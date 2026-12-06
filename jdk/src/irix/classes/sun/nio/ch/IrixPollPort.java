/*
 * Copyright (c) 2008, 2024, Oracle and/or its affiliates. All rights reserved.
 * Copyright (c) 2012, 2024 SAP SE. All rights reserved.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 * This code is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 only, as
 * published by the Free Software Foundation.  Oracle designates this
 * particular file as subject to the "Classpath" exception as provided
 * by Oracle in the LICENSE file that accompanied this code.
 *
 * This code is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
 * version 2 for more details (a copy is included in the LICENSE file that
 * accompanied this code).
 *
 * You should have received a copy of the GNU General Public License version
 * 2 along with this work; if not, write to the Free Software Foundation,
 * Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301 USA.
 *
 * Please contact Oracle, 500 Oracle Parkway, Redwood Shores, CA 94065 USA
 * or visit www.oracle.com if you need additional information or have any
 * questions.
 */

package sun.nio.ch;

import java.io.IOException;
import java.nio.channels.spi.AsynchronousChannelProvider;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Iterator;
import java.util.Map;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.RejectedExecutionException;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.locks.ReentrantLock;
import sun.misc.Unsafe;

/**
 * AsynchronousChannelGroup implementation based on poll(2), for IRIX. AixPollPort with
 * AIX's pollset replaced by a map of one-shot interests that every poll passes to poll(2).
 *
 * As there, one handler thread at a time polls; it hands the other events to the threads
 * waiting on the queue. Two pipes wake the poller: one for tasks and shutdown, one for
 * changes to the interests (startPoll, preUnregister). Those changes are synchronous: they
 * either run while no thread polls, or the caller interrupts the poll and waits for the
 * poller to make them. So once preUnregister returns, no poll(2) has the file descriptor,
 * which matters on IRIX: close(2) blocks while another thread polls the descriptor.
 */
final class IrixPollPort
    extends Port
{
    private static final Unsafe UNSAFE = Unsafe.getUnsafe();

    // struct pollfd { int fd; short events; short revents; }
    private static final int SIZE_POLLFD = 8;
    private static final int FD_OFFSET = 0;
    private static final int EVENT_OFFSET = 4;
    private static final int REVENT_OFFSET = 6;

    static {
        IOUtil.load();
    }

    // fd -> events of interest, one-shot (guarded by controlQueue)
    private final Map<Integer, Integer> interests = new HashMap<>();

    // true if port is closed
    private boolean closed;

    // pipe used for wakeups and shutdown: sp[0] is polled, sp[1] written
    private final int[] sp;

    // pipe used to interrupt the poll for interest changes
    private final int[] ctlSp;

    // number of wakeups pending
    private final AtomicInteger wakeupCount = new AtomicInteger();

    // the pollfd array (the polling thread only)
    private long pollArray;
    private int pollCapacity;

    // the ready events of the last poll (the polling thread only)
    private int[] readyFds = new int[16];
    private int[] readyEvents = new int[16];

    // maximum number of events to queue for the other handler threads
    private static final int MAX_EVENTS_TO_POLL = 512;

    // An Event is a channel and the events it is ready for
    static class Event {
        final PollableChannel channel;
        final int events;

        Event(PollableChannel channel, int events) {
            this.channel = channel;
            this.events = events;
        }

        PollableChannel channel()   { return channel; }
        int events()                { return events; }
    }

    // queue of events for cases that a polling thread dequeues more than one event
    private final ArrayBlockingQueue<Event> queue;
    private final Event NEED_TO_POLL = new Event(null, 0);
    private final Event EXECUTE_TASK_OR_SHUTDOWN = new Event(null, 0);
    private final Event CONTINUE_AFTER_CTL_EVENT = new Event(null, 0);

    // A change to the interests
    static class ControlEvent {
        final int fd;
        final int events;
        final boolean removeOnly;

        ControlEvent(int fd, int events, boolean removeOnly) {
            this.fd = fd;
            this.events = events;
            this.removeOnly = removeOnly;
        }
    }

    // changes not made yet (also the monitor that guards interests)
    private final HashSet<ControlEvent> controlQueue = new HashSet<>();

    // held by the polling thread while it polls
    private final ReentrantLock controlLock = new ReentrantLock();

    IrixPollPort(AsynchronousChannelProvider provider, ThreadPool pool)
        throws IOException
    {
        super(provider, pool);
        long p = IOUtil.makePipe(false);
        this.sp = new int[] { (int) (p >>> 32), (int) p };
        try {
            p = IOUtil.makePipe(false);
        } catch (RuntimeException | Error x) {  // JDK 8's makePipe declares no IOException
            FileDispatcherImpl.closeIntFD(sp[0]);
            FileDispatcherImpl.closeIntFD(sp[1]);
            throw x;
        }
        this.ctlSp = new int[] { (int) (p >>> 32), (int) p };
        this.queue = new ArrayBlockingQueue<>(MAX_EVENTS_TO_POLL);
        this.queue.offer(NEED_TO_POLL);
    }

    IrixPollPort start() {
        startThreads(new EventHandlerTask());
        return this;
    }

    /**
     * Release all resources
     */
    private void implClose() {
        synchronized (this) {
            if (closed)
                return;
            closed = true;
        }
        if (pollArray != 0) {
            UNSAFE.freeMemory(pollArray);
            pollArray = 0;
        }
        try {
            FileDispatcherImpl.closeIntFD(sp[0]);
            FileDispatcherImpl.closeIntFD(sp[1]);
            FileDispatcherImpl.closeIntFD(ctlSp[0]);
            FileDispatcherImpl.closeIntFD(ctlSp[1]);
        } catch (IOException ignore) { }
    }

    private static void interrupt(int fd) {
        try {
            write1(fd);
        } catch (IOException x) {
            throw new AssertionError(x);
        }
    }

    void wakeup() {
        if (wakeupCount.incrementAndGet() == 1) {
            // write byte to pipe to unblock the poll
            interrupt(sp[1]);
        }
    }

    @Override
    void executeOnHandlerTask(Runnable task) {
        synchronized (this) {
            if (closed)
                throw new RejectedExecutionException();
            offerTask(task);
            wakeup();
        }
    }

    @Override
    void shutdownHandlerTasks() {
        // If no tasks are running then just release resources; otherwise
        // write to the one end of the pipe to wakeup the poll threads.
        int nThreads = threadCount();
        if (nThreads == 0) {
            implClose();
        } else {
            // send interrupt to each thread
            while (nThreads-- > 0) {
                wakeup();
            }
        }
    }

    // invoke by clients to register a file descriptor
    @Override
    void startPoll(int fd, int events) {
        queueControlEvent(new ControlEvent(fd, events, false));
    }

    // Callback method for implementations that need special handling when fd is removed
    @Override
    protected void preUnregister(int fd) {
        queueControlEvent(new ControlEvent(fd, 0, true));
    }

    // Add control event into queue and wait for completion.
    private void queueControlEvent(ControlEvent ev) {
        synchronized (controlQueue) {
            controlQueue.add(ev);
            // interrupt the poll so the polling thread makes the change
            interrupt(ctlSp[1]);
            do {
                // make the changes ourselves if no thread polls
                if (controlLock.tryLock()) {
                    try {
                        processControlQueue();
                    } finally {
                        controlLock.unlock();
                    }
                } else {
                    try {
                        // the polling thread makes the change
                        controlQueue.wait(100);
                    } catch (InterruptedException e) {
                        // ignore exception and try again
                    }
                }
            } while (controlQueue.contains(ev));
        }
    }

    // Make the queued changes (holding the controlQueue monitor).
    private void processControlQueue() {
        Iterator<ControlEvent> iter = controlQueue.iterator();
        while (iter.hasNext()) {
            ControlEvent ev = iter.next();
            if (ev.removeOnly) {
                interests.remove(ev.fd);
            } else {
                interests.put(ev.fd, ev.events);
            }
            iter.remove();
        }
        controlQueue.notifyAll();
    }

    private void ensureCapacity(int n) {
        if (n > pollCapacity) {
            int cap = Math.max(n, pollCapacity * 2);
            long a = UNSAFE.allocateMemory((long) cap * SIZE_POLLFD);
            if (pollArray != 0) {
                UNSAFE.freeMemory(pollArray);
            }
            pollArray = a;
            pollCapacity = cap;
        }
    }

    // poll(2); its own native, not PollPoller's: using PollPoller would initialize Poller
    // (and start its threads) from here, and Poller's initializer creates PollPollers
    // before PollPoller's own initializer has run
    private static native int poll0(long pollAddress, int numfds, int timeout);

    // write a byte to a wakeup pipe (JDK 8 has no IOUtil.write1)
    private static native void write1(int fd) throws IOException;

    private static void putPollFd(long p, int fd, int events) {
        UNSAFE.putInt(p + FD_OFFSET, fd);
        UNSAFE.putShort(p + EVENT_OFFSET, (short) events);
        UNSAFE.putShort(p + REVENT_OFFSET, (short) 0);
    }

    /*
     * Task to process events from poll and dispatch to the channel's
     * onEvent handler.
     *
     * Events are retrieved from poll in batch and offered to a BlockingQueue
     * where they are consumed by handler threads. A special "NEED_TO_POLL"
     * event is used to signal one consumer to re-poll when all events have
     * been consumed.
     */
    private class EventHandlerTask implements Runnable {
        // Polls and returns the number of ready file descriptors in readyFds/readyEvents.
        private int pollOnce() throws IOException {
            controlLock.lock();
            try {
                int n;
                synchronized (controlQueue) {
                    n = interests.size() + 2;
                    ensureCapacity(n);
                    putPollFd(pollArray, sp[0], Net.POLLIN);
                    putPollFd(pollArray + SIZE_POLLFD, ctlSp[0], Net.POLLIN);
                    int i = 2;
                    for (Map.Entry<Integer, Integer> e : interests.entrySet()) {
                        putPollFd(pollArray + (long) i++ * SIZE_POLLFD, e.getKey(), e.getValue());
                    }
                }
                int ready = poll0(pollArray, n, -1);
                if (ready <= 0) {
                    return 0;   // EINTR
                }
                if (ready > readyFds.length) {
                    int len = Math.min(ready, MAX_EVENTS_TO_POLL);
                    readyFds = new int[len];
                    readyEvents = new int[len];
                }
                // at most what the event queue holds (with NEED_TO_POLL); the rest keep their
                // interest and are reported by the next poll
                int max = Math.min(ready, MAX_EVENTS_TO_POLL - 1);
                int m = 0;
                synchronized (controlQueue) {
                    for (int i = 0; i < n && m < max; i++) {
                        long p = pollArray + (long) i * SIZE_POLLFD;
                        int revents = UNSAFE.getShort(p + REVENT_OFFSET) & 0xffff;
                        if (revents != 0) {
                            int fd = UNSAFE.getInt(p + FD_OFFSET);
                            // one-shot: a channel's interest ends when it is reported
                            if (fd != sp[0] && fd != ctlSp[0]) {
                                interests.remove(fd);
                            }
                            readyFds[m] = fd;
                            readyEvents[m] = revents;
                            m++;
                        }
                    }
                }
                return m;
            } finally {
                controlLock.unlock();
            }
        }

        private Event poll() throws IOException {
            try {
                for (;;) {
                    int n = pollOnce();
                    /*
                     * 'n' events have been read. Here we map them to their
                     * corresponding channel in batch and queue n-1 so that
                     * they can be handled by other handler threads. The last
                     * event is handled by this thread (and so is not queued).
                     */
                    fdToChannelLock.readLock().lock();
                    try {
                        while (n-- > 0) {
                            int fd = readyFds[n];

                            // wakeup
                            if (fd == sp[0]) {
                                if (wakeupCount.decrementAndGet() == 0) {
                                    // no more wakeups so drain pipe
                                    IOUtil.drain(sp[0]);
                                }

                                // queue special event if there are more events
                                // to handle.
                                if (n > 0) {
                                    queue.offer(EXECUTE_TASK_OR_SHUTDOWN);
                                    continue;
                                }
                                return EXECUTE_TASK_OR_SHUTDOWN;
                            }

                            // wakeup to process control event
                            if (fd == ctlSp[0]) {
                                synchronized (controlQueue) {
                                    IOUtil.drain(ctlSp[0]);
                                    processControlQueue();
                                }
                                if (n > 0) {
                                    continue;
                                }
                                return CONTINUE_AFTER_CTL_EVENT;
                            }

                            PollableChannel channel = fdToChannel.get(fd);
                            if (channel != null) {
                                Event ev = new Event(channel, readyEvents[n]);

                                // n-1 events are queued; This thread handles
                                // the last one except for the wakeup
                                if (n > 0) {
                                    queue.offer(ev);
                                } else {
                                    return ev;
                                }
                            }
                        }
                    } finally {
                        fdToChannelLock.readLock().unlock();
                    }
                }
            } finally {
                // to ensure that some thread will poll when all events have
                // been consumed
                queue.offer(NEED_TO_POLL);
            }
        }

        public void run() {
            Invoker.GroupAndInvokeCount myGroupAndInvokeCount =
                Invoker.getGroupAndInvokeCount();
            final boolean isPooledThread = (myGroupAndInvokeCount != null);
            boolean replaceMe = false;
            Event ev;
            try {
                for (;;) {
                    // reset invoke count
                    if (isPooledThread)
                        myGroupAndInvokeCount.resetInvokeCount();

                    try {
                        replaceMe = false;
                        ev = queue.take();

                        // no events and this thread has been "selected" to
                        // poll for more.
                        if (ev == NEED_TO_POLL) {
                            try {
                                ev = poll();
                            } catch (IOException x) {
                                x.printStackTrace();
                                return;
                            }
                        }
                    } catch (InterruptedException x) {
                        continue;
                    }

                    // contine after we processed a control event
                    if (ev == CONTINUE_AFTER_CTL_EVENT) {
                        continue;
                    }

                    // handle wakeup to execute task or shutdown
                    if (ev == EXECUTE_TASK_OR_SHUTDOWN) {
                        Runnable task = pollTask();
                        if (task == null) {
                            // shutdown request
                            return;
                        }
                        // run task (may throw error/exception)
                        replaceMe = true;
                        task.run();
                        continue;
                    }

                    // process event
                    try {
                        ev.channel().onEvent(ev.events(), isPooledThread);
                    } catch (Error | RuntimeException x) {
                        replaceMe = true;
                        throw x;
                    }
                }
            } finally {
                // last handler to exit when shutdown releases resources
                int remaining = threadExit(this, replaceMe);
                if (remaining == 0 && isShutdown()) {
                    implClose();
                }
            }
        }
    }
}
