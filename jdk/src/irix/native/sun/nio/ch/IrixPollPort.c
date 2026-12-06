/*
 * Copyright (c) 2026. IRIX port.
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
 */

/* IrixPollPort's natives (from the JDK 25 IRIX port's PollPoller.c). */

#include <errno.h>
#include <poll.h>
#include <unistd.h>

#include "jni.h"
#include "jni_util.h"
#include "jvm.h"
#include "jlong.h"
#include "nio.h"
#include "sun_nio_ch_IrixPollPort.h"

JNIEXPORT jint JNICALL
Java_sun_nio_ch_IrixPollPort_poll0(JNIEnv *env, jclass clazz,
                                   jlong address, jint numfds, jint timeout)
{
    struct pollfd *a = (struct pollfd *) jlong_to_ptr(address);
    int res = poll(a, (nfds_t) numfds, timeout);
    if (res < 0) {
        if (errno == EINTR) {
            return IOS_INTERRUPTED;
        }
        JNU_ThrowIOExceptionWithLastError(env, "poll failed");
        return IOS_THROWN;
    }
    return (jint) res;
}

JNIEXPORT void JNICALL
Java_sun_nio_ch_IrixPollPort_write1(JNIEnv *env, jclass clazz, jint fd)
{
    char c = 1;
    int res;
    do {
        res = write(fd, &c, 1);
    } while (res < 0 && errno == EINTR);
    if (res < 0 && errno != EAGAIN) {
        JNU_ThrowIOExceptionWithLastError(env, "write failed");
    }
}
