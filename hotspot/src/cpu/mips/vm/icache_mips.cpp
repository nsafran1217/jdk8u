/*
 * Copyright (c) 1997, 2010, Oracle and/or its affiliates. All rights reserved.
 * Copyright (c) 2015, 2021, Loongson Technology. All rights reserved.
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

#include "precompiled.hpp"
#include "asm/macroAssembler.hpp"
#include "runtime/icache.hpp"

#ifdef TARGET_OS_FAMILY_irix
#include <sys/cachectl.h>

#define __ _masm->

// The R10000 family's I-cache is not coherent with stores (Loongson 3's is, hence Loongson's
// empty stub): new code is not seen by instruction fetch until the data cache is written back
// and the I-cache invalidated. IRIX's cacheflush(2) does both over a range, on every CPU.
// (iris doesn't model the incoherence: check JIT code on real hardware.)
static int icache_flush(address addr, int lines, int magic) {
  if (lines > 0) {
    ::cacheflush((void*)addr, lines << ICache::log2_line_size, BCACHE);
  }
  return magic;
}

void ICacheStubGenerator::generate_icache_flush(ICache::flush_icache_stub_t* flush_icache_stub) {
  address start = (address)icache_flush;
  *flush_icache_stub = (ICache::flush_icache_stub_t)start;

  // ICache::invalidate_range() requires its first call to be for the flush stub.
  ICache::invalidate_range(start, 0);

  {
    StubCodeMark mark(this, "ICache", "fake_stub_for_inlined_icache_flush");
    __ jr(RA);
    __ delayed()->nop();
  }
}

#undef __

#else

void ICacheStubGenerator::generate_icache_flush(ICache::flush_icache_stub_t* flush_icache_stub)
{
#define __ _masm->
  StubCodeMark mark(this, "ICache", "flush_icache_stub");
  address start = __ pc();

  __ jr_hb(RA);
  __ delayed()->ori(V0, RA2, 0);

  *flush_icache_stub = (ICache::flush_icache_stub_t)start;
#undef __
}

#endif
