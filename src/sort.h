// sort.h - xs.sort() and xs.argSort(indices), keys and all (see docs/spec/builtins.md#sorting).
//
// The sort is WikiSort, Mike McFadden's block merge sort (github.com/BonzaiThePenguin/WikiSort),
// public domain, in its form without a cache: stable, in place, O(n log n), with no recursion and
// no buffers on the stack, since the board's stack is small. Its binary searches stand in for the
// original's galloping ones, and insertion sorts for its sorting networks, to keep the code small.
//
// The code is written once, here, as a macro, as random.h's is: vm.c compiles it, and aot.c puts
// its text in the C it writes. So it uses no names but its own and the C library's, and it can't
// hold comments.
//
// rio_sort runs the sort instruction: it sorts the n items at byte items in mem or, when indexed,
// fills the orderLen Ints at byte order with 0 to n - 1 and sorts those, comparing the items they
// name. It returns 1 if orderLen isn't n, else 0. Its descriptor d, constant words, is the item's
// size in bytes, the number of keys, then each key, compared in order until two items differ:
//   bits 0-15    the key's byte in the item
//   bits 16-20   a bitfield's first bit
//   bits 21-25   a bitfield's width; 0 for a whole word
//   bits 26-28   its kind: 0 Int (or an enum), 1 a signed bitfield, 2 Float (NaN sorts last), 3 a
//                String or Blob (by bytes, then length, as scmp), 4 a byte
//   bit 29       descending
//   bit 30       through a ?&T: bits 16-25 are its word in the item, and the key's byte is in
//                its T; nil sorts after every value, either way
// The positions the sort moves are items, or with indexed, the Ints naming them: rio_sortLess
// compares two positions' items and rio_sortSwap swaps two positions, so one sort serves both.
#ifndef rio_SORT_H
#define rio_SORT_H
#include <string.h>

#define rio_SORT_KEY_BIT_AT 16
#define rio_SORT_KEY_WIDTH 21
#define rio_SORT_KEY_KIND 26
#define rio_SORT_KEY_DOWN (1u << 29)
#define rio_SORT_KEY_REF (1u << 30)
enum {
  rio_SortKey_int, rio_SortKey_bits, rio_SortKey_float, rio_SortKey_bytes, rio_SortKey_byte,
};

#define rio_SORT(X) X(                                                                            \
typedef struct { uint32_t start, end; } rio_SortRange;                                            \
typedef struct {                                                                                  \
  uint8_t *mem, *items;                                                                           \
  uint32_t *order;                                                                                \
  uint32_t size, keyCount;                                                                        \
  const uint32_t *keys;                                                                           \
} rio_Sorter;                                                                                     \
static rio_SortRange rio_sortRange(uint32_t start, uint32_t end) {                                \
  rio_SortRange r;                                                                                \
  r.start = start;                                                                                \
  r.end = end;                                                                                    \
  return r;                                                                                       \
}                                                                                                 \
static const uint8_t *rio_sortAt(const rio_Sorter *s, uint32_t i) {                               \
  return s->items + (s->order ? s->order[i] : i) * s->size;                                       \
}                                                                                                 \
static int rio_sortLess(const rio_Sorter *s, uint32_t i, uint32_t j) {                            \
  const uint8_t *x = rio_sortAt(s, i), *y = rio_sortAt(s, j);                                     \
  uint32_t k;                                                                                     \
  for (k = 0; k < s->keyCount; k++) {                                                             \
    uint32_t key = s->keys[k], at = key & 0xFFFF, kind = key >> 26 & 7, width = key >> 21 & 31;   \
    uint32_t a = 0, b = 0, m, n;                                                                  \
    int order;                                                                                    \
    x = rio_sortAt(s, i);                                                                         \
    y = rio_sortAt(s, j);                                                                         \
    if (key >> 30 & 1) {                                                                          \
      memcpy(&m, x + (key >> 16 & 1023) * 4, 4);                                                  \
      memcpy(&n, y + (key >> 16 & 1023) * 4, 4);                                                  \
      x = s->mem + m;                                                                             \
      y = s->mem + n;                                                                             \
      width = 0;                                                                                  \
      if (!m != !n) return !n;                                                                    \
      if (!m) continue;                                                                           \
    }                                                                                             \
    memcpy(&a, x + at, kind == 4 ? 1 : 4);                                                        \
    memcpy(&b, y + at, kind == 4 ? 1 : 4);                                                        \
    if (kind == 2) {                                                                              \
      float f, g;                                                                                 \
      memcpy(&f, &a, 4);                                                                          \
      memcpy(&g, &b, 4);                                                                          \
      order = f < g ? -1 : f > g ? 1 : (f != f) - (g != g);                                       \
    } else if (kind == 3) {                                                                       \
      memcpy(&m, x + at + 4, 4);                                                                  \
      memcpy(&n, y + at + 4, 4);                                                                  \
      order = memcmp(s->mem + a, s->mem + b, m < n ? m : n);                                      \
      order = order ? (order < 0 ? -1 : 1) : (m < n ? -1 : m > n);                                \
    } else if (kind == 4) {                                                                       \
      order = (a & 255) < (b & 255) ? -1 : (a & 255) > (b & 255);                                 \
    } else {                                                                                      \
      if (width) {                                                                                \
        m = (1u << width) - 1;                                                                    \
        n = kind == 1 ? 1u << (width - 1) : 0;                                                    \
        a = ((a >> (key >> 16 & 31) & m) ^ n) - n;                                                \
        b = ((b >> (key >> 16 & 31) & m) ^ n) - n;                                                \
      }                                                                                           \
      order = (int32_t)a < (int32_t)b ? -1 : (int32_t)a > (int32_t)b;                             \
    }                                                                                             \
    if (order) return key >> 29 & 1 ? order > 0 : order < 0;                                      \
  }                                                                                               \
  return 0;                                                                                       \
}                                                                                                 \
static void rio_sortSwap(const rio_Sorter *s, uint32_t i, uint32_t j) {                           \
  uint8_t *x, *y, t;                                                                              \
  uint32_t n = s->size, w, v;                                                                     \
  if (s->order) {                                                                                 \
    w = s->order[i];                                                                              \
    s->order[i] = s->order[j];                                                                    \
    s->order[j] = w;                                                                              \
    return;                                                                                       \
  }                                                                                               \
  x = s->items + i * n;                                                                           \
  y = s->items + j * n;                                                                           \
  for (; n >= 4; n -= 4, x += 4, y += 4) {                                                        \
    memcpy(&w, x, 4);                                                                             \
    memcpy(&v, y, 4);                                                                             \
    memcpy(x, &v, 4);                                                                             \
    memcpy(y, &w, 4);                                                                             \
  }                                                                                               \
  while (n--) t = *x, *x++ = *y, *y++ = t;                                                        \
}                                                                                                 \
static void rio_sortBlockSwap(const rio_Sorter *s, uint32_t i, uint32_t j, uint32_t n) {          \
  while (n--) rio_sortSwap(s, i++, j++);                                                          \
}                                                                                                 \
static void rio_sortReverse(const rio_Sorter *s, uint32_t start, uint32_t end) {                  \
  while (start + 1 < end) rio_sortSwap(s, start++, --end);                                        \
}                                                                                                 \
static void rio_sortRotate(const rio_Sorter *s, uint32_t amount, rio_SortRange r) {               \
  rio_sortReverse(s, r.start, r.start + amount);                                                  \
  rio_sortReverse(s, r.start + amount, r.end);                                                    \
  rio_sortReverse(s, r.start, r.end);                                                             \
}                                                                                                 \
static uint32_t rio_sortFirst(const rio_Sorter *s, uint32_t value, rio_SortRange r) {             \
  uint32_t start = r.start, end = r.end, mid;                                                     \
  while (start < end) {                                                                           \
    mid = start + (end - start) / 2;                                                              \
    if (rio_sortLess(s, mid, value)) {                                                            \
      start = mid + 1;                                                                            \
    } else {                                                                                      \
      end = mid;                                                                                  \
    }                                                                                             \
  }                                                                                               \
  return start;                                                                                   \
}                                                                                                 \
static uint32_t rio_sortLast(const rio_Sorter *s, uint32_t value, rio_SortRange r) {              \
  uint32_t start = r.start, end = r.end, mid;                                                     \
  while (start < end) {                                                                           \
    mid = start + (end - start) / 2;                                                              \
    if (!rio_sortLess(s, value, mid)) {                                                           \
      start = mid + 1;                                                                            \
    } else {                                                                                      \
      end = mid;                                                                                  \
    }                                                                                             \
  }                                                                                               \
  return start;                                                                                   \
}                                                                                                 \
static void rio_sortInsertion(const rio_Sorter *s, rio_SortRange r) {                             \
  uint32_t i, j;                                                                                  \
  for (i = r.start + 1; i < r.end; i++) {                                                         \
    for (j = i; j > r.start && rio_sortLess(s, j, j - 1); j--) rio_sortSwap(s, j, j - 1);         \
  }                                                                                               \
}                                                                                                 \
static void rio_sortMergeInternal(                                                                \
  const rio_Sorter *s, rio_SortRange a, rio_SortRange b, rio_SortRange buffer                     \
) {                                                                                               \
  uint32_t aCount = 0, bCount = 0, insert = 0;                                                    \
  if (b.end > b.start && a.end > a.start) {                                                       \
    for (;;) {                                                                                    \
      if (!rio_sortLess(s, b.start + bCount, buffer.start + aCount)) {                            \
        rio_sortSwap(s, a.start + insert++, buffer.start + aCount++);                             \
        if (aCount >= a.end - a.start) break;                                                     \
      } else {                                                                                    \
        rio_sortSwap(s, a.start + insert++, b.start + bCount++);                                  \
        if (bCount >= b.end - b.start) break;                                                     \
      }                                                                                           \
    }                                                                                             \
  }                                                                                               \
  rio_sortBlockSwap(s, buffer.start + aCount, a.start + insert, a.end - a.start - aCount);        \
}                                                                                                 \
static void rio_sortMergeInPlace(const rio_Sorter *s, rio_SortRange a, rio_SortRange b) {         \
  uint32_t mid, amount;                                                                           \
  if (a.end == a.start || b.end == b.start) return;                                               \
  for (;;) {                                                                                      \
    mid = rio_sortFirst(s, a.start, b);                                                           \
    amount = mid - a.end;                                                                         \
    rio_sortRotate(s, a.end - a.start, rio_sortRange(a.start, mid));                              \
    if (b.end == mid) break;                                                                      \
    b.start = mid;                                                                                \
    a = rio_sortRange(a.start + amount, b.start);                                                 \
    a.start = rio_sortLast(s, a.start, a);                                                        \
    if (a.end == a.start) break;                                                                  \
  }                                                                                               \
}                                                                                                 \
static void rio_sortMerge(                                                                        \
  const rio_Sorter *s, rio_SortRange a, rio_SortRange b, rio_SortRange buffer                     \
) {                                                                                               \
  if (buffer.end > buffer.start) {                                                                \
    rio_sortMergeInternal(s, a, b, buffer);                                                       \
  } else {                                                                                        \
    rio_sortMergeInPlace(s, a, b);                                                                \
  }                                                                                               \
}                                                                                                 \
typedef struct {                                                                                  \
  uint32_t size, numerator, decimal, denominator, decimalStep, numeratorStep;                     \
} rio_SortLevels;                                                                                 \
static rio_SortRange rio_sortNextRange(rio_SortLevels *it) {                                      \
  uint32_t start = it->decimal;                                                                   \
  it->decimal += it->decimalStep;                                                                 \
  it->numerator += it->numeratorStep;                                                             \
  if (it->numerator >= it->denominator) {                                                         \
    it->numerator -= it->denominator;                                                             \
    it->decimal++;                                                                                \
  }                                                                                               \
  return rio_sortRange(start, it->decimal);                                                       \
}                                                                                                 \
static void rio_sortBlocks(                                                                       \
  const rio_Sorter *s, rio_SortRange a, rio_SortRange b, rio_SortRange buffer1,                   \
  rio_SortRange buffer2, uint32_t blockSize                                                       \
) {                                                                                               \
  rio_SortRange blockA = a, firstA, lastA, lastB, blockB;                                         \
  uint32_t indexA, index, findA, minA, bSplit, bRemaining;                                        \
  firstA = rio_sortRange(a.start, a.start + (blockA.end - blockA.start) % blockSize);             \
  for (indexA = buffer1.start, index = firstA.end; index < blockA.end; indexA++) {                \
    rio_sortSwap(s, indexA, index);                                                               \
    index += blockSize;                                                                           \
  }                                                                                               \
  lastA = firstA;                                                                                 \
  lastB = rio_sortRange(0, 0);                                                                    \
  blockB = rio_sortRange(                                                                         \
    b.start, b.start + (blockSize < b.end - b.start ? blockSize : b.end - b.start)                \
  );                                                                                              \
  blockA.start += firstA.end - firstA.start;                                                      \
  indexA = buffer1.start;                                                                         \
  if (buffer2.end > buffer2.start) {                                                              \
    rio_sortBlockSwap(s, lastA.start, buffer2.start, lastA.end - lastA.start);                    \
  }                                                                                               \
  while (blockA.end > blockA.start) {                                                             \
    if (                                                                                          \
      (lastB.end > lastB.start && !rio_sortLess(s, lastB.end - 1, indexA)) ||                     \
      blockB.end == blockB.start                                                                  \
    ) {                                                                                           \
      bSplit = rio_sortFirst(s, indexA, lastB);                                                   \
      bRemaining = lastB.end - bSplit;                                                            \
      minA = blockA.start;                                                                        \
      for (findA = minA + blockSize; findA < blockA.end; findA += blockSize) {                    \
        if (rio_sortLess(s, findA, minA)) minA = findA;                                           \
      }                                                                                           \
      rio_sortBlockSwap(s, blockA.start, minA, blockSize);                                        \
      rio_sortSwap(s, blockA.start, indexA++);                                                    \
      rio_sortMerge(s, lastA, rio_sortRange(lastA.end, bSplit), buffer2);                         \
      if (buffer2.end > buffer2.start) {                                                          \
        rio_sortBlockSwap(s, blockA.start, buffer2.start, blockSize);                             \
        rio_sortBlockSwap(s, bSplit, blockA.start + blockSize - bRemaining, bRemaining);          \
      } else {                                                                                    \
        rio_sortRotate(                                                                           \
          s, blockA.start - bSplit, rio_sortRange(bSplit, blockA.start + blockSize)               \
        );                                                                                        \
      }                                                                                           \
      lastA = rio_sortRange(                                                                      \
        blockA.start - bRemaining, blockA.start - bRemaining + blockSize                          \
      );                                                                                          \
      lastB = rio_sortRange(lastA.end, lastA.end + bRemaining);                                   \
      blockA.start += blockSize;                                                                  \
    } else if (blockB.end - blockB.start < blockSize) {                                           \
      rio_sortRotate(                                                                             \
        s, blockB.start - blockA.start, rio_sortRange(blockA.start, blockB.end)                   \
      );                                                                                          \
      lastB = rio_sortRange(blockA.start, blockA.start + blockB.end - blockB.start);              \
      blockA.start += blockB.end - blockB.start;                                                  \
      blockA.end += blockB.end - blockB.start;                                                    \
      blockB.end = blockB.start;                                                                  \
    } else {                                                                                      \
      rio_sortBlockSwap(s, blockA.start, blockB.start, blockSize);                                \
      lastB = rio_sortRange(blockA.start, blockA.start + blockSize);                              \
      blockA.start += blockSize;                                                                  \
      blockA.end += blockSize;                                                                    \
      blockB.start += blockSize;                                                                  \
      blockB.end = blockB.end > b.end - blockSize ? b.end : blockB.end + blockSize;               \
    }                                                                                             \
  }                                                                                               \
  rio_sortMerge(s, lastA, rio_sortRange(lastA.end, b.end), buffer2);                              \
}                                                                                                 \
static void rio_sortLevel(const rio_Sorter *s, rio_SortLevels *it) {                              \
  rio_SortRange a, b, buffer1, buffer2, range;                                                    \
  struct { uint32_t from, to, count; rio_SortRange range; } pull[2];                              \
  uint32_t length = it->decimalStep, blockSize = 1, bufferSize, find, separately = 0, last;       \
  uint32_t count, index, p = 0, k, start, amount;                                                 \
  while ((blockSize + 1) * (blockSize + 1) <= length) blockSize++;                                \
  bufferSize = length / blockSize + 1;                                                            \
  buffer1 = buffer2 = rio_sortRange(0, 0);                                                        \
  memset(pull, 0, sizeof pull);                                                                   \
  find = bufferSize + bufferSize;                                                                 \
  if (find > length) {                                                                            \
    find = bufferSize;                                                                            \
    separately = 1;                                                                               \
  }                                                                                               \
  it->numerator = it->decimal = 0;                                                                \
  while (it->decimal < it->size) {                                                                \
    a = rio_sortNextRange(it);                                                                    \
    b = rio_sortNextRange(it);                                                                    \
    for (last = a.start, count = 1; count < find; last = index, count++) {                        \
      index = rio_sortLast(s, last, rio_sortRange(last + 1, a.end));                              \
      if (index == a.end) break;                                                                  \
    }                                                                                             \
    index = last;                                                                                 \
    if (count >= bufferSize || (p == 0 && count > buffer1.end - buffer1.start)) {                 \
      pull[p].range = rio_sortRange(a.start, b.end);                                              \
      pull[p].count = count;                                                                      \
      pull[p].from = index;                                                                       \
      pull[p].to = a.start;                                                                       \
    }                                                                                             \
    if (count >= bufferSize) {                                                                    \
      p = 1;                                                                                      \
      if (count == bufferSize + bufferSize) {                                                     \
        buffer1 = rio_sortRange(a.start, a.start + bufferSize);                                   \
        buffer2 = rio_sortRange(a.start + bufferSize, a.start + count);                           \
        break;                                                                                    \
      } else if (find == bufferSize + bufferSize) {                                               \
        buffer1 = rio_sortRange(a.start, a.start + count);                                        \
        find = bufferSize;                                                                        \
      } else if (separately) {                                                                    \
        buffer1 = rio_sortRange(a.start, a.start + count);                                        \
        separately = 0;                                                                           \
      } else {                                                                                    \
        buffer2 = rio_sortRange(a.start, a.start + count);                                        \
        break;                                                                                    \
      }                                                                                           \
    } else if (p == 0 && count > buffer1.end - buffer1.start) {                                   \
      buffer1 = rio_sortRange(a.start, a.start + count);                                          \
    }                                                                                             \
    for (last = b.end - 1, count = 1; count < find; last = index - 1, count++) {                  \
      index = rio_sortFirst(s, last, rio_sortRange(b.start, last));                               \
      if (index == b.start) break;                                                                \
    }                                                                                             \
    index = last;                                                                                 \
    if (count >= bufferSize || (p == 0 && count > buffer1.end - buffer1.start)) {                 \
      pull[p].range = rio_sortRange(a.start, b.end);                                              \
      pull[p].count = count;                                                                      \
      pull[p].from = index;                                                                       \
      pull[p].to = b.end;                                                                         \
    }                                                                                             \
    if (count >= bufferSize) {                                                                    \
      p = 1;                                                                                      \
      if (count == bufferSize + bufferSize) {                                                     \
        buffer1 = rio_sortRange(b.end - count, b.end - bufferSize);                               \
        buffer2 = rio_sortRange(b.end - bufferSize, b.end);                                       \
        break;                                                                                    \
      } else if (find == bufferSize + bufferSize) {                                               \
        buffer1 = rio_sortRange(b.end - count, b.end);                                            \
        find = bufferSize;                                                                        \
      } else if (separately) {                                                                    \
        buffer1 = rio_sortRange(b.end - count, b.end);                                            \
        separately = 0;                                                                           \
      } else {                                                                                    \
        if (pull[0].range.start == a.start) pull[0].range.end -= pull[1].count;                   \
        buffer2 = rio_sortRange(b.end - count, b.end);                                            \
        break;                                                                                    \
      }                                                                                           \
    } else if (p == 0 && count > buffer1.end - buffer1.start) {                                   \
      buffer1 = rio_sortRange(b.end - count, b.end);                                              \
    }                                                                                             \
  }                                                                                               \
  for (p = 0; p < 2; p++) {                                                                       \
    length = pull[p].count;                                                                       \
    if (pull[p].to < pull[p].from) {                                                              \
      index = pull[p].from;                                                                       \
      for (count = 1; count < length; count++) {                                                  \
        index = rio_sortFirst(                                                                    \
          s, index - 1, rio_sortRange(pull[p].to, pull[p].from - (count - 1))                     \
        );                                                                                        \
        range = rio_sortRange(index + 1, pull[p].from + 1);                                       \
        rio_sortRotate(s, range.end - range.start - count, range);                                \
        pull[p].from = index + count;                                                             \
      }                                                                                           \
    } else if (pull[p].to > pull[p].from) {                                                       \
      index = pull[p].from + 1;                                                                   \
      for (count = 1; count < length; count++) {                                                  \
        index = rio_sortLast(s, index, rio_sortRange(index, pull[p].to));                         \
        range = rio_sortRange(pull[p].from, index - 1);                                           \
        rio_sortRotate(s, count, range);                                                          \
        pull[p].from = index - 1 - count;                                                         \
      }                                                                                           \
    }                                                                                             \
  }                                                                                               \
  bufferSize = buffer1.end - buffer1.start;                                                       \
  blockSize = it->decimalStep / bufferSize + 1;                                                   \
  it->numerator = it->decimal = 0;                                                                \
  while (it->decimal < it->size) {                                                                \
    a = rio_sortNextRange(it);                                                                    \
    b = rio_sortNextRange(it);                                                                    \
    start = a.start;                                                                              \
    for (k = 0; k < 2; k++) {                                                                     \
      if (start != pull[k].range.start) continue;                                                 \
      if (pull[k].from > pull[k].to) {                                                            \
        a.start += pull[k].count;                                                                 \
      } else if (pull[k].from < pull[k].to) {                                                     \
        b.end -= pull[k].count;                                                                   \
      }                                                                                           \
    }                                                                                             \
    if (a.end == a.start || b.end == b.start) continue;                                           \
    if (rio_sortLess(s, b.end - 1, a.start)) {                                                    \
      rio_sortRotate(s, a.end - a.start, rio_sortRange(a.start, b.end));                          \
    } else if (rio_sortLess(s, a.end, a.end - 1)) {                                               \
      rio_sortBlocks(s, a, b, buffer1, buffer2, blockSize);                                       \
    }                                                                                             \
  }                                                                                               \
  rio_sortInsertion(s, buffer2);                                                                  \
  for (p = 0; p < 2; p++) {                                                                       \
    if (pull[p].from > pull[p].to) {                                                              \
      range = rio_sortRange(pull[p].range.start, pull[p].range.start + pull[p].count);            \
      while (range.end > range.start) {                                                           \
        index = rio_sortFirst(s, range.start, rio_sortRange(range.end, pull[p].range.end));       \
        amount = index - range.end;                                                               \
        rio_sortRotate(s, range.end - range.start, rio_sortRange(range.start, index));            \
        range.start += amount + 1;                                                                \
        range.end += amount;                                                                      \
      }                                                                                           \
    } else if (pull[p].from < pull[p].to) {                                                       \
      range = rio_sortRange(pull[p].range.end - pull[p].count, pull[p].range.end);                \
      while (range.end > range.start) {                                                           \
        index = rio_sortLast(s, range.end - 1, rio_sortRange(pull[p].range.start, range.start));  \
        amount = range.start - index;                                                             \
        rio_sortRotate(s, amount, rio_sortRange(index, range.end));                               \
        range.start -= amount;                                                                    \
        range.end -= amount + 1;                                                                  \
      }                                                                                           \
    }                                                                                             \
  }                                                                                               \
}                                                                                                 \
static int rio_sort(                                                                              \
  uint8_t *mem, uint32_t items, uint32_t n, uint32_t order, uint32_t orderLen, int indexed,       \
  const uint32_t *d                                                                               \
) {                                                                                               \
  rio_Sorter s;                                                                                   \
  rio_SortLevels it;                                                                              \
  uint32_t i, two = 1;                                                                            \
  if (indexed && orderLen != n) return 1;                                                         \
  s.mem = mem;                                                                                    \
  s.items = mem + items;                                                                          \
  s.order = indexed ? (uint32_t *)(void *)(mem + order) : 0;                                      \
  s.size = d[0];                                                                                  \
  s.keyCount = d[1];                                                                              \
  s.keys = d + 2;                                                                                 \
  for (i = 0; indexed && i < n; i++) s.order[i] = i;                                              \
  if (n < 8) {                                                                                    \
    rio_sortInsertion(&s, rio_sortRange(0, n));                                                   \
    return 0;                                                                                     \
  }                                                                                               \
  while (two <= n / 2) two += two;                                                                \
  it.size = n;                                                                                    \
  it.denominator = two / 4;                                                                       \
  it.numeratorStep = n % it.denominator;                                                          \
  it.decimalStep = n / it.denominator;                                                            \
  it.numerator = it.decimal = 0;                                                                  \
  while (it.decimal < n) rio_sortInsertion(&s, rio_sortNextRange(&it));                           \
  for (;;) {                                                                                      \
    rio_sortLevel(&s, &it);                                                                       \
    it.decimalStep += it.decimalStep;                                                             \
    it.numeratorStep += it.numeratorStep;                                                         \
    if (it.numeratorStep >= it.denominator) {                                                     \
      it.numeratorStep -= it.denominator;                                                         \
      it.decimalStep++;                                                                           \
    }                                                                                             \
    if (it.decimalStep >= n) break;                                                               \
  }                                                                                               \
  return 0;                                                                                       \
})

#define rio_SORT_CODE(...) __VA_ARGS__
#define rio_SORT_TEXT(...) #__VA_ARGS__

#endif
