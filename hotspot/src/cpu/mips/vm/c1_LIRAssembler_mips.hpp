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

#ifndef CPU_MIPS_VM_C1_LIRASSEMBLER_MIPS_HPP
#define CPU_MIPS_VM_C1_LIRASSEMBLER_MIPS_HPP

// ArrayCopyStub needs access to bailout
friend class ArrayCopyStub;

 private:
  int array_element_size(BasicType type) const;

  void arith_fpu_implementation(LIR_Code code, int left_index, int right_index,
                                int dest_index, bool pop_fpu_stack);

  bool is_literal_address(LIR_Address* addr);

  // MIPS has only base + simm16 addressing: an index or a large displacement is added into
  // tmp (SCR1 unless the caller needs it), which is then the base of the returned Address.
  Address as_Address(LIR_Address* addr, Register tmp);

  // Ensure we have a valid Address (base+offset) to a stack-slot.
  Address stack_slot_address(int index, uint shift, int adjust = 0);

  // Record the type of the receiver in ReceiverTypeData
  void type_profile_helper(Register mdo, ciMethodData *md, ciProfileData *data,
                           Register recv, Label* update_done);
  void add_debug_info_for_branch(address adr, CodeEmitInfo* info);

  // *addr == cmpval ? *addr = newval, SCR1 = 1 : SCR1 = 0 (sync before and after).
  // Preserves addr, newval and cmpval.
  void casw(Register addr, Register newval, Register cmpval);
  void casl(Register addr, Register newval, Register cmpval);

  void deoptimize_trap(CodeEmitInfo *info);

  // Sets SCR2 to a truth value for "left cond right" (integer compare); returns true if a
  // nonzero SCR2 means the condition holds, false if zero means it holds. May use SCR1.
  bool int_cond_to_scr2(LIR_Condition condition, Register left, Register right);
  Register int_operand(LIR_Opr opr, Register tmp);

  // C1's null checks on field and array accesses are implicit (the access faults in page 0)
  // while ImplicitNullChecks is on. On IRIX rld maps page 0 for OpenGL, loads and stores through
  // null then don't fault, and os_irix.cpp turns the flag off (and deoptimizes the code so
  // far); from then on C1 tests the base and branches to the NPE stub. (As the JDK 25 port.)
  static bool explicit_null_checks() { return !ImplicitNullChecks; }
 public:
  void explicit_null_check(Register obj, CodeEmitInfo* info);
 private:
  // A memory access's null check: explicit as above, else the debug info for the fault at the
  // next instruction.
  void null_check_for_access(LIR_Address* addr, CodeEmitInfo* info);

public:
  void store_parameter(Register r, int offset_from_sp_in_words);
  void store_parameter(jint c,     int offset_from_sp_in_words);
  void store_parameter(jobject c,  int offset_from_sp_in_words);

  enum {
    // call stub: CompiledStaticCall::to_interp_stub_size() (and alignment)
    call_stub_size = 24 * NativeInstruction::nop_instruction_size,
    exception_handler_size = DEBUG_ONLY(1*K) NOT_DEBUG(175),
    deopt_handler_size = 8 * NativeInstruction::nop_instruction_size
  };

#endif // CPU_MIPS_VM_C1_LIRASSEMBLER_MIPS_HPP
