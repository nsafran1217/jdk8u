/*
 * Copyright (c) 2003, 2013, Oracle and/or its affiliates. All rights reserved.
 * Copyright 2007, 2008, 2009, 2010 Red Hat, Inc.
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


// IRIX/MIPS (N64, big-endian, MIPS IV) for the template interpreter, C1 and C2.
// Built from os_irix_zero.cpp (IRIX stacks, FP state, context printing), Loongson's
// os_linux_mips.cpp (the JIT signal paths) and the JDK 25 IRIX port's os_irix_mips.cpp
// (ucontext on gregs[CTX_*], SIGTRAP for "break").

#include <pthread.h>
#include <sys/resource.h>

#include "asm/macroAssembler.hpp"
#include "classfile/classLoader.hpp"
#include "classfile/systemDictionary.hpp"
#include "classfile/vmSymbols.hpp"
#include "code/icBuffer.hpp"
#include "code/vtableStubs.hpp"
#include "interpreter/interpreter.hpp"
#include "jvm_irix.h"
#include "memory/allocation.inline.hpp"
#include "mutex_irix.inline.hpp"
#include "nativeInst_mips.hpp"
#include "os_share_irix.hpp"
#include "prims/jniFastGetField.hpp"
#include "prims/jvm.h"
#include "prims/jvm_misc.hpp"
#include "runtime/arguments.hpp"
#include "runtime/extendedPC.hpp"
#include "runtime/frame.inline.hpp"
#include "runtime/interfaceSupport.hpp"
#include "runtime/java.hpp"
#include "runtime/javaCalls.hpp"
#include "runtime/mutexLocker.hpp"
#include "runtime/osThread.hpp"
#include "runtime/sharedRuntime.hpp"
#include "runtime/stubRoutines.hpp"
#include "runtime/thread.inline.hpp"
#include "runtime/timer.hpp"
#include "utilities/events.hpp"
#include "utilities/vmError.hpp"
#include "utilities/debug.hpp"

# include <sys/types.h>
# include <signal.h>
# include <errno.h>
# include <ucontext.h>

address os::current_stack_pointer() {
  // Not "return &local": GCC folds that to 0 (found in the Zero port).
  return (address)__builtin_frame_address(0);
}

char* os::non_memory_address_word() {
  // Must never look like an address returned by reserve_memory,
  // even in its subfields (as defined by the CPU immediate fields,
  // if the CPU splits constants across multiple instructions).
  return (char*) -1;
}

void os::initialize_thread(Thread* thr) {
  // Nothing to do.
}

address os::Irix::ucontext_get_pc(ucontext_t* uc) {
  // IRIX N64: uc_mcontext.gregs[CTX_EPC] (irix-ports tools/gate/sigprobe.c).
  return (address)uc->uc_mcontext.gregs[CTX_EPC];
}

static void ucontext_set_pc(ucontext_t* uc, address pc) {
  uc->uc_mcontext.gregs[CTX_EPC] = (greg_t)pc;
}

intptr_t* os::Irix::ucontext_get_sp(ucontext_t* uc) {
  return (intptr_t*)uc->uc_mcontext.gregs[CTX_SP];
}

intptr_t* os::Irix::ucontext_get_fp(ucontext_t* uc) {
  // $s8 is the frame pointer (GCC -fno-omit-frame-pointer; FP in generated code).
  return (intptr_t*)uc->uc_mcontext.gregs[CTX_S8];
}

// For Forte Analyzer AsyncGetCallTrace profiling support: nested signal frames are not
// skipped, so this is os::fetch_frame_from_context().
ExtendedPC os::Irix::fetch_frame_from_ucontext(Thread* thread,
  ucontext_t* uc, intptr_t** ret_sp, intptr_t** ret_fp) {
  assert(thread != NULL, "just checking");
  assert(ret_sp != NULL, "just checking");
  assert(ret_fp != NULL, "just checking");
  return os::fetch_frame_from_context(uc, ret_sp, ret_fp);
}

ExtendedPC os::fetch_frame_from_context(void* ucVoid,
                    intptr_t** ret_sp, intptr_t** ret_fp) {
  ExtendedPC  epc;
  ucontext_t* uc = (ucontext_t*)ucVoid;
  if (uc != NULL) {
    epc = ExtendedPC(os::Irix::ucontext_get_pc(uc));
    if (ret_sp) *ret_sp = os::Irix::ucontext_get_sp(uc);
    if (ret_fp) *ret_fp = os::Irix::ucontext_get_fp(uc);
  } else {
    // construct empty ExtendedPC for return value checking
    epc = ExtendedPC(NULL);
    if (ret_sp) *ret_sp = (intptr_t *)NULL;
    if (ret_fp) *ret_fp = (intptr_t *)NULL;
  }
  return epc;
}

frame os::fetch_frame_from_context(void* ucVoid) {
  intptr_t* sp;
  intptr_t* fp;
  ExtendedPC epc = fetch_frame_from_context(ucVoid, &sp, &fp);
  return frame(sp, fp, epc.pc());
}

// GCC keeps the frame pointer (-fno-omit-frame-pointer).
frame os::get_sender_for_C_frame(frame* fr) {
  return frame(fr->sender_sp(), fr->link(), fr->sender_pc());
}

intptr_t* __attribute__((noinline)) os::get_previous_fp() {
  return (intptr_t*)__builtin_frame_address(1);
}

frame os::current_frame() {
  // As the JDK 25 IRIX port: only the error reporter uses this, for the stack bounds
  // (the sp) and a native stack walk (a frame without a pc is skipped).
  frame dummy = frame();
  dummy.set_sp((intptr_t *) current_stack_pointer());
  return dummy;
}

// Utility functions

extern "C" JNIEXPORT int
JVM_handle_irix_signal(int sig,
                       siginfo_t* info,
                       void* ucVoid,
                       int abort_if_unrecognized) {
  ucontext_t* uc = (ucontext_t*) ucVoid;

  Thread* t = ThreadLocalStorage::get_thread_slow();

  SignalHandlerMark shm(t);

  // Note: it's not uncommon that JNI code uses signal/sigset to install
  // then restore certain signal handler (e.g. to temporarily block SIGPIPE,
  // or have a SIGILL handler when detecting CPU type). When that happens,
  // JVM_handle_irix_signal() might be invoked with junk info/ucVoid. To
  // avoid unnecessary crash when libjsig is not preloaded, try handle signals
  // that do not require siginfo/ucontext first.

  if (sig == SIGPIPE || sig == SIGXFSZ) {
    // allow chained handler to go first
    if (os::Irix::chained_handler(sig, info, ucVoid)) {
      return true;
    } else {
      if (PrintMiscellaneous && (WizardMode || Verbose)) {
        char buf[64];
        warning("Ignoring %s - see bugs 4229104 or 646499219",
                os::exception_name(sig, buf, sizeof(buf)));
      }
      return true;
    }
  }

  JavaThread* thread = NULL;
  VMThread* vmthread = NULL;
  if (os::Irix::signal_handlers_are_installed) {
    if (t != NULL ){
      if(t->is_Java_thread()) {
        thread = (JavaThread*)t;
      }
      else if(t->is_VM_thread()){
        vmthread = (VMThread *)t;
      }
    }
  }

  // SafeFetch32/N faulted (any thread): continue at its continuation, which returns the
  // error value. Loongson's linux_mips handler lacked this; irix_check_page_zero (os_irix.cpp)
  // relies on it.
  if ((sig == SIGSEGV || sig == SIGBUS) && uc != NULL) {
    address fault_pc = os::Irix::ucontext_get_pc(uc);
    if (StubRoutines::is_safefetch_fault(fault_pc)) {
      ucontext_set_pc(uc, StubRoutines::continuation_for_safefetch_fault(fault_pc));
      return true;
    }
  }

  // decide if this trap can be handled by a stub
  address stub = NULL;
  address pc   = NULL;

  //%note os_trap_1
  if (info != NULL && uc != NULL && thread != NULL) {
    pc = (address) os::Irix::ucontext_get_pc(uc);

    // Handle ALL stack overflow variations here
    if (sig == SIGSEGV) {
      address addr = (address) info->si_addr;

      // check if fault address is within thread stack
      if (addr < thread->stack_base() &&
          addr >= thread->stack_base() - thread->stack_size()) {
        // stack overflow
        if (thread->in_stack_yellow_zone(addr)) {
          thread->disable_stack_yellow_zone();
          if (thread->thread_state() == _thread_in_Java) {
            // Throw a stack overflow exception.  Guard pages will be reenabled
            // while unwinding the stack.
            stub = SharedRuntime::continuation_for_implicit_exception(thread, pc, SharedRuntime::STACK_OVERFLOW);
          } else {
            // Thread was in the vm or native code.  Return and try to finish.
            return 1;
          }
        } else if (thread->in_stack_red_zone(addr)) {
          // Fatal red zone violation.  Disable the guard pages and fall through
          // to handle_unexpected_exception way down below.
          thread->disable_stack_red_zone();
          tty->print_raw_cr("An irrecoverable stack overflow has occurred.");
        }
        // IRIX stacks do not grow on demand below a pthread's mapping (no MAP_GROWSDOWN):
        // nothing to expand.
      }
    }

    if (thread->thread_state() == _thread_in_Java) {
      // Java thread running in Java code => find exception handler if any
      // a fault inside compiled code, the interpreter, or a stub
      int insn = *(int*)pc;   // a whole word: the opcode fields are not byte-aligned (big-endian)

      // Handle signal from NativeJump::patch_verified_entry(): a COP0 instruction, which
      // traps from user mode (SIGILL).
      if ((sig == SIGILL || sig == SIGTRAP) && nativeInstruction_at(pc)->is_sigill_zombie_not_entrant()) {
        stub = SharedRuntime::get_handle_wrong_method_stub();
      } else if (sig == SIGSEGV && os::is_poll_address((address)info->si_addr)) {
        stub = SharedRuntime::get_poll_stub(pc);
      } else if (sig == SIGBUS /* && info->si_code == BUS_OBJERR */) {
        // BugId 4454115: A read from a MappedByteBuffer can fault
        // here if the underlying file has been truncated.
        // Do not crash the VM in such a case.
        CodeBlob* cb = CodeCache::find_blob_unsafe(pc);
        nmethod* nm = (cb != NULL && cb->is_nmethod()) ? (nmethod*)cb : NULL;
        if (nm != NULL && nm->has_unsafe_access()) {
          stub = StubRoutines::handler_for_unsafe_access();
        }
      } else if ((sig == SIGFPE || sig == SIGTRAP) &&
                 ((insn >> 26) & 0x3f) == 0 && (insn & 0x3f) == Assembler::teq_op) {
        // Integer division by zero: compiled code uses an explicit "teq" (the R10000/R12000
        // "div" does not trap). IRIX may deliver SIGTRAP rather than SIGFPE for a trap.
        stub = SharedRuntime::continuation_for_implicit_exception(thread,
                                pc,
                                SharedRuntime::IMPLICIT_DIVIDE_BY_ZERO);
      } else if (sig == SIGTRAP && ((insn >> 26) & 0x3f) == 0 && (insn & 0x3f) == Assembler::break_op) {
        // MacroAssembler::stop() has already printed its message: report and die.
        VMError err(t, sig, pc, info, ucVoid);
        err.report_and_die();
      } else if (sig == SIGSEGV &&
          !MacroAssembler::needs_explicit_null_check((intptr_t)info->si_addr)) {
        // Determination of interpreter/vtable stub/compiled code null exception
        stub = SharedRuntime::continuation_for_implicit_exception(thread, pc, SharedRuntime::IMPLICIT_NULL);
      }
    } else if (thread->thread_state() == _thread_in_vm &&
               sig == SIGBUS && /* info->si_code == BUS_OBJERR && */
               thread->doing_unsafe_access()) {
      stub = StubRoutines::handler_for_unsafe_access();
    }

    // jni_fast_Get<Primitive>Field can trap at certain pc's if a GC kicks in
    // and the heap gets shrunk before the field access.
    if ((sig == SIGSEGV) || (sig == SIGBUS)) {
      address addr = JNI_FastGetField::find_slowcase_pc(pc);
      if (addr != (address)-1) {
        stub = addr;
      }
    }

    // Check to see if we caught the safepoint code in the
    // process of write protecting the memory serialization page.
    // It write enables the page immediately after protecting it
    // so we can just return to retry the write.
    if ((sig == SIGSEGV) &&
        os::is_memory_serialize_page(thread, (address) info->si_addr)) {
      // Block current thread until the memory serialize page permission restored.
      os::block_on_serialize_page_trap();
      return true;
    }
  }

  if (stub != NULL) {
    // save all thread context in case we need to restore it
    if (thread != NULL) thread->set_saved_exception_pc(pc);

    ucontext_set_pc(uc, stub);
    return true;
  }

  // signal-chaining
  if (os::Irix::chained_handler(sig, info, ucVoid)) {
     return true;
  }

  if (!abort_if_unrecognized) {
    // caller wants another chance, so give it to him
    return false;
  }

  if (pc == NULL && uc != NULL) {
    pc = os::Irix::ucontext_get_pc(uc);
  }

  // unmask current signal
  sigset_t newset;
  sigemptyset(&newset);
  sigaddset(&newset, sig);
  sigprocmask(SIG_UNBLOCK, &newset, NULL);

  VMError err(t, sig, pc, info, ucVoid);
  err.report_and_die();

  ShouldNotReachHere();
  return true; // Mute compiler
}

void os::Irix::init_thread_fpu_state(void) {
  // IRIX starts processes with the FP control register's FS bit set (flush subnormal
  // results to zero), which breaks Java's gradual underflow: 4.9E-324 parsed as 0.0
  // (tools/gate/FINDINGS.md, FP). Clear it; threads created afterwards inherit it.
  // (Loongson's SetFSFOFN flag is not used on IRIX.)
  unsigned int fcsr;
  __asm__ volatile("cfc1 %0, $31" : "=r"(fcsr));
  fcsr &= ~0x01000000u;   // FPCSR_FLUSH_ZERO
  __asm__ volatile("ctc1 %0, $31" : : "r"(fcsr));
}

bool os::is_allocatable(size_t bytes) {
  return true;
}

///////////////////////////////////////////////////////////////////////////////
// thread stack

size_t os::Irix::min_stack_allowed = 64 * K;

bool os::Irix::supports_variable_stack_size() {
  return true;
}

size_t os::Irix::default_stack_size(os::ThreadType thr_type) {
#ifdef _LP64
  size_t s = (thr_type == os::compiler_thread ? 4 * M : 1 * M);
#else
  size_t s = (thr_type == os::compiler_thread ? 2 * M : 512 * K);
#endif // _LP64
  return s;
}

size_t os::Irix::default_guard_size(os::ThreadType thr_type) {
  // Only enable glibc guard pages for non-Java threads
  // (Java threads have HotSpot guard pages)
  return (thr_type == java_thread ? 0 : page_size());
}

static void current_stack_region(address *bottom, size_t *size) {
  // No pthread_attr_get_np on IRIX: /proc and libpthread's save area (os_irix.cpp).
  address base;
  os::Irix::current_stack_base_and_size(&base, size);
  *bottom = base - *size;
}

address os::current_stack_base() {
  address bottom;
  size_t size;
  current_stack_region(&bottom, &size);
  return bottom + size;
}

size_t os::current_stack_size() {
  // stack size includes normal stack and HotSpot guard pages
  address bottom;
  size_t size;
  current_stack_region(&bottom, &size);
  return size;
}

/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////
// helper functions for fatal error handler

void os::print_context(outputStream* st, void* context) {
  if (context == NULL) {
    return;
  }
  const ucontext_t* uc = (const ucontext_t*)context;
  const greg_t* g = uc->uc_mcontext.gregs;
  st->print_cr("Registers:");
  static const char* names[32] = {
    "zero", "at", "v0", "v1", "a0", "a1", "a2", "a3",
    "a4", "a5", "a6", "a7", "t0", "t1", "t2", "t3",
    "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7",
    "t8", "t9", "k0", "k1", "gp", "sp", "s8", "ra" };
  for (int i = 0; i < 32; i++) {
    st->print("%-4s=" INTPTR_FORMAT "%s", names[i], (intptr_t)g[i], (i % 4 == 3) ? "\n" : "  ");
  }
  st->print_cr("epc =" INTPTR_FORMAT "  cause=" INTPTR_FORMAT "  sr=" INTPTR_FORMAT,
               (intptr_t)g[CTX_EPC], (intptr_t)g[CTX_CAUSE], (intptr_t)g[CTX_SR]);
  st->print_cr("mdlo=" INTPTR_FORMAT "  mdhi=" INTPTR_FORMAT, (intptr_t)g[CTX_MDLO], (intptr_t)g[CTX_MDHI]);
  st->cr();
}

void os::print_register_info(outputStream *st, void *context) {
  if (context == NULL) {
    return;
  }
  const ucontext_t* uc = (const ucontext_t*)context;
  const greg_t* g = uc->uc_mcontext.gregs;
  st->print_cr("Register to memory mapping:");
  st->cr();
  for (int n = 0; n < 32; n++) {
    st->print("r%-2d=", n);
    print_location(st, (intptr_t)g[n]);
  }
  st->cr();
}



void os::setup_fpu() {
}

#ifndef PRODUCT
void os::verify_stack_alignment() {
  assert(((intptr_t)os::current_stack_pointer() & (StackAlignmentInBytes-1)) == 0, "incorrect stack alignment");
}
#endif

bool os::is_ActiveCoresMP() {
  return UseActiveCoresMP && _initial_active_processor_count == 1;
}
