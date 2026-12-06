/*
 * Copyright (c) 2026. All rights reserved.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 * This code is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 only, as
 * published by the Free Software Foundation.
 */

/*
 * IRIX 6.5 compatibility layer, force-included (-include) into every native
 * compilation of the IRIX build (make/common/NativeCompilation.gmk, hotspot/make/irix/makefiles/gcc.make); the
 * definitions are in irix_compat.c, which is compiled into every library and
 * executable (weak and hidden, so each binary has its own private copy).
 *
 * 1. The printf family. IRIX libc's printf engine does not know the C99 length
 *    modifiers z, t and j: it prints them literally and then takes the wrong
 *    varargs (%jd in fprintf loops forever), and vsnprintf(NULL, 0, ...)
 *    returns -1 (tools/gate/FINDINGS.md). The asm labels below rename every
 *    reference to these functions, in C and in C++ (also after <cstdio> has
 *    #undef'd any macros), to the irix_* versions, which rewrite z/t/j to l
 *    (all are 64-bit, like long, in N64) and return the C99 length.
 *
 * 2. Functions IRIX libc lacks (strnlen, strndup, setenv, ...).
 */
#ifndef IRIX_COMPAT_H
#define IRIX_COMPAT_H

/* JDK 8 compiles HotSpot and some libraries as C++98, where <stdint.h>/<inttypes.h> hide the
 * limit, constant and PRI* macros unless these come first. */
#if defined(__cplusplus) && !defined(__ASSEMBLER__)
#ifndef __STDC_FORMAT_MACROS
#define __STDC_FORMAT_MACROS 1
#endif
#ifndef __STDC_LIMIT_MACROS
#define __STDC_LIMIT_MACROS 1
#endif
#ifndef __STDC_CONSTANT_MACROS
#define __STDC_CONSTANT_MACROS 1
#endif
#endif

#ifndef __ASSEMBLER__

#include <stddef.h>
#include <stdarg.h>
#include <sys/types.h>
/* glibc pulls these in transitively; the JDK relies on that (INT_MAX, read/close, ...). */
#include <limits.h>
#include <stdint.h>         /* GCC's: C99 types (int_fast*_t); IRIX's needs -c99 */
#include <unistd.h>
#include <sys/filio.h>      /* FIONREAD */
/* <sys/socket.h> has "#define sa_len sa_union.sa_generic.sa_len2", which breaks the
   JDK's local variables of that name. Include it now and drop the macro. */
#include <sys/socket.h>
#undef sa_len

#ifdef __cplusplus
extern "C" {
#endif

/* Declared here before any system header, so the asm label is on the first
   declaration. FILE is struct __file_s in IRIX's <stdio.h>. */
struct __file_s;
int printf(const char *, ...) __asm__("irix_printf");
int fprintf(struct __file_s *, const char *, ...) __asm__("irix_fprintf");
int sprintf(char *, const char *, ...) __asm__("irix_sprintf");
int snprintf(char *, size_t, const char *, ...) __asm__("irix_snprintf");
int vprintf(const char *, va_list) __asm__("irix_vprintf");
int vfprintf(struct __file_s *, const char *, va_list) __asm__("irix_vfprintf");
int vsprintf(char *, const char *, va_list) __asm__("irix_vsprintf");
int vsnprintf(char *, size_t, const char *, va_list) __asm__("irix_vsnprintf");
#ifdef __cplusplus
}
#endif
/* Now, so that FILE is struct __file_s: a file that defines _POSIX_SOURCE before it includes
   <stdio.h> (libpng) would get an untagged FILE, and conflicting types for the above. */
#include <stdio.h>
#ifdef __cplusplus
extern "C" {
#endif

/* IRIX's <unistd.h> declares _exit without noreturn; HotSpot redeclares it
   [[noreturn]], which must then be on the first declaration. */
void _exit(int) __attribute__((__noreturn__));

/* C99 math that IRIX's libm has but <math.h> does not declare (some only under
   MIPSpro's -c99, some never). */
double round(double);
float roundf(float);
long lround(double);
long long llround(double);
long lrint(double);
float rintf(float);
double nearbyint(double);
double fmin(double, double);
double fmax(double, double);
float fminf(float, float);
float fmaxf(float, float);
double fma(double, double, double);
float fmaf(float, float, float);
double fdim(double, double);
double remquo(double, double, int *);
double exp2(double);
double log2(double);
float exp2f(float);
float log2f(float);
double scalbn(double, int);
double tgamma(double);
double nan(const char *);
float nanf(const char *);
float copysignf(float, float);

/* Missing from IRIX 6.5 libc. */
int strerror_r(int, char *, size_t) __asm__("irix_strerror_r");    /* XSI */
ssize_t getline(char **, size_t *, struct __file_s *) __asm__("irix_getline");
ssize_t getdelim(char **, size_t *, int, struct __file_s *) __asm__("irix_getdelim");

/* The *at() family: only AT_FDCWD is supported (the JDK finds openat & co. missing at
   run time and does without SecureDirectoryStream). No futimens: -1/ENOSYS. */
#ifndef AT_FDCWD
#define AT_FDCWD            -100
#define AT_SYMLINK_NOFOLLOW 0x100
#define AT_REMOVEDIR        0x200
#endif
struct timespec;
int utimensat(int, const char *, const struct timespec *, int) __asm__("irix_utimensat");
int futimens(int, const struct timespec *) __asm__("irix_futimens");
int fchmodat(int, const char *, mode_t, int) __asm__("irix_fchmodat");

size_t strnlen(const char *, size_t) __asm__("irix_strnlen");
char *strndup(const char *, size_t) __asm__("irix_strndup");
int setenv(const char *, const char *, int) __asm__("irix_setenv");
int unsetenv(const char *) __asm__("irix_unsetenv");
int getloadavg(double [], int) __asm__("irix_getloadavg");
int posix_memalign(void **, size_t, size_t) __asm__("irix_posix_memalign");

/* dladdr() on rld's _RLD_DLADDR. IRIX's <dlfcn.h> has neither; Dl_info is <rld_interface.h>'s,
   under its own guard. */
#ifndef _RLD_INTERFACE_DLFCN_H_DLADDR
#define _RLD_INTERFACE_DLFCN_H_DLADDR
typedef struct Dl_info {
  const char *dli_fname;
  void       *dli_fbase;
  const char *dli_sname;
  void       *dli_saddr;
  int         dli_version;
  int         dli_reserved1;
  long        dli_reserved[4];
} Dl_info;
#endif
int dladdr(const void *, Dl_info *) __asm__("irix_dladdr");

/* No RTLD_DEFAULT: dlopen(NULL)'s handle finds the exe, its libraries and every object
   dlopen'ed RTLD_GLOBAL (tools/gate/FINDINGS.md). */
void *irix_rtld_default(void);
#define RTLD_DEFAULT irix_rtld_default()

#ifdef __cplusplus
}
#endif

#endif /* !__ASSEMBLER__ */

/* Not in IRIX's headers. */
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0    /* no symlink protection on open(2) */
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC 0     /* callers that need it set FD_CLOEXEC with fcntl(2) */
#endif
#ifndef dirfd
#define dirfd(dirp) ((dirp)->__dd_fd)
#endif
#ifndef SUN_LEN
#define SUN_LEN(su) (sizeof(*(su)) - sizeof((su)->sun_path) + strlen((su)->sun_path))
#endif
#ifndef RTLD_NOLOAD
#define RTLD_NOLOAD 0   /* no "only if already loaded": dlopen loads it */
#endif
#ifndef IOV_MAX
#define IOV_MAX 16      /* _XOPEN_IOV_MAX; IRIX has it only through sysconf */
#endif
#ifndef PTHREAD_STACK_MIN
#define PTHREAD_STACK_MIN (64 * 1024)
#endif
/* No CLOCK_MONOTONIC. CLOCK_SGI_CYCLE is the free-running 64-bit hardware cycle
   counter (80 ns resolution on an Octane), which never goes backwards. */
#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC CLOCK_SGI_CYCLE
#endif


/* C99 format macros: IRIX's <inttypes.h> defines them only for MIPSpro's -c99
   (__c99). These are its N64 values, except that the *PTR ones use 'l' since
   intptr_t is long (int64_t is long long). */
#if !defined(__c99) && !defined(PRId8)
#define PRId16 "hd"
#define PRId32 "d"
#define PRId64 "lld"
#define PRId8 "hhd"
#define PRIdFAST16 PRId16
#define PRIdFAST32 PRId32
#define PRIdFAST64 PRId64
#define PRIdFAST8 PRId8
#define PRIdLEAST16 PRId16
#define PRIdLEAST32 PRId32
#define PRIdLEAST64 PRId64
#define PRIdLEAST8 PRId8
#define PRIdMAX PRId64
#define PRIdPTR "ld"
#define PRIi16 "hi"
#define PRIi32 "i"
#define PRIi64 "lli"
#define PRIi8 "hhi"
#define PRIiFAST16 PRIi16
#define PRIiFAST32 PRIi32
#define PRIiFAST64 PRIi64
#define PRIiFAST8 PRIi8
#define PRIiLEAST16 PRIi16
#define PRIiLEAST32 PRIi32
#define PRIiLEAST64 PRIi64
#define PRIiLEAST8 PRIi8
#define PRIiMAX PRIi64
#define PRIiPTR "li"
#define PRIo16 "ho"
#define PRIo32 "o"
#define PRIo64 "llo"
#define PRIo8 "hho"
#define PRIoFAST16 PRIo16
#define PRIoFAST32 PRIo32
#define PRIoFAST64 PRIo64
#define PRIoFAST8 PRIo8
#define PRIoLEAST16 PRIo16
#define PRIoLEAST32 PRIo32
#define PRIoLEAST64 PRIo64
#define PRIoLEAST8 PRIo8
#define PRIoMAX PRIo64
#define PRIoPTR "lo"
#define PRIu16 "hu"
#define PRIu32 "u"
#define PRIu64 "llu"
#define PRIu8 "hhu"
#define PRIuFAST16 PRIu16
#define PRIuFAST32 PRIu32
#define PRIuFAST64 PRIu64
#define PRIuFAST8 PRIu8
#define PRIuLEAST16 PRIu16
#define PRIuLEAST32 PRIu32
#define PRIuLEAST64 PRIu64
#define PRIuLEAST8 PRIu8
#define PRIuMAX PRIu64
#define PRIuPTR "lu"
#define PRIx16 "hx"
#define PRIX16 "hX"
#define PRIx32 "x"
#define PRIX32 "X"
#define PRIx64 "llx"
#define PRIX64 "llX"
#define PRIx8 "hhx"
#define PRIX8 "hhX"
#define PRIxFAST16 PRIx16
#define PRIXFAST16 PRIX16
#define PRIxFAST32 PRIx32
#define PRIXFAST32 PRIX32
#define PRIxFAST64 PRIx64
#define PRIXFAST64 PRIX64
#define PRIxFAST8 PRIx8
#define PRIXFAST8 PRIX8
#define PRIxLEAST16 PRIx16
#define PRIXLEAST16 PRIX16
#define PRIxLEAST32 PRIx32
#define PRIXLEAST32 PRIX32
#define PRIxLEAST64 PRIx64
#define PRIXLEAST64 PRIX64
#define PRIxLEAST8 PRIx8
#define PRIXLEAST8 PRIX8
#define PRIxMAX PRIx64
#define PRIXMAX PRIX64
#define PRIxPTR "lx"
#define PRIXPTR "lX"
#define SCNd16 "hd"
#define SCNd32 "d"
#define SCNd64 "lld"
#define SCNd8 "hhd"
#define SCNdFAST16 SCNd16
#define SCNdFAST32 SCNd32
#define SCNdFAST64 SCNd64
#define SCNdFAST8 SCNd8
#define SCNdLEAST16 SCNd16
#define SCNdLEAST32 SCNd32
#define SCNdLEAST64 SCNd64
#define SCNdLEAST8 SCNd8
#define SCNdMAX SCNd64
#define SCNdPTR "ld"
#define SCNi16 "hi"
#define SCNi32 "i"
#define SCNi64 "lli"
#define SCNi8 "hhi"
#define SCNiFAST16 SCNi16
#define SCNiFAST32 SCNi32
#define SCNiFAST64 SCNi64
#define SCNiFAST8 SCNi8
#define SCNiLEAST16 SCNi16
#define SCNiLEAST32 SCNi32
#define SCNiLEAST64 SCNi64
#define SCNiLEAST8 SCNi8
#define SCNiMAX SCNi64
#define SCNiPTR "li"
#define SCNo16 "ho"
#define SCNo32 "o"
#define SCNo64 "llo"
#define SCNo8 "hho"
#define SCNoFAST16 SCNo16
#define SCNoFAST32 SCNo32
#define SCNoFAST64 SCNo64
#define SCNoFAST8 SCNo8
#define SCNoLEAST16 SCNo16
#define SCNoLEAST32 SCNo32
#define SCNoLEAST64 SCNo64
#define SCNoLEAST8 SCNo8
#define SCNoMAX SCNo64
#define SCNoPTR "lo"
#define SCNu16 "hu"
#define SCNu32 "u"
#define SCNu64 "llu"
#define SCNu8 "hhu"
#define SCNuFAST16 SCNu16
#define SCNuFAST32 SCNu32
#define SCNuFAST64 SCNu64
#define SCNuFAST8 SCNu8
#define SCNuLEAST16 SCNu16
#define SCNuLEAST32 SCNu32
#define SCNuLEAST64 SCNu64
#define SCNuLEAST8 SCNu8
#define SCNuMAX SCNu64
#define SCNuPTR "lu"
#define SCNx16 "hx"
#define SCNX16 "hX"
#define SCNx32 "x"
#define SCNX32 "X"
#define SCNx64 "llx"
#define SCNX64 "llX"
#define SCNx8 "hhx"
#define SCNX8 "hhX"
#define SCNxFAST16 SCNx16
#define SCNXFAST16 SCNX16
#define SCNxFAST32 SCNx32
#define SCNXFAST32 SCNX32
#define SCNxFAST64 SCNx64
#define SCNXFAST64 SCNX64
#define SCNxFAST8 SCNx8
#define SCNXFAST8 SCNX8
#define SCNxLEAST16 SCNx16
#define SCNXLEAST16 SCNX16
#define SCNxLEAST32 SCNx32
#define SCNXLEAST32 SCNX32
#define SCNxLEAST64 SCNx64
#define SCNXLEAST64 SCNX64
#define SCNxLEAST8 SCNx8
#define SCNXLEAST8 SCNX8
#define SCNxMAX SCNx64
#define SCNXMAX SCNX64
#define SCNxPTR "lx"
#define SCNXPTR "lX"
#endif

/* C99 floating-point classification (IRIX's <math.h> has it only for -c99). For C:
   libstdc++'s <cmath> provides std:: versions for C++. After <math.h>, which declares
   isnan() as a function. */
#if !defined(__cplusplus) && !defined(__ASSEMBLER__)
#include <math.h>
#ifndef FP_NAN
#define FP_NAN       0
#define FP_INFINITE  1
#define FP_ZERO      2
#define FP_SUBNORMAL 3
#define FP_NORMAL    4
#endif
#ifndef fpclassify
#define fpclassify(x) __builtin_fpclassify(FP_NAN, FP_INFINITE, FP_NORMAL, FP_SUBNORMAL, FP_ZERO, (x))
#endif
#ifndef isinf
#define isinf(x) __builtin_isinf(x)
#endif
#ifndef isfinite
#define isfinite(x) __builtin_isfinite(x)
#endif
#ifndef signbit
#define signbit(x) __builtin_signbit(x)
#endif
#endif

#endif /* IRIX_COMPAT_H */
