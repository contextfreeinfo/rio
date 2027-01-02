// print.h - values as text, by their types' descriptors: log and format for structs, arrays,
// slices, builders, builder views and unions (see docs/spec/builtins.md#log).
//
// The compiler writes a descriptor of each type printed into the constants, the first time it is
// printed (rio_descriptor in builtins.c), and one instruction prints a value through it (logv and
// pushv), so a struct takes one instruction, not one for each field. The printer is written once,
// here, as a macro: vm.c compiles it, and aot.c puts its text in the C it writes. So it uses no
// names but its own, memcpy and rio_formatFloat, and it can't hold comments: its functions are
// described below.
//
// A descriptor is constant words, starting with its kind: a rio_Print_ value, plus rio_Print_text
// when its elements are bytes, printed as text. Then, by kind:
//   int, byte, float, bool, proc   nothing more
//   enum                           its names' first constant (values are 0 to n - 1), how many
//   struct                         its name (a string constant: address, length), its field count,
//                                  then each field's name, offset and descriptor
//   array                          its length, the element size and descriptor
//   slice, builder view            the element size and descriptor
//   builder                        the element size and descriptor, and its capacity
//   union                          how many types it lists, then each one's descriptor (0: nil)
//   bits                           a struct's bitfield: its first bit in the word, its bits
//                                  (negative: signed), and its value's descriptor (an enum's or a
//                                  Bool's; 0: Int)
//   range                          nothing more (a Range: first..=last)
//   ref                            its T's descriptor (a ?&T: nil, or its T; 0: not made, as ...)
// Constants are slots: a descriptor names its strings and other descriptors by slot number.
//
// rio_Out is where the text goes: out, from len, up to cap. capped is set for a log line, so long
// sequences show their first rio_Print_shown elements and long nested text its first
// rio_Print_textShown bytes. full is set once it runs out of room, and the rest is dropped. spec is
// the address of format's settings, or 0. A value is at an address in mem (structs, arrays,
// builders, unions), or is the words w0, w1, w2 themselves: a slice's address and length, or a
// builder view's address of its length, address of its data, and capacity.
//
// The printer's functions:
//   rio_utf8Len        how many bytes the UTF-8 character at s is, with n left, or 0 if they
//                      don't make one.
//   rio_outShown       text as shown, not as bytes: control bytes, 127 and bytes that aren't UTF-8
//                      as \xHH. In quoted text, also \n \t \r \0 \" \\ as Rio writes them; else
//                      line breaks, tabs and \r stay as they are.
//   rio_outQuoted      text inside a value: quoted, escaped as Rio writes it.
//   rio_printEnum      enum value v, of descriptor d: its name, or its number if it has none.
//   rio_bitsValue      a bitfield's value, of descriptor d, from the word at p: shifted down, a
//                      signed one's top bit spread.
//   rio_holdsOk        whether the value at p, of descriptor d, holds only what its type can:
//                      enums one of their values, Bools 0 or 1, unions one of their tags. unpack
//                      checks this, since bytes could hold anything.
//   rio_printElements  n elements of descriptor d's element type from address at: text, or
//                      {a, b, ...}, as source writes them.
//   rio_printAt        the value at address p, of descriptor d. An enum's values are 0 to n - 1.
//   rio_printValue     a value as logv and pushv have it: a slice's or builder view's words
//                      themselves, else its address.
//   rio_outFormatted   a value as format's settings say (pushf; see docs/spec/builtins.md#format),
//                      at the address spec: width, digits, places, base and textWidth, each 0 for
//                      as print does it. Text, Bools and enums use textWidth, numbers width. kind
//                      is 0 for an Int (w0), 1 for a Float (its bits, w0), 2 for a Bool (w0), 3
//                      for text (address w0, length w1). digits also puts zeros before a Float's
//                      whole part.
//   rio_parseNumber    text as a number, for s.toInt(base) and s.toFloat() (see
//                      docs/spec/builtins.md#conversions): a sign or none, digits, and nothing
//                      else, into *out (an Int, or a Float's bits); 0 if it isn't one. base is 2
//                      to 36 for an Int: base 10 within an Int's range, any other up to 32 bits
//                      (ffffffff is -1, as format writes it). base 0 is for a Float, with a
//                      literal's digits (1.5, 2e-3, 7), worked out as the lexer does. An exponent
//                      past 1000 gives inf or 0 anyway, so it stops counting there.
#ifndef rio_PRINT_H
#define rio_PRINT_H

#define rio_PRINT_KINDS                                                                          \
enum {                                                                                           \
  rio_Print_int = 1, rio_Print_byte, rio_Print_float, rio_Print_bool, rio_Print_proc,            \
  rio_Print_enum, rio_Print_struct, rio_Print_array, rio_Print_slice, rio_Print_builder,         \
  rio_Print_builderView, rio_Print_union, rio_Print_bits, rio_Print_range, rio_Print_ref,        \
  rio_Print_text = 256, rio_Print_shown = 10, rio_Print_textShown = 40, rio_Print_depth = 8,     \
};

#define rio_PRINTER(X) X(                                                                        \
typedef struct {                                                                                 \
  uint8_t *out;                                                                                  \
  uint32_t len, cap, spec;                                                                       \
  int capped, full;                                                                              \
} rio_Out;                                                                                       \
static uint32_t rio_printWord(const uint8_t *mem, uint32_t p) {                                  \
  uint32_t v;                                                                                    \
  memcpy(&v, mem + p, 4);                                                                        \
  return v;                                                                                      \
}                                                                                                \
static void rio_outBytes(rio_Out *o, const void *s, uint32_t n) {                                \
  if (n > o->cap - o->len) {                                                                     \
    n = o->cap - o->len;                                                                         \
    o->full = 1;                                                                                 \
  }                                                                                              \
  memcpy(o->out + o->len, s, n);                                                                 \
  o->len += n;                                                                                   \
}                                                                                                \
static void rio_outInt(rio_Out *o, int32_t v) {                                                  \
  char b[12];                                                                                    \
  int n = 0;                                                                                     \
  uint32_t u = v < 0 ? 0u - (uint32_t)v : (uint32_t)v;                                           \
  do {                                                                                           \
    b[11 - n++] = (char)('0' + u % 10);                                                          \
    u /= 10;                                                                                     \
  } while (u);                                                                                   \
  if (v < 0) b[11 - n++] = '-';                                                                  \
  rio_outBytes(o, b + 12 - n, (uint32_t)n);                                                      \
}                                                                                                \
static uint32_t rio_utf8Len(const uint8_t *s, uint32_t n) {                                      \
  uint32_t k, i;                                                                                 \
  uint8_t c = s[0], lo = 0x80, hi = 0xBF;                                                        \
  if (c < 0x80) return 1;                                                                        \
  k = c >= 0xC2 && c <= 0xDF ? 2 : c >= 0xE0 && c <= 0xEF ? 3 : c >= 0xF0 && c <= 0xF4 ? 4 : 0;  \
  if (!k || k > n) return 0;                                                                     \
  if (c == 0xE0) {                                                                               \
    lo = 0xA0;                                                                                   \
  } else if (c == 0xED) {                                                                        \
    hi = 0x9F;                                                                                   \
  } else if (c == 0xF0) {                                                                        \
    lo = 0x90;                                                                                   \
  } else if (c == 0xF4) {                                                                        \
    hi = 0x8F;                                                                                   \
  }                                                                                              \
  if (s[1] < lo || s[1] > hi) return 0;                                                          \
  for (i = 2; i < k; i++) {                                                                      \
    if (s[i] < 0x80 || s[i] > 0xBF) return 0;                                                    \
  }                                                                                              \
  return k;                                                                                      \
}                                                                                                \
static void rio_outShown(rio_Out *o, const uint8_t *s, uint32_t n, int quoted) {                 \
  uint32_t i = 0, k;                                                                             \
  while (i < n && !o->full) {                                                                    \
    char e[4];                                                                                   \
    uint8_t c = s[i];                                                                            \
    e[0] = 92;                                                                                   \
    if (quoted && (c == 10 || c == 9 || c == 13 || c == 0 || c == 34 || c == 92)) {              \
      e[1] = c == 10 ? 'n' : c == 9 ? 't' : c == 13 ? 'r' : c == 0 ? '0' : (char)c;              \
      rio_outBytes(o, e, 2);                                                                     \
      i++;                                                                                       \
    } else if (c == 10 || c == 9 || c == 13 || (c >= 32 && c < 127)) {                           \
      rio_outBytes(o, &c, 1);                                                                    \
      i++;                                                                                       \
    } else if (c >= 0x80 && (k = rio_utf8Len(s + i, n - i)) != 0) {                              \
      rio_outBytes(o, s + i, k);                                                                 \
      i += k;                                                                                    \
    } else {                                                                                     \
      e[1] = 'x';                                                                                \
      e[2] = "0123456789abcdef"[c >> 4];                                                         \
      e[3] = "0123456789abcdef"[c & 15];                                                         \
      rio_outBytes(o, e, 4);                                                                     \
      i++;                                                                                       \
    }                                                                                            \
  }                                                                                              \
}                                                                                                \
static void rio_outQuoted(rio_Out *o, const uint8_t *s, uint32_t n) {                            \
  uint32_t most = o->capped && n > rio_Print_textShown ? rio_Print_textShown : n;                \
  rio_outBytes(o, "\"", 1);                                                                      \
  rio_outShown(o, s, most, 1);                                                                   \
  if (most < n) rio_outBytes(o, "...", 3);                                                       \
  rio_outBytes(o, "\"", 1);                                                                      \
}                                                                                                \
static void rio_printAt(const uint8_t *mem, rio_Out *o, uint32_t d, uint32_t p, int depth);      \
static void rio_outFormatted(                                                                    \
  const uint8_t *mem, rio_Out *o, uint32_t spec, int kind, uint32_t w0, uint32_t w1              \
);                                                                                               \
static void rio_printEnum(const uint8_t *mem, rio_Out *o, uint32_t d, uint32_t v) {              \
  uint32_t names = rio_printWord(mem, (d + 1) * 4), n = rio_printWord(mem, (d + 2) * 4);         \
  if (v < n && o->spec) {                                                                        \
    rio_outFormatted(                                                                            \
      mem, o, o->spec, 3, rio_printWord(mem, (names + 2 * v) * 4),                               \
      rio_printWord(mem, (names + 2 * v + 1) * 4)                                                \
    );                                                                                           \
  } else if (v < n) {                                                                            \
    rio_outBytes(                                                                                \
      o, mem + rio_printWord(mem, (names + 2 * v) * 4),                                          \
      rio_printWord(mem, (names + 2 * v + 1) * 4)                                                \
    );                                                                                           \
  } else {                                                                                       \
    rio_outInt(o, (int32_t)v);                                                                   \
  }                                                                                              \
}                                                                                                \
static void rio_printBool(const uint8_t *mem, rio_Out *o, uint32_t v) {                          \
  if (o->spec) {                                                                                 \
    rio_outFormatted(mem, o, o->spec, 2, v, 0);                                                  \
  } else if (v) {                                                                                \
    rio_outBytes(o, "true", 4);                                                                  \
  } else {                                                                                       \
    rio_outBytes(o, "false", 5);                                                                 \
  }                                                                                              \
}                                                                                                \
static uint32_t rio_bitsValue(const uint8_t *mem, uint32_t d, uint32_t p) {                      \
  uint32_t at = rio_printWord(mem, d * 4 + 4), w = rio_printWord(mem, p);                        \
  int32_t bits = (int32_t)rio_printWord(mem, d * 4 + 8), width = bits < 0 ? -bits : bits;        \
  w = (w >> at) & ((1u << width) - 1);                                                           \
  if (bits < 0 && (w >> (width - 1) & 1)) w |= ~0u << width;                                     \
  return w;                                                                                      \
}                                                                                                \
static int rio_holdsOk(const uint8_t *mem, uint32_t d, uint32_t p) {                             \
  uint32_t k = d ? rio_printWord(mem, d * 4) & 255 : 0, n, i, e, size;                           \
  switch (k) {                                                                                   \
  case rio_Print_bool: return rio_printWord(mem, p) <= 1;                                        \
  case rio_Print_enum: return rio_printWord(mem, p) < rio_printWord(mem, (d + 2) * 4);           \
  case rio_Print_bits: {                                                                         \
    e = rio_printWord(mem, d * 4 + 12);                                                          \
    if (!e || (rio_printWord(mem, e * 4) & 255) != rio_Print_enum) return 1;                     \
    return rio_bitsValue(mem, d, p) < rio_printWord(mem, (e + 2) * 4);                           \
  }                                                                                              \
  case rio_Print_struct: {                                                                       \
    n = rio_printWord(mem, (d + 2) * 4);                                                         \
    for (i = 0; i < n; i++) {                                                                    \
      uint32_t f = d + 3 + 3 * i;                                                                \
      if (                                                                                       \
        !rio_holdsOk(mem, rio_printWord(mem, (f + 2) * 4), p + rio_printWord(mem, (f + 1) * 4))  \
      ) {                                                                                        \
        return 0;                                                                                \
      }                                                                                          \
    }                                                                                            \
    return 1;                                                                                    \
  }                                                                                              \
  case rio_Print_union: {                                                                        \
    i = rio_printWord(mem, p);                                                                   \
    if (i >= rio_printWord(mem, (d + 1) * 4)) return 0;                                          \
    e = rio_printWord(mem, (d + 2 + i) * 4);                                                     \
    return !e || rio_holdsOk(mem, e, p + 4);                                                     \
  }                                                                                              \
  case rio_Print_array: {                                                                        \
    n = rio_printWord(mem, (d + 1) * 4);                                                         \
    size = rio_printWord(mem, (d + 2) * 4);                                                      \
    e = rio_printWord(mem, (d + 3) * 4);                                                         \
    for (i = 0; i < n; i++) {                                                                    \
      if (!rio_holdsOk(mem, e, p + i * size)) return 0;                                          \
    }                                                                                            \
    return 1;                                                                                    \
  }                                                                                              \
  default: return 1;                                                                             \
  }                                                                                              \
}                                                                                                \
static void rio_printElements(                                                                   \
  const uint8_t *mem, rio_Out *o, uint32_t d, uint32_t at, uint32_t n, int depth                 \
) {                                                                                              \
  uint32_t k = rio_printWord(mem, d * 4), array = (k & 255) == rio_Print_array, i, shown;        \
  uint32_t size = rio_printWord(mem, (d + 1 + array) * 4);                                       \
  uint32_t e = rio_printWord(mem, (d + 2 + array) * 4);                                          \
  if (!e) {                                                                                      \
    rio_outBytes(o, "...", 3);                                                                   \
    return;                                                                                      \
  }                                                                                              \
  if (k & rio_Print_text) {                                                                      \
    if (depth) {                                                                                 \
      rio_outQuoted(o, mem + at, n);                                                             \
    } else if (o->spec) {                                                                        \
      rio_outFormatted(mem, o, o->spec, 3, at, n);                                               \
    } else if (o->capped) {                                                                      \
      rio_outShown(o, mem + at, n, 0);                                                           \
    } else {                                                                                     \
      rio_outBytes(o, mem + at, n);                                                              \
    }                                                                                            \
    return;                                                                                      \
  }                                                                                              \
  shown = o->capped && n > rio_Print_shown ? rio_Print_shown : n;                                \
  rio_outBytes(o, "{", 1);                                                                       \
  for (i = 0; i < shown && !o->full; i++) {                                                      \
    if (i) rio_outBytes(o, ", ", 2);                                                             \
    rio_printAt(mem, o, e, at + i * size, depth + 1);                                            \
  }                                                                                              \
  if (shown < n) {                                                                               \
    rio_outBytes(o, ", ... ", 6);                                                                \
    rio_outInt(o, (int32_t)(n - shown));                                                         \
    rio_outBytes(o, " more", 5);                                                                 \
  }                                                                                              \
  rio_outBytes(o, "}", 1);                                                                       \
}                                                                                                \
static void rio_printAt(const uint8_t *mem, rio_Out *o, uint32_t d, uint32_t p, int depth) {     \
  uint32_t k = rio_printWord(mem, d * 4), n, i;                                                  \
  if (o->full) return;                                                                           \
  if (depth > rio_Print_depth) {                                                                 \
    rio_outBytes(o, "...", 3);                                                                   \
    return;                                                                                      \
  }                                                                                              \
  switch (k & 255) {                                                                             \
  case rio_Print_int: {                                                                          \
    if (o->spec) {                                                                               \
      rio_outFormatted(mem, o, o->spec, 0, rio_printWord(mem, p), 0);                            \
    } else {                                                                                     \
      rio_outInt(o, (int32_t)rio_printWord(mem, p));                                             \
    }                                                                                            \
    return;                                                                                      \
  }                                                                                              \
  case rio_Print_byte: {                                                                         \
    if (o->spec) {                                                                               \
      rio_outFormatted(mem, o, o->spec, 0, mem[p], 0);                                           \
    } else {                                                                                     \
      rio_outInt(o, mem[p]);                                                                     \
    }                                                                                            \
    return;                                                                                      \
  }                                                                                              \
  case rio_Print_range: {                                                                        \
    uint32_t first = rio_printWord(mem, p), last = rio_printWord(mem, p + 4);                    \
    if (o->spec) {                                                                               \
      rio_outFormatted(mem, o, o->spec, 0, first, 0);                                            \
    } else {                                                                                     \
      rio_outInt(o, (int32_t)first);                                                             \
    }                                                                                            \
    rio_outBytes(o, "..=", 3);                                                                   \
    if (o->spec) {                                                                               \
      rio_outFormatted(mem, o, o->spec, 0, last, 0);                                             \
    } else {                                                                                     \
      rio_outInt(o, (int32_t)last);                                                              \
    }                                                                                            \
    return;                                                                                      \
  }                                                                                              \
  case rio_Print_bits: {                                                                         \
    uint32_t w = rio_bitsValue(mem, d, p), e = rio_printWord(mem, d * 4 + 12);                   \
    uint32_t ek = e ? rio_printWord(mem, e * 4) & 255 : 0;                                       \
    if (ek == rio_Print_enum) {                                                                  \
      rio_printEnum(mem, o, e, w);                                                               \
    } else if (ek == rio_Print_bool) {                                                           \
      rio_printBool(mem, o, w);                                                                  \
    } else if (o->spec) {                                                                        \
      rio_outFormatted(mem, o, o->spec, 0, w, 0);                                                \
    } else {                                                                                     \
      rio_outInt(o, (int32_t)w);                                                                 \
    }                                                                                            \
    return;                                                                                      \
  }                                                                                              \
  case rio_Print_float: {                                                                        \
    char b[40];                                                                                  \
    float f;                                                                                     \
    uint32_t w = rio_printWord(mem, p);                                                          \
    if (o->spec) {                                                                               \
      rio_outFormatted(mem, o, o->spec, 1, w, 0);                                                \
      return;                                                                                    \
    }                                                                                            \
    memcpy(&f, &w, 4);                                                                           \
    rio_outBytes(o, b, (uint32_t)rio_formatFloat(b, f));                                         \
    return;                                                                                      \
  }                                                                                              \
  case rio_Print_bool: {                                                                         \
    rio_printBool(mem, o, rio_printWord(mem, p));                                                \
    return;                                                                                      \
  }                                                                                              \
  case rio_Print_proc: {                                                                         \
    rio_outBytes(o, "proc", 4);                                                                  \
    return;                                                                                      \
  }                                                                                              \
  case rio_Print_ref: {                                                                          \
    uint32_t at = rio_printWord(mem, p), e = rio_printWord(mem, (d + 1) * 4);                    \
    if (!at) {                                                                                   \
      rio_outBytes(o, "nil", 3);                                                                 \
    } else if (!e) {                                                                             \
      rio_outBytes(o, "...", 3);                                                                 \
    } else {                                                                                     \
      rio_printAt(mem, o, e, at, depth + 1);                                                     \
    }                                                                                            \
    return;                                                                                      \
  }                                                                                              \
  case rio_Print_enum: {                                                                         \
    rio_printEnum(mem, o, d, rio_printWord(mem, p));                                             \
    return;                                                                                      \
  }                                                                                              \
  case rio_Print_struct: {                                                                       \
    uint32_t name = rio_printWord(mem, (d + 1) * 4);                                             \
    n = rio_printWord(mem, (d + 2) * 4);                                                         \
    rio_outBytes(o, mem + rio_printWord(mem, name * 4), rio_printWord(mem, (name + 1) * 4));     \
    rio_outBytes(o, "{", 1);                                                                     \
    for (i = 0; i < n && !o->full; i++) {                                                        \
      uint32_t f = d + 3 + 3 * i, fieldName = rio_printWord(mem, f * 4);                         \
      if (i) rio_outBytes(o, ", ", 2);                                                           \
      rio_outBytes(                                                                              \
        o, mem + rio_printWord(mem, fieldName * 4), rio_printWord(mem, (fieldName + 1) * 4)      \
      );                                                                                         \
      rio_outBytes(o, " = ", 3);                                                                 \
      rio_printAt(                                                                               \
        mem, o, rio_printWord(mem, (f + 2) * 4), p + rio_printWord(mem, (f + 1) * 4), depth + 1  \
      );                                                                                         \
    }                                                                                            \
    rio_outBytes(o, "}", 1);                                                                     \
    return;                                                                                      \
  }                                                                                              \
  case rio_Print_union: {                                                                        \
    uint32_t tag = rio_printWord(mem, p), member;                                                \
    n = rio_printWord(mem, (d + 1) * 4);                                                         \
    member = tag < n ? rio_printWord(mem, (d + 2 + tag) * 4) : 0;                                \
    if (member) {                                                                                \
      rio_printAt(mem, o, member, p + 4, depth);                                                 \
    } else {                                                                                     \
      rio_outBytes(o, "nil", 3);                                                                 \
    }                                                                                            \
    return;                                                                                      \
  }                                                                                              \
  case rio_Print_array: {                                                                        \
    rio_printElements(mem, o, d, p, rio_printWord(mem, (d + 1) * 4), depth);                     \
    return;                                                                                      \
  }                                                                                              \
  case rio_Print_slice: {                                                                        \
    rio_printElements(mem, o, d, rio_printWord(mem, p), rio_printWord(mem, p + 4), depth);       \
    return;                                                                                      \
  }                                                                                              \
  case rio_Print_builder: {                                                                      \
    uint32_t cap = rio_printWord(mem, (d + 3) * 4);                                              \
    n = rio_printWord(mem, p);                                                                   \
    rio_printElements(mem, o, d, p + 4, n < cap ? n : cap, depth);                               \
    return;                                                                                      \
  }                                                                                              \
  case rio_Print_builderView: {                                                                  \
    uint32_t cap = rio_printWord(mem, p + 8);                                                    \
    n = rio_printWord(mem, rio_printWord(mem, p));                                               \
    rio_printElements(mem, o, d, rio_printWord(mem, p + 4), n < cap ? n : cap, depth);           \
    return;                                                                                      \
  }                                                                                              \
  }                                                                                              \
}                                                                                                \
static void rio_printValue(                                                                      \
  const uint8_t *mem, rio_Out *o, uint32_t d, uint32_t w0, uint32_t w1, uint32_t w2              \
) {                                                                                              \
  uint32_t k = rio_printWord(mem, d * 4) & 255, n;                                               \
  if (k == rio_Print_slice) {                                                                    \
    rio_printElements(mem, o, d, w0, w1, 0);                                                     \
  } else if (k == rio_Print_builderView) {                                                       \
    n = rio_printWord(mem, w0);                                                                  \
    rio_printElements(mem, o, d, w1, n < w2 ? n : w2, 0);                                        \
  } else {                                                                                       \
    rio_printAt(mem, o, d, w0, 0);                                                               \
  }                                                                                              \
}                                                                                                \
static void rio_outPad(rio_Out *o, int32_t n) {                                                  \
  while (n-- > 0 && !o->full) rio_outBytes(o, " ", 1);                                           \
}                                                                                                \
static void rio_outFormatted(                                                                    \
  const uint8_t *mem, rio_Out *o, uint32_t spec, int kind, uint32_t w0, uint32_t w1              \
) {                                                                                              \
  int32_t width = (int32_t)rio_printWord(mem, spec);                                             \
  int32_t digits = (int32_t)rio_printWord(mem, spec + 4);                                        \
  int32_t places = (int32_t)rio_printWord(mem, spec + 8);                                        \
  int32_t base = (int32_t)rio_printWord(mem, spec + 12), n = 0, k = 0, at;                       \
  char b[96], t[72];                                                                             \
  const uint8_t *s = (const uint8_t *)b;                                                         \
  uint32_t len, u;                                                                               \
  if (kind >= 2) width = (int32_t)rio_printWord(mem, spec + 16);                                 \
  if (digits > 64) digits = 64;                                                                  \
  if (kind == 3) {                                                                               \
    s = mem + w0;                                                                                \
    len = w1;                                                                                    \
  } else if (kind == 2) {                                                                        \
    len = w0 ? 4u : 5u;                                                                          \
    memcpy(b, w0 ? "true" : "false", len);                                                       \
  } else if (kind == 0) {                                                                        \
    if (base < 2 || base > 16) base = 10;                                                        \
    u = base == 10 && (int32_t)w0 < 0 ? 0u - w0 : w0;                                            \
    if (base == 10 && (int32_t)w0 < 0) b[n++] = '-';                                             \
    do {                                                                                         \
      t[k++] = "0123456789abcdef"[u % (uint32_t)base];                                           \
      u /= (uint32_t)base;                                                                       \
    } while (u);                                                                                 \
    while (k < digits) t[k++] = '0';                                                             \
    while (k) b[n++] = t[--k];                                                                   \
    len = (uint32_t)n;                                                                           \
  } else {                                                                                       \
    float f;                                                                                     \
    double v, scale = 1;                                                                         \
    memcpy(&f, &w0, 4);                                                                          \
    v = f < 0 ? -(double)f : (double)f;                                                          \
    if (places > 9) places = 9;                                                                  \
    for (k = 0; k < places; k++) scale *= 10;                                                    \
    if (places > 0 && f == f && v * scale < 1e18) {                                              \
      uint64_t q = (uint64_t)(v * scale + 0.5);                                                  \
      uint64_t whole = q / (uint64_t)scale, part = q % (uint64_t)scale;                          \
      if (f < 0 && q) b[n++] = '-';                                                              \
      k = 0;                                                                                     \
      do {                                                                                       \
        t[k++] = (char)('0' + whole % 10);                                                       \
        whole /= 10;                                                                             \
      } while (whole);                                                                           \
      while (k < digits) t[k++] = '0';                                                           \
      while (k) b[n++] = t[--k];                                                                 \
      b[n++] = '.';                                                                              \
      for (k = places - 1; k >= 0; k--) {                                                        \
        b[n + k] = (char)('0' + part % 10);                                                      \
        part /= 10;                                                                              \
      }                                                                                          \
      n += places;                                                                               \
    } else {                                                                                     \
      n = rio_formatFloat(b, f);                                                                 \
      at = b[0] == '-';                                                                          \
      for (k = at; k < n && b[k] >= '0' && b[k] <= '9'; k++) {}                                  \
      if (k > at && k - at < digits) {                                                           \
        int32_t more = digits - (k - at);                                                        \
        memmove(b + at + more, b + at, (size_t)(n - at));                                        \
        memset(b + at, '0', (size_t)more);                                                       \
        n += more;                                                                               \
      }                                                                                          \
    }                                                                                            \
    len = (uint32_t)n;                                                                           \
  }                                                                                              \
  if (width > 0) rio_outPad(o, width - (int32_t)len);                                            \
  rio_outBytes(o, s, len);                                                                       \
  if (width < 0) rio_outPad(o, -width - (int32_t)len);                                           \
}                                                                                                \
static int rio_parseNumber(const uint8_t *s, uint32_t n, int base, uint32_t *out) {              \
  uint32_t i = 0, v = 0, digits = 0;                                                             \
  int negative = 0, k, x = 0, down = 0;                                                          \
  double d = 0, scale = 1;                                                                       \
  if (n && (s[0] == '-' || s[0] == '+')) negative = s[i++] == '-';                               \
  for (; i < n; i++, digits++) {                                                                 \
    k = s[i] >= '0' && s[i] <= '9' ? s[i] - '0' :                                                \
      (s[i] | 32) >= 'a' && (s[i] | 32) <= 'z' ? (s[i] | 32) - 'a' + 10 : 99;                    \
    if (k >= (base ? base : 10)) break;                                                          \
    if (!base) {                                                                                 \
      d = d * 10 + k;                                                                            \
    } else if ((uint64_t)v * (uint32_t)base + (uint32_t)k > 0xFFFFFFFFu) {                       \
      return 0;                                                                                  \
    } else {                                                                                     \
      v = v * (uint32_t)base + (uint32_t)k;                                                      \
    }                                                                                            \
  }                                                                                              \
  if (!digits) return 0;                                                                         \
  if (base) {                                                                                    \
    if (i < n || (base == 10 && v > (negative ? 0x80000000u : 0x7FFFFFFFu))) return 0;           \
    *out = negative ? 0u - v : v;                                                                \
    return 1;                                                                                    \
  }                                                                                              \
  if (i + 1 < n && s[i] == '.' && s[i + 1] >= '0' && s[i + 1] <= '9') {                          \
    for (i++; i < n && s[i] >= '0' && s[i] <= '9'; i++) d += (s[i] - '0') * (scale /= 10);       \
  }                                                                                              \
  if (i < n && (s[i] | 32) == 'e') {                                                             \
    if (++i < n && (s[i] == '-' || s[i] == '+')) down = s[i++] == '-';                           \
    if (i >= n || s[i] < '0' || s[i] > '9') return 0;                                            \
    for (; i < n && s[i] >= '0' && s[i] <= '9'; i++) {                                           \
      if (x < 1000) x = x * 10 + (s[i] - '0');                                                   \
    }                                                                                            \
    while (x--) d = down ? d / 10 : d * 10;                                                      \
  }                                                                                              \
  if (i < n) return 0;                                                                           \
  {                                                                                              \
    float f = (float)d;                                                                          \
    if (negative) f = -f;                                                                        \
    memcpy(out, &f, 4);                                                                          \
  }                                                                                              \
  return 1;                                                                                      \
}                                                                                                \
)

#define rio_PRINT_CODE(...) __VA_ARGS__
#define rio_PRINT_TEXT(...) #__VA_ARGS__
#define rio_PRINT_STRING(m) rio_PRINT_TEXT(m)

#endif
