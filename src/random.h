// random.h - Random's numbers (see docs/spec/builtins.md#random).
//
// The generator is xoshiro128** 1.1, by David Blackman and Sebastiano Vigna, 2018, public domain
// (prng.di.unimi.it). Its 128 bits of state are a Random's four Ints. It is seeded through
// SplitMix32, where each step adds the golden ratio to a count and mixes it, so any seed, 0
// included, gives a well-mixed state. A Random of all zeros, as Random{} is and a seeded one's
// state never is, is seeded with 0 when it is first used: the default seed is 0.
//
// The code is written once, here, as a macro, as print.h's printer is: vm.c compiles it, and aot.c
// puts its text in the C it writes. So it uses no names but its own and the C library's, and it
// can't hold comments.
//
// rio_rnd runs the rnd instruction. which, the instruction's x, says what to do; s is the Random,
// its four words in memory; a is the result's word, and c the arguments' words, c[0] and c[1] in
// order. Its results are the same on every machine, except normal's: its log, sqrt and cos are the
// C library's, whose last bits may differ, as sin's do.
#ifndef rio_RANDOM_H
#define rio_RANDOM_H
#include <math.h> // normal's sqrtf, logf and cosf
#include <string.h>

#define rio_RANDOM_KINDS                                                                         \
  enum {                                                                                         \
    rio_Rnd_next, rio_Rnd_within, rio_Rnd_float, rio_Rnd_chance, rio_Rnd_normal,                 \
    rio_Rnd_weighted, rio_Rnd_shuffle, rio_Rnd_mix, rio_Rnd_seeded, rio_Rnd_count                \
  };

#define rio_RANDOM(X) X(                                                                         \
static uint32_t rio_rngTurn(uint32_t x, int k) { return (x << k) | (x >> (32 - k)); }            \
static uint32_t rio_rngSplit(uint32_t *x) {                                                      \
  uint32_t z = (*x += 0x9e3779b9u);                                                              \
  z = (z ^ (z >> 16)) * 0x85ebca6bu;                                                             \
  z = (z ^ (z >> 13)) * 0xc2b2ae35u;                                                             \
  return z ^ (z >> 16);                                                                          \
}                                                                                                \
static void rio_rngSeed(uint32_t *s, uint32_t seed) {                                            \
  s[0] = rio_rngSplit(&seed);                                                                    \
  s[1] = rio_rngSplit(&seed);                                                                    \
  s[2] = rio_rngSplit(&seed);                                                                    \
  s[3] = rio_rngSplit(&seed);                                                                    \
}                                                                                                \
static uint32_t rio_rngNext(uint32_t *s) {                                                       \
  uint32_t result, t;                                                                            \
  if (!(s[0] | s[1] | s[2] | s[3])) rio_rngSeed(s, 0);                                           \
  result = rio_rngTurn(s[1] * 5u, 7) * 9u;                                                       \
  t = s[1] << 9;                                                                                 \
  s[2] ^= s[0];                                                                                  \
  s[3] ^= s[1];                                                                                  \
  s[1] ^= s[2];                                                                                  \
  s[0] ^= s[3];                                                                                  \
  s[2] ^= t;                                                                                     \
  s[3] = rio_rngTurn(s[3], 11);                                                                  \
  return result;                                                                                 \
}                                                                                                \
static int32_t rio_rngWithin(uint32_t *s, int32_t first, int32_t last) {                         \
  uint32_t n, low, floor;                                                                        \
  uint64_t m;                                                                                    \
  if (last < first) return first;                                                                \
  n = (uint32_t)last - (uint32_t)first + 1u;                                                     \
  if (!n) return (int32_t)rio_rngNext(s);                                                        \
  m = (uint64_t)rio_rngNext(s) * n;                                                              \
  low = (uint32_t)m;                                                                             \
  if (low < n) {                                                                                 \
    floor = (0u - n) % n;                                                                        \
    while (low < floor) {                                                                        \
      m = (uint64_t)rio_rngNext(s) * n;                                                          \
      low = (uint32_t)m;                                                                         \
    }                                                                                            \
  }                                                                                              \
  return (int32_t)((uint32_t)first + (uint32_t)(m >> 32));                                       \
}                                                                                                \
static float rio_rngFloat(uint32_t *s) {                                                         \
  return (float)(rio_rngNext(s) >> 8) * (1.0f / 16777216.0f);                                    \
}                                                                                                \
static void rio_rnd(uint8_t *mem, int which, uint32_t *s, rio_Val *a, const rio_Val *c) {        \
  switch (which) {                                                                               \
  case 0: {                                                                                      \
    a->u = rio_rngNext(s);                                                                       \
    break;                                                                                       \
  }                                                                                              \
  case 1: {                                                                                      \
    a->i = rio_rngWithin(s, c[0].i, c[1].i);                                                     \
    break;                                                                                       \
  }                                                                                              \
  case 2: {                                                                                      \
    a->f = rio_rngFloat(s);                                                                      \
    break;                                                                                       \
  }                                                                                              \
  case 3: {                                                                                      \
    a->i = rio_rngFloat(s) < c[0].f;                                                             \
    break;                                                                                       \
  }                                                                                              \
  case 4: {                                                                                      \
    float u = ((float)(rio_rngNext(s) >> 8) + 1.0f) * (1.0f / 16777216.0f), v = rio_rngFloat(s); \
    a->f = c[0].f + c[1].f * sqrtf(-2.0f * logf(u)) * cosf(6.28318530718f * v);                  \
    break;                                                                                       \
  }                                                                                              \
  case 5: {                                                                                      \
    uint32_t n = c[1].u, i, last = 0;                                                            \
    float sum = 0, w, at;                                                                        \
    for (i = 0; i < n; i++) {                                                                    \
      memcpy(&w, mem + c[0].u + 4 * i, 4);                                                       \
      if (w > 0) sum += w;                                                                       \
    }                                                                                            \
    a->i = -1;                                                                                   \
    if (!(sum > 0)) break;                                                                       \
    at = rio_rngFloat(s) * sum;                                                                  \
    for (i = 0; i < n; i++) {                                                                    \
      memcpy(&w, mem + c[0].u + 4 * i, 4);                                                       \
      if (!(w > 0)) continue;                                                                    \
      last = i;                                                                                  \
      if (at < w) break;                                                                         \
      at -= w;                                                                                   \
    }                                                                                            \
    a->i = (int32_t)last;                                                                        \
    break;                                                                                       \
  }                                                                                              \
  case 6: {                                                                                      \
    uint32_t n = c[1].u, size = a->u, i, k, j;                                                   \
    uint8_t *x = mem + c[0].u;                                                                   \
    for (i = n; i > 1; i--) {                                                                    \
      j = (uint32_t)rio_rngWithin(s, 0, (int32_t)(i - 1));                                       \
      if (j != i - 1) {                                                                          \
        for (k = 0; k < size; k++) {                                                             \
          uint8_t b = x[(i - 1) * size + k];                                                     \
          x[(i - 1) * size + k] = x[j * size + k];                                               \
          x[j * size + k] = b;                                                                   \
        }                                                                                        \
      }                                                                                          \
    }                                                                                            \
    break;                                                                                       \
  }                                                                                              \
  case 7: {                                                                                      \
    uint32_t m = c[0].u;                                                                         \
    rio_rngNext(s);                                                                              \
    s[0] ^= rio_rngSplit(&m);                                                                    \
    s[1] ^= rio_rngSplit(&m);                                                                    \
    s[2] ^= rio_rngSplit(&m);                                                                    \
    s[3] ^= rio_rngSplit(&m);                                                                    \
    if (!(s[0] | s[1] | s[2] | s[3])) s[0] = 1;                                                  \
    break;                                                                                       \
  }                                                                                              \
  case 8: {                                                                                      \
    rio_rngSeed(s, c[0].u);                                                                      \
    break;                                                                                       \
  }                                                                                              \
  }                                                                                              \
})

#define rio_RANDOM_CODE(...) __VA_ARGS__
#define rio_RANDOM_TEXT(...) #__VA_ARGS__

#endif
