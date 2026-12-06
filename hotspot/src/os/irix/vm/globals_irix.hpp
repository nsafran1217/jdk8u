/*
 * Copyright (c) 2005, 2011, Oracle and/or its affiliates. All rights reserved.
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

#ifndef OS_IRIX_VM_GLOBALS_IRIX_HPP
#define OS_IRIX_VM_GLOBALS_IRIX_HPP

//
// Defines Irix specific flags. They are not available on other platforms.
//
#define RUNTIME_OS_FLAGS(develop, develop_pd, product, product_pd, diagnostic, notproduct) \
  product(bool, UseOprofile, false,                                     \
        "enable support for Oprofile profiler")                         \
                                                                        \
  product(uintx, IrixPageSize, 0,                                       \
          "IRIX: the page size to ask the kernel for in data and stack "\
          "mappings created after VM start (heap, code cache, "         \
          "metaspace, malloc): pm_setdefault, like dplace(1) "          \
          "-data_pagesize. 0: the system's (16 KB). Sizes the kernel "  \
          "has enabled: sysmp MPSA_LPGSTATS (64K on an Octane)")        \
                                                                        \
  product(bool, IrixBoundThreads, false,                                \
          "IRIX: create Java threads as bound pthreads "                \
          "(PTHREAD_SCOPE_BOUND_NP: each on its own kernel execution "  \
          "vehicle, not multiplexed). Threads that use OpenGL need "    \
          "it: libGL's per-thread page (page 0, which rld maps "        \
          "MAP_LOCAL) vanishes from an unbound thread when another "    \
          "thread forks (tools/gate/glpage.c)")                         \
                                                                        \
  diagnostic(ccstr, PCSampleFile, NULL,                                 \
          "IRIX: sample the pc of every thread (sprofil) over the code "\
          "cache, libjvm and the other loaded objects; write the "      \
          "histogram to this file at exit (%p: the pid) and the code "  \
          "cache map to /tmp/perf-<pid>.map (tools/jitprof.py)")        \
                                                                        \
  diagnostic(intx, PCSampleDelay, 0,                                    \
          "With PCSampleFile: start sampling this many seconds after "  \
          "VM start")                                                   \
                                                                        \
  diagnostic(bool, PCSampleFast, false,                                 \
          "With PCSampleFile: sample every 1 ms (sprofil PROF_FAST) "   \
          "instead of every 10 ms")

//
// Defines Irix-specific default values. The flags are available on all
// platforms, but they may have different default values on other platforms.
//
define_pd_global(bool, UseLargePages, false);
define_pd_global(bool, UseLargePagesIndividualAllocation, false);
define_pd_global(bool, UseOSErrorReporting, false);
define_pd_global(bool, UseThreadPriorities, true) ;

#endif // OS_IRIX_VM_GLOBALS_IRIX_HPP
