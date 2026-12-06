/*
 * Copyright (c) 2000, 2021, Oracle and/or its affiliates. All rights reserved.
 * Copyright (c) 2021, Loongson Technology. All rights reserved.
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
#include "asm/assembler.hpp"
#include "c1/c1_CodeStubs.hpp"
#include "c1/c1_Defs.hpp"
#include "c1/c1_MacroAssembler.hpp"
#include "c1/c1_Runtime1.hpp"
#include "compiler/disassembler.hpp"
#include "compiler/oopMap.hpp"
#include "interpreter/interpreter.hpp"
#include "memory/universe.hpp"
#include "nativeInst_mips.hpp"
#include "oops/compiledICHolder.hpp"
#include "oops/oop.inline.hpp"
#include "prims/jvmtiExport.hpp"
#include "register_mips.hpp"
#include "runtime/sharedRuntime.hpp"
#include "runtime/signature.hpp"
#include "runtime/stubRoutines.hpp"
#include "runtime/vframe.hpp"
#include "runtime/vframeArray.hpp"
#include "vmreg_mips.inline.hpp"
#if INCLUDE_ALL_GCS
#include "gc_implementation/g1/g1SATBCardTableModRefBS.hpp"
#endif

#define A0 RA0
#define A1 RA1
#define A2 RA2
#define A3 RA3
#define A4 RA4
#define A5 RA5
#define A6 RA6
#define A7 RA7
#define T0 RT0
#define T1 RT1
#define T2 RT2
#define T3 RT3
#define T8 RT8
#define T9 RT9

// MIPS (from cpu/loongarch's C1). Differences that matter here:
// - Every branch, jump and call has a delay slot (filled with delayed()->nop()).
// - call() and jmp() load their target into T9 (SCR2): arguments to a stub never travel in T9.
// - Results come back in V0; the exception oop and pc travel in V0 and V1 (as the MIPS
//   interpreter and C2 do).
// - No pc-relative address load: the frame anchor's last_Java_pc is a patchable_set48
//   (an internal_word, relocated with the code) filled in once the return address is known.
//   last_Java_pc, the oop map and the call's return address are the same pc.

// Records SP and FP in the anchor and a placeholder pc; returns the placeholder's offset.
static int set_last_Java_frame_placeholder(MacroAssembler* masm) {
  masm->sd(FP, TREG, in_bytes(JavaThread::last_Java_fp_offset()));
  int off = masm->offset();
  masm->relocate(relocInfo::internal_word_type);
  masm->patchable_set48(AT, (long)masm->pc());
  masm->sd(AT, TREG, in_bytes(JavaThread::frame_anchor_offset() + JavaFrameAnchor::last_Java_pc_offset()));
  // last_Java_sp last: it makes the anchor walkable
  masm->sd(SP, TREG, in_bytes(JavaThread::last_Java_sp_offset()));
  return off;
}

static void patch_last_Java_pc(MacroAssembler* masm, int placeholder_offset, address pc) {
  CodeBuffer cb(masm->addr_at(placeholder_offset), 4 * BytesPerInstWord);
  MacroAssembler patch(&cb);
  patch.patchable_set48(AT, (long)pc);
}

// Calls entry (a C function: thread in A0, arguments in A1..A3) with the frame anchor set.
// Returns the offset of the return address (where the oop map goes).
static int call_with_anchor(MacroAssembler* masm, address entry) {
  masm->move(A0, TREG);
  int placeholder = set_last_Java_frame_placeholder(masm);
  masm->call(entry, relocInfo::runtime_call_type);
  masm->delayed()->nop();
  int call_offset = masm->offset();
  patch_last_Java_pc(masm, placeholder, masm->pc());
  return call_offset;
}

// Implementation of StubAssembler

int StubAssembler::call_RT(Register oop_result1, Register metadata_result, address entry, int args_size) {
  // setup registers
  assert(!(oop_result1->is_valid() || metadata_result->is_valid()) || oop_result1 != metadata_result,
         "registers must be different");
  assert(oop_result1 != TREG && metadata_result != TREG, "registers must be different");
  assert(args_size >= 0, "illegal args_size");

  set_num_rt_args(0); // Nothing on stack

  // do the call
  int call_offset = call_with_anchor(this, entry);
  // verify callee-saved register
#ifdef ASSERT
  { Label L;
    get_thread(SCR1);
    beq(TREG, SCR1, L);
    delayed()->nop();
    stop("StubAssembler::call_RT: TREG not callee saved?");
    bind(L);
  }
#endif
  reset_last_Java_frame(true);

  // check for pending exceptions
  { Label L;
    // check for pending exceptions (java_thread is set upon return)
    ld_ptr(SCR1, TREG, in_bytes(Thread::pending_exception_offset()));
    beq(SCR1, R0, L);
    delayed()->nop();
    // exception pending => remove activation and forward to exception handler
    // make sure that the vm_results are cleared
    if (oop_result1->is_valid()) {
      st_ptr(R0, TREG, in_bytes(JavaThread::vm_result_offset()));
    }
    if (metadata_result->is_valid()) {
      st_ptr(R0, TREG, in_bytes(JavaThread::vm_result_2_offset()));
    }
    if (frame_size() == no_frame_size) {
      leave();
      // StubRoutines::forward_exception_entry wants the throwing pc on the stack
      push(RA);
      jmp(StubRoutines::forward_exception_entry(), relocInfo::runtime_call_type);
      delayed()->nop();
    } else if (_stub_id == Runtime1::forward_exception_id) {
      should_not_reach_here();
    } else {
      jmp(Runtime1::entry_for(Runtime1::forward_exception_id), relocInfo::runtime_call_type);
      delayed()->nop();
    }
    bind(L);
  }
  // get oop results if there are any and reset the values in the thread
  if (oop_result1->is_valid()) {
    get_vm_result(oop_result1, TREG);
  }
  if (metadata_result->is_valid()) {
    get_vm_result_2(metadata_result, TREG);
  }
  return call_offset;
}

int StubAssembler::call_RT(Register oop_result1, Register metadata_result,
                           address entry, Register arg1) {
  if (arg1 != A1) move(A1, arg1);
  return call_RT(oop_result1, metadata_result, entry, 1);
}

int StubAssembler::call_RT(Register oop_result1, Register metadata_result,
                           address entry, Register arg1, Register arg2) {
  if (A1 == arg2) {
    if (A2 == arg1) {
      move(SCR1, arg1);
      move(arg1, arg2);
      move(arg2, SCR1);
    } else {
      move(A2, arg2);
      move(A1, arg1);
    }
  } else {
    if (arg1 != A1) move(A1, arg1);
    if (arg2 != A2) move(A2, arg2);
  }
  return call_RT(oop_result1, metadata_result, entry, 2);
}

int StubAssembler::call_RT(Register oop_result1, Register metadata_result,
                           address entry, Register arg1, Register arg2, Register arg3) {
  // if there is any conflict use the stack
  if (arg1 == A2 || arg1 == A3 ||
      arg2 == A1 || arg2 == A3 ||
      arg3 == A1 || arg3 == A2) {
    daddiu(SP, SP, -4 * wordSize);
    sd(arg1, SP, 0 * wordSize);
    sd(arg2, SP, 1 * wordSize);
    sd(arg3, SP, 2 * wordSize);
    ld(A1, SP, 0 * wordSize);
    ld(A2, SP, 1 * wordSize);
    ld(A3, SP, 2 * wordSize);
    daddiu(SP, SP, 4 * wordSize);
  } else {
    if (arg1 != A1) move(A1, arg1);
    if (arg2 != A2) move(A2, arg2);
    if (arg3 != A3) move(A3, arg3);
  }
  return call_RT(oop_result1, metadata_result, entry, 3);
}

// Implementation of StubFrame

class StubFrame: public StackObj {
 private:
  StubAssembler* _sasm;

 public:
  StubFrame(StubAssembler* sasm, const char* name, bool must_gc_arguments);
  void load_argument(int offset_in_words, Register reg);

  ~StubFrame();
};

#define __ _sasm->

StubFrame::StubFrame(StubAssembler* sasm, const char* name, bool must_gc_arguments) {
  _sasm = sasm;
  __ set_info(name, must_gc_arguments);
  __ enter();
}

// load parameters that were stored with LIR_Assembler::store_parameter
// Note: offsets for store_parameter and load_argument must match
void StubFrame::load_argument(int offset_in_words, Register reg) {
  __ load_parameter(offset_in_words, reg);
}

StubFrame::~StubFrame() {
  __ leave();
  __ jr(RA);
  __ delayed()->nop();
}

#undef __

// Implementation of Runtime1

#define __ sasm->

// Stack layout for saving/restoring all the registers needed during a runtime
// call (this includes deoptimization), in words from SP:
//
//   0 .. 31   F0 .. F31 (sdc1: a float is in the low word, at +4 on big-endian;
//             RegisterMap::pd_location handles that)
//  32 .. 57   the GPRs in save_regs[] (and a pad word)
//  58         FP  (from enter())
//  59         RA  (from enter())
//
// Users of this frame may have arguments to a runtime call on the stack: those are in the
// caller's frame (store_parameter), above RA.

static const Register save_regs[] = {
  V0, V1, A0, A1, A2, A3, A4, A5, A6, A7, T0, T1, T2, T3,
  S0, S1, S2, S3, S4, S5, S6, S7, T8, T9, GP
};
static const int nof_save_regs = sizeof(save_regs) / sizeof(save_regs[0]);

enum reg_save_layout {
  fpu_save_words     = 32,
  cpu_save_words     = 26,     // nof_save_regs, padded to an even number
  reg_save_words     = fpu_save_words + cpu_save_words,
  reg_save_frame_size = reg_save_words + 2 /* FP, RA */
};

static int cpu_reg_save_offsets[RegisterImpl::number_of_registers];   // in slots, from SP
static int fpu_reg_save_offsets[FloatRegisterImpl::number_of_registers];

static OopMap* generate_oop_map(StubAssembler* sasm, bool save_fpu_registers) {
  int frame_size_in_bytes = reg_save_frame_size * BytesPerWord;
  sasm->set_frame_size(frame_size_in_bytes / BytesPerWord);
  int frame_size_in_slots = frame_size_in_bytes / VMRegImpl::stack_slot_size;
  OopMap* oop_map = new OopMap(frame_size_in_slots, 0);

  for (int i = 0; i < nof_save_regs; i++) {
    Register r = save_regs[i];
    if (r != SCR1 && r != SCR2) {
      int sp_offset = cpu_reg_save_offsets[r->encoding()];
      oop_map->set_callee_saved(VMRegImpl::stack2reg(sp_offset), r->as_VMReg());
    }
  }

  if (save_fpu_registers) {
    for (int i = 0; i < FloatRegisterImpl::number_of_registers; i++) {
      FloatRegister r = as_FloatRegister(i);
      int sp_offset = fpu_reg_save_offsets[i];
      oop_map->set_callee_saved(VMRegImpl::stack2reg(sp_offset), r->as_VMReg());
    }
  }

  return oop_map;
}

static OopMap* save_live_registers(StubAssembler* sasm,
                                   bool save_fpu_registers = true) {
  __ block_comment("save_live_registers");

  __ daddiu(SP, SP, -reg_save_words * wordSize);

  for (int i = 0; i < nof_save_regs; i++) {
    __ sd(save_regs[i], SP, (fpu_save_words + i) * wordSize);
  }

  if (save_fpu_registers) {
    for (int i = 0; i < FloatRegisterImpl::number_of_registers; i++) {
      __ sdc1(as_FloatRegister(i), SP, i * wordSize);
    }
  }

  return generate_oop_map(sasm, save_fpu_registers);
}

static void restore_live_registers_common(StubAssembler* sasm, bool restore_fpu_registers,
                                          Register except) {
  if (restore_fpu_registers) {
    for (int i = 0; i < FloatRegisterImpl::number_of_registers; i++) {
      __ ldc1(as_FloatRegister(i), SP, i * wordSize);
    }
  }

  for (int i = 0; i < nof_save_regs; i++) {
    if (save_regs[i] != except) {
      __ ld(save_regs[i], SP, (fpu_save_words + i) * wordSize);
    }
  }

  __ daddiu(SP, SP, reg_save_words * wordSize);
}

static void restore_live_registers(StubAssembler* sasm, bool restore_fpu_registers = true) {
  restore_live_registers_common(sasm, restore_fpu_registers, noreg);
}

static void restore_live_registers_except_v0(StubAssembler* sasm, bool restore_fpu_registers = true) {
  restore_live_registers_common(sasm, restore_fpu_registers, V0);
}

void Runtime1::initialize_pd() {
  assert(nof_save_regs <= cpu_save_words, "layout");
  assert(reg_save_frame_size % 2 == 0, "16-byte aligned frames");
  for (int i = 0; i < RegisterImpl::number_of_registers; i++) {
    cpu_reg_save_offsets[i] = -1;
  }
  // SP offsets are in halfwords (stack slots)
  for (int i = 0; i < FloatRegisterImpl::number_of_registers; i++) {
    fpu_reg_save_offsets[i] = i * 2;
  }
  for (int i = 0; i < nof_save_regs; i++) {
    cpu_reg_save_offsets[save_regs[i]->encoding()] = (fpu_save_words + i) * 2;
  }
}

// target: the entry point of the method that creates and posts the exception oop
// has_argument: true if the exception needs an argument (passed in SCR1)

OopMapSet* Runtime1::generate_exception_throw(StubAssembler* sasm, address target,
                                              bool has_argument) {
  // make a frame and preserve the caller's caller-save registers
  OopMap* oop_map = save_live_registers(sasm);
  int call_offset;
  if (!has_argument) {
    call_offset = __ call_RT(noreg, noreg, target);
  } else {
    __ move(A1, SCR1);
    call_offset = __ call_RT(noreg, noreg, target, 1);
  }
  OopMapSet* oop_maps = new OopMapSet();
  oop_maps->add_gc_map(call_offset, oop_map);
  return oop_maps;
}

OopMapSet* Runtime1::generate_handle_exception(StubID id, StubAssembler *sasm) {
  __ block_comment("generate_handle_exception");

  // incoming parameters
  const Register exception_oop = V0;
  const Register exception_pc  = V1;

  // Save registers, if required.
  OopMapSet* oop_maps = new OopMapSet();
  OopMap* oop_map = NULL;
  switch (id) {
  case forward_exception_id:
    // We're handling an exception in the context of a compiled frame.
    // The registers have been saved in the standard places.  Perform
    // an exception lookup in the caller and dispatch to the handler
    // if found.  Otherwise unwind and dispatch to the callers
    // exception handler.
    oop_map = generate_oop_map(sasm, 1 /*thread*/);

    // load and clear pending exception oop into V0
    __ ld_ptr(exception_oop, TREG, in_bytes(Thread::pending_exception_offset()));
    __ st_ptr(R0, TREG, in_bytes(Thread::pending_exception_offset()));

    // load issuing PC (the return address for this stub) into V1
    __ ld_ptr(exception_pc, FP, 1 * BytesPerWord);

    // make sure that the vm_results are cleared (may be unnecessary)
    __ st_ptr(R0, TREG, in_bytes(JavaThread::vm_result_offset()));
    __ st_ptr(R0, TREG, in_bytes(JavaThread::vm_result_2_offset()));
    break;
  case handle_exception_nofpu_id:
  case handle_exception_id:
    // At this point all registers MAY be live.
    oop_map = save_live_registers(sasm, id != handle_exception_nofpu_id);
    break;
  case handle_exception_from_callee_id: {
    // At this point all registers except exception oop (V0) and
    // exception pc (V1) are dead.
    const int frame_size = 2 /*fp, return address*/;
    oop_map = new OopMap(frame_size * VMRegImpl::slots_per_word, 0);
    sasm->set_frame_size(frame_size);
    break;
  }
  default: ShouldNotReachHere();
  }

  // verify that only V0 and V1 are valid at this time
  __ invalidate_registers(false, false, true, true, true, true);
  // verify that V0 contains a valid exception
  __ verify_not_null_oop(exception_oop);

#ifdef ASSERT
  // check that fields in JavaThread for exception oop and issuing pc are
  // empty before writing to them
  Label oop_empty;
  __ ld_ptr(SCR1, TREG, in_bytes(JavaThread::exception_oop_offset()));
  __ beq(SCR1, R0, oop_empty);
  __ delayed()->nop();
  __ stop("exception oop already set");
  __ bind(oop_empty);

  Label pc_empty;
  __ ld_ptr(SCR1, TREG, in_bytes(JavaThread::exception_pc_offset()));
  __ beq(SCR1, R0, pc_empty);
  __ delayed()->nop();
  __ stop("exception pc already set");
  __ bind(pc_empty);
#endif

  // save exception oop and issuing pc into JavaThread
  // (exception handler will load it from here)
  __ st_ptr(exception_oop, TREG, in_bytes(JavaThread::exception_oop_offset()));
  __ st_ptr(exception_pc, TREG, in_bytes(JavaThread::exception_pc_offset()));

  // patch throwing pc into return address (has bci & oop map)
  __ st_ptr(exception_pc, FP, 1 * BytesPerWord);

  // compute the exception handler.
  // the exception oop and the throwing pc are read from the fields in JavaThread
  int call_offset = __ call_RT(noreg, noreg, CAST_FROM_FN_PTR(address, exception_handler_for_pc));
  oop_maps->add_gc_map(call_offset, oop_map);

  // V0: handler address
  //      will be the deopt blob if nmethod was deoptimized while we looked up
  //      handler regardless of whether handler existed in the nmethod.

  // only V0 is valid at this time, all other registers have been destroyed by the runtime call
  __ invalidate_registers(false, true, true, true, true, true);

  // patch the return address, this stub will directly return to the exception handler
  __ st_ptr(V0, FP, 1 * BytesPerWord);

  switch (id) {
    case forward_exception_id:
    case handle_exception_nofpu_id:
    case handle_exception_id:
      // Restore the registers that were saved at the beginning.
      restore_live_registers(sasm, id != handle_exception_nofpu_id);
      break;
    case handle_exception_from_callee_id:
      break;
    default:  ShouldNotReachHere();
  }

  return oop_maps;
}

void Runtime1::generate_unwind_exception(StubAssembler *sasm) {
  // incoming parameters
  const Register exception_oop = V0;
  // other registers used in this stub
  const Register exception_pc = V1;
  const Register handler_addr = T9;

  // verify that only V0 is valid at this time
  __ invalidate_registers(false, true, true, true, true, true);

#ifdef ASSERT
  // check that fields in JavaThread for exception oop and issuing pc are empty
  Label oop_empty;
  __ ld_ptr(SCR1, TREG, in_bytes(JavaThread::exception_oop_offset()));
  __ beq(SCR1, R0, oop_empty);
  __ delayed()->nop();
  __ stop("exception oop must be empty");
  __ bind(oop_empty);

  Label pc_empty;
  __ ld_ptr(SCR1, TREG, in_bytes(JavaThread::exception_pc_offset()));
  __ beq(SCR1, R0, pc_empty);
  __ delayed()->nop();
  __ stop("exception pc must be empty");
  __ bind(pc_empty);
#endif

  // Save our return address because
  // exception_handler_for_return_address will destroy it.  We also
  // save exception_oop
  __ daddiu(SP, SP, -2 * wordSize);
  __ sd(RA, SP, 0 * wordSize);
  __ sd(exception_oop, SP, 1 * wordSize);

  // search the exception handler address of the caller (using the return address)
  __ call_VM_leaf(CAST_FROM_FN_PTR(address, SharedRuntime::exception_handler_for_return_address), TREG, RA);
  // V0: exception handler address of the caller

  // move result of call into correct register
  __ move(handler_addr, V0);

  // get throwing pc (= return address).
  // RA has been destroyed by the call
  __ ld(RA, SP, 0 * wordSize);
  __ ld(exception_oop, SP, 1 * wordSize);
  __ daddiu(SP, SP, 2 * wordSize);
  __ move(exception_pc, RA);

  __ verify_not_null_oop(exception_oop);

  // continue at exception handler (return address removed)
  // note: do *not* remove arguments when unwinding the
  //       activation since the caller assumes having
  //       all arguments on the stack when entering the
  //       runtime to determine the exception handler
  //       (GC happens at call site with arguments!)
  // V0: exception oop
  // V1: throwing pc
  // T9: exception handler
  __ jr(handler_addr);
  __ delayed()->nop();
}

// Not reached: C1 on MIPS deoptimizes instead of patching (PatchingStub::emit_code). The
// stubs are generated anyway, as on LoongArch.
OopMapSet* Runtime1::generate_patching(StubAssembler* sasm, address target) {
  DeoptimizationBlob* deopt_blob = SharedRuntime::deopt_blob();
  assert(deopt_blob != NULL, "deoptimization blob must have been created");

  OopMap* oop_map = save_live_registers(sasm);

  int call_offset = call_with_anchor(sasm, target);
  OopMapSet* oop_maps = new OopMapSet();
  oop_maps->add_gc_map(call_offset, oop_map);

  __ reset_last_Java_frame(true);

  // Runtime will return true if the nmethod has been deoptimized, this is the
  // expected scenario and anything else is  an error. Note that we maintain a
  // check on the result purely as a defensive measure.
  Label no_deopt;
  __ beq(V0, R0, no_deopt); // Have we deoptimized?
  __ delayed()->nop();

  // Perform a re-execute. The proper return  address is already on the stack,
  // we just need  to restore registers, pop  all of our frame  but the return
  // address and jump to the deopt blob.
  restore_live_registers(sasm);
  __ leave();
  __ jmp(deopt_blob->unpack_with_reexecution(), relocInfo::runtime_call_type);
  __ delayed()->nop();

  __ bind(no_deopt);
  restore_live_registers(sasm);
  __ leave();
  __ jr(RA);
  __ delayed()->nop();

  return oop_maps;
}

OopMapSet* Runtime1::generate_code_for(StubID id, StubAssembler* sasm) {
  // for better readability
  const bool must_gc_arguments = true;
  const bool dont_gc_arguments = false;

  // default value; overwritten for some optimized stubs that are called
  // from methods that do not use the fpu
  bool save_fpu_registers = true;

  // stub code & info for the different stubs
  OopMapSet* oop_maps = NULL;
  OopMap* oop_map = NULL;
  switch (id) {
    {
    case forward_exception_id:
      {
        oop_maps = generate_handle_exception(id, sasm);
        __ leave();
        __ jr(RA);
        __ delayed()->nop();
      }
      break;

    case throw_div0_exception_id:
      {
        StubFrame f(sasm, "throw_div0_exception", dont_gc_arguments);
        oop_maps = generate_exception_throw(sasm, CAST_FROM_FN_PTR(address, throw_div0_exception), false);
      }
      break;

    case throw_null_pointer_exception_id:
      {
        StubFrame f(sasm, "throw_null_pointer_exception", dont_gc_arguments);
        oop_maps = generate_exception_throw(sasm, CAST_FROM_FN_PTR(address, throw_null_pointer_exception), false);
      }
      break;

    case new_instance_id:
    case fast_new_instance_id:
    case fast_new_instance_init_check_id:
      {
        Register klass = A3; // Incoming
        Register obj   = V0; // Result

        if (id == new_instance_id) {
          __ set_info("new_instance", dont_gc_arguments);
        } else if (id == fast_new_instance_id) {
          __ set_info("fast new_instance", dont_gc_arguments);
        } else {
          assert(id == fast_new_instance_init_check_id, "bad StubID");
          __ set_info("fast new_instance init check", dont_gc_arguments);
        }

        // The compiled code allocates in the TLAB inline; this is the slow path
        // (no inline shared-eden allocation here).

        __ enter();
        OopMap* map = save_live_registers(sasm);
        int call_offset = __ call_RT(obj, noreg, CAST_FROM_FN_PTR(address, new_instance), klass);
        oop_maps = new OopMapSet();
        oop_maps->add_gc_map(call_offset, map);
        restore_live_registers_except_v0(sasm);
        __ verify_oop(obj);
        __ leave();
        __ jr(RA);
        __ delayed()->nop();

        // V0: new instance
      }

      break;

    case counter_overflow_id:
      {
        Register bci = A1, method = A2;
        __ enter();
        OopMap* map = save_live_registers(sasm);
        // Retrieve bci (store_parameter(jint) stores a sign-extended doubleword)
        __ ld(bci, FP, 2 * BytesPerWord);
        // And a pointer to the Method*
        __ ld(method, FP, 3 * BytesPerWord);
        int call_offset = __ call_RT(noreg, noreg, CAST_FROM_FN_PTR(address, counter_overflow), bci, method);
        oop_maps = new OopMapSet();
        oop_maps->add_gc_map(call_offset, map);
        restore_live_registers(sasm);
        __ leave();
        __ jr(RA);
        __ delayed()->nop();
      }
      break;

    case new_type_array_id:
    case new_object_array_id:
      {
        Register length   = S0; // Incoming
        Register klass    = A3; // Incoming
        Register obj      = V0; // Result

        if (id == new_type_array_id) {
          __ set_info("new_type_array", dont_gc_arguments);
        } else {
          __ set_info("new_object_array", dont_gc_arguments);
        }

#ifdef ASSERT
        // assert object type is really an array of the proper kind
        {
          Label ok;
          Register t0 = obj;
          __ lw(t0, klass, in_bytes(Klass::layout_helper_offset()));
          __ sra(t0, t0, Klass::_lh_array_tag_shift);
          int tag = ((id == new_type_array_id)
                     ? Klass::_lh_array_tag_type_value
                     : Klass::_lh_array_tag_obj_value);
          __ li(SCR1, tag);
          __ beq(t0, SCR1, ok);
          __ delayed()->nop();
          __ stop("assert(is an array klass)");
          __ should_not_reach_here();
          __ bind(ok);
        }
#endif // ASSERT

        // The compiled code allocates in the TLAB inline; this is the slow path.

        __ enter();
        OopMap* map = save_live_registers(sasm);
        int call_offset;
        if (id == new_type_array_id) {
          call_offset = __ call_RT(obj, noreg, CAST_FROM_FN_PTR(address, new_type_array), klass, length);
        } else {
          call_offset = __ call_RT(obj, noreg, CAST_FROM_FN_PTR(address, new_object_array), klass, length);
        }

        oop_maps = new OopMapSet();
        oop_maps->add_gc_map(call_offset, map);
        restore_live_registers_except_v0(sasm);

        __ verify_oop(obj);
        __ leave();
        __ jr(RA);
        __ delayed()->nop();

        // V0: new array
      }
      break;

    case new_multi_array_id:
      {
        StubFrame f(sasm, "new_multi_array", dont_gc_arguments);
        // A0: klass
        // S0: rank
        // A2: address of 1st dimension
        OopMap* map = save_live_registers(sasm);
        __ move(A1, A0);
        __ move(A3, A2);
        __ move(A2, S0);
        int call_offset = __ call_RT(V0, noreg, CAST_FROM_FN_PTR(address, new_multi_array), A1, A2, A3);

        oop_maps = new OopMapSet();
        oop_maps->add_gc_map(call_offset, map);
        restore_live_registers_except_v0(sasm);

        // V0: new multi array
        __ verify_oop(V0);
      }
      break;

    case register_finalizer_id:
      {
        __ set_info("register_finalizer", dont_gc_arguments);

        // This is called via call_runtime so the arguments
        // will be place in C abi locations: the receiver is in A0

        __ verify_oop(A0);

        // load the klass and check the has finalizer flag
        Label register_finalizer;
        Register t = A5;
        __ load_klass(t, A0);
        __ lw(t, t, in_bytes(Klass::access_flags_offset()));
        __ li(SCR1, JVM_ACC_HAS_FINALIZER);
        __ andr(SCR1, t, SCR1);
        __ bne(SCR1, R0, register_finalizer);
        __ delayed()->nop();
        __ jr(RA);
        __ delayed()->nop();

        __ bind(register_finalizer);
        __ enter();
        OopMap* oop_map = save_live_registers(sasm);
        int call_offset = __ call_RT(noreg, noreg, CAST_FROM_FN_PTR(address, SharedRuntime::register_finalizer), A0);
        oop_maps = new OopMapSet();
        oop_maps->add_gc_map(call_offset, oop_map);

        // Now restore all the live registers
        restore_live_registers(sasm);

        __ leave();
        __ jr(RA);
        __ delayed()->nop();
      }
      break;

    case throw_class_cast_exception_id:
      {
        StubFrame f(sasm, "throw_class_cast_exception", dont_gc_arguments);
        oop_maps = generate_exception_throw(sasm, CAST_FROM_FN_PTR(address, throw_class_cast_exception), true);
      }
      break;

    case throw_incompatible_class_change_error_id:
      {
        StubFrame f(sasm, "throw_incompatible_class_cast_exception", dont_gc_arguments);
        oop_maps = generate_exception_throw(sasm, CAST_FROM_FN_PTR(address, throw_incompatible_class_change_error), false);
      }
      break;

    case slow_subtype_check_id:
      {
        // Typical calling sequence (LIR_Assembler):
        //   daddiu SP, SP, -16; sd klass, 8(SP); sd super, 0(SP)   (the subclass is deepest)
        //   call slow_subtype_check
        //   ld result, 0(SP); daddiu SP, SP, 16
        enum layout {
          a0_off, a0_off_hi,
          a2_off, a2_off_hi,
          a4_off, a4_off_hi,
          a5_off, a5_off_hi,
          sup_k_off, sup_k_off_hi,
          klass_off, klass_off_hi,
          framesize,
          result_off = sup_k_off
        };

        __ set_info("slow_subtype_check", dont_gc_arguments);
        __ daddiu(SP, SP, -4 * wordSize);
        __ sd(A0, SP, a0_off * VMRegImpl::stack_slot_size);
        __ sd(A2, SP, a2_off * VMRegImpl::stack_slot_size);
        __ sd(A4, SP, a4_off * VMRegImpl::stack_slot_size);
        __ sd(A5, SP, a5_off * VMRegImpl::stack_slot_size);

        // This is called by pushing args and not with C abi
        __ ld(A4, SP, klass_off * VMRegImpl::stack_slot_size); // subclass
        __ ld(A0, SP, sup_k_off * VMRegImpl::stack_slot_size); // superclass

        Label miss;
        __ check_klass_subtype_slow_path(A4, A0, A2, A5, NULL, &miss);

        // fallthrough on success:
        __ li(SCR1, 1);
        __ sd(SCR1, SP, result_off * VMRegImpl::stack_slot_size); // result
        __ ld(A0, SP, a0_off * VMRegImpl::stack_slot_size);
        __ ld(A2, SP, a2_off * VMRegImpl::stack_slot_size);
        __ ld(A4, SP, a4_off * VMRegImpl::stack_slot_size);
        __ ld(A5, SP, a5_off * VMRegImpl::stack_slot_size);
        __ jr(RA);
        __ delayed()->daddiu(SP, SP, 4 * wordSize);

        __ bind(miss);
        __ sd(R0, SP, result_off * VMRegImpl::stack_slot_size); // result
        __ ld(A0, SP, a0_off * VMRegImpl::stack_slot_size);
        __ ld(A2, SP, a2_off * VMRegImpl::stack_slot_size);
        __ ld(A4, SP, a4_off * VMRegImpl::stack_slot_size);
        __ ld(A5, SP, a5_off * VMRegImpl::stack_slot_size);
        __ jr(RA);
        __ delayed()->daddiu(SP, SP, 4 * wordSize);
      }
      break;

    case monitorenter_nofpu_id:
      save_fpu_registers = false;
      // fall through
    case monitorenter_id:
      {
        StubFrame f(sasm, "monitorenter", dont_gc_arguments);
        OopMap* map = save_live_registers(sasm, save_fpu_registers);

        // Called with store_parameter and not C abi

        f.load_argument(1, A1); // A1: object
        f.load_argument(0, A2); // A2: lock address

        int call_offset = __ call_RT(noreg, noreg, CAST_FROM_FN_PTR(address, monitorenter), A1, A2);

        oop_maps = new OopMapSet();
        oop_maps->add_gc_map(call_offset, map);
        restore_live_registers(sasm, save_fpu_registers);
      }
      break;

    case monitorexit_nofpu_id:
      save_fpu_registers = false;
      // fall through
    case monitorexit_id:
      {
        StubFrame f(sasm, "monitorexit", dont_gc_arguments);
        OopMap* map = save_live_registers(sasm, save_fpu_registers);

        // Called with store_parameter and not C abi

        f.load_argument(0, A1); // A1: lock address

        // note: really a leaf routine but must setup last java sp
        //       => use call_RT for now (speed can be improved by
        //       doing last java sp setup manually)
        int call_offset = __ call_RT(noreg, noreg, CAST_FROM_FN_PTR(address, monitorexit), A1);

        oop_maps = new OopMapSet();
        oop_maps->add_gc_map(call_offset, map);
        restore_live_registers(sasm, save_fpu_registers);
      }
      break;

    case deoptimize_id:
      {
        StubFrame f(sasm, "deoptimize", dont_gc_arguments);
        OopMap* oop_map = save_live_registers(sasm);
        int call_offset = __ call_RT(noreg, noreg, CAST_FROM_FN_PTR(address, deoptimize));

        oop_maps = new OopMapSet();
        oop_maps->add_gc_map(call_offset, oop_map);
        restore_live_registers(sasm);
        DeoptimizationBlob* deopt_blob = SharedRuntime::deopt_blob();
        assert(deopt_blob != NULL, "deoptimization blob must have been created");
        __ leave();
        // RA: the return address into the deoptimized method (re-executed)
        __ jmp(deopt_blob->unpack_with_reexecution(), relocInfo::runtime_call_type);
        __ delayed()->nop();
      }
      break;

    case throw_range_check_failed_id:
      {
        StubFrame f(sasm, "range_check_failed", dont_gc_arguments);
        oop_maps = generate_exception_throw(sasm, CAST_FROM_FN_PTR(address, throw_range_check_exception), true);
      }
      break;

    case unwind_exception_id:
      {
        __ set_info("unwind_exception", dont_gc_arguments);
        // note: no stubframe since we are about to leave the current
        //       activation and we are calling a leaf VM function only.
        generate_unwind_exception(sasm);
      }
      break;

    case access_field_patching_id:
      {
        StubFrame f(sasm, "access_field_patching", dont_gc_arguments);
        // we should set up register map
        oop_maps = generate_patching(sasm, CAST_FROM_FN_PTR(address, access_field_patching));
      }
      break;

    case load_klass_patching_id:
      {
        StubFrame f(sasm, "load_klass_patching", dont_gc_arguments);
        // we should set up register map
        oop_maps = generate_patching(sasm, CAST_FROM_FN_PTR(address, move_klass_patching));
      }
      break;

    case load_mirror_patching_id:
      {
        StubFrame f(sasm, "load_mirror_patching", dont_gc_arguments);
        // we should set up register map
        oop_maps = generate_patching(sasm, CAST_FROM_FN_PTR(address, move_mirror_patching));
      }
      break;

    case load_appendix_patching_id:
      {
        StubFrame f(sasm, "load_appendix_patching", dont_gc_arguments);
        // we should set up register map
        oop_maps = generate_patching(sasm, CAST_FROM_FN_PTR(address, move_appendix_patching));
      }
      break;

    case handle_exception_nofpu_id:
    case handle_exception_id:
      {
        StubFrame f(sasm, "handle_exception", dont_gc_arguments);
        oop_maps = generate_handle_exception(id, sasm);
      }
      break;

    case handle_exception_from_callee_id:
      {
        StubFrame f(sasm, "handle_exception_from_callee", dont_gc_arguments);
        oop_maps = generate_handle_exception(id, sasm);
      }
      break;

    case throw_index_exception_id:
      {
        StubFrame f(sasm, "index_range_check_failed", dont_gc_arguments);
        oop_maps = generate_exception_throw(sasm, CAST_FROM_FN_PTR(address, throw_index_exception), true);
      }
      break;

    case throw_array_store_exception_id:
      {
        StubFrame f(sasm, "throw_array_store_exception", dont_gc_arguments);
        // tos + 0: link
        //     + 1: return address
        oop_maps = generate_exception_throw(sasm, CAST_FROM_FN_PTR(address, throw_array_store_exception), true);
      }
      break;

#if INCLUDE_ALL_GCS

    case g1_pre_barrier_slow_id:
      {
        StubFrame f(sasm, "g1_pre_barrier", dont_gc_arguments);
        // arg0 : previous value of memory

        BarrierSet* bs = Universe::heap()->barrier_set();
        if (bs->kind() != BarrierSet::G1SATBCTLogging) {
          __ li(A1, (int)id);
          __ call_RT(noreg, noreg, CAST_FROM_FN_PTR(address, unimplemented_entry), A1);
          __ should_not_reach_here();
          break;
        }

        const Register pre_val = A0;
        const Register thread = TREG;
        const Register tmp = SCR2;

        int in_progress_off = in_bytes(JavaThread::satb_mark_queue_offset() +
                                       PtrQueue::byte_offset_of_active());
        int queue_index_off = in_bytes(JavaThread::satb_mark_queue_offset() +
                                       PtrQueue::byte_offset_of_index());
        int buffer_off      = in_bytes(JavaThread::satb_mark_queue_offset() +
                                       PtrQueue::byte_offset_of_buf());

        Label done;
        Label runtime;

        // Can we store original value in the thread's buffer?
        __ ld_ptr(tmp, thread, queue_index_off);
        __ beq(tmp, R0, runtime);
        __ delayed()->nop();

        __ daddiu(tmp, tmp, -wordSize);
        __ st_ptr(tmp, thread, queue_index_off);
        __ ld_ptr(SCR1, thread, buffer_off);
        __ daddu(tmp, tmp, SCR1);
        f.load_argument(0, SCR1);
        __ st_ptr(SCR1, tmp, 0);
        __ b(done);
        __ delayed()->nop();

        __ bind(runtime);
        __ pushad();
        f.load_argument(0, pre_val);
        __ call_VM_leaf(CAST_FROM_FN_PTR(address, SharedRuntime::g1_wb_pre), pre_val, thread);
        __ popad();
        __ bind(done);
      }
      break;
    case g1_post_barrier_slow_id:
      {
        StubFrame f(sasm, "g1_post_barrier", dont_gc_arguments);

        BarrierSet* bs = Universe::heap()->barrier_set();
        if (bs->kind() != BarrierSet::G1SATBCTLogging) {
          __ li(A1, (int)id);
          __ call_RT(noreg, noreg, CAST_FROM_FN_PTR(address, unimplemented_entry), A1);
          __ should_not_reach_here();
          break;
        }
        CardTableModRefBS* ct = (CardTableModRefBS*)bs;
        assert(sizeof(*ct->byte_map_base) == sizeof(jbyte), "adjust this code");

        Label done;
        Label runtime;

        // At this point we know new_value is non-NULL and the new_value crosses regions.
        // Must check to see if card is already dirty

        const Register thread = TREG;

        int queue_index_off = in_bytes(JavaThread::dirty_card_queue_offset() +
                                       PtrQueue::byte_offset_of_index());
        int buffer_off      = in_bytes(JavaThread::dirty_card_queue_offset() +
                                       PtrQueue::byte_offset_of_buf());

        const Register card_addr = SCR2;
        // RA is saved by the StubFrame: free here.
        const Register tmp = RA;

        // arg0: store_address
        f.load_argument(0, card_addr);
        __ dsrl(card_addr, card_addr, CardTableModRefBS::card_shift);
        __ li(tmp, (intptr_t)ct->byte_map_base);
        __ daddu(card_addr, card_addr, tmp);
        __ lbu(SCR1, card_addr, 0);
        __ daddiu(SCR1, SCR1, -(int)G1SATBCardTableModRefBS::g1_young_card_val());
        __ beq(SCR1, R0, done);
        __ delayed()->nop();

        assert((int)CardTableModRefBS::dirty_card_val() == 0, "must be 0");

        __ sync();
        __ lbu(SCR1, card_addr, 0);
        __ beq(SCR1, R0, done);
        __ delayed()->nop();

        // storing region crossing non-NULL, card is clean.
        // dirty card and log.
        __ sb(R0, card_addr, 0);

        __ ld_ptr(SCR1, thread, queue_index_off);
        __ beq(SCR1, R0, runtime);
        __ delayed()->nop();
        __ daddiu(SCR1, SCR1, -wordSize);
        __ st_ptr(SCR1, thread, queue_index_off);

        // Reuse RA to hold buffer_addr
        const Register buffer_addr = RA;

        __ ld_ptr(buffer_addr, thread, buffer_off);
        __ daddu(SCR1, buffer_addr, SCR1);
        __ sd(card_addr, SCR1, 0);
        __ b(done);
        __ delayed()->nop();

        __ bind(runtime);
        __ pushad();
        // card_addr is SCR2 (T9): pass it before call_VM_leaf loads T9
        __ move(A0, card_addr);
        __ call_VM_leaf(CAST_FROM_FN_PTR(address, SharedRuntime::g1_wb_post), A0, thread);
        __ popad();
        __ bind(done);

      }
      break;
#endif

    case predicate_failed_trap_id:
      {
        StubFrame f(sasm, "predicate_failed_trap", dont_gc_arguments);

        OopMap* map = save_live_registers(sasm);

        int call_offset = __ call_RT(noreg, noreg, CAST_FROM_FN_PTR(address, predicate_failed_trap));
        oop_maps = new OopMapSet();
        oop_maps->add_gc_map(call_offset, map);
        restore_live_registers(sasm);
        __ leave();
        DeoptimizationBlob* deopt_blob = SharedRuntime::deopt_blob();
        assert(deopt_blob != NULL, "deoptimization blob must have been created");

        __ jmp(deopt_blob->unpack_with_reexecution(), relocInfo::runtime_call_type);
        __ delayed()->nop();
      }
      break;

    case dtrace_object_alloc_id:
      {
        // V0: object
        StubFrame f(sasm, "dtrace_object_alloc", dont_gc_arguments);
        save_live_registers(sasm);

        __ move(A0, V0);
        __ call_VM_leaf(CAST_FROM_FN_PTR(address, SharedRuntime::dtrace_object_alloc), A0);

        restore_live_registers(sasm);
      }
      break;

    default:
      {
        StubFrame f(sasm, "unimplemented entry", dont_gc_arguments);
        __ li(A1, (int)id);
        __ call_RT(noreg, noreg, CAST_FROM_FN_PTR(address, unimplemented_entry), A1);
        __ should_not_reach_here();
      }
      break;
    }
  }
  return oop_maps;
}

#undef __

const char *Runtime1::pd_name_for_address(address entry) {
  Unimplemented();
  return 0;
}
