#
# Copyright (c) 2006, 2021, Oracle and/or its affiliates. All rights reserved.
# DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
#
# This code is free software; you can redistribute it and/or modify it
# under the terms of the GNU General Public License version 2 only, as
# published by the Free Software Foundation.
#
# This code is distributed in the hope that it will be useful, but WITHOUT
# ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
# FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
# version 2 for more details (a copy is included in the LICENSE file that
# accompanied this code).
#
# You should have received a copy of the GNU General Public License version
# 2 along with this work; if not, write to the Free Software Foundation,
# Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301 USA.
#
# Please contact Oracle, 500 Oracle Parkway, Redwood Shores, CA 94065 USA
# or visit www.oracle.com if you need additional information or have any
# questions.
#
#

#
# This file has been modified by Loongson Technology in 2020. These
# modifications are Copyright (c) 2018, 2020, Loongson Technology, and are made
# available on the same license terms set forth above.
#

# The common definitions for hotspot IRIX builds (IRIX 6.5, MIPS64 N64, big-endian;
# cross-built only). Copied from make/linux/makefiles/defs.make and cut down to the two
# IRIX platforms, zero and mips64. Include the top level defs.make under make directory
# instead of this one. This file is included into make/defs.make.

SLASH_JAVA ?= /java

# Cross builds only: ARCH comes from CROSS_COMPILE_ARCH (hotspot-spec.gmk), never uname.
ifndef ARCH
  ARCH := $(CROSS_COMPILE_ARCH)
endif

PATH_SEP ?= :

ifeq ($(LP64), 1)
  ARCH_DATA_MODEL ?= 64
else
  ARCH_DATA_MODEL ?= 32
endif

# zero
ifeq ($(findstring true, $(JVM_VARIANT_ZERO) $(JVM_VARIANT_ZEROSHARK)), true)
  ifeq ($(ARCH_DATA_MODEL), 64)
    MAKE_ARGS      += LP64=1
  endif
  PLATFORM         = irix-zero
  VM_PLATFORM      = irix_$(ZERO_LIBARCH)
  HS_ARCH          = zero
  ARCH             = zero
endif

# hotspot-spec.gmk passes ARCH=mips (OPENJDK_TARGET_CPU_ARCH); the shared defs.make wants mips64
ifeq ($(ARCH), mips)
  ARCH=mips64
endif

# mips (N64 only)
ifeq ($(ARCH), mips64)
  ARCH_DATA_MODEL  = 64
  MAKE_ARGS        += LP64=1
  PLATFORM         = irix-mips64
  VM_PLATFORM      = irix_mips64
  HS_ARCH          = mips
endif

ifeq ($(JVM_VARIANTS),)
  JVM_VARIANTS:=server
  JVM_VARIANT_SERVER:=true
endif

# No full debug symbols: binutils 2.20 (the IRIX cross objcopy) can't read GCC 15's DWARF.
ENABLE_FULL_DEBUG_SYMBOLS = 0

JDK_INCLUDE_SUBDIR=irix

# Library suffix
LIBRARY_SUFFIX=so

EXPORT_LIST += $(EXPORT_DOCS_DIR)/platform/jvmti/jvmti.html

# No libjsig (vm.make).
EXPORT_SERVER_DIR = $(EXPORT_JRE_LIB_ARCH_DIR)/server
EXPORT_CLIENT_DIR = $(EXPORT_JRE_LIB_ARCH_DIR)/client
EXPORT_MINIMAL_DIR = $(EXPORT_JRE_LIB_ARCH_DIR)/minimal

ifeq ($(findstring true, $(JVM_VARIANT_SERVER) $(JVM_VARIANT_ZERO) $(JVM_VARIANT_ZEROSHARK) $(JVM_VARIANT_CORE)), true)
  EXPORT_LIST += $(EXPORT_SERVER_DIR)/Xusage.txt
  EXPORT_LIST += $(EXPORT_SERVER_DIR)/libjvm.$(LIBRARY_SUFFIX)
endif

ifeq ($(JVM_VARIANT_CLIENT),true)
  EXPORT_LIST += $(EXPORT_CLIENT_DIR)/Xusage.txt
  EXPORT_LIST += $(EXPORT_CLIENT_DIR)/libjvm.$(LIBRARY_SUFFIX)
endif

# No Serviceability Agent on IRIX (libsaproc needs ptrace/<link.h>-style debugger support;
# the JDK 25 port has it off too).
