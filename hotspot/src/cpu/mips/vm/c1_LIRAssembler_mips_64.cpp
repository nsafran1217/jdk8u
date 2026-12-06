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
#include "asm/macroAssembler.inline.hpp"
#include "asm/assembler.hpp"
#include "c1/c1_CodeStubs.hpp"
#include "c1/c1_Compilation.hpp"
#include "c1/c1_LIRAssembler.hpp"
#include "c1/c1_MacroAssembler.hpp"
#include "c1/c1_Runtime1.hpp"
#include "c1/c1_ValueStack.hpp"
#include "ci/ciArrayKlass.hpp"
#include "ci/ciInstance.hpp"
#include "code/compiledIC.hpp"
#include "gc_interface/collectedHeap.hpp"
#include "nativeInst_mips.hpp"
#include "oops/objArrayKlass.hpp"
#include "runtime/frame.inline.hpp"
#include "runtime/sharedRuntime.hpp"
#include "runtime/stubRoutines.hpp"
#include "vmreg_mips.inline.hpp"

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

// MIPS (big-endian N64, MIPS IV) C1 back end, from cpu/loongarch's C1 design (compare-and-branch
// and compare-and-cmove LIR ops, deoptimization instead of patching) in MIPS vocabulary:
// - every branch, jump and call has a delay slot (filled with delayed()->nop());
// - addressing is base + simm16 only (as_Address forms the rest in a scratch register);
// - 32-bit operations want sign-extended inputs (R1x000) and give sign-extended results: ints
//   live sign-extended in the 64-bit registers;
// - SCR1 (T8) and SCR2 (T9) are C1's scratch registers, AT the MacroAssembler's; call() and
//   jmp() load T9;
// - branches are 16-bit (+-128 KB): emit_deopt_handler bails out of a method whose code
//   gets near that.

#ifndef PRODUCT
#define COMMENT(x) do { __ block_comment(x); } while (0)
#else
#define COMMENT(x)
#endif

NEEDS_CLEANUP // remove this definitions?

#define __ _masm->

static void select_different_registers(Register preserve, Register extra,
                                       Register &tmp1, Register &tmp2) {
  if (tmp1 == preserve) {
    assert_different_registers(tmp1, tmp2, extra);
    tmp1 = extra;
  } else if (tmp2 == preserve) {
    assert_different_registers(tmp1, tmp2, extra);
    tmp2 = extra;
  }
  assert_different_registers(preserve, tmp1, tmp2);
}

static void select_different_registers(Register preserve, Register extra,
                                       Register &tmp1, Register &tmp2,
                                       Register &tmp3) {
  if (tmp1 == preserve) {
    assert_different_registers(tmp1, tmp2, tmp3, extra);
    tmp1 = extra;
  } else if (tmp2 == preserve) {
    assert_different_registers(tmp1, tmp2, tmp3, extra);
    tmp2 = extra;
  } else if (tmp3 == preserve) {
    assert_different_registers(tmp1, tmp2, tmp3, extra);
    tmp3 = extra;
  }
  assert_different_registers(preserve, tmp1, tmp2, tmp3);
}

bool LIR_Assembler::is_small_constant(LIR_Opr opr) { Unimplemented(); return false; }

LIR_Opr LIR_Assembler::receiverOpr() {
  return FrameMap::receiver_opr;
}

// The interpreter passes the OSR buffer in T0 (templateTable_mips_64.cpp), the receiver register.
LIR_Opr LIR_Assembler::osrBufferPointer() {
  return FrameMap::as_pointer_opr(receiverOpr()->as_register());
}

//--------------fpu register translations-----------------------

void LIR_Assembler::set_24bit_FPU() { Unimplemented(); }

void LIR_Assembler::reset_FPU() { Unimplemented(); }

void LIR_Assembler::fpop() { Unimplemented(); }

void LIR_Assembler::fxch(int i) { Unimplemented(); }

void LIR_Assembler::fld(int i) { Unimplemented(); }

void LIR_Assembler::ffree(int i) { Unimplemented(); }

void LIR_Assembler::breakpoint() { Unimplemented(); }

void LIR_Assembler::push(LIR_Opr opr) { Unimplemented(); }

void LIR_Assembler::pop(LIR_Opr opr) { Unimplemented(); }

bool LIR_Assembler::is_literal_address(LIR_Address* addr) { Unimplemented(); return false; }

static Register as_reg(LIR_Opr op) {
  return op->is_double_cpu() ? op->as_register_lo() : op->as_register();
}

static jlong as_long(LIR_Opr data) {
  jlong result;
  switch (data->type()) {
  case T_INT:
    result = (data->as_jint());
    break;
  case T_LONG:
    result = (data->as_jlong());
    break;
  default:
    ShouldNotReachHere();
    result = 0; // unreachable
  }
  return result;
}

// Shift by a constant, 64-bit (sa 0..63).
static void dsll_any(MacroAssembler* masm, Register rd, Register rt, int sa) {
  if (sa < 32) masm->dsll(rd, rt, sa); else masm->dsll32(rd, rt, sa - 32);
}
static void dsra_any(MacroAssembler* masm, Register rd, Register rt, int sa) {
  if (sa < 32) masm->dsra(rd, rt, sa); else masm->dsra32(rd, rt, sa - 32);
}
static void dsrl_any(MacroAssembler* masm, Register rd, Register rt, int sa) {
  if (sa < 32) masm->dsrl(rd, rt, sa); else masm->dsrl32(rd, rt, sa - 32);
}

Address LIR_Assembler::as_Address(LIR_Address* addr, Register tmp) {
  Register base = addr->base()->as_pointer_register();
  LIR_Opr opr = addr->index();
  intx disp = addr->disp();
  if (opr->is_cpu_register()) {
    Register index = as_reg(opr);
    assert_different_registers(tmp, base);
    int scale = addr->scale();
    if (scale != 0) {
      __ dsll(tmp, index, scale);
      __ daddu(tmp, tmp, base);
    } else {
      __ daddu(tmp, base, index);
    }
    if (!Assembler::is_simm16(disp)) {
      assert(tmp != AT, "AT holds the displacement");
      __ li(AT, disp);
      __ daddu(tmp, tmp, AT);
      disp = 0;
    }
    return Address(tmp, disp);
  }
  if (Assembler::is_simm16(disp)) {
    return Address(base, disp);
  }
  __ li(tmp, disp);
  __ daddu(tmp, tmp, base);
  return Address(tmp, 0);
}

Address LIR_Assembler::as_Address(LIR_Address* addr) {
  return as_Address(addr, SCR1);
}

Address LIR_Assembler::as_Address_hi(LIR_Address* addr) {
  ShouldNotReachHere();
  return Address();
}

Address LIR_Assembler::as_Address_lo(LIR_Address* addr) {
  return as_Address(addr);
}

// Ensure a valid Address (base + offset) to a stack-slot. FrameMap::validate_frame keeps the
// frame under 32 KB.
Address LIR_Assembler::stack_slot_address(int index, uint size, int adjust) {
  precond(size == 4 || size == 8);
  Address addr = frame_map()->address_for_slot(index, adjust);
  precond(addr.index() == noreg);
  precond(addr.base() == SP);
  precond(addr.disp() > 0);
  assert(Assembler::is_simm16(addr.disp()), "frame too big");
  uint mask = size - 1;
  assert((addr.disp() & mask) == 0, "scaled offsets only");
  return addr;
}

void LIR_Assembler::explicit_null_check(Register obj, CodeEmitInfo* info) {
  // offset -1: no implicit exception table entry; the stub's call carries the debug info
  ImplicitNullCheckStub* npe = new ImplicitNullCheckStub(-1, info);
  append_code_stub(npe);
  __ beq(obj, R0, *npe->entry());
  __ delayed()->nop();
}

void LIR_Assembler::null_check_for_access(LIR_Address* addr, CodeEmitInfo* info) {
  if (explicit_null_checks() && addr->base()->is_valid()) {
    explicit_null_check(addr->base()->as_pointer_register(), info);
  } else {
    add_debug_info_for_null_check_here(info);
  }
}

void LIR_Assembler::osr_entry() {
  offsets()->set_value(CodeOffsets::OSR_Entry, code_offset());
  BlockBegin* osr_entry = compilation()->hir()->osr_entry();
  ValueStack* entry_state = osr_entry->state();
  int number_of_locks = entry_state->locks_size();

  // we jump here if osr happens with the interpreter
  // state set up to continue at the beginning of the
  // loop that triggered osr - in particular, we have
  // the following registers setup:
  //
  // T0: osr buffer
  // RA: the interpreted caller's return address
  //

  // build frame
  ciMethod* m = compilation()->method();
  __ build_frame(initial_frame_size_in_bytes(), bang_size_in_bytes());

  // OSR buffer is
  //
  // locals[nlocals-1..0]
  // monitors[0..number_of_locks]
  //
  // locals is a direct copy of the interpreter frame so in the osr buffer
  // so first slot in the local array is the last local from the interpreter
  // and last slot is local[0] (receiver) from the interpreter
  //
  // Similarly with locks. The first lock slot in the osr buffer is the nth lock
  // from the interpreter frame, the nth lock slot in the osr buffer is 0th lock
  // in the interpreter frame (the method lock if a sync method)

  // Initialize monitors in the compiled activation.
  //   T0: pointer to osr buffer
  //
  // All other registers are dead at this point and the locals will be
  // copied into place by code emitted in the IR.

  Register OSR_buf = osrBufferPointer()->as_pointer_register();
  {
    assert(frame::interpreter_frame_monitor_size() == BasicObjectLock::size(), "adjust code below");
    int monitor_offset = BytesPerWord * method()->max_locals() + (2 * BytesPerWord) * (number_of_locks - 1);
    // SharedRuntime::OSR_migration_begin() packs BasicObjectLocks in
    // the OSR buffer using 2 word entries: first the lock and then
    // the oop.
    for (int i = 0; i < number_of_locks; i++) {
      int slot_offset = monitor_offset - ((i * 2) * BytesPerWord);
#ifdef ASSERT
      // verify the interpreter's monitor has a non-null object
      {
        Label L;
        __ ld(SCR1, OSR_buf, slot_offset + 1 * BytesPerWord);
        __ bne(SCR1, R0, L);
        __ delayed()->nop();
        __ stop("locked object is NULL");
        __ bind(L);
      }
#endif
      Address lock_addr = frame_map()->address_for_monitor_lock(i);
      Address obj_addr = frame_map()->address_for_monitor_object(i);
      __ ld(SCR1, OSR_buf, slot_offset + 0);
      __ sd(SCR1, lock_addr.base(), lock_addr.disp());
      __ ld(SCR1, OSR_buf, slot_offset + 1 * BytesPerWord);
      __ sd(SCR1, obj_addr.base(), obj_addr.disp());
    }
  }
}

// inline cache check; done before the frame is built. As C2's MachUEPNode.
int LIR_Assembler::check_icache() {
  Register receiver = FrameMap::receiver_opr->as_register();
  Register ic_klass = IC_Klass;
  int start_offset = __ offset();
  Label dont;

  __ verify_oop(receiver);

  // The receiver is never null here (the caller's IC did the null check).
  __ load_klass(SCR2, receiver);
  __ beq(SCR2, ic_klass, dont);
  __ delayed()->nop();

  // if icache check fails, then jump to runtime routine
  // Note: RECEIVER must still contain the receiver!
  __ jmp(SharedRuntime::get_ic_miss_stub(), relocInfo::runtime_call_type);
  __ delayed()->nop();

  // We align the verified entry point unless the method body
  // (including its inline cache check) will fit in a single 64-byte
  // icache line.
  if (!method()->is_accessor() || __ offset() - start_offset > 4 * 4) {
    // force alignment after the cache check.
    __ align(CodeEntryAlignment);
  }

  __ bind(dont);
  return start_offset;
}

void LIR_Assembler::jobject2reg(jobject o, Register reg) {
  if (o == NULL) {
    __ move(reg, R0);
  } else {
    int oop_index = __ oop_recorder()->find_index(o);
    RelocationHolder rspec = oop_Relocation::spec(oop_index);
    __ relocate(rspec);
    __ patchable_set48(reg, (long)o);
  }
}

// No code patching on MIPS (as on LoongArch): an unresolved field, klass, mirror or appendix
// calls a Runtime1 patching stub that deoptimizes; the interpreter resolves it.
void LIR_Assembler::deoptimize_trap(CodeEmitInfo *info) {
  address target = NULL;

  switch (patching_id(info)) {
  case PatchingStub::access_field_id:
    target = Runtime1::entry_for(Runtime1::access_field_patching_id);
    break;
  case PatchingStub::load_klass_id:
    target = Runtime1::entry_for(Runtime1::load_klass_patching_id);
    break;
  case PatchingStub::load_mirror_id:
    target = Runtime1::entry_for(Runtime1::load_mirror_patching_id);
    break;
  case PatchingStub::load_appendix_id:
    target = Runtime1::entry_for(Runtime1::load_appendix_patching_id);
    break;
  default: ShouldNotReachHere();
  }

  __ call(target, relocInfo::runtime_call_type);
  __ delayed()->nop();
  add_call_info_here(info);
}

void LIR_Assembler::jobject2reg_with_patching(Register reg, CodeEmitInfo *info) {
  deoptimize_trap(info);
}

// This specifies the rsp decrement needed to build the frame
int LIR_Assembler::initial_frame_size_in_bytes() const {
  // if rounding, must let FrameMap know!
  return in_bytes(frame_map()->framesize_in_bytes());
}

int LIR_Assembler::emit_exception_handler() {
  // if the last instruction is a call (typically to do a throw which
  // is coming at the end after block reordering) the return address
  // must still point into the code area in order to avoid assertion
  // failures when searching for the corresponding bci => add a nop
  // (was bug 5/14/1999 - gri)
  __ nop();

  // generate code for exception handler
  address handler_base = __ start_a_stub(exception_handler_size);
  if (handler_base == NULL) {
    // not enough space left for the handler
    bailout("exception handler overflow");
    return -1;
  }

  int offset = code_offset();

  // the exception oop and pc are in V0, and V1
  // no other registers need to be preserved, so invalidate them
  __ invalidate_registers(false, false, true, true, true, true);

  // check that there is really an exception
  __ verify_not_null_oop(V0);

  // search an exception handler (V0: exception oop, V1: throwing pc)
  __ call(Runtime1::entry_for(Runtime1::handle_exception_from_callee_id), relocInfo::runtime_call_type);
  __ delayed()->nop();
  __ should_not_reach_here();
  guarantee(code_offset() - offset <= exception_handler_size, "overflow");
  __ end_a_stub();

  return offset;
}

// Emit the code to remove the frame from the stack in the exception unwind path.
int LIR_Assembler::emit_unwind_handler() {
#ifndef PRODUCT
  if (CommentedAssembly) {
    _masm->block_comment("Unwind handler");
  }
#endif

  int offset = code_offset();

  // Fetch the exception from TLS and clear out exception related thread state
  __ ld_ptr(V0, TREG, in_bytes(JavaThread::exception_oop_offset()));
  __ st_ptr(R0, TREG, in_bytes(JavaThread::exception_oop_offset()));
  __ st_ptr(R0, TREG, in_bytes(JavaThread::exception_pc_offset()));

  __ bind(_unwind_handler_entry);
  __ verify_not_null_oop(V0);
  if (method()->is_synchronized() || compilation()->env()->dtrace_method_probes()) {
    __ move(S0, V0);  // Preserve the exception
  }

  // Perform needed unlocking
  MonitorExitStub* stub = NULL;
  if (method()->is_synchronized()) {
    monitor_address(0, FrameMap::a0_opr);
    stub = new MonitorExitStub(FrameMap::a0_opr, true, 0);
    __ unlock_object(A5, A4, A0, *stub->entry());
    __ bind(*stub->continuation());
  }

  if (compilation()->env()->dtrace_method_probes()) {
    __ mov_metadata(A1, method()->constant_encoding());
    __ call_VM_leaf(CAST_FROM_FN_PTR(address, SharedRuntime::dtrace_method_exit), TREG, A1);
  }

  if (method()->is_synchronized() || compilation()->env()->dtrace_method_probes()) {
    __ move(V0, S0);  // Restore the exception
  }

  // remove the activation and dispatch to the unwind handler
  __ block_comment("remove_frame and dispatch to the unwind handler");
  __ remove_frame(initial_frame_size_in_bytes());
  __ jmp(Runtime1::entry_for(Runtime1::unwind_exception_id), relocInfo::runtime_call_type);
  __ delayed()->nop();

  // Emit the slow path assembly
  if (stub != NULL) {
    stub->emit_code(this);
  }

  return offset;
}

int LIR_Assembler::emit_deopt_handler() {
  // Branches are 16-bit (+-128 KB) and all code stubs are in the insts section: give up on a
  // method whose code gets near that (label patching would wrap). The handlers below go in
  // the stubs section and are reached by calls only.
  if (code_offset() > 120 * K) {
    bailout("MIPS: method code too large for 16-bit branches");
    return -1;
  }

  // if the last instruction is a call (typically to do a throw which
  // is coming at the end after block reordering) the return address
  // must still point into the code area in order to avoid assertion
  // failures when searching for the corresponding bci => add a nop
  // (was bug 5/14/1999 - gri)
  __ nop();

  // generate code for exception handler
  address handler_base = __ start_a_stub(deopt_handler_size);
  if (handler_base == NULL) {
    // not enough space left for the handler
    bailout("deopt handler overflow");
    return -1;
  }

  int offset = code_offset();

  // The deopt blob finds the handler as RA - NativeCall::return_address_offset_long: this
  // call is patchable_set48(T9) + jalr + delay slot, 6 instructions.
  __ call(SharedRuntime::deopt_blob()->unpack(), relocInfo::runtime_call_type);
  __ delayed()->nop();
  assert(code_offset() - offset == NativeCall::return_address_offset_long, "deopt blob expects this");
  guarantee(code_offset() - offset <= deopt_handler_size, "overflow");
  __ end_a_stub();

  return offset;
}

void LIR_Assembler::add_debug_info_for_branch(address adr, CodeEmitInfo* info) {
  _masm->code_section()->relocate(adr, relocInfo::poll_type);
  int pc_offset = code_offset();
  flush_debug_info(pc_offset);
  info->record_debug_info(compilation()->debug_info_recorder(), pc_offset);
  if (info->exception_handlers() != NULL) {
    compilation()->add_exception_handlers_for_pco(pc_offset, info->exception_handlers());
  }
}

// As C2's epilog: the poll is lw AT, 0(reg) (NativeInstruction::is_safepoint_poll).
void LIR_Assembler::return_op(LIR_Opr result) {
  assert(result->is_illegal() || !result->is_single_cpu() || result->as_register() == V0,
         "word returns are in V0,");

  // Pop the stack before the safepoint code
  __ remove_frame(initial_frame_size_in_bytes());

  __ li(SCR1, os::get_polling_page());
  __ relocate(relocInfo::poll_return_type);
  __ lw(AT, SCR1, 0);
  __ jr(RA);
  __ delayed()->nop();
}

int LIR_Assembler::safepoint_poll(LIR_Opr tmp, CodeEmitInfo* info) {
  guarantee(info != NULL, "Shouldn't be NULL");
  __ li(SCR1, os::get_polling_page());
  add_debug_info_for_branch(info); // This isn't just debug info: it's the oop map
  __ relocate(relocInfo::poll_type);
  __ lw(AT, SCR1, 0);
  return __ offset();
}

void LIR_Assembler::move_regs(Register from_reg, Register to_reg) {
  if (from_reg != to_reg) {
    __ move(to_reg, from_reg);
  }
}

void LIR_Assembler::swap_reg(Register a, Register b) { Unimplemented(); }

void LIR_Assembler::const2reg(LIR_Opr src, LIR_Opr dest, LIR_PatchCode patch_code, CodeEmitInfo* info) {
  assert(src->is_constant(), "should not call otherwise");
  assert(dest->is_register(), "should not call otherwise");
  LIR_Const* c = src->as_constant_ptr();

  switch (c->type()) {
    case T_INT:
      assert(patch_code == lir_patch_none, "no patching handled here");
      __ li(dest->as_register(), c->as_jint());
      break;
    case T_ADDRESS:
      assert(patch_code == lir_patch_none, "no patching handled here");
      __ li(dest->as_register(), c->as_jint());
      break;
    case T_LONG:
      assert(patch_code == lir_patch_none, "no patching handled here");
      __ li(dest->as_register_lo(), (intptr_t)c->as_jlong());
      break;
    case T_OBJECT:
      if (patch_code == lir_patch_none) {
        jobject2reg(c->as_jobject(), dest->as_register());
      } else {
        jobject2reg_with_patching(dest->as_register(), info);
      }
      break;
    case T_METADATA:
      if (patch_code != lir_patch_none) {
        klass2reg_with_patching(dest->as_register(), info);
      } else {
        __ mov_metadata(dest->as_register(), c->as_metadata());
      }
      break;
    case T_FLOAT:
      // the bits through a GPR (no constant section; mtc1 sets the low word)
      if (c->as_jint_bits() == 0) {
        __ mtc1(R0, dest->as_float_reg());
      } else {
        __ li(SCR1, c->as_jint_bits());
        __ mtc1(SCR1, dest->as_float_reg());
      }
      break;
    case T_DOUBLE:
      if (c->as_jlong_bits() == 0) {
        __ dmtc1(R0, dest->as_double_reg());
      } else {
        __ li(SCR1, (intptr_t)c->as_jlong_bits());
        __ dmtc1(SCR1, dest->as_double_reg());
      }
      break;
    default:
      ShouldNotReachHere();
  }
}

void LIR_Assembler::const2stack(LIR_Opr src, LIR_Opr dest) {
  LIR_Const* c = src->as_constant_ptr();
  switch (c->type()) {
  case T_OBJECT:
    if (!c->as_jobject()) {
      Address a = frame_map()->address_for_slot(dest->single_stack_ix());
      __ sd(R0, a.base(), a.disp());
    } else {
      const2reg(src, FrameMap::scr1_opr, lir_patch_none, NULL);
      reg2stack(FrameMap::scr1_opr, dest, c->type(), false);
    }
    break;
  case T_ADDRESS:
    const2reg(src, FrameMap::scr1_opr, lir_patch_none, NULL);
    reg2stack(FrameMap::scr1_opr, dest, c->type(), false);
    break;
  case T_INT:
  case T_FLOAT:
    {
      Address a = frame_map()->address_for_slot(dest->single_stack_ix());
      if (c->as_jint_bits() == 0) {
        __ sw(R0, a.base(), a.disp());
      } else {
        __ li(SCR2, c->as_jint_bits());
        __ sw(SCR2, a.base(), a.disp());
      }
    }
    break;
  case T_LONG:
  case T_DOUBLE:
    {
      Address a = frame_map()->address_for_slot(dest->double_stack_ix(), lo_word_offset_in_bytes);
      if (c->as_jlong_bits() == 0) {
        __ sd(R0, a.base(), a.disp());
      } else {
        __ li(SCR2, (intptr_t)c->as_jlong_bits());
        __ sd(SCR2, a.base(), a.disp());
      }
    }
    break;
  default:
    ShouldNotReachHere();
  }
}

void LIR_Assembler::const2mem(LIR_Opr src, LIR_Opr dest, BasicType type,
                              CodeEmitInfo* info, bool wide) {
  assert(src->is_constant(), "should not call otherwise");
  LIR_Const* c = src->as_constant_ptr();
  LIR_Address* to_addr = dest->as_address_ptr();

  Address a = as_Address(to_addr);
  if (info) null_check_for_access(to_addr, info);
  switch (type) {
  case T_ADDRESS:
    assert(c->as_jint() == 0, "should be");
    __ sd(R0, a.base(), a.disp());
    break;
  case T_LONG:
    assert(c->as_jlong() == 0, "should be");
    __ sd(R0, a.base(), a.disp());
    break;
  case T_INT:
    assert(c->as_jint() == 0, "should be");
    __ sw(R0, a.base(), a.disp());
    break;
  case T_OBJECT:
  case T_ARRAY:
    assert(c->as_jobject() == 0, "should be");
    if (UseCompressedOops && !wide) {
      __ sw(R0, a.base(), a.disp());
    } else {
      __ sd(R0, a.base(), a.disp());
    }
    break;
  case T_CHAR:
  case T_SHORT:
    assert(c->as_jint() == 0, "should be");
    __ sh(R0, a.base(), a.disp());
    break;
  case T_BOOLEAN:
  case T_BYTE:
    assert(c->as_jint() == 0, "should be");
    __ sb(R0, a.base(), a.disp());
    break;
  default:
    ShouldNotReachHere();
  }
}

void LIR_Assembler::reg2reg(LIR_Opr src, LIR_Opr dest) {
  assert(src->is_register(), "should not call otherwise");
  assert(dest->is_register(), "should not call otherwise");

  // move between cpu-registers
  if (dest->is_single_cpu()) {
    if (src->type() == T_LONG) {
      // Can do LONG -> OBJECT
      move_regs(src->as_register_lo(), dest->as_register());
      return;
    }
    assert(src->is_single_cpu(), "must match");
    if (src->type() == T_OBJECT) {
      __ verify_oop(src->as_register());
    }
    move_regs(src->as_register(), dest->as_register());
  } else if (dest->is_double_cpu()) {
    if (src->type() == T_OBJECT || src->type() == T_ARRAY) {
      // Surprising to me but we can see move of a long to t_object
      __ verify_oop(src->as_register());
      move_regs(src->as_register(), dest->as_register_lo());
      return;
    }
    assert(src->is_double_cpu(), "must match");
    Register f_lo = src->as_register_lo();
    Register f_hi = src->as_register_hi();
    Register t_lo = dest->as_register_lo();
    Register t_hi = dest->as_register_hi();
    assert(f_hi == f_lo, "must be same");
    assert(t_hi == t_lo, "must be same");
    move_regs(f_lo, t_lo);
  } else if (dest->is_single_fpu()) {
    __ mov_s(dest->as_float_reg(), src->as_float_reg());
  } else if (dest->is_double_fpu()) {
    __ mov_d(dest->as_double_reg(), src->as_double_reg());
  } else {
    ShouldNotReachHere();
  }
}

void LIR_Assembler::reg2stack(LIR_Opr src, LIR_Opr dest, BasicType type, bool pop_fpu_stack) {
  precond(src->is_register() && dest->is_stack());

  uint const c_sz32 = sizeof(uint32_t);
  uint const c_sz64 = sizeof(uint64_t);

  if (src->is_single_cpu()) {
    int index = dest->single_stack_ix();
    if (type == T_OBJECT || type == T_ARRAY) {
      Address a = stack_slot_address(index, c_sz64);
      __ sd(src->as_register(), a.base(), a.disp());
      __ verify_oop(src->as_register());
    } else if (type == T_METADATA || type == T_DOUBLE || type == T_ADDRESS) {
      Address a = stack_slot_address(index, c_sz64);
      __ sd(src->as_register(), a.base(), a.disp());
    } else {
      Address a = stack_slot_address(index, c_sz32);
      __ sw(src->as_register(), a.base(), a.disp());
    }
  } else if (src->is_double_cpu()) {
    int index = dest->double_stack_ix();
    Address a = stack_slot_address(index, c_sz64, lo_word_offset_in_bytes);
    __ sd(src->as_register_lo(), a.base(), a.disp());
  } else if (src->is_single_fpu()) {
    int index = dest->single_stack_ix();
    Address a = stack_slot_address(index, c_sz32);
    __ swc1(src->as_float_reg(), a.base(), a.disp());
  } else if (src->is_double_fpu()) {
    int index = dest->double_stack_ix();
    Address a = stack_slot_address(index, c_sz64);
    __ sdc1(src->as_double_reg(), a.base(), a.disp());
  } else {
    ShouldNotReachHere();
  }
}

void LIR_Assembler::reg2mem(LIR_Opr src, LIR_Opr dest, BasicType type, LIR_PatchCode patch_code,
                            CodeEmitInfo* info, bool pop_fpu_stack, bool wide, bool /* unaligned */) {
  LIR_Address* to_addr = dest->as_address_ptr();
  Register compressed_src = SCR2;

  if (patch_code != lir_patch_none) {
    deoptimize_trap(info);
    return;
  }

  if (type == T_OBJECT || type == T_ARRAY) {
    __ verify_oop(src->as_register());

    if (UseCompressedOops && !wide) {
      __ move(compressed_src, src->as_register());
      __ encode_heap_oop(compressed_src);
    } else {
      compressed_src = src->as_register();
    }
  }

  Address a = as_Address(to_addr);   // SCR1
  if (info != NULL) {
    null_check_for_access(to_addr, info);  // the debug info is for the store below
  }
  switch (type) {
    case T_FLOAT:
      __ swc1(src->as_float_reg(), a.base(), a.disp());
      break;
    case T_DOUBLE:
      __ sdc1(src->as_double_reg(), a.base(), a.disp());
      break;
    case T_ARRAY:  // fall through
    case T_OBJECT: // fall through
      if (UseCompressedOops && !wide) {
        __ sw(compressed_src, a.base(), a.disp());
      } else {
        __ sd(compressed_src, a.base(), a.disp());
      }
      break;
    case T_METADATA:
      // We get here to store a method pointer to the stack to pass to
      // a dtrace runtime call. This can't work on 64 bit with
      // compressed klass ptrs: T_METADATA can be a compressed klass
      // ptr or a 64 bit method pointer.
      ShouldNotReachHere();
      __ sd(src->as_register(), a.base(), a.disp());
      break;
    case T_ADDRESS:
      __ sd(src->as_register(), a.base(), a.disp());
      break;
    case T_INT:
      __ sw(src->as_register(), a.base(), a.disp());
      break;
    case T_LONG:
      __ sd(src->as_register_lo(), a.base(), a.disp());
      break;
    case T_BYTE: // fall through
    case T_BOOLEAN:
      __ sb(src->as_register(), a.base(), a.disp());
      break;
    case T_CHAR: // fall through
    case T_SHORT:
      __ sh(src->as_register(), a.base(), a.disp());
      break;
    default:
      ShouldNotReachHere();
  }
}

void LIR_Assembler::stack2reg(LIR_Opr src, LIR_Opr dest, BasicType type) {
  precond(src->is_stack() && dest->is_register());

  uint const c_sz32 = sizeof(uint32_t);
  uint const c_sz64 = sizeof(uint64_t);

  if (dest->is_single_cpu()) {
    int index = src->single_stack_ix();
    if (type == T_OBJECT || type == T_ARRAY) {
      Address a = stack_slot_address(index, c_sz64);
      __ ld(dest->as_register(), a.base(), a.disp());
      __ verify_oop(dest->as_register());
    } else if (type == T_METADATA || type == T_ADDRESS) {
      Address a = stack_slot_address(index, c_sz64);
      __ ld(dest->as_register(), a.base(), a.disp());
    } else {
      Address a = stack_slot_address(index, c_sz32);
      __ lw(dest->as_register(), a.base(), a.disp());
    }
  } else if (dest->is_double_cpu()) {
    int index = src->double_stack_ix();
    Address a = stack_slot_address(index, c_sz64, lo_word_offset_in_bytes);
    __ ld(dest->as_register_lo(), a.base(), a.disp());
  } else if (dest->is_single_fpu()) {
    int index = src->single_stack_ix();
    Address a = stack_slot_address(index, c_sz32);
    __ lwc1(dest->as_float_reg(), a.base(), a.disp());
  } else if (dest->is_double_fpu()) {
    int index = src->double_stack_ix();
    Address a = stack_slot_address(index, c_sz64);
    __ ldc1(dest->as_double_reg(), a.base(), a.disp());
  } else {
    ShouldNotReachHere();
  }
}

void LIR_Assembler::klass2reg_with_patching(Register reg, CodeEmitInfo* info) {
  deoptimize_trap(info);
}

void LIR_Assembler::stack2stack(LIR_Opr src, LIR_Opr dest, BasicType type) {
  LIR_Opr temp;

  if (type == T_LONG || type == T_DOUBLE)
    temp = FrameMap::scr1_long_opr;
  else
    temp = FrameMap::scr1_opr;

  stack2reg(src, temp, src->type());
  reg2stack(temp, dest, dest->type(), false);
}

void LIR_Assembler::mem2reg(LIR_Opr src, LIR_Opr dest, BasicType type, LIR_PatchCode patch_code,
                            CodeEmitInfo* info, bool wide, bool /* unaligned */) {
  LIR_Address* addr = src->as_address_ptr();

  if (addr->base()->type() == T_OBJECT) {
    __ verify_oop(addr->base()->as_pointer_register());
  }

  if (patch_code != lir_patch_none) {
    deoptimize_trap(info);
    return;
  }

  Address a = as_Address(addr);   // SCR1
  if (info != NULL) {
    null_check_for_access(addr, info);  // the debug info is for the load below
  }
  switch (type) {
    case T_FLOAT:
      __ lwc1(dest->as_float_reg(), a.base(), a.disp());
      break;
    case T_DOUBLE:
      __ ldc1(dest->as_double_reg(), a.base(), a.disp());
      break;
    case T_ARRAY:  // fall through
    case T_OBJECT: // fall through
      if (UseCompressedOops && !wide) {
        __ lwu(dest->as_register(), a.base(), a.disp());
      } else {
        __ ld(dest->as_register(), a.base(), a.disp());
      }
      break;
    case T_METADATA:
      // We get here to store a method pointer to the stack to pass to
      // a dtrace runtime call. This can't work on 64 bit with
      // compressed klass ptrs: T_METADATA can be a compressed klass
      // ptr or a 64 bit method pointer.
      ShouldNotReachHere();
      __ ld(dest->as_register(), a.base(), a.disp());
      break;
    case T_ADDRESS:
      // FIXME: OMG this is a horrible kludge.  Any offset from an
      // address that matches klass_offset_in_bytes() will be loaded
      // as a word, not a long.
      if (UseCompressedClassPointers && addr->disp() == oopDesc::klass_offset_in_bytes()) {
        __ lwu(dest->as_register(), a.base(), a.disp());
      } else {
        __ ld(dest->as_register(), a.base(), a.disp());
      }
      break;
    case T_INT:
      __ lw(dest->as_register(), a.base(), a.disp());
      break;
    case T_LONG:
      __ ld(dest->as_register_lo(), a.base(), a.disp());
      break;
    case T_BYTE:
      __ lb(dest->as_register(), a.base(), a.disp());
      break;
    case T_BOOLEAN:
      __ lbu(dest->as_register(), a.base(), a.disp());
      break;
    case T_CHAR:
      __ lhu(dest->as_register(), a.base(), a.disp());
      break;
    case T_SHORT:
      __ lh(dest->as_register(), a.base(), a.disp());
      break;
    default:
      ShouldNotReachHere();
  }

  if (type == T_ARRAY || type == T_OBJECT) {
    if (UseCompressedOops && !wide) {
      __ decode_heap_oop(dest->as_register());
    }
    __ verify_oop(dest->as_register());
  } else if (type == T_ADDRESS && addr->disp() == oopDesc::klass_offset_in_bytes()) {
    if (UseCompressedClassPointers) {
      __ decode_klass_not_null(dest->as_register());
    }
  }
}

void LIR_Assembler::prefetchr(LIR_Opr src) { Unimplemented(); }

void LIR_Assembler::prefetchw(LIR_Opr src) { Unimplemented(); }

int LIR_Assembler::array_element_size(BasicType type) const {
  int elem_size = type2aelembytes(type);
  return exact_log2(elem_size);
}

void LIR_Assembler::emit_op3(LIR_Op3* op) {
  switch (op->code()) {
  case lir_idiv:
  case lir_irem:
    arithmetic_idiv(op->code(), op->in_opr1(), op->in_opr2(), op->in_opr3(),
                    op->result_opr(), op->info());
    break;
  default:
    ShouldNotReachHere();
    break;
  }
}

void LIR_Assembler::emit_opBranch(LIR_OpBranch* op) {
#ifdef ASSERT
  assert(op->block() == NULL || op->block()->label() == op->label(), "wrong label");
  if (op->block() != NULL)  _branch_target_blocks.append(op->block());
  assert(op->cond() == lir_cond_always, "must be");
#endif

  if (op->info() != NULL)
    add_debug_info_for_branch(op->info());

  __ b(*(op->label()));
  __ delayed()->nop();
}

// An integer operand in a register: a register operand itself, R0 for a zero constant, else
// the constant in tmp.
Register LIR_Assembler::int_operand(LIR_Opr opr, Register tmp) {
  if (opr->is_single_cpu()) {
    return opr->as_register();
  } else if (opr->is_double_cpu()) {
    return opr->as_register_lo();
  }
  assert(opr->is_constant(), "register or constant");
  jlong imm = 0;
  switch (opr->type()) {
  case T_INT:
  case T_ADDRESS:
    imm = opr->as_constant_ptr()->as_jint();
    break;
  case T_LONG:
    imm = opr->as_constant_ptr()->as_jlong();
    break;
  case T_METADATA:
    imm = (intptr_t)opr->as_constant_ptr()->as_metadata();
    break;
  case T_OBJECT:
  case T_ARRAY:
    if (opr->as_constant_ptr()->as_jobject() != NULL) {
      jobject2reg(opr->as_constant_ptr()->as_jobject(), tmp);
      return tmp;
    }
    return R0;
  default:
    ShouldNotReachHere();
  }
  if (imm == 0) {
    return R0;
  }
  __ li(tmp, imm);
  return tmp;
}

// Ints are sign-extended in their registers, so 64-bit compares serve for both widths.
bool LIR_Assembler::int_cond_to_scr2(LIR_Condition condition, Register l, Register r) {
  switch (condition) {
    case lir_cond_equal:        __ xorr(SCR2, l, r); return false;  // zero: holds
    case lir_cond_notEqual:     __ xorr(SCR2, l, r); return true;
    case lir_cond_less:         __ slt (SCR2, l, r); return true;
    case lir_cond_greaterEqual: __ slt (SCR2, l, r); return false;
    case lir_cond_greater:      __ slt (SCR2, r, l); return true;
    case lir_cond_lessEqual:    __ slt (SCR2, r, l); return false;
    case lir_cond_belowEqual:   __ sltu(SCR2, r, l); return false;  // l <= r unsigned
    case lir_cond_aboveEqual:   __ sltu(SCR2, l, r); return false;  // l >= r unsigned
    default: ShouldNotReachHere();
  }
  return false;
}

void LIR_Assembler::emit_opCmpBranch(LIR_OpCmpBranch* op) {
#ifdef ASSERT
  assert(op->block() == NULL || op->block()->label() == op->label(), "wrong label");
  if (op->block() != NULL)  _branch_target_blocks.append(op->block());
  if (op->ublock() != NULL) _branch_target_blocks.append(op->ublock());
#endif

  if (op->info() != NULL) {
    assert(op->in_opr1()->is_address() || op->in_opr2()->is_address(),
           "shouldn't be codeemitinfo for non-address operands");
    add_debug_info_for_null_check_here(op->info()); // exception possible
  }

  Label& L = *(op->label());
  LIR_Opr opr1 = op->in_opr1();
  LIR_Opr opr2 = op->in_opr2();
  assert(op->condition() != lir_cond_always, "must be");

  if (op->code() == lir_cmp_float_branch) {
    // is_unordered: the branch is taken when an operand is NaN
    bool is_unordered = (op->ublock() == op->block());
    bool dbl = opr1->is_double_fpu();
    FloatRegister l = dbl ? opr1->as_double_reg() : opr1->as_float_reg();
    FloatRegister r = dbl ? opr2->as_double_reg() : opr2->as_float_reg();
    assert(dbl ? opr2->is_double_fpu() : (opr1->is_single_fpu() && opr2->is_single_fpu()), "fpu operands");
    bool branch_on_true = true;
    switch (op->condition()) {
      case lir_cond_equal:
        if (is_unordered) { if (dbl) __ c_ueq_d(l, r); else __ c_ueq_s(l, r); }
        else              { if (dbl) __ c_eq_d(l, r);  else __ c_eq_s(l, r); }
        break;
      case lir_cond_notEqual:
        // !(ordered and equal) / !(unordered or equal)
        if (is_unordered) { if (dbl) __ c_eq_d(l, r);  else __ c_eq_s(l, r); }
        else              { if (dbl) __ c_ueq_d(l, r); else __ c_ueq_s(l, r); }
        branch_on_true = false;
        break;
      case lir_cond_less:
        if (is_unordered) { if (dbl) __ c_ult_d(l, r); else __ c_ult_s(l, r); }
        else              { if (dbl) __ c_olt_d(l, r); else __ c_olt_s(l, r); }
        break;
      case lir_cond_lessEqual:
        if (is_unordered) { if (dbl) __ c_ule_d(l, r); else __ c_ule_s(l, r); }
        else              { if (dbl) __ c_ole_d(l, r); else __ c_ole_s(l, r); }
        break;
      case lir_cond_greaterEqual:
        if (is_unordered) { if (dbl) __ c_ule_d(r, l); else __ c_ule_s(r, l); }
        else              { if (dbl) __ c_ole_d(r, l); else __ c_ole_s(r, l); }
        break;
      case lir_cond_greater:
        if (is_unordered) { if (dbl) __ c_ult_d(r, l); else __ c_ult_s(r, l); }
        else              { if (dbl) __ c_olt_d(r, l); else __ c_olt_s(r, l); }
        break;
      default:
        ShouldNotReachHere();
    }
    if (branch_on_true) {
      __ bc1t(L);
    } else {
      __ bc1f(L);
    }
    __ delayed()->nop();
    return;
  }

  if (opr1->is_constant() && opr2->is_single_cpu()) {
    // tableswitch
    Unimplemented();
  }
  assert(opr1->is_single_cpu() || opr1->is_double_cpu(), "must be");
  Register reg1 = as_reg(opr1);
  Register reg2 = int_operand(opr2, SCR1);

  switch (op->condition()) {
    case lir_cond_equal:
      __ beq(reg1, reg2, L);
      break;
    case lir_cond_notEqual:
      __ bne(reg1, reg2, L);
      break;
    default:
      if (reg2 == R0 && op->condition() == lir_cond_less) {
        __ bltz(reg1, L);
      } else if (reg2 == R0 && op->condition() == lir_cond_greaterEqual) {
        __ bgez(reg1, L);
      } else if (reg2 == R0 && op->condition() == lir_cond_greater) {
        __ bgtz(reg1, L);
      } else if (reg2 == R0 && op->condition() == lir_cond_lessEqual) {
        __ blez(reg1, L);
      } else {
        bool nonzero_holds = int_cond_to_scr2(op->condition(), reg1, reg2);
        if (nonzero_holds) {
          __ bne(SCR2, R0, L);
        } else {
          __ beq(SCR2, R0, L);
        }
      }
  }
  __ delayed()->nop();
}

// f2i, d2i, f2l, d2l as the template interpreter (templateTable_mips_64.cpp): trunc gives
// 2^31-1 (2^63-1) for NaN and out of range; NaN becomes 0 and a negative input MIN.
void LIR_Assembler::emit_opConvert(LIR_OpConvert* op) {
  LIR_Opr src  = op->in_opr();
  LIR_Opr dest = op->result_opr();
  LIR_Opr tmp  = op->tmp();

  switch (op->bytecode()) {
    case Bytecodes::_i2f:
      __ mtc1(src->as_register(), dest->as_float_reg());
      __ cvt_s_w(dest->as_float_reg(), dest->as_float_reg());
      break;
    case Bytecodes::_i2d:
      __ mtc1(src->as_register(), dest->as_double_reg());
      __ cvt_d_w(dest->as_double_reg(), dest->as_double_reg());
      break;
    case Bytecodes::_l2d:
      __ dmtc1(src->as_register_lo(), dest->as_double_reg());
      __ cvt_d_l(dest->as_double_reg(), dest->as_double_reg());
      break;
    case Bytecodes::_l2f:
      __ dmtc1(src->as_register_lo(), dest->as_float_reg());
      __ cvt_s_l(dest->as_float_reg(), dest->as_float_reg());
      break;
    case Bytecodes::_f2d:
      __ cvt_d_s(dest->as_double_reg(), src->as_float_reg());
      break;
    case Bytecodes::_d2f:
      __ cvt_s_d(dest->as_float_reg(), src->as_double_reg());
      break;
    case Bytecodes::_i2c:
      __ andi(dest->as_register(), src->as_register(), 0xffff);
      break;
    case Bytecodes::_i2l:
      __ sll(dest->as_register_lo(), src->as_register(), 0);
      break;
    case Bytecodes::_i2s:
      __ sll(dest->as_register(), src->as_register(), 16);
      __ sra(dest->as_register(), dest->as_register(), 16);
      break;
    case Bytecodes::_i2b:
      __ sll(dest->as_register(), src->as_register(), 24);
      __ sra(dest->as_register(), dest->as_register(), 24);
      break;
    case Bytecodes::_l2i:
      __ sll(dest->as_register(), src->as_register_lo(), 0);
      break;
    // The temporary may be the source register (LinearScan lets a temp share a dying input):
    // everything that reads the source comes before the trunc. NaN: c.un sets fcc0, which
    // the trunc leaves alone; the sign: the source bits in SCR2.
    case Bytecodes::_f2i: {
      Label L;
      FloatRegister fsrc = src->as_float_reg();
      FloatRegister ftmp = tmp->as_float_reg();
      Register d = dest->as_register();
      __ mfc1(SCR2, fsrc);
      __ c_un_s(fsrc, fsrc);
      __ trunc_w_s(ftmp, fsrc);
      __ mfc1(d, ftmp);
      __ movt(d, R0);             // NaN: 0
      __ li(SCR1, 0x7fffffff);    // what trunc gives for NaN and out of range
      __ bne(SCR1, d, L);
      __ delayed()->nop();
      __ bgez(SCR2, L);           // positive: MAX
      __ delayed()->nop();
      __ lui(d, 0x8000);          // negative: MIN
      __ bind(L);
      break;
    }
    case Bytecodes::_f2l: {
      Label L;
      FloatRegister fsrc = src->as_float_reg();
      FloatRegister ftmp = tmp->as_float_reg();
      Register d = dest->as_register_lo();
      __ mfc1(SCR2, fsrc);
      __ c_un_s(fsrc, fsrc);
      __ trunc_l_s(ftmp, fsrc);
      __ dmfc1(d, ftmp);
      __ movt(d, R0);             // NaN: 0
      __ daddiu(SCR1, R0, -1);
      __ dsrl(SCR1, SCR1, 1);     // MAX, what trunc gives for NaN and out of range
      __ bne(SCR1, d, L);
      __ delayed()->nop();
      __ bgez(SCR2, L);           // positive: MAX
      __ delayed()->nop();
      __ daddiu(d, SCR1, 1);      // negative: MIN
      __ bind(L);
      break;
    }
    case Bytecodes::_d2i: {
      Label L;
      FloatRegister fsrc = src->as_double_reg();
      FloatRegister ftmp = tmp->as_double_reg();
      Register d = dest->as_register();
      __ dmfc1(SCR2, fsrc);
      __ c_un_d(fsrc, fsrc);
      __ trunc_w_d(ftmp, fsrc);
      __ mfc1(d, ftmp);
      __ movt(d, R0);             // NaN: 0
      __ li(SCR1, 0x7fffffff);
      __ bne(SCR1, d, L);
      __ delayed()->nop();
      __ bgez(SCR2, L);           // positive: MAX
      __ delayed()->nop();
      __ lui(d, 0x8000);          // negative: MIN
      __ bind(L);
      break;
    }
    case Bytecodes::_d2l: {
      Label L;
      FloatRegister fsrc = src->as_double_reg();
      FloatRegister ftmp = tmp->as_double_reg();
      Register d = dest->as_register_lo();
      __ dmfc1(SCR2, fsrc);
      __ c_un_d(fsrc, fsrc);
      __ trunc_l_d(ftmp, fsrc);
      __ dmfc1(d, ftmp);
      __ movt(d, R0);             // NaN: 0
      __ daddiu(SCR1, R0, -1);
      __ dsrl(SCR1, SCR1, 1);
      __ bne(SCR1, d, L);
      __ delayed()->nop();
      __ bgez(SCR2, L);           // positive: MAX
      __ delayed()->nop();
      __ daddiu(d, SCR1, 1);      // negative: MIN
      __ bind(L);
      break;
    }
    default: ShouldNotReachHere();
  }
}

void LIR_Assembler::emit_alloc_obj(LIR_OpAllocObj* op) {
  if (op->init_check()) {
    __ lbu(SCR1, op->klass()->as_register(), in_bytes(InstanceKlass::init_state_offset()));
    __ li(SCR2, InstanceKlass::fully_initialized);
    add_debug_info_for_null_check_here(op->stub()->info());
    __ bne(SCR1, SCR2, *op->stub()->entry());
    __ delayed()->nop();
  }
  __ allocate_object(op->obj()->as_register(), op->tmp1()->as_register(),
                     op->tmp2()->as_register(), op->header_size(),
                     op->object_size(), op->klass()->as_register(),
                     *op->stub()->entry());
  __ bind(*op->stub()->continuation());
}

void LIR_Assembler::emit_alloc_array(LIR_OpAllocArray* op) {
  Register len =  op->len()->as_register();
  if (UseSlowPath ||
      (!UseFastNewObjectArray && (op->type() == T_OBJECT || op->type() == T_ARRAY)) ||
      (!UseFastNewTypeArray   && (op->type() != T_OBJECT && op->type() != T_ARRAY))) {
    __ b(*op->stub()->entry());
    __ delayed()->nop();
  } else {
    Register tmp1 = op->tmp1()->as_register();
    Register tmp2 = op->tmp2()->as_register();
    Register tmp3 = op->tmp3()->as_register();
    if (len == tmp1) {
      tmp1 = tmp3;
    } else if (len == tmp2) {
      tmp2 = tmp3;
    } else if (len == tmp3) {
      // everything is ok
    } else {
      __ move(tmp3, len);
    }
    __ allocate_array(op->obj()->as_register(), len, tmp1, tmp2,
                      arrayOopDesc::header_size(op->type()),
                      array_element_size(op->type()),
                      op->klass()->as_register(),
                      *op->stub()->entry());
  }
  __ bind(*op->stub()->continuation());
}

// mdo + offset as a base + simm16 address (the offset into SCR2 if large).
static Address mdo_address(MacroAssembler* masm, Register mdo, int offset) {
  if (Assembler::is_simm16(offset)) {
    return Address(mdo, offset);
  }
  masm->li(SCR2, offset);
  masm->daddu(SCR2, SCR2, mdo);
  return Address(SCR2, 0);
}

void LIR_Assembler::type_profile_helper(Register mdo, ciMethodData *md, ciProfileData *data,
                                        Register recv, Label* update_done) {
  for (uint i = 0; i < ReceiverTypeData::row_limit(); i++) {
    Label next_test;
    // See if the receiver is receiver[n].
    Address recv_addr = mdo_address(_masm, mdo, md->byte_offset_of_slot(data, ReceiverTypeData::receiver_offset(i)));
    __ ld(SCR1, recv_addr.base(), recv_addr.disp());
    __ bne(recv, SCR1, next_test);
    __ delayed()->nop();
    Address data_addr = mdo_address(_masm, mdo, md->byte_offset_of_slot(data, ReceiverTypeData::receiver_count_offset(i)));
    __ ld(SCR1, data_addr.base(), data_addr.disp());
    __ daddiu(SCR1, SCR1, DataLayout::counter_increment);
    __ sd(SCR1, data_addr.base(), data_addr.disp());
    __ b(*update_done);
    __ delayed()->nop();
    __ bind(next_test);
  }

  // Didn't find receiver; find next empty slot and fill it in
  for (uint i = 0; i < ReceiverTypeData::row_limit(); i++) {
    Label next_test;
    Address recv_addr = mdo_address(_masm, mdo, md->byte_offset_of_slot(data, ReceiverTypeData::receiver_offset(i)));
    __ ld(SCR1, recv_addr.base(), recv_addr.disp());
    __ bne(SCR1, R0, next_test);
    __ delayed()->nop();
    __ sd(recv, recv_addr.base(), recv_addr.disp());
    __ li(SCR1, DataLayout::counter_increment);
    Address data_addr = mdo_address(_masm, mdo, md->byte_offset_of_slot(data, ReceiverTypeData::receiver_count_offset(i)));
    __ sd(SCR1, data_addr.base(), data_addr.disp());
    __ b(*update_done);
    __ delayed()->nop();
    __ bind(next_test);
  }
}

// Calls Runtime1's slow_subtype_check: sub at 8(SP), super at 0(SP), the result (0/1) back
// at 0(SP). Leaves the result in result.
static void call_slow_subtype_check(MacroAssembler* masm, Register sub, Register super,
                                    Register result) {
  masm->daddiu(SP, SP, -2 * wordSize);
  masm->sd(super, SP, 0 * wordSize);
  masm->sd(sub, SP, 1 * wordSize);
  masm->call(Runtime1::entry_for(Runtime1::slow_subtype_check_id), relocInfo::runtime_call_type);
  masm->delayed()->nop();
  masm->ld(result, SP, 0 * wordSize);
  masm->daddiu(SP, SP, 2 * wordSize);
}

void LIR_Assembler::emit_typecheck_helper(LIR_OpTypeCheck *op, Label* success,
                                          Label* failure, Label* obj_is_null) {
  // we always need a stub for the failure case.
  CodeStub* stub = op->stub();
  Register obj = op->object()->as_register();
  Register k_RInfo = op->tmp1()->as_register();
  Register klass_RInfo = op->tmp2()->as_register();
  Register dst = op->result_opr()->as_register();
  ciKlass* k = op->klass();
  Register Rtmp1 = noreg;

  // check if it needs to be profiled
  ciMethodData* md = NULL;
  ciProfileData* data = NULL;

  const bool should_profile = op->should_profile();

  if (should_profile) {
    ciMethod* method = op->profiled_method();
    assert(method != NULL, "Should have method");
    int bci = op->profiled_bci();
    md = method->method_data_or_null();
    assert(md != NULL, "Sanity");
    data = md->bci_to_data(bci);
    assert(data != NULL, "need data for type check");
    assert(data->is_ReceiverTypeData(), "need ReceiverTypeData for type check");
  }

  Label profile_cast_success, profile_cast_failure;
  Label *success_target = should_profile ? &profile_cast_success : success;
  Label *failure_target = should_profile ? &profile_cast_failure : failure;

  if (obj == k_RInfo) {
    k_RInfo = dst;
  } else if (obj == klass_RInfo) {
    klass_RInfo = dst;
  }
  if (k->is_loaded() && !UseCompressedClassPointers) {
    select_different_registers(obj, dst, k_RInfo, klass_RInfo);
  } else {
    Rtmp1 = op->tmp3()->as_register();
    select_different_registers(obj, dst, k_RInfo, klass_RInfo, Rtmp1);
  }

  assert_different_registers(obj, k_RInfo, klass_RInfo);

  if (should_profile) {
    Label not_null;
    __ bne(obj, R0, not_null);
    __ delayed()->nop();
    // Object is null; update MDO and exit
    Register mdo = klass_RInfo;
    __ mov_metadata(mdo, md->constant_encoding());
    Address data_addr = mdo_address(_masm, mdo, md->byte_offset_of_slot(data, DataLayout::flags_offset()));
    __ lbu(SCR1, data_addr.base(), data_addr.disp());
    __ ori(SCR1, SCR1, BitData::null_seen_byte_constant());
    __ sb(SCR1, data_addr.base(), data_addr.disp());
    __ b(*obj_is_null);
    __ delayed()->nop();
    __ bind(not_null);
  } else {
    __ beq(obj, R0, *obj_is_null);
    __ delayed()->nop();
  }

  if (!k->is_loaded()) {
    klass2reg_with_patching(k_RInfo, op->info_for_patch());
  } else {
    __ mov_metadata(k_RInfo, k->constant_encoding());
  }
  __ verify_oop(obj);

  if (op->fast_check()) {
    // get object class
    // not a safepoint as obj null check happens earlier
    __ load_klass(SCR2, obj);
    __ bne(SCR2, k_RInfo, *failure_target);
    __ delayed()->nop();
    // successful cast, fall through to profile or jump
  } else {
    // get object class
    // not a safepoint as obj null check happens earlier
    __ load_klass(klass_RInfo, obj);
    if (k->is_loaded()) {
      // See if we get an immediate positive hit
      __ ld(SCR1, klass_RInfo, k->super_check_offset());
      if ((juint)in_bytes(Klass::secondary_super_cache_offset()) != k->super_check_offset()) {
        __ bne(k_RInfo, SCR1, *failure_target);
        __ delayed()->nop();
        // successful cast, fall through to profile or jump
      } else {
        // See if we get an immediate positive hit
        __ beq(k_RInfo, SCR1, *success_target);
        __ delayed()->nop();
        // check for self
        __ beq(klass_RInfo, k_RInfo, *success_target);
        __ delayed()->nop();

        call_slow_subtype_check(_masm, klass_RInfo, k_RInfo, klass_RInfo);
        // result is a boolean
        __ beq(klass_RInfo, R0, *failure_target);
        __ delayed()->nop();
        // successful cast, fall through to profile or jump
      }
    } else {
      // perform the fast part of the checking logic
      __ check_klass_subtype_fast_path(klass_RInfo, k_RInfo, Rtmp1, success_target, failure_target, NULL);
      // call out-of-line instance of __ check_klass_subtype_slow_path(...):
      call_slow_subtype_check(_masm, klass_RInfo, k_RInfo, k_RInfo);
      // result is a boolean
      __ beq(k_RInfo, R0, *failure_target);
      __ delayed()->nop();
      // successful cast, fall through to profile or jump
    }
  }
  if (should_profile) {
    Register mdo = klass_RInfo, recv = k_RInfo;
    __ bind(profile_cast_success);
    __ mov_metadata(mdo, md->constant_encoding());
    __ load_klass(recv, obj);
    type_profile_helper(mdo, md, data, recv, success);
    __ b(*success);
    __ delayed()->nop();

    __ bind(profile_cast_failure);
    __ mov_metadata(mdo, md->constant_encoding());
    Address counter_addr = mdo_address(_masm, mdo, md->byte_offset_of_slot(data, CounterData::count_offset()));
    __ ld(SCR1, counter_addr.base(), counter_addr.disp());
    __ daddiu(SCR1, SCR1, -DataLayout::counter_increment);
    __ sd(SCR1, counter_addr.base(), counter_addr.disp());
    __ b(*failure);
    __ delayed()->nop();
  }
  __ b(*success);
  __ delayed()->nop();
}

void LIR_Assembler::emit_opTypeCheck(LIR_OpTypeCheck* op) {
  const bool should_profile = op->should_profile();

  LIR_Code code = op->code();
  if (code == lir_store_check) {
    Register value = op->object()->as_register();
    Register array = op->array()->as_register();
    Register k_RInfo = op->tmp1()->as_register();
    Register klass_RInfo = op->tmp2()->as_register();
    Register Rtmp1 = op->tmp3()->as_register();
    CodeStub* stub = op->stub();

    // check if it needs to be profiled
    ciMethodData* md = NULL;
    ciProfileData* data = NULL;

    if (should_profile) {
      ciMethod* method = op->profiled_method();
      assert(method != NULL, "Should have method");
      int bci = op->profiled_bci();
      md = method->method_data_or_null();
      assert(md != NULL, "Sanity");
      data = md->bci_to_data(bci);
      assert(data != NULL, "need data for type check");
      assert(data->is_ReceiverTypeData(), "need ReceiverTypeData for type check");
    }
    Label profile_cast_success, profile_cast_failure, done;
    Label *success_target = should_profile ? &profile_cast_success : &done;
    Label *failure_target = should_profile ? &profile_cast_failure : stub->entry();

    if (should_profile) {
      Label not_null;
      __ bne(value, R0, not_null);
      __ delayed()->nop();
      // Object is null; update MDO and exit
      Register mdo = klass_RInfo;
      __ mov_metadata(mdo, md->constant_encoding());
      Address data_addr = mdo_address(_masm, mdo, md->byte_offset_of_slot(data, DataLayout::flags_offset()));
      __ lbu(SCR1, data_addr.base(), data_addr.disp());
      __ ori(SCR1, SCR1, BitData::null_seen_byte_constant());
      __ sb(SCR1, data_addr.base(), data_addr.disp());
      __ b(done);
      __ delayed()->nop();
      __ bind(not_null);
    } else {
      __ beq(value, R0, done);
      __ delayed()->nop();
    }

    if (explicit_null_checks()) {
      explicit_null_check(array, op->info_for_exception());
    } else {
      add_debug_info_for_null_check_here(op->info_for_exception());
    }
    __ load_klass(k_RInfo, array);
    __ load_klass(klass_RInfo, value);

    // get instance klass (it's already uncompressed)
    __ ld(k_RInfo, k_RInfo, in_bytes(ObjArrayKlass::element_klass_offset()));
    // perform the fast part of the checking logic
    __ check_klass_subtype_fast_path(klass_RInfo, k_RInfo, Rtmp1, success_target, failure_target, NULL);
    // call out-of-line instance of __ check_klass_subtype_slow_path(...):
    call_slow_subtype_check(_masm, klass_RInfo, k_RInfo, k_RInfo);
    // result is a boolean
    __ beq(k_RInfo, R0, *failure_target);
    __ delayed()->nop();
    // fall through to the success case

    if (should_profile) {
      Register mdo = klass_RInfo, recv = k_RInfo;
      __ bind(profile_cast_success);
      __ mov_metadata(mdo, md->constant_encoding());
      __ load_klass(recv, value);
      type_profile_helper(mdo, md, data, recv, &done);
      __ b(done);
      __ delayed()->nop();

      __ bind(profile_cast_failure);
      __ mov_metadata(mdo, md->constant_encoding());
      Address counter_addr = mdo_address(_masm, mdo, md->byte_offset_of_slot(data, CounterData::count_offset()));
      __ ld(SCR1, counter_addr.base(), counter_addr.disp());
      __ daddiu(SCR1, SCR1, -DataLayout::counter_increment);
      __ sd(SCR1, counter_addr.base(), counter_addr.disp());
      __ b(*stub->entry());
      __ delayed()->nop();
    }

    __ bind(done);
  } else if (code == lir_checkcast) {
    Register obj = op->object()->as_register();
    Register dst = op->result_opr()->as_register();
    Label success;
    emit_typecheck_helper(op, &success, op->stub()->entry(), &success);
    __ bind(success);
    if (dst != obj) {
      __ move(dst, obj);
    }
  } else if (code == lir_instanceof) {
    Register obj = op->object()->as_register();
    Register dst = op->result_opr()->as_register();
    Label success, failure, done;
    emit_typecheck_helper(op, &success, &failure, &failure);
    __ bind(failure);
    __ b(done);
    __ delayed()->daddu(dst, R0, R0);
    __ bind(success);
    __ li(dst, 1);
    __ bind(done);
  } else {
    ShouldNotReachHere();
  }
}

// ll/sc compare-and-swap with a full barrier on each side (Java's CAS is a volatile read and
// write). SCR1 = 1 if stored, else 0. AT is the loop's scratch.
void LIR_Assembler::casw(Register addr, Register newval, Register cmpval) {
  assert_different_registers(addr, newval, cmpval, SCR1, AT);
  Label again, fail, done;
  __ sync();
  __ bind(again);
  __ ll(AT, addr, 0);
  __ bne(AT, cmpval, fail);
  __ delayed()->nop();
  __ move(SCR1, newval);
  __ sc(SCR1, addr, 0);
  __ beq(SCR1, R0, again);
  __ delayed()->nop();
  __ b(done);
  __ delayed()->nop();
  __ bind(fail);
  __ move(SCR1, R0);
  __ bind(done);
  __ sync();
}

void LIR_Assembler::casl(Register addr, Register newval, Register cmpval) {
  assert_different_registers(addr, newval, cmpval, SCR1, AT);
  Label again, fail, done;
  __ sync();
  __ bind(again);
  __ lld(AT, addr, 0);
  __ bne(AT, cmpval, fail);
  __ delayed()->nop();
  __ move(SCR1, newval);
  __ scd(SCR1, addr, 0);
  __ beq(SCR1, R0, again);
  __ delayed()->nop();
  __ b(done);
  __ delayed()->nop();
  __ bind(fail);
  __ move(SCR1, R0);
  __ bind(done);
  __ sync();
}

void LIR_Assembler::emit_compare_and_swap(LIR_OpCompareAndSwap* op) {
  assert(VM_Version::supports_cx8(), "wrong machine");
  Register addr;
  if (op->addr()->is_register()) {
    addr = as_reg(op->addr());
  } else {
    assert(op->addr()->is_address(), "what else?");
    LIR_Address* addr_ptr = op->addr()->as_address_ptr();
    assert(addr_ptr->disp() == 0, "need 0 disp");
    assert(addr_ptr->index() == LIR_OprDesc::illegalOpr(), "need 0 index");
    addr = as_reg(addr_ptr->base());
  }
  Register newval = as_reg(op->new_value());
  Register cmpval = as_reg(op->cmp_value());

  if (op->code() == lir_cas_obj) {
    if (UseCompressedOops) {
      Register t1 = op->tmp1()->as_register();
      assert(op->tmp1()->is_valid(), "must be");
      __ move(t1, cmpval);
      __ encode_heap_oop(t1);
      cmpval = t1;
      __ move(SCR2, newval);
      __ encode_heap_oop(SCR2);
      newval = SCR2;
      // the narrow oops compare as zero-extended words: ll sign-extends
      __ sll(cmpval, cmpval, 0);
      casw(addr, newval, cmpval);
    } else {
      casl(addr, newval, cmpval);
    }
  } else if (op->code() == lir_cas_int) {
    casw(addr, newval, cmpval);
  } else {
    casl(addr, newval, cmpval);
  }
}

void LIR_Assembler::cmove(LIR_Condition condition, LIR_Opr opr1, LIR_Opr opr2,
                          LIR_Opr result, BasicType type) {
  Unimplemented();
}

// result = (left cond right) ? src1 : src2, integer compare, integer/pointer values.
void LIR_Assembler::cmp_cmove(LIR_Condition condition, LIR_Opr left, LIR_Opr right,
                              LIR_Opr src1, LIR_Opr src2, LIR_Opr result, BasicType type) {
  assert(result->is_single_cpu() || result->is_double_cpu(), "expect single register for result");
  assert(left->is_single_cpu() || left->is_double_cpu(), "must be");
  Register regd = as_reg(result);
  Register regl = as_reg(left);
  Register regr = int_operand(right, SCR1);

  // the condition in SCR2
  bool nonzero_holds = int_cond_to_scr2(condition, regl, regr);

  // the values: src2 (or src1 when src2 is regd) in SCR1 when not in a register
  Register reg1 = noreg;
  Register reg2 = noreg;
  if (src2->is_register()) {
    reg2 = as_reg(src2);
  } else {
    LIR_Opr tmp = src2->type() == T_LONG ? FrameMap::scr1_long_opr : FrameMap::scr1_opr;
    if (src2->is_stack()) stack2reg(src2, tmp, result->type()); else const2reg(src2, tmp, lir_patch_none, NULL);
    reg2 = SCR1;
  }
  if (src1->is_register()) {
    reg1 = as_reg(src1);
  } else if (reg2 != regd) {
    if (src1->is_stack()) stack2reg(src1, result, result->type()); else const2reg(src1, result, lir_patch_none, NULL);
    reg1 = regd;
  } else {
    assert(reg2 != SCR1, "src2 is in regd");
    LIR_Opr tmp = src1->type() == T_LONG ? FrameMap::scr1_long_opr : FrameMap::scr1_opr;
    if (src1->is_stack()) stack2reg(src1, tmp, result->type()); else const2reg(src1, tmp, lir_patch_none, NULL);
    reg1 = SCR1;
  }

  // select: movn/movz move when SCR2 is nonzero/zero
  if (reg1 == regd) {
    // keep src1 unless the condition fails
    if (nonzero_holds) __ movz(regd, reg2, SCR2); else __ movn(regd, reg2, SCR2);
  } else if (reg2 == regd) {
    // keep src2 unless the condition holds
    if (nonzero_holds) __ movn(regd, reg1, SCR2); else __ movz(regd, reg1, SCR2);
  } else {
    __ move(regd, reg2);
    if (nonzero_holds) __ movn(regd, reg1, SCR2); else __ movz(regd, reg1, SCR2);
  }
}

void LIR_Assembler::arith_op(LIR_Code code, LIR_Opr left, LIR_Opr right, LIR_Opr dest,
                             CodeEmitInfo* info, bool pop_fpu_stack) {
  assert(info == NULL, "should never be used, idiv/irem and ldiv/lrem not handled by this method");

  if (left->is_single_cpu()) {
    Register lreg = left->as_register();
    Register dreg = as_reg(dest);

    if (right->is_single_cpu()) {
      // cpu register - cpu register
      assert(left->type() == T_INT && right->type() == T_INT && dest->type() == T_INT, "should be");
      Register rreg = right->as_register();
      switch (code) {
        case lir_add: __ addu32(dreg, lreg, rreg); break;
        case lir_sub: __ subu32(dreg, lreg, rreg); break;
        case lir_mul: __ mult(lreg, rreg); __ mflo(dreg); break;
        default:      ShouldNotReachHere();
      }
    } else if (right->is_double_cpu()) {
      Register rreg = right->as_register_lo();
      // single_cpu + double_cpu: can happen with obj+long
      assert(code == lir_add || code == lir_sub, "mismatched arithmetic op");
      switch (code) {
        case lir_add: __ daddu(dreg, lreg, rreg); break;
        case lir_sub: __ dsubu(dreg, lreg, rreg); break;
        default:      ShouldNotReachHere();
      }
    } else if (right->is_constant()) {
      // cpu register - constant
      jlong c;

      switch(right->type()) {
        case T_LONG:
          c = right->as_constant_ptr()->as_jlong();
          break;
        case T_INT:
        case T_ADDRESS:
          c = right->as_constant_ptr()->as_jint();
          break;
        default:
          ShouldNotReachHere();
          c = 0; // unreachable
          break;
      }

      assert(code == lir_add || code == lir_sub, "mismatched arithmetic op");
      if (c == 0 && dreg == lreg) {
        COMMENT("effective nop elided");
        return;
      }
      if (code == lir_sub) {
        c = -c;
      }

      switch(left->type()) {
        case T_INT:
          if (Assembler::is_simm16(c)) {
            __ addiu32(dreg, lreg, c);
          } else {
            __ li(SCR1, c);
            __ addu32(dreg, lreg, SCR1);
          }
          break;
        case T_OBJECT:
        case T_ADDRESS:
          if (Assembler::is_simm16(c)) {
            __ daddiu(dreg, lreg, c);
          } else {
            __ li(SCR1, c);
            __ daddu(dreg, lreg, SCR1);
          }
          break;
        default:
          ShouldNotReachHere();
      }
    } else {
      ShouldNotReachHere();
    }
  } else if (left->is_double_cpu()) {
    Register lreg_lo = left->as_register_lo();

    if (right->is_double_cpu()) {
      // cpu register - cpu register
      Register rreg_lo = right->as_register_lo();
      Register dreg = dest->as_register_lo();
      switch (code) {
        case lir_add: __ daddu(dreg, lreg_lo, rreg_lo); break;
        case lir_sub: __ dsubu(dreg, lreg_lo, rreg_lo); break;
        case lir_mul: __ dmult(lreg_lo, rreg_lo); __ mflo(dreg); break;
        // MIN_VALUE / -1 (no trap); the divisor was checked for zero
        case lir_div: __ java_div(dreg, lreg_lo, rreg_lo, true, false); break;
        case lir_rem: __ java_div(dreg, lreg_lo, rreg_lo, true, true); break;
        default:      ShouldNotReachHere();
      }

    } else if (right->is_constant()) {
      jlong c = right->as_constant_ptr()->as_jlong();
      Register dreg = as_reg(dest);
      switch (code) {
        case lir_add:
        case lir_sub:
          if (c == 0 && dreg == lreg_lo) {
            COMMENT("effective nop elided");
            return;
          }
          if (code == lir_sub) {
            c = -c;
          }
          if (Assembler::is_simm16(c)) {
            __ daddiu(dreg, lreg_lo, c);
          } else {
            __ li(SCR1, c);
            __ daddu(dreg, lreg_lo, SCR1);
          }
          break;
        case lir_div:
          assert(c > 0 && is_power_of_2(c), "divisor must be power-of-2 constant");
          if (c == 1) {
            // move lreg_lo to dreg if divisor is 1
            __ move(dreg, lreg_lo);
          } else {
            unsigned int shift = exact_log2(c);
            // use scr1 as intermediate result register
            __ dsra32(SCR1, lreg_lo, 31);
            dsrl_any(_masm, SCR1, SCR1, 64 - shift);
            __ daddu(SCR1, lreg_lo, SCR1);
            dsra_any(_masm, dreg, SCR1, shift);
          }
          break;
        case lir_rem:
          assert(c > 0 && is_power_of_2(c), "divisor must be power-of-2 constant");
          if (c == 1) {
            // move 0 to dreg if divisor is 1
            __ move(dreg, R0);
          } else {
            // l > 0 ? l & (c-1) : -((-l) & (c-1))
            __ dsubu(SCR1, R0, lreg_lo);
            __ slt(SCR2, SCR1, R0);
            __ andi(dreg, lreg_lo, c - 1);
            __ andi(SCR1, SCR1, c - 1);
            __ dsubu(SCR1, R0, SCR1);
            __ movz(dreg, SCR1, SCR2);
          }
          break;
        default:
          ShouldNotReachHere();
      }
    } else {
      ShouldNotReachHere();
    }
  } else if (left->is_single_fpu()) {
    assert(right->is_single_fpu(), "right hand side of float arithmetics needs to be float register");
    switch (code) {
      case lir_add: __ add_s (dest->as_float_reg(), left->as_float_reg(), right->as_float_reg()); break;
      case lir_sub: __ sub_s (dest->as_float_reg(), left->as_float_reg(), right->as_float_reg()); break;
      case lir_mul_strictfp: // fall through
      case lir_mul: __ mul_s (dest->as_float_reg(), left->as_float_reg(), right->as_float_reg()); break;
      case lir_div_strictfp: // fall through
      case lir_div: __ div_s (dest->as_float_reg(), left->as_float_reg(), right->as_float_reg()); break;
      default:      ShouldNotReachHere();
    }
  } else if (left->is_double_fpu()) {
    if (right->is_double_fpu()) {
      // fpu register - fpu register
      switch (code) {
        case lir_add: __ add_d (dest->as_double_reg(), left->as_double_reg(), right->as_double_reg()); break;
        case lir_sub: __ sub_d (dest->as_double_reg(), left->as_double_reg(), right->as_double_reg()); break;
        case lir_mul_strictfp: // fall through
        case lir_mul: __ mul_d (dest->as_double_reg(), left->as_double_reg(), right->as_double_reg()); break;
        case lir_div_strictfp: // fall through
        case lir_div: __ div_d (dest->as_double_reg(), left->as_double_reg(), right->as_double_reg()); break;
        default:      ShouldNotReachHere();
      }
    } else {
      ShouldNotReachHere();
    }
  } else if (left->is_single_stack() || left->is_address()) {
    assert(left == dest, "left and dest must be equal");
    ShouldNotReachHere();
  } else {
    ShouldNotReachHere();
  }
}

void LIR_Assembler::arith_fpu_implementation(LIR_Code code, int left_index, int right_index,
                                             int dest_index, bool pop_fpu_stack) {
  Unimplemented();
}

void LIR_Assembler::intrinsic_op(LIR_Code code, LIR_Opr value, LIR_Opr unused, LIR_Opr dest, LIR_Op* op) {
  switch(code) {
    case lir_abs : __ abs_d(dest->as_double_reg(), value->as_double_reg()); break;
    case lir_sqrt: __ sqrt_d(dest->as_double_reg(), value->as_double_reg()); break;
    default      : ShouldNotReachHere();
  }
}

// andi/ori/xori zero-extend their 16-bit immediate; other constants go through SCR1.
void LIR_Assembler::logic_op(LIR_Code code, LIR_Opr left, LIR_Opr right, LIR_Opr dst) {
  assert(left->is_single_cpu() || left->is_double_cpu(), "expect single or double register");
  Register Rleft = as_reg(left);
  Register Rdst = as_reg(dst);

  if (right->is_constant()) {
    jlong c = right->is_single_cpu() ? 0 :
              (right->type() == T_LONG ? right->as_jlong() : (jlong)right->as_jint());
    if (Assembler::is_uimm(c, 16)) {
      switch (code) {
        case lir_logic_and: __ andi(Rdst, Rleft, c); break;
        case lir_logic_or:  __ ori (Rdst, Rleft, c); break;
        case lir_logic_xor: __ xori(Rdst, Rleft, c); break;
        default:            ShouldNotReachHere(); break;
      }
      return;
    }
    __ li(SCR1, c);
    switch (code) {
      case lir_logic_and: __ andr(Rdst, Rleft, SCR1); break;
      case lir_logic_or:  __ orr (Rdst, Rleft, SCR1); break;
      case lir_logic_xor: __ xorr(Rdst, Rleft, SCR1); break;
      default:            ShouldNotReachHere(); break;
    }
  } else {
    Register Rright = as_reg(right);
    switch (code) {
      case lir_logic_and: __ andr(Rdst, Rleft, Rright); break;
      case lir_logic_or:  __ orr (Rdst, Rleft, Rright); break;
      case lir_logic_xor: __ xorr(Rdst, Rleft, Rright); break;
      default:            ShouldNotReachHere(); break;
    }
  }
}

void LIR_Assembler::arithmetic_idiv(LIR_Code code, LIR_Opr left, LIR_Opr right,
                                    LIR_Opr illegal, LIR_Opr result, CodeEmitInfo* info) {
  // opcode check
  assert((code == lir_idiv) || (code == lir_irem), "opcode must be idiv or irem");
  bool is_irem = (code == lir_irem);

  // operand check
  assert(left->is_single_cpu(), "left must be register");
  assert(right->is_single_cpu() || right->is_constant(), "right must be register or constant");
  assert(result->is_single_cpu(), "result must be register");
  Register lreg = left->as_register();
  Register dreg = result->as_register();

  // power-of-2 constant check and codegen
  if (right->is_constant()) {
    int c = right->as_constant_ptr()->as_jint();
    assert(c > 0 && is_power_of_2(c), "divisor must be power-of-2 constant");
    if (is_irem) {
      if (c == 1) {
        // move 0 to dreg if divisor is 1
        __ move(dreg, R0);
      } else {
        // l > 0 ? l & (c-1) : -((-l) & (c-1))
        __ subu32(SCR1, R0, lreg);
        __ slt(SCR2, SCR1, R0);
        __ andi(dreg, lreg, c - 1);
        __ andi(SCR1, SCR1, c - 1);
        __ subu32(SCR1, R0, SCR1);
        __ movz(dreg, SCR1, SCR2);
      }
    } else {
      if (c == 1) {
        // move lreg to dreg if divisor is 1
        __ move(dreg, lreg);
      } else {
        unsigned int shift = exact_log2(c);
        // use scr1 as intermediate result register
        __ sra(SCR1, lreg, 31);
        __ srl(SCR1, SCR1, 32 - shift);
        __ addu32(SCR1, lreg, SCR1);
        __ sra(dreg, SCR1, shift);
      }
    }
  } else {
    // MIN_VALUE / -1 (no trap); the divisor was checked for zero
    Register rreg = right->as_register();
    __ java_div(dreg, lreg, rreg, false, is_irem);
  }
}

void LIR_Assembler::comp_op(LIR_Condition condition, LIR_Opr opr1, LIR_Opr opr2, LIR_Op2* op) {
  Unimplemented();
}

// fcmpl/dcmpl (lir_ucmp_fd2i): NaN gives -1; fcmpg/dcmpg (lir_cmp_fd2i): NaN gives 1.
void LIR_Assembler::comp_fl2i(LIR_Code code, LIR_Opr left, LIR_Opr right, LIR_Opr dst, LIR_Op2* op){
  if (code == lir_cmp_fd2i || code == lir_ucmp_fd2i) {
    bool is_unordered_less = (code == lir_ucmp_fd2i);
    Register d = dst->as_register();
    __ daddiu(SCR2, R0, 1);
    __ move(SCR1, R0);
    if (left->is_single_fpu()) {
      FloatRegister l = left->as_float_reg(), r = right->as_float_reg();
      if (is_unordered_less) __ c_ult_s(l, r); else __ c_olt_s(l, r);
      __ movt(SCR1, SCR2);       // less
      __ move(d, R0);
      if (is_unordered_less) __ c_olt_s(r, l); else __ c_ult_s(r, l);
      __ movt(d, SCR2);          // greater
    } else if (left->is_double_fpu()) {
      FloatRegister l = left->as_double_reg(), r = right->as_double_reg();
      if (is_unordered_less) __ c_ult_d(l, r); else __ c_olt_d(l, r);
      __ movt(SCR1, SCR2);       // less
      __ move(d, R0);
      if (is_unordered_less) __ c_olt_d(r, l); else __ c_ult_d(r, l);
      __ movt(d, SCR2);          // greater
    } else {
      ShouldNotReachHere();
    }
    __ dsubu(d, d, SCR1);
  } else if (code == lir_cmp_l2i) {
    __ slt(SCR1, left->as_register_lo(), right->as_register_lo());
    __ slt(dst->as_register(), right->as_register_lo(), left->as_register_lo());
    __ dsubu(dst->as_register(), dst->as_register(), SCR1);
  } else {
    ShouldNotReachHere();
  }
}

void LIR_Assembler::align_call(LIR_Code code) {}

// As C2 (mips_64.ad Java_Static_Call / Java_Dynamic_Call): NativeCall and CompiledIC know
// these forms. The return address is after the delay slot.
void LIR_Assembler::call(LIR_OpJavaCall* op, relocInfo::relocType rtype) {
  address call = __ trampoline_call(AddressLiteral(op->addr(), rtype));
  if (call == NULL) {
    bailout("trampoline stub overflow");
    return;
  }
  add_call_info(code_offset(), op->info());
}

void LIR_Assembler::ic_call(LIR_OpJavaCall* op) {
  __ ic_call(op->addr());
  add_call_info(code_offset(), op->info());
}

/* Currently, vtable-dispatch is only enabled for sparc platforms */
void LIR_Assembler::vtable_call(LIR_OpJavaCall* op) {
  ShouldNotReachHere();
}

// As CompiledStaticCall::emit_to_interp_stub (compiledIC_mips.cpp).
void LIR_Assembler::emit_static_call_stub() {
  address call_pc = __ pc();
  address stub = __ start_a_stub(call_stub_size);
  if (stub == NULL) {
    bailout("static call stub overflow");
    return;
  }

  int start = __ offset();

  __ relocate(static_stub_Relocation::spec(call_pc));

  // Code stream for loading method may be changed.
  __ nop();   // synci is MIPS32r2 (SIGILL on R1x000); patching flushes with ICache

  // Rmethod contains Method*, it should be relocated for GC
  // static stub relocation also tags the Method* in the code-stream.
  __ mov_metadata(Rmethod, NULL);
  // This is recognized as unresolved by relocs/nativeInst/ic code
  __ relocate(relocInfo::runtime_call_type);
  __ patchable_jump((address)-1);
  __ align(16);

  assert(__ offset() - start <= call_stub_size, "stub too big");
  __ end_a_stub();
}

void LIR_Assembler::throw_op(LIR_Opr exceptionPC, LIR_Opr exceptionOop, CodeEmitInfo* info) {
  assert(exceptionOop->as_register() == V0, "must match");
  assert(exceptionPC->as_register() == V1, "must match");

  // exception object is not added to oop map by LinearScan
  // (LinearScan assumes that no oops are in fixed registers)
  info->add_register_oop(exceptionOop);
  Runtime1::StubID unwind_id;

  // get current pc information
  // pc is only needed if the method has an exception handler, the unwind code does not need it.
  if (compilation()->debug_info_recorder()->last_pc_offset() == __ offset()) {
    // As no instructions have been generated yet for this LIR node it's
    // possible that an oop map already exists for the current offset.
    // In that case insert an dummy NOP here to ensure all oop map PCs
    // are unique. See JDK-8237483.
    __ nop();
  }
  // the throwing pc: the address of the instructions that load it (an internal_word,
  // relocated with the code)
  int pc_for_athrow_offset = __ offset();
  address pc_for_athrow = __ pc();
  __ relocate(relocInfo::internal_word_type);
  __ patchable_set48(exceptionPC->as_register(), (long)pc_for_athrow);
  add_call_info(pc_for_athrow_offset, info); // for exception handler

  __ verify_not_null_oop(V0);
  // search an exception handler (V0: exception oop, V1: throwing pc)
  if (compilation()->has_fpu_code()) {
    unwind_id = Runtime1::handle_exception_id;
  } else {
    unwind_id = Runtime1::handle_exception_nofpu_id;
  }
  __ call(Runtime1::entry_for(unwind_id), relocInfo::runtime_call_type);
  __ delayed()->nop();

  // FIXME: enough room for two byte trap   ????
  __ nop();
}

void LIR_Assembler::unwind_op(LIR_Opr exceptionOop) {
  assert(exceptionOop->as_register() == V0, "must match");
  __ b(_unwind_handler_entry);
  __ delayed()->nop();
}

void LIR_Assembler::shift_op(LIR_Code code, LIR_Opr left, LIR_Opr count, LIR_Opr dest, LIR_Opr tmp) {
  Register lreg = as_reg(left);
  Register dreg = as_reg(dest);
  Register creg = count->as_register();

  switch (left->type()) {
    case T_INT:
      switch (code) {
        case lir_shl:  __ sllv(dreg, lreg, creg); break;
        case lir_shr:  __ srav(dreg, lreg, creg); break;
        case lir_ushr: __ srlv(dreg, lreg, creg); break;
        default:       ShouldNotReachHere(); break;
      }
      break;
    case T_LONG:
    case T_ADDRESS:
    case T_OBJECT:
      switch (code) {
        case lir_shl:  __ dsllv(dreg, lreg, creg); break;
        case lir_shr:  __ dsrav(dreg, lreg, creg); break;
        case lir_ushr: __ dsrlv(dreg, lreg, creg); break;
        default:       ShouldNotReachHere(); break;
      }
      break;
    default:
      ShouldNotReachHere();
      break;
  }
}

void LIR_Assembler::shift_op(LIR_Code code, LIR_Opr left, jint count, LIR_Opr dest) {
  Register dreg = as_reg(dest);
  Register lreg = as_reg(left);

  switch (left->type()) {
    case T_INT:
      count &= 0x1f;
      switch (code) {
        case lir_shl:  __ sll(dreg, lreg, count); break;
        case lir_shr:  __ sra(dreg, lreg, count); break;
        case lir_ushr: __ srl(dreg, lreg, count); break;
        default:       ShouldNotReachHere(); break;
      }
      break;
    case T_LONG:
    case T_ADDRESS:
    case T_OBJECT:
      count &= 0x3f;
      switch (code) {
        case lir_shl:  dsll_any(_masm, dreg, lreg, count); break;
        case lir_shr:  dsra_any(_masm, dreg, lreg, count); break;
        case lir_ushr: dsrl_any(_masm, dreg, lreg, count); break;
        default:       ShouldNotReachHere(); break;
      }
      break;
    default:
      ShouldNotReachHere();
      break;
  }
}

void LIR_Assembler::store_parameter(Register r, int offset_from_sp_in_words) {
  assert(offset_from_sp_in_words >= 0, "invalid offset from sp");
  int offset_from_sp_in_bytes = offset_from_sp_in_words * BytesPerWord;
  assert(offset_from_sp_in_bytes < frame_map()->reserved_argument_area_size(), "invalid offset");
  __ sd(r, SP, offset_from_sp_in_bytes);
}

// A jint as a sign-extended doubleword (Runtime1 loads it with ld).
void LIR_Assembler::store_parameter(jint c,     int offset_from_sp_in_words) {
  assert(offset_from_sp_in_words >= 0, "invalid offset from sp");
  int offset_from_sp_in_bytes = offset_from_sp_in_words * BytesPerWord;
  assert(offset_from_sp_in_bytes < frame_map()->reserved_argument_area_size(), "invalid offset");
  __ li(SCR2, c);
  __ sd(SCR2, SP, offset_from_sp_in_bytes);
}

void LIR_Assembler::store_parameter(jobject o,  int offset_from_sp_in_words) {
  ShouldNotReachHere();
}

// This code replaces a call to arraycopy; no exception may
// be thrown in this code, they must be thrown in the System.arraycopy
// activation frame; we could save some checks if this would not be the case
//
// MIPS has no generic or checkcast arraycopy stubs: those cases take the slow path (a call
// to System.arraycopy). The copy stubs take (A0 from, A1 to, A2 count).
void LIR_Assembler::emit_arraycopy(LIR_OpArrayCopy* op) {
  ciArrayKlass* default_type = op->expected_type();
  Register src = op->src()->as_register();
  Register dst = op->dst()->as_register();
  Register src_pos = op->src_pos()->as_register();
  Register dst_pos = op->dst_pos()->as_register();
  Register length  = op->length()->as_register();
  Register tmp = op->tmp()->as_register();

  CodeStub* stub = op->stub();
  int flags = op->flags();
  BasicType basic_type = default_type != NULL ? default_type->element_type()->basic_type() : T_ILLEGAL;
  if (basic_type == T_ARRAY) basic_type = T_OBJECT;

  // if we don't know anything, just go through the generic arraycopy
  if (default_type == NULL) {
    __ b(*stub->entry());
    __ delayed()->nop();
    __ bind(*stub->continuation());
    return;
  }

  assert(default_type != NULL && default_type->is_array_klass() && default_type->is_loaded(),
         "must be true at this point");

  int elem_size = type2aelembytes(basic_type);
  int scale = exact_log2(elem_size);

  int length_offset = arrayOopDesc::length_offset_in_bytes();
  int klass_offset = oopDesc::klass_offset_in_bytes();

  // test for NULL
  if (flags & LIR_OpArrayCopy::src_null_check) {
    __ beq(src, R0, *stub->entry());
    __ delayed()->nop();
  }
  if (flags & LIR_OpArrayCopy::dst_null_check) {
    __ beq(dst, R0, *stub->entry());
    __ delayed()->nop();
  }

  // If the compiler was not able to prove that exact type of the source or the destination
  // of the arraycopy is an array type, check at runtime if the source or the destination is
  // an instance type.
  if (flags & LIR_OpArrayCopy::type_check) {
    if (!(flags & LIR_OpArrayCopy::LIR_OpArrayCopy::dst_objarray)) {
      __ load_klass(tmp, dst);
      __ lw(SCR1, tmp, in_bytes(Klass::layout_helper_offset()));
      __ li(SCR2, Klass::_lh_neutral_value);
      __ slt(SCR1, SCR1, SCR2);
      __ beq(SCR1, R0, *stub->entry());   // lh >= neutral: not an array
      __ delayed()->nop();
    }

    if (!(flags & LIR_OpArrayCopy::LIR_OpArrayCopy::src_objarray)) {
      __ load_klass(tmp, src);
      __ lw(SCR1, tmp, in_bytes(Klass::layout_helper_offset()));
      __ li(SCR2, Klass::_lh_neutral_value);
      __ slt(SCR1, SCR1, SCR2);
      __ beq(SCR1, R0, *stub->entry());
      __ delayed()->nop();
    }
  }

  // check if negative
  if (flags & LIR_OpArrayCopy::src_pos_positive_check) {
    __ bltz(src_pos, *stub->entry());
    __ delayed()->nop();
  }
  if (flags & LIR_OpArrayCopy::dst_pos_positive_check) {
    __ bltz(dst_pos, *stub->entry());
    __ delayed()->nop();
  }

  if (flags & LIR_OpArrayCopy::length_positive_check) {
    __ bltz(length, *stub->entry());
    __ delayed()->nop();
  }

  // pos + length > array length (unsigned: a wrapped sum is large)
  if (flags & LIR_OpArrayCopy::src_range_check) {
    __ addu32(tmp, src_pos, length);
    __ lwu(SCR1, src, length_offset);
    __ dsll32(tmp, tmp, 0);
    __ dsrl32(tmp, tmp, 0);
    __ sltu(SCR1, SCR1, tmp);
    __ bne(SCR1, R0, *stub->entry());
    __ delayed()->nop();
  }
  if (flags & LIR_OpArrayCopy::dst_range_check) {
    __ addu32(tmp, dst_pos, length);
    __ lwu(SCR1, dst, length_offset);
    __ dsll32(tmp, tmp, 0);
    __ dsrl32(tmp, tmp, 0);
    __ sltu(SCR1, SCR1, tmp);
    __ bne(SCR1, R0, *stub->entry());
    __ delayed()->nop();
  }

  if (flags & LIR_OpArrayCopy::type_check) {
    // We don't know the array types are compatible
    if (basic_type != T_OBJECT) {
      // Simple test for basic type arrays
      if (UseCompressedClassPointers) {
        __ lwu(tmp, src, klass_offset);
        __ lwu(SCR1, dst, klass_offset);
      } else {
        __ ld(tmp, src, klass_offset);
        __ ld(SCR1, dst, klass_offset);
      }
      __ bne(tmp, SCR1, *stub->entry());
      __ delayed()->nop();
    } else {
      // For object arrays, if src is a sub class of dst then we can
      // safely do the copy.
      Label cont, slow;

      __ daddiu(SP, SP, -2 * wordSize);
      __ sd(dst, SP, 0 * wordSize);
      __ sd(src, SP, 1 * wordSize);

      __ load_klass(src, src);
      __ load_klass(dst, dst);

      __ check_klass_subtype_fast_path(src, dst, tmp, &cont, &slow, NULL);

      call_slow_subtype_check(_masm, src, dst, dst);

      __ bne(dst, R0, cont);
      __ delayed()->nop();

      __ bind(slow);
      __ ld(dst, SP, 0 * wordSize);
      __ ld(src, SP, 1 * wordSize);
      __ daddiu(SP, SP, 2 * wordSize);

      // no checkcast_arraycopy stub: the slow path does the per-element check
      __ b(*stub->entry());
      __ delayed()->nop();

      __ bind(cont);
      __ ld(dst, SP, 0 * wordSize);
      __ ld(src, SP, 1 * wordSize);
      __ daddiu(SP, SP, 2 * wordSize);
    }
  }

#ifdef ASSERT
  if (basic_type != T_OBJECT || !(flags & LIR_OpArrayCopy::type_check)) {
    // Sanity check the known type with the incoming class.  For the
    // primitive case the types must match exactly with src.klass and
    // dst.klass each exactly matching the default type.  For the
    // object array case, if no type check is needed then either the
    // dst type is exactly the expected type and the src type is a
    // subtype which we can't check or src is the same array as dst
    // but not necessarily exactly of type default_type.
    Label known_ok, halt;
    __ mov_metadata(tmp, default_type->constant_encoding());
    if (UseCompressedClassPointers) {
      __ encode_klass_not_null(tmp);
    }

    if (basic_type != T_OBJECT) {
      if (UseCompressedClassPointers) {
        __ lwu(SCR1, dst, klass_offset);
      } else {
        __ ld(SCR1, dst, klass_offset);
      }
      __ bne(tmp, SCR1, halt);
      __ delayed()->nop();
      if (UseCompressedClassPointers) {
        __ lwu(SCR1, src, klass_offset);
      } else {
        __ ld(SCR1, src, klass_offset);
      }
      __ beq(tmp, SCR1, known_ok);
      __ delayed()->nop();
    } else {
      if (UseCompressedClassPointers) {
        __ lwu(SCR1, dst, klass_offset);
      } else {
        __ ld(SCR1, dst, klass_offset);
      }
      __ beq(tmp, SCR1, known_ok);
      __ delayed()->nop();
      __ beq(src, dst, known_ok);
      __ delayed()->nop();
    }
    __ bind(halt);
    __ stop("incorrect type information in arraycopy");
    __ bind(known_ok);
  }
#endif

#ifndef PRODUCT
  if (PrintC1Statistics) {
    __ li(SCR2, Runtime1::arraycopy_count_address(basic_type));
    __ lw(SCR1, SCR2, 0);
    __ addiu32(SCR1, SCR1, 1);
    __ sw(SCR1, SCR2, 0);
  }
#endif

  // The Java calling convention puts src in T0, src_pos in A0, dst in A1, dst_pos in A2 and
  // length in A3 (LIRGenerator::do_ArrayCopy): each C argument is formed from registers not
  // yet overwritten.
  assert(src == T0 && src_pos == A0 && dst == A1 && dst_pos == A2 && length == A3, "arraycopy registers");
  // Loongson's copy stubs require count > 0 (C2 takes its zero_path first): the int/oop ones
  // copy an element before testing the count when from and to are 4 mod 8.
  __ beq(length, R0, *stub->continuation());
  __ delayed()->nop();
  int base_offset = arrayOopDesc::base_offset_in_bytes(basic_type);
  __ dsll(A0, src_pos, scale);
  __ daddu(A0, A0, src);
  __ daddiu(A0, A0, base_offset);
  __ dsll(SCR1, dst_pos, scale);   // dst is A1
  __ daddu(A1, dst, SCR1);
  __ daddiu(A1, A1, base_offset);
  __ dsll32(A2, length, 0);
  __ dsrl32(A2, A2, 0);

  bool disjoint = (flags & LIR_OpArrayCopy::overlapping) == 0;
  bool aligned = (flags & LIR_OpArrayCopy::unaligned) == 0;
  const char *name;
  address entry = StubRoutines::select_arraycopy_function(basic_type, aligned, disjoint, name, false);

  __ call(entry, relocInfo::runtime_call_type);
  __ delayed()->nop();

  __ bind(*stub->continuation());
}

void LIR_Assembler::emit_lock(LIR_OpLock* op) {
  Register obj = op->obj_opr()->as_register(); // may not be an oop
  Register hdr = op->hdr_opr()->as_register();
  Register lock = op->lock_opr()->as_register();
  if (!UseFastLocking) {
    __ b(*op->stub()->entry());
    __ delayed()->nop();
  } else if (op->code() == lir_lock) {
    Register scratch = noreg;
    if (UseBiasedLocking) {
      scratch = op->scratch_opr()->as_register();
    }
    assert(BasicLock::displaced_header_offset_in_bytes() == 0,
           "lock_reg must point to the displaced header");
    if (op->info() != NULL && explicit_null_checks()) {
      explicit_null_check(obj, op->info());
    }
    // add debug info for NullPointerException only if one is possible
    int null_check_offset = __ lock_object(hdr, obj, lock, scratch, *op->stub()->entry());
    if (op->info() != NULL && !explicit_null_checks()) {
      add_debug_info_for_null_check(null_check_offset, op->info());
    }
    // done
  } else if (op->code() == lir_unlock) {
    assert(BasicLock::displaced_header_offset_in_bytes() == 0,
           "lock_reg must point to the displaced header");
    __ unlock_object(hdr, obj, lock, *op->stub()->entry());
  } else {
    Unimplemented();
  }
  __ bind(*op->stub()->continuation());
}

static void increment_mdo_counter(MacroAssembler* masm, Address a, int inc) {
  masm->ld(SCR1, a.base(), a.disp());
  masm->daddiu(SCR1, SCR1, inc);
  masm->sd(SCR1, a.base(), a.disp());
}

void LIR_Assembler::emit_profile_call(LIR_OpProfileCall* op) {
  ciMethod* method = op->profiled_method();
  ciMethod* callee = op->profiled_callee();
  int bci = op->profiled_bci();

  // Update counter for all call types
  ciMethodData* md = method->method_data_or_null();
  assert(md != NULL, "Sanity");
  ciProfileData* data = md->bci_to_data(bci);
  assert(data != NULL && data->is_CounterData(), "need CounterData for calls");
  assert(op->mdo()->is_single_cpu(),  "mdo must be allocated");
  Register mdo  = op->mdo()->as_register();
  __ mov_metadata(mdo, md->constant_encoding());
  Bytecodes::Code bc = method->java_code_at_bci(bci);
  const bool callee_is_static = callee->is_loaded() && callee->is_static();
  // Perform additional virtual call profiling for invokevirtual and
  // invokeinterface bytecodes
  if ((bc == Bytecodes::_invokevirtual || bc == Bytecodes::_invokeinterface) &&
      !callee_is_static &&  // required for optimized MH invokes
      C1ProfileVirtualCalls) {
    assert(op->recv()->is_single_cpu(), "recv must be allocated");
    Register recv = op->recv()->as_register();
    assert_different_registers(mdo, recv);
    assert(data->is_VirtualCallData(), "need VirtualCallData for virtual calls");
    ciKlass* known_klass = op->known_holder();
    if (C1OptimizeVirtualCallProfiling && known_klass != NULL) {
      // We know the type that will be seen at this call site; we can
      // statically update the MethodData* rather than needing to do
      // dynamic tests on the receiver type

      // NOTE: we should probably put a lock around this search to
      // avoid collisions by concurrent compilations
      ciVirtualCallData* vc_data = (ciVirtualCallData*) data;
      uint i;
      for (i = 0; i < VirtualCallData::row_limit(); i++) {
        ciKlass* receiver = vc_data->receiver(i);
        if (known_klass->equals(receiver)) {
          Address data_addr = mdo_address(_masm, mdo, md->byte_offset_of_slot(data, VirtualCallData::receiver_count_offset(i)));
          increment_mdo_counter(_masm, data_addr, DataLayout::counter_increment);
          return;
        }
      }

      // Receiver type not found in profile data; select an empty slot

      // Note that this is less efficient than it should be because it
      // always does a write to the receiver part of the
      // VirtualCallData rather than just the first time
      for (i = 0; i < VirtualCallData::row_limit(); i++) {
        ciKlass* receiver = vc_data->receiver(i);
        if (receiver == NULL) {
          __ mov_metadata(recv, known_klass->constant_encoding());
          Address recv_addr = mdo_address(_masm, mdo, md->byte_offset_of_slot(data, VirtualCallData::receiver_offset(i)));
          __ sd(recv, recv_addr.base(), recv_addr.disp());
          Address data_addr = mdo_address(_masm, mdo, md->byte_offset_of_slot(data, VirtualCallData::receiver_count_offset(i)));
          increment_mdo_counter(_masm, data_addr, DataLayout::counter_increment);
          return;
        }
      }
    } else {
      __ load_klass(recv, recv);
      Label update_done;
      type_profile_helper(mdo, md, data, recv, &update_done);
      // Receiver did not match any saved receiver and there is no empty row for it.
      // Increment total counter to indicate polymorphic case.
      Address counter_addr = mdo_address(_masm, mdo, md->byte_offset_of_slot(data, CounterData::count_offset()));
      increment_mdo_counter(_masm, counter_addr, DataLayout::counter_increment);

      __ bind(update_done);
    }
  } else {
    // Static call
    Address counter_addr = mdo_address(_masm, mdo, md->byte_offset_of_slot(data, CounterData::count_offset()));
    increment_mdo_counter(_masm, counter_addr, DataLayout::counter_increment);
  }
}

void LIR_Assembler::emit_delay(LIR_OpDelay*) {
  Unimplemented();
}

void LIR_Assembler::monitor_address(int monitor_no, LIR_Opr dst) {
  Address a = frame_map()->address_for_monitor_lock(monitor_no);
  __ daddiu(dst->as_register(), a.base(), a.disp());
}

void LIR_Assembler::emit_updatecrc32(LIR_OpUpdateCRC32* op) {
  ShouldNotReachHere();  // UseCRC32Intrinsics is off on MIPS
}

void LIR_Assembler::emit_profile_type(LIR_OpProfileType* op) {
  COMMENT("emit_profile_type {");
  Register obj = op->obj()->as_register();
  Register tmp = op->tmp()->as_pointer_register();
  LIR_Address* mdp = op->mdp()->as_address_ptr();
  if (mdp->index()->is_valid() || !Assembler::is_simm16(mdp->disp())) {
    bailout("MIPS: MDO offset too large");
    return;
  }
  Address mdo_addr = as_Address(mdp, SCR1);
  ciKlass* exact_klass = op->exact_klass();
  intptr_t current_klass = op->current_klass();
  bool not_null = op->not_null();
  bool no_conflict = op->no_conflict();

  Label update, next, none;

  bool do_null = !not_null;
  bool exact_klass_set = exact_klass != NULL && ciTypeEntries::valid_ciklass(current_klass) == exact_klass;
  bool do_update = !TypeEntries::is_type_unknown(current_klass) && !exact_klass_set;

  assert(do_null || do_update, "why are we here?");
  assert(!TypeEntries::was_null_seen(current_klass) || do_update, "why are we here?");
  assert(mdo_addr.base() != SCR1 && mdo_addr.base() != SCR2, "wrong register");
  Register mb = mdo_addr.base();
  int md = mdo_addr.disp();

  __ verify_oop(obj);

  if (tmp != obj) {
    __ move(tmp, obj);
  }
  if (do_null) {
    __ bne(tmp, R0, update);
    __ delayed()->nop();
    if (!TypeEntries::was_null_seen(current_klass)) {
      __ ld(SCR2, mb, md);
      __ ori(SCR2, SCR2, TypeEntries::null_seen);
      __ sd(SCR2, mb, md);
    }
    if (do_update) {
#ifndef ASSERT
      __ b(next);
      __ delayed()->nop();
    }
#else
      __ b(next);
      __ delayed()->nop();
    }
  } else {
    __ bne(tmp, R0, update);
    __ delayed()->nop();
    __ stop("unexpected null obj");
#endif
  }

  __ bind(update);

  if (do_update) {
#ifdef ASSERT
    if (exact_klass != NULL) {
      Label ok;
      __ load_klass(tmp, tmp);
      __ mov_metadata(SCR1, exact_klass->constant_encoding());
      __ beq(tmp, SCR1, ok);
      __ delayed()->nop();
      __ stop("exact klass and actual klass differ");
      __ bind(ok);
    }
#endif
    if (!no_conflict) {
      if (exact_klass == NULL || TypeEntries::is_type_none(current_klass)) {
        if (exact_klass != NULL) {
          __ mov_metadata(tmp, exact_klass->constant_encoding());
        } else {
          __ load_klass(tmp, tmp);
        }

        __ ld(SCR2, mb, md);
        __ xorr(tmp, tmp, SCR2);
        assert(TypeEntries::type_klass_mask == -4, "must be");
        __ dsrl(SCR1, tmp, 2);
        // klass seen before, nothing to do. The unknown bit may have been
        // set already but no need to check.
        __ beq(SCR1, R0, next);
        __ delayed()->nop();

        __ andi(SCR1, tmp, TypeEntries::type_unknown);
        __ bne(SCR1, R0, next); // already unknown. Nothing to do anymore.
        __ delayed()->nop();

        if (TypeEntries::is_type_none(current_klass)) {
          __ beq(SCR2, R0, none);
          __ delayed()->nop();
          __ li(SCR1, (u1)TypeEntries::null_seen);
          __ beq(SCR2, SCR1, none);
          __ delayed()->nop();
          // There is a chance that the checks above (re-reading profiling
          // data from memory) fail if another thread has just set the
          // profiling to this obj's klass
          membar_acquire();
          __ ld(SCR2, mb, md);
          __ xorr(tmp, tmp, SCR2);
          assert(TypeEntries::type_klass_mask == -4, "must be");
          __ dsrl(SCR1, tmp, 2);
          __ beq(SCR1, R0, next);
          __ delayed()->nop();
        }
      } else {
        assert(ciTypeEntries::valid_ciklass(current_klass) != NULL &&
               ciTypeEntries::valid_ciklass(current_klass) != exact_klass, "conflict only");

        __ ld(tmp, mb, md);
        __ andi(SCR2, tmp, TypeEntries::type_unknown);
        __ bne(SCR2, R0, next); // already unknown. Nothing to do anymore.
        __ delayed()->nop();
      }

      // different than before. Cannot keep accurate profile.
      __ ld(SCR2, mb, md);
      __ ori(SCR2, SCR2, TypeEntries::type_unknown);
      __ sd(SCR2, mb, md);

      if (TypeEntries::is_type_none(current_klass)) {
        __ b(next);
        __ delayed()->nop();

        __ bind(none);
        // first time here. Set profile type.
        __ sd(tmp, mb, md);
      }
    } else {
      // There's a single possible klass at this profile point
      assert(exact_klass != NULL, "should be");
      if (TypeEntries::is_type_none(current_klass)) {
        __ mov_metadata(tmp, exact_klass->constant_encoding());
        __ ld(SCR2, mb, md);
        __ xorr(tmp, tmp, SCR2);
        assert(TypeEntries::type_klass_mask == -4, "must be");
        __ dsrl(SCR1, tmp, 2);
        __ beq(SCR1, R0, next);
        __ delayed()->nop();
#ifdef ASSERT
        {
          Label ok;
          __ ld(SCR1, mb, md);
          __ beq(SCR1, R0, ok);
          __ delayed()->nop();
          __ li(SCR2, (u1)TypeEntries::null_seen);
          __ beq(SCR1, SCR2, ok);
          __ delayed()->nop();
          // may have been set by another thread
          membar_acquire();
          __ mov_metadata(SCR1, exact_klass->constant_encoding());
          __ ld(SCR2, mb, md);
          __ xorr(SCR2, SCR1, SCR2);
          assert(TypeEntries::type_mask == -2, "must be");
          __ dsrl(SCR2, SCR2, 1);
          __ beq(SCR2, R0, ok);
          __ delayed()->nop();

          __ stop("unexpected profiling mismatch");
          __ bind(ok);
        }
#endif
        // first time here. Set profile type.
        __ sd(tmp, mb, md);
      } else {
        assert(ciTypeEntries::valid_ciklass(current_klass) != NULL &&
               ciTypeEntries::valid_ciklass(current_klass) != exact_klass, "inconsistent");

        __ ld(tmp, mb, md);
        __ andi(SCR1, tmp, TypeEntries::type_unknown);
        __ bne(SCR1, R0, next); // already unknown. Nothing to do anymore.
        __ delayed()->nop();

        __ ori(tmp, tmp, TypeEntries::type_unknown);
        __ sd(tmp, mb, md);
      }
    }

    __ bind(next);
  }
  COMMENT("} emit_profile_type");
}

void LIR_Assembler::align_backward_branch_target() {}

void LIR_Assembler::negate(LIR_Opr left, LIR_Opr dest) {
  if (left->is_single_cpu()) {
    assert(dest->is_single_cpu(), "expect single result reg");
    __ subu32(dest->as_register(), R0, left->as_register());
  } else if (left->is_double_cpu()) {
    assert(dest->is_double_cpu(), "expect double result reg");
    __ dsubu(dest->as_register_lo(), R0, left->as_register_lo());
  } else if (left->is_single_fpu()) {
    assert(dest->is_single_fpu(), "expect single float result reg");
    __ neg_s(dest->as_float_reg(), left->as_float_reg());
  } else {
    assert(left->is_double_fpu(), "expect double float operand reg");
    assert(dest->is_double_fpu(), "expect double float result reg");
    __ neg_d(dest->as_double_reg(), left->as_double_reg());
  }
}

void LIR_Assembler::leal(LIR_Opr addr, LIR_Opr dest) {
  Address a = as_Address(addr->as_address_ptr(), SCR1);
  __ daddiu(dest->as_register_lo(), a.base(), a.disp());
}

// A C function (frem, drem, the libm intrinsics, ...) or a Runtime1 stub: call() goes through
// T9, which PIC C code needs.
void LIR_Assembler::rt_call(LIR_Opr result, address dest, const LIR_OprList* args,
                            LIR_Opr tmp, CodeEmitInfo* info) {
  assert(!tmp->is_valid(), "don't need temporary");
  __ call(dest, relocInfo::runtime_call_type);
  __ delayed()->nop();
  if (info != NULL) {
    add_call_info_here(info);
  }
}

void LIR_Assembler::volatile_move_op(LIR_Opr src, LIR_Opr dest, BasicType type,
                                     CodeEmitInfo* info) {
  if (dest->is_address() || src->is_address()) {
    move_op(src, dest, type, lir_patch_none, info,
            /*pop_fpu_stack*/false, /*unaligned*/false, /*wide*/false);
  } else {
    ShouldNotReachHere();
  }
}

#ifdef ASSERT
// emit run-time assertion
void LIR_Assembler::emit_assert(LIR_OpAssert* op) {
  assert(op->code() == lir_assert, "must be");
  Label ok;

  if (op->in_opr1()->is_valid()) {
    assert(op->in_opr2()->is_valid(), "both operands must be valid");
    assert(op->in_opr1()->is_cpu_register() || op->in_opr2()->is_cpu_register(), "must be");
    Register reg1 = as_reg(op->in_opr1());
    Register reg2 = as_reg(op->in_opr2());
    switch (op->condition()) {
      case lir_cond_equal:    __ beq(reg1, reg2, ok); break;
      case lir_cond_notEqual: __ bne(reg1, reg2, ok); break;
      default: {
        bool nonzero_holds = int_cond_to_scr2(op->condition(), reg1, reg2);
        if (nonzero_holds) __ bne(SCR2, R0, ok); else __ beq(SCR2, R0, ok);
      }
    }
    __ delayed()->nop();
  } else {
    assert(op->in_opr2()->is_illegal(), "both operands must be illegal");
    assert(op->condition() == lir_cond_always, "no other conditions allowed");
  }
  if (op->halt()) {
    const char* str = __ code_string(op->msg());
    __ stop(str);
  } else {
    breakpoint();
  }
  __ bind(ok);
}
#endif

// MIPS IV has one barrier, sync.
void LIR_Assembler::membar() {
  COMMENT("membar");
  __ sync();
}

void LIR_Assembler::membar_acquire() {
  __ sync();
}

void LIR_Assembler::membar_release() {
  __ sync();
}

void LIR_Assembler::membar_loadload() {
  __ sync();
}

void LIR_Assembler::membar_storestore() {
  __ sync();
}

void LIR_Assembler::membar_loadstore() {
  __ sync();
}

void LIR_Assembler::membar_storeload() {
  __ sync();
}

void LIR_Assembler::get_thread(LIR_Opr result_reg) {
  __ move(result_reg->as_register(), TREG);
}

void LIR_Assembler::peephole(LIR_List *lir) {
}

// getAndAdd / getAndSet with ll/sc (only if VM_Version claims the atomics; it does not yet).
void LIR_Assembler::atomic_op(LIR_Code code, LIR_Opr src, LIR_Opr data,
                              LIR_Opr dest, LIR_Opr tmp_op) {
  Address a = as_Address(src->as_address_ptr(), SCR1);
  BasicType type = src->type();
  Register dst = as_reg(dest);
  Register tmp = as_reg(tmp_op);
  bool is_oop = (type == T_OBJECT || type == T_ARRAY);
  bool is_word = (type == T_INT) || (is_oop && UseCompressedOops);
  assert_different_registers(dst, tmp, SCR1, SCR2, AT);

  __ daddiu(tmp, a.base(), a.disp());

  Register val;
  if (code == lir_xadd) {
    if (data->is_constant()) {
      __ li(SCR2, as_long(data));
      val = SCR2;
    } else {
      val = as_reg(data);
    }
  } else {
    assert(code == lir_xchg, "xadd or xchg");
    val = as_reg(data);
    if (is_oop && UseCompressedOops) {
      __ move(SCR2, val);
      __ encode_heap_oop(SCR2);
      val = SCR2;
    }
  }
  assert_different_registers(dst, val, tmp);

  Label again;
  __ sync();
  __ bind(again);
  if (is_word) __ ll(dst, tmp, 0); else __ lld(dst, tmp, 0);
  if (code == lir_xadd) {
    if (is_word) __ addu32(SCR1, dst, val); else __ daddu(SCR1, dst, val);
  } else {
    __ move(SCR1, val);
  }
  if (is_word) __ sc(SCR1, tmp, 0); else __ scd(SCR1, tmp, 0);
  __ beq(SCR1, R0, again);
  __ delayed()->nop();
  __ sync();

  if (is_oop && UseCompressedOops) {
    __ dsll32(dst, dst, 0);
    __ dsrl32(dst, dst, 0);
    __ decode_heap_oop(dst);
  }
}

#undef __
