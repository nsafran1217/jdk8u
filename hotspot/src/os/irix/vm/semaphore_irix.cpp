/*
 * Copyright (c) 2018, Oracle and/or its affiliates. All rights reserved.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 * This code is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 only, as
 * published by the Free Software Foundation.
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
 *
 */

#include "precompiled/precompiled.hpp"
#include "semaphore_irix.hpp"
#include "utilities/debug.hpp"

#include <errno.h>
#include <sys/time.h>

IrixSemaphore::IrixSemaphore(uint value) : _count(value) {
  int ret = pthread_mutex_init(&_mutex, NULL);
  guarantee(ret == 0, err_msg("pthread_mutex_init failed: %d", ret));
  ret = pthread_cond_init(&_cond, NULL);
  guarantee(ret == 0, err_msg("pthread_cond_init failed: %d", ret));
}

IrixSemaphore::~IrixSemaphore() {
  pthread_cond_destroy(&_cond);
  pthread_mutex_destroy(&_mutex);
}

void IrixSemaphore::signal(uint count) {
  pthread_mutex_lock(&_mutex);
  _count += count;
  if (count == 1) {
    pthread_cond_signal(&_cond);
  } else {
    pthread_cond_broadcast(&_cond);
  }
  pthread_mutex_unlock(&_mutex);
}

void IrixSemaphore::wait() {
  pthread_mutex_lock(&_mutex);
  while (_count == 0) {
    int ret = pthread_cond_wait(&_cond, &_mutex);
    assert(ret == 0 || ret == EINTR, err_msg("pthread_cond_wait failed: %d", ret));
  }
  _count--;
  pthread_mutex_unlock(&_mutex);
}

bool IrixSemaphore::trywait() {
  pthread_mutex_lock(&_mutex);
  bool got = _count > 0;
  if (got) {
    _count--;
  }
  pthread_mutex_unlock(&_mutex);
  return got;
}

bool IrixSemaphore::timedwait(struct timespec ts) {
  pthread_mutex_lock(&_mutex);
  while (_count == 0) {
    int ret = pthread_cond_timedwait(&_cond, &_mutex, &ts);
    if (ret == ETIMEDOUT) {
      break;
    }
    assert(ret == 0 || ret == EINTR, err_msg("pthread_cond_timedwait failed: %d", ret));
  }
  bool got = _count > 0;
  if (got) {
    _count--;
  }
  pthread_mutex_unlock(&_mutex);
  return got;
}

bool IrixSemaphore::timedwait(unsigned int sec, int nsec) {
  struct timeval tv;
  gettimeofday(&tv, NULL);
  jlong nanos = (jlong)tv.tv_usec * 1000 + nsec;
  struct timespec ts;
  ts.tv_sec = tv.tv_sec + sec + (time_t)(nanos / NANOSECS_PER_SEC);
  ts.tv_nsec = (long)(nanos % NANOSECS_PER_SEC);
  return timedwait(ts);
}
