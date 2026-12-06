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

#ifndef CPU_MIPS_VM_C1_DEFS_MIPS_HPP
#define CPU_MIPS_VM_C1_DEFS_MIPS_HPP

// C1 for MIPS64 (IRIX N64, big-endian), from cpu/loongarch's C1.

// native word offsets from memory address
// (a long or double takes one 64-bit word: both "halves" are the same word)
enum {
  pd_lo_word_offset_in_bytes = 0,
  pd_hi_word_offset_in_bytes = BytesPerWord
};

// explicit rounding operations are required to implement the strictFP mode
enum {
  pd_strict_fp_requires_explicit_rounding = false
};

// Registers (c1_FrameMap_mips_64.cpp, FrameMap::initialize). C1 numbers its registers
// itself: 0-19 are allocatable, all caller-saved (compiled Java code saves nothing for
// its callers, as C2's SOC registers in mips_64.ad): A0-A7, T0-T3, V0, V1, S0-S4, S7.
// The rest are fixed: S5 (heap base), S6 (TREG, the thread), FP, RA, SP, GP, R0, AT
// (the MacroAssembler's scratch), K0, K1, T8 and T9 (C1's SCR1 and SCR2).
enum {
  pd_nof_cpu_regs_frame_map = RegisterImpl::number_of_registers,      // number of registers used during code emission
  pd_nof_fpu_regs_frame_map = FloatRegisterImpl::number_of_registers, // number of registers used during code emission

  pd_nof_caller_save_cpu_regs_frame_map = 20, // number of registers killed by calls
  pd_nof_caller_save_fpu_regs_frame_map = 32, // number of registers killed by calls

  // no callee-saved registers (an empty range)
  pd_first_callee_saved_reg = pd_nof_caller_save_cpu_regs_frame_map,
  pd_last_callee_saved_reg  = pd_nof_caller_save_cpu_regs_frame_map - 1,

  pd_last_allocatable_cpu_reg = pd_nof_caller_save_cpu_regs_frame_map - 1,

  pd_nof_cpu_regs_reg_alloc = pd_nof_caller_save_cpu_regs_frame_map, // number of registers that are visible to register allocator
  pd_nof_fpu_regs_reg_alloc = 31, // F0-F30: F31 is C1's FP scratch (FSCR)

  pd_nof_cpu_regs_linearscan = 32, // number of registers visible to linear scan
  pd_nof_fpu_regs_linearscan = pd_nof_fpu_regs_frame_map, // number of registers visible to linear scan
  pd_nof_xmm_regs_linearscan = 0,  // don't have vector registers

  pd_first_cpu_reg = 0,
  pd_last_cpu_reg = pd_nof_cpu_regs_reg_alloc - 1,
  pd_first_byte_reg = 0,
  pd_last_byte_reg = pd_nof_cpu_regs_reg_alloc - 1,

  pd_first_fpu_reg = pd_nof_cpu_regs_frame_map,
  pd_last_fpu_reg =  pd_first_fpu_reg + 30,

  // no callee-saved FPRs for compiled Java code (an empty range)
  pd_first_callee_saved_fpu_reg = pd_first_fpu_reg + 32,
  pd_last_callee_saved_fpu_reg  = pd_first_fpu_reg + 31
};

// Encoding of float value in debug info.  This is true on x86 where
// floats are extended to doubles when stored in the stack, false for
// MIPS where floats and doubles are stored in their native form.
// (Big-endian: LinearScan names a float in an FPR by the register's odd,
// low-word VMReg; registerMap_mips.hpp finds it 4 bytes into the saved FPR.)
enum {
  pd_float_saved_as_double = false
};

// C1's scratch registers (FrameMap::scr1_opr, scr2_opr), never allocated. AT stays the
// MacroAssembler's own scratch: many macros (indexed and large-offset addresses, li, cmpxchg,
// load_klass) clobber it, so C1 code keeps nothing in AT across a macro. SCR2 (T9) is also
// the call register: calls and far jumps clobber it.
#define SCR1 RT8
#define SCR2 RT9
// C1's FP scratch register (not allocated: pd_nof_fpu_regs_reg_alloc)
#define FSCR F31

#endif // CPU_MIPS_VM_C1_DEFS_MIPS_HPP
