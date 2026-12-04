// SPDX-FileCopyrightText: 2026 Core Devices LLC
// SPDX-License-Identifier: Apache-2.0

// Compact memcpy, memmove and memset, replacing the C library's
// speed-optimized ones. Word loops when the pointers allow it.

#include <stddef.h>
#include <stdint.h>

void *memcpy(void *restrict dst, const void *restrict src, size_t n) {
  uint8_t *d = dst;
  const uint8_t *s = src;

  if ((((uintptr_t)d | (uintptr_t)s) & 3U) == 0U) {
    for (; n >= 4U; n -= 4U, d += 4, s += 4) {
      *(uint32_t *)d = *(const uint32_t *)s;
    }
  }
  while (n--) {
    *d++ = *s++;
  }
  return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
  uint8_t *d = dst;
  const uint8_t *s = src;

  if ((uintptr_t)d - (uintptr_t)s >= n) {
    // No overlap that a forward copy would clobber.
    return memcpy(dst, src, n);
  }
  while (n--) {
    d[n] = s[n];
  }
  return dst;
}

void *memset(void *dst, int c, size_t n) {
  uint8_t *d = dst;

  if (((uintptr_t)d & 3U) == 0U) {
    const uint32_t w = (uint8_t)c * 0x01010101U;
    for (; n >= 4U; n -= 4U, d += 4) {
      *(uint32_t *)d = w;
    }
  }
  while (n--) {
    *d++ = (uint8_t)c;
  }
  return dst;
}

// ARM EABI entry points, so nothing pulls the C library's copies back in.
#define PRV_ALIAS(name, target, ...) \
  void *name(__VA_ARGS__) __attribute__((alias(#target)))
PRV_ALIAS(__aeabi_memcpy, memcpy, void *restrict, const void *restrict, size_t);
PRV_ALIAS(__aeabi_memcpy4, memcpy, void *restrict, const void *restrict, size_t);
PRV_ALIAS(__aeabi_memcpy8, memcpy, void *restrict, const void *restrict, size_t);
PRV_ALIAS(__aeabi_memmove, memmove, void *, const void *, size_t);
PRV_ALIAS(__aeabi_memmove4, memmove, void *, const void *, size_t);
PRV_ALIAS(__aeabi_memmove8, memmove, void *, const void *, size_t);
