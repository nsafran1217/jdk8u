/*
 * Copyright (c) 2026. All rights reserved.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 * This code is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 only, as
 * published by the Free Software Foundation.
 */

/*
 * IRIX 6.5 compatibility functions; see irix_compat.h (force-included, so the
 * libc names used below are already redirected to the irix_* versions: libc
 * itself is reached through the libc_* asm-label aliases).
 *
 * Every function is weak and hidden: this file is compiled into each library
 * and executable, and static archives that carry it may be linked into a
 * library that has its own copy.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <dlfcn.h>
#include <rld_interface.h>
#include <sys/sysmp.h>
#include <sys/sysget.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>

#define COMPAT __attribute__((weak, visibility("hidden")))

/* The real libc entry points. */
extern int libc_xpg5_vsnprintf(char *, size_t, const char *, va_list) __asm__("_xpg5_vsnprintf");
extern int libc_vfprintf(FILE *, const char *, va_list) __asm__("vfprintf");
extern int libc_vsprintf(char *, const char *, va_list) __asm__("vsprintf");

/* rld defines it (libc.so.1 has it undefined); weak so ld accepts the reference. */
#pragma weak _rld_new_interface

/*
 * Copy fmt to out, rewriting the length modifiers z, t and j to l (size_t,
 * ptrdiff_t and intmax_t are all long-sized in N64) and a plain %p to 0x%lx
 * (IRIX prints %p without 0x). Returns out, or fmt itself when nothing needed
 * rewriting; NULL if out (of size cap) is too small.
 */
static const char *irix_fix_format(const char *fmt, char *out, size_t cap) {
  const char *p = fmt;
  size_t o = 0;
  int changed = 0;
  while (*p != '\0') {
    char c = *p++;
    if (o + 8 >= cap) return NULL;
    out[o++] = c;
    if (c != '%') continue;
    if (*p == '%') { out[o++] = *p++; continue; }
    const char *spec = p;
    while (*p != '\0' && strchr("-+ #0'123456789.*$", *p) != NULL) {
      if (o + 8 >= cap) return NULL;
      out[o++] = *p++;
    }
    if (*p == 'z' || *p == 't' || *p == 'j') {
      out[o++] = 'l';
      p++;
      changed = 1;
    } else if (*p == 'p' && p == spec) {
      /* "%p" -> "0x%lx" */
      o--;
      memcpy(out + o, "0x%lx", 5);
      o += 5;
      p++;
      changed = 1;
    }
  }
  out[o] = '\0';
  return changed ? out : fmt;
}

#define FIX_FORMAT(fmt)                                                   \
  char fix_buf_[512];                                                     \
  char *fix_heap_ = NULL;                                                 \
  const char *fixed_ = irix_fix_format(fmt, fix_buf_, sizeof fix_buf_);   \
  if (fixed_ == NULL) {                                                   \
    size_t cap_ = strlen(fmt) * 3 + 16;                                   \
    fix_heap_ = (char *)malloc(cap_);                                     \
    fixed_ = fix_heap_ != NULL ? irix_fix_format(fmt, fix_heap_, cap_) : fmt; \
  }

COMPAT int irix_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap) {
  FIX_FORMAT(fmt);
  int r;
  if (n == 0 || buf == NULL) {
    /* IRIX returns -1 for a zero size: format into a scratch buffer instead. */
    char tmp[1024];
    va_list aq;
    va_copy(aq, ap);
    r = libc_xpg5_vsnprintf(tmp, sizeof tmp, fixed_, aq);
    va_end(aq);
    size_t cap = sizeof tmp;
    while (r < 0 || (size_t)r >= cap) {
      cap = (r >= 0) ? (size_t)r + 1 : cap * 4;
      if (cap > (64u << 20)) { r = -1; break; }
      char *big = (char *)malloc(cap);
      if (big == NULL) { r = -1; break; }
      va_copy(aq, ap);
      r = libc_xpg5_vsnprintf(big, cap, fixed_, aq);
      va_end(aq);
      free(big);
      if (r >= 0 && (size_t)r < cap) break;
    }
  } else {
    r = libc_xpg5_vsnprintf(buf, n, fixed_, ap);
  }
  free(fix_heap_);
  return r;
}

COMPAT int irix_snprintf(char *buf, size_t n, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int r = irix_vsnprintf(buf, n, fmt, ap);
  va_end(ap);
  return r;
}

COMPAT int irix_vsprintf(char *buf, const char *fmt, va_list ap) {
  FIX_FORMAT(fmt);
  int r = libc_vsprintf(buf, fixed_, ap);
  free(fix_heap_);
  return r;
}

COMPAT int irix_sprintf(char *buf, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int r = irix_vsprintf(buf, fmt, ap);
  va_end(ap);
  return r;
}

COMPAT int irix_vfprintf(FILE *f, const char *fmt, va_list ap) {
  FIX_FORMAT(fmt);
  int r = libc_vfprintf(f, fixed_, ap);
  free(fix_heap_);
  return r;
}

COMPAT int irix_fprintf(FILE *f, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int r = irix_vfprintf(f, fmt, ap);
  va_end(ap);
  return r;
}

COMPAT int irix_vprintf(const char *fmt, va_list ap) {
  return irix_vfprintf(stdout, fmt, ap);
}

COMPAT int irix_printf(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int r = irix_vfprintf(stdout, fmt, ap);
  va_end(ap);
  return r;
}

COMPAT size_t irix_strnlen(const char *s, size_t max) {
  const char *e = (const char *)memchr(s, '\0', max);
  return e != NULL ? (size_t)(e - s) : max;
}

COMPAT char *irix_strndup(const char *s, size_t n) {
  size_t len = irix_strnlen(s, n);
  char *d = (char *)malloc(len + 1);
  if (d != NULL) {
    memcpy(d, s, len);
    d[len] = '\0';
  }
  return d;
}

/* putenv keeps the string: allocate it, and never free it (as setenv may leak). */
COMPAT int irix_setenv(const char *name, const char *value, int overwrite) {
  if (name == NULL || *name == '\0' || strchr(name, '=') != NULL) {
    errno = EINVAL;
    return -1;
  }
  if (!overwrite && getenv(name) != NULL) return 0;
  size_t nl = strlen(name), vl = strlen(value);
  char *s = (char *)malloc(nl + vl + 2);
  if (s == NULL) { errno = ENOMEM; return -1; }
  memcpy(s, name, nl);
  s[nl] = '=';
  memcpy(s + nl + 1, value, vl + 1);
  return putenv(s) == 0 ? 0 : -1;
}

COMPAT int irix_unsetenv(const char *name) {
  extern char **environ;
  if (name == NULL || *name == '\0' || strchr(name, '=') != NULL) {
    errno = EINVAL;
    return -1;
  }
  size_t nl = strlen(name);
  char **r = environ, **w = environ;
  for (; *r != NULL; r++) {
    if (strncmp(*r, name, nl) == 0 && (*r)[nl] == '=') continue;
    *w++ = *r;
  }
  *w = NULL;
  return 0;
}

/* The kernel's 1/5/15 minute load averages, avenrun[3] scaled by 1024, read as IRIX's top
   does: sysget(SGT_KSYM) of "avenrun" (no privilege needed, unlike /dev/kmem). */
COMPAT int irix_getloadavg(double loadavg[], int nelem) {
  __int32_t av[3];
  sgt_cookie_t ck;
  int i;
  if (nelem <= 0) return 0;
  SGT_COOKIE_INIT(&ck);
  SGT_COOKIE_SET_KSYM(&ck, KSYM_AVENRUN);
  if (sysget(SGT_KSYM, (char *)av, (int)sizeof av, SGT_READ, &ck) != (int)sizeof av) return -1;
  if (nelem > 3) nelem = 3;
  for (i = 0; i < nelem; i++) loadavg[i] = av[i] / 1024.0;
  return nelem;
}

COMPAT int irix_posix_memalign(void **res, size_t align, size_t size) {
  if (align < sizeof(void *) || (align & (align - 1)) != 0) return EINVAL;
  void *p = memalign(align, size);
  if (p == NULL) return ENOMEM;
  *res = p;
  return 0;
}

COMPAT int irix_strerror_r(int errnum, char *buf, size_t n) {
  /* IRIX's strerror returns pointers into a constant table. */
  const char *s = strerror(errnum);
  if (s == NULL) return EINVAL;
  if (n == 0) return ERANGE;
  size_t len = strlen(s);
  if (len >= n) {
    memcpy(buf, s, n - 1);
    buf[n - 1] = '\0';
    return ERANGE;
  }
  memcpy(buf, s, len + 1);
  return 0;
}

COMPAT ssize_t irix_getdelim(char **lineptr, size_t *n, int delim, FILE *fp) {
  if (lineptr == NULL || n == NULL || fp == NULL) {
    errno = EINVAL;
    return -1;
  }
  if (*lineptr == NULL || *n == 0) {
    *n = 128;
    *lineptr = (char *)malloc(*n);
    if (*lineptr == NULL) { errno = ENOMEM; return -1; }
  }
  size_t len = 0;
  for (;;) {
    int c = getc(fp);
    if (c == EOF) {
      if (len == 0) return -1;
      break;
    }
    if (len + 2 > *n) {
      size_t nn = *n * 2;
      char *p = (char *)realloc(*lineptr, nn);
      if (p == NULL) { errno = ENOMEM; return -1; }
      *lineptr = p;
      *n = nn;
    }
    (*lineptr)[len++] = (char)c;
    if (c == delim) break;
  }
  (*lineptr)[len] = '\0';
  return (ssize_t)len;
}

COMPAT ssize_t irix_getline(char **lineptr, size_t *n, FILE *fp) {
  return irix_getdelim(lineptr, n, '\n', fp);
}

COMPAT int irix_utimensat(int dirfd, const char *path, const struct timespec *ts, int flags) {
  if (dirfd != AT_FDCWD && path[0] != '/') { errno = ENOSYS; return -1; }
  if (flags & AT_SYMLINK_NOFOLLOW) {
    struct stat st;
    if (lstat(path, &st) != 0) return -1;
    if (S_ISLNK(st.st_mode)) { errno = ENOSYS; return -1; }  /* no lutimes */
  }
  if (ts == NULL) return utimes(path, NULL);
  struct timeval tv[2];
  tv[0].tv_sec = ts[0].tv_sec;
  tv[0].tv_usec = ts[0].tv_nsec / 1000;
  tv[1].tv_sec = ts[1].tv_sec;
  tv[1].tv_usec = ts[1].tv_nsec / 1000;
  return utimes(path, tv);
}

COMPAT int irix_futimens(int fd, const struct timespec *ts) {
  (void)fd; (void)ts;
  errno = ENOSYS;
  return -1;
}

COMPAT int irix_fchmodat(int dirfd, const char *path, mode_t mode, int flags) {
  if ((dirfd != AT_FDCWD && path[0] != '/') || (flags & AT_SYMLINK_NOFOLLOW)) {
    errno = ENOSYS;
    return -1;
  }
  return chmod(path, mode);
}

COMPAT void *irix_rtld_default(void) {
  static void *volatile handle;
  if (handle == NULL) handle = dlopen(NULL, RTLD_LAZY);
  return handle;
}

COMPAT int irix_dladdr(const void *addr, Dl_info *info) {
  if (_rld_new_interface == NULL) return 0;
  memset(info, 0, sizeof *info);
  _rld_new_interface(_RLD_DLADDR, addr, info);
  return info->dli_fname != NULL ? 1 : 0;
}
