#pragma once
// PSRAM blocks for the audio engines, without the audio dropping out.
//
// The core's allocator clears a block when it is handed out and again when
// it is given back (megabytes for FIBRE, DRAFT, SPOOL...). Done in one go,
// that fills the CPU's data cache with written-to PSRAM lines; every audio
// update then has to write them out to the chip before it can load its own
// data, runs late, and blocks of sound are lost (~50 ms when FIBRE came in).
//
// Here a block is cleared when it is handed out and when it comes back as
// before, but in small pieces, each written out to the chip at once.
#include <Arduino.h>
#include <stdlib.h>
#include <string.h>
#include "smalloc.h"
extern "C" uint8_t external_psram_size;

// zero n bytes of PSRAM, 4 KB at a time, none of it left in the cache
inline void PsramZero(void* p, size_t n) {
  char* c = static_cast<char*>(p);
  while (n) {
    const size_t k = n < 4096 ? n : 4096;
    memset(c, 0, k);
    arm_dcache_flush_delete(c, k);
    c += k;
    n -= k;
  }
}

inline bool IsPsram(const void* p) { return (uint32_t(p) >> 28) == 7; }

// the memory budget: what the module has (0, 8 or 16 MB of PSRAM, read at
// start) and what Loom's blocks hold of it, counted as they are taken and
// given back, so a device can ask what is left without walking the pool
inline size_t psram_used = 0;
extern "C" uint32_t _extram_start, _extram_end;  // (the linker's: Loom's fixed EXTMEM variables)
// what the pool can hand out: the chips less the fixed EXTMEM variables
inline size_t PsramTotal() {
#if defined(ARDUINO_TEENSY41)
  if (!external_psram_size) return 0;
  const size_t fixed = size_t(reinterpret_cast<char*>(&_extram_end) - reinterpret_cast<char*>(&_extram_start));
  return (size_t(external_psram_size) << 20) - fixed;
#else
  return 0;
#endif
}
inline size_t PsramRoom() { const size_t t = PsramTotal(); return t > psram_used ? t - psram_used : 0; }

#ifdef PSRAM_TRACE
// (PsramTrace.cpp: USB 'A' lists who holds the PSRAM; these blocks don't
// go through extmem_malloc, so they are told about here)
void PsramTraceAdd(void* p, size_t n, uint32_t at);
void PsramTraceDrop(void* p);
// who took the block: PsramAlloc's caller (it is never inlined, so this
// is the device's own code)
#define PSRAM_HERE() uint32_t(__builtin_return_address(0))
#endif

// a zeroed block, in PSRAM if there is room (else in RAM2, like extmem_calloc).
// zero false: not cleared (a big buffer that is written before it is read:
// clearing 2 x 1.4 MB took ~0.4 s, the whole module waiting)
__attribute__((noinline)) inline void* PsramAlloc(size_t n, bool zero = true) {
#if defined(ARDUINO_TEENSY41)
  if (external_psram_size) {
    smalloc_pool& pool = extmem_smalloc_pool;
    const int z = pool.do_zero;
    pool.do_zero = 0;
    void* p = sm_malloc_pool(&pool, n);
    pool.do_zero = z;
    if (p) {
      // (cleared all the same: an engine still writing while its block
      // went back would leave something in "free" memory)
      if (zero) PsramZero(p, n);
      psram_used += n;
#ifdef PSRAM_TRACE
      PsramTraceAdd(p, n, PSRAM_HERE());
#endif
      return p;
    }
  }
#endif
  return calloc(n, 1);
}

inline void PsramFree(void* p);

// the two biggest free pieces of the pool, in bytes one block can take
// (one pass over it, ~50 ms with 2.6 MB free; a failing PsramAlloc walks
// as much, so a buffer is sized with this first instead of trying sizes)
extern "C" int smalloc_is_alloc(struct smalloc_pool*, struct smalloc_hdr*);
inline size_t PsramBiggest(size_t* second = nullptr) {
  size_t b1 = 0, b2 = 0;
#if defined(ARDUINO_TEENSY41)
  if (external_psram_size) {
    smalloc_pool& pool = extmem_smalloc_pool;
    constexpr size_t HDR = 3 * sizeof(size_t);  // (smalloc's header: rsz, usz, tag)
    char* const base = static_cast<char*>(pool.pool);
    char* const end = base + pool.pool_size;
    auto taken = [&](char* h) { return smalloc_is_alloc(&pool, reinterpret_cast<struct smalloc_hdr*>(h)); };
    char* h = base;
    while (h < end) {
      if (taken(h)) { h += HDR + reinterpret_cast<size_t*>(h)[0] + HDR; continue; }
      char* f = h;
      // (free memory is kept zeroed: rsz 0 there, no need to check the tag)
      while (f < end && (reinterpret_cast<size_t*>(f)[0] == 0 || !taken(f))) f += HDR;
      const size_t gap = size_t(f - h);
      const size_t use = gap > 3 * HDR ? gap - 3 * HDR : 0;  // its header, the check tag, slack
      if (use > b1) { b2 = b1; b1 = use; } else if (use > b2) b2 = use;
      h = f;
    }
  }
#endif
  if (second) *second = b2;
  return b1;
}

// working memory an engine touches every block: RAM2 if there is room
// (quicker), PSRAM when RAM2's heap is short. Zeroed. FastFree gives
// either kind back
inline void* FastAlloc(size_t n) {
  void* p = calloc(n, 1);
  return p ? p : PsramAlloc(n);
}
// a buffer only used now and then (SD reads and writes in the main loop):
// PSRAM, so RAM2 stays free for what the audio touches every block; RAM2
// only on a module without PSRAM. Taken once, kept (not zeroed)
inline void* IoBuffer(size_t n) {
  void* p = external_psram_size ? PsramAlloc(n) : nullptr;
  return p ? p : malloc(n);
}
inline void FastFree(void* p);

inline void PsramFree(void* p) {
  if (!p) return;
#if defined(ARDUINO_TEENSY41)
  if (IsPsram(p)) {
#ifdef PSRAM_TRACE
    PsramTraceDrop(p);
#endif
    // the block's sizes sit in its header, just before it (smalloc: rsz,
    // usz, tag); after the user's usz bytes come a check tag (one header
    // long, cleared by sm_free itself) and the slack, up to rsz + a header
    const size_t rsz = static_cast<const size_t*>(p)[-3];
    const size_t usz = static_cast<const size_t*>(p)[-2];
    psram_used = psram_used > usz ? psram_used - usz : 0;
    constexpr size_t HDR = 3 * sizeof(size_t);
    PsramZero(p, usz);
    smalloc_pool& pool = extmem_smalloc_pool;
    const int z = pool.do_zero;
    pool.do_zero = 0;
    sm_free_pool(&pool, p);  // (checks the tag first)
    pool.do_zero = z;
    if (rsz > usz) PsramZero(static_cast<char*>(p) + usz + HDR, rsz - usz);
    return;
  }
#endif
  free(p);
}

inline void FastFree(void* p) {
  if (!p) return;
#if defined(ARDUINO_TEENSY41)
  if (IsPsram(p)) { PsramFree(p); return; }
#endif
  free(p);
}
