/* error reporting tests: each snippet must fail with exactly this kind, position and message */
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <string.h>
#include "rio.h"

static unsigned char mem[1 << 20];
static rio_Instr code[4096];
static rio_Vm vm;

typedef struct {
  const char *src, *def, *defval; /* optional -D */
  uint32_t memsize;               /* 0 = all of mem */
  int kind, line, col, len;       /* line/col/len -1 = don't check */
  const char *msg;                /* substring of the message */
} Case;

/* 200 lines of code: with a big global in a small memory, its code moves into place over the compiler's
   own state (rio_finish), which must be read first */
#define X10 "  x += 1\n  x += 1\n  x += 1\n  x += 1\n  x += 1\n  x += 1\n  x += 1\n  x += 1\n  x += 1\n  x += 1\n"
#define X200 X10 X10 X10 X10 X10 X10 X10 X10 X10 X10 X10 X10 X10 X10 X10 X10 X10 X10 X10 X10
#define FINISH_OVER(n) {"a: Blob[" #n "]\nf :: proc(x: Int) -> Int\n" X200 "  return x\nend\nassert(f(0) == 200)\n", 0, 0, 65536, rio_ErrorKind_none, 0, 0, 0, ""}

static const Case cases[] = {
  FINISH_OVER(56000), FINISH_OVER(57000), FINISH_OVER(58000), FINISH_OVER(59000),
  /* compile errors point at the token at fault */
  {"x := 1\ny := x + nope\n", 0, 0, 0, rio_ErrorKind_compile, 2, 10, 4, "undefined name"},
  /* a type parameter named as a type in scope would hide it: an error, on the parameter */
  {"Count :: Int\nf :: proc[Count](x: Count) -> Count\n  return x\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, 11, 5, "type parameter Count hides the type Count"},
  {"f :: proc[T, Int](x: T, y: Int)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 1, 14, 3, "type parameter Int hides the type Int"},
  {"Count :: Int\nS :: struct[Count]\n  x: Count\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, 13, 5, "type parameter Count hides the type Count"},
  {"Count :: Int\nLess :: (proc[Count](a, b: &Count) -> Bool)\n", 0, 0, 0, rio_ErrorKind_compile, 2, 15, 5, "type parameter Count hides the type Count"},
  {"P :: struct\n  x: Int\nend\nf :: proc[P](x: P)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 4, 11, 1, "type parameter P hides the type P"},
  {"f :: proc[T](xs: []T) -> Int\n  return xs.len()\nend\ng :: proc[T](xs: []T) -> Int\n  return f(xs)\nend\nS :: struct[T]\n  xs: []T\nend\nS.count :: proc[T]() -> Int do return self.xs.len()\nys := [_]Int{1, 2}\nassert(g(ys[]) == 2 and S[Int]{xs = ys[]}.count() == 2)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  /* an index out of bounds says the index and the length */
  {"xs: [1000]Int\ni := 1000\nxs[i] += 1\n", 0, 0, 0, rio_ErrorKind_runtime, 3, 0, 0, "index 1000 out of bounds (length 1000)"},
  {"xs: [4]Int\ni := -1\nlog(xs[i])\n", 0, 0, 0, rio_ErrorKind_runtime, 3, 0, 0, "index -1 out of bounds (length 4)"},
  {"xs: [3]Int\nlog(xs[3])\n", 0, 0, 0, rio_ErrorKind_compile, 2, 8, 1, "index 3 out of bounds (length 3)"},
  /* an error about a value goes on the value, not the token after it: an argument, a field's value, an
     index, an assigned place; a call's argument count goes on its ')' */
  {"F :: (proc(a, b: &Int) -> Int)\nf: F\nx := 1\ny := f(x, &x)\n", 0, 0, 0, rio_ErrorKind_compile, 4, 8, 1, "this parameter is a reference: pass &x"},
  {"f :: proc(a: Int)\nend\nf(1 + 2.0)\n", 0, 0, 0, rio_ErrorKind_compile, 3, 3, 7, "type mismatch"},
  {"S :: struct\n  a: Int\nend\ns := S{a = \"x\"}\n", 0, 0, 0, rio_ErrorKind_compile, 4, 12, 3, "type mismatch"},
  {"xs: [2]Int\ny := xs[1.0 + 2.0]\n", 0, 0, 0, rio_ErrorKind_compile, 2, 9, 9, "index must be Int"},
  {"X :: 1\nX = 2\n", 0, 0, 0, rio_ErrorKind_compile, 2, 1, 1, "cannot assign"},
  {"f :: proc(a, b: Int) -> Int\n  return a\nend\nx := f(1)\n", 0, 0, 0, rio_ErrorKind_compile, 4, 9, 1, "wrong number of arguments"},
  {"x: Nope = 1\n", 0, 0, 0, rio_ErrorKind_compile, 1, 4, 4, "type expected"},
  {"v := 3\nif v\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, 4, 1, "condition must be Bool"},
  {"s := \"abc\"\ns[0] = 1\n", 0, 0, 0, rio_ErrorKind_compile, 2, 1, 4, "cannot assign"},
  {"f :: proc(n: Int) -> Int\n  return f(n)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, 10, 1, "recursion is not allowed"},
  {"b := hexBlob(\"abc\")\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "odd number of hex digits"},
  {"b := hexBlob(\"0g\")\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "only hex digits"},
  {"s := \"ab\"\nb := hexBlob(s)\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "string literal"},
  {"V :: struct\n  x: Float\nend\nv := V{1}\n", 0, 0, 0, rio_ErrorKind_compile, 4, 8, 1, "must be named"},
  {"V :: struct\n  x: Float\nend\nv := V{x = 1, x = 2}\n", 0, 0, 0, rio_ErrorKind_compile, 4, 15, 1, "field set twice"},
  {"V :: struct\n  x, y: Int\nend\na := V{x = 1}\nv := V{y = 2, ...a}\n", 0, 0, 0, rio_ErrorKind_compile, 5, 15, 1, "...x goes first: the fields after it change the copy"},
  {"V :: struct\n  x: Int\nend\nW :: struct\n  x: Int\nend\nw := W{x = 1}\nv := V{...w}\n", 0, 0, 0, rio_ErrorKind_compile, 8, 11, 1, "type mismatch: ...x copies a value of the literal's own type"},
  {"V :: struct\n  x, y: Int\nend\na := V{x = 1}\nv := V{...a, y = 1, y = 2}\n", 0, 0, 0, rio_ErrorKind_compile, 5, 21, 1, "field set twice"},
  {"V :: struct\n  x: Int\nend\na := V{x = 1}\nv := V{..a}\n", 0, 0, 0, rio_ErrorKind_compile, 5, 10, 1, "a copy to start from is ...x"},
  {"V :: struct\n  s: String\nend\nf :: proc() -> V\n  b: Blob[4]\n  q := V{s = b[].asString()}\n  return {...q}\nend\n", 0, 0, 0, rio_ErrorKind_compile, 7, 10, 6, "this holds a view of the proc's own memory"},
  {"for i in 0..<3\n  break\nend\nbreak\n", 0, 0, 0, rio_ErrorKind_compile, 4, 1, 5, "not inside a loop"},
  {"a: for i in 0..<3\n  for j in 0..<3\n    break b\n  end\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, 11, 1, "no loop with this label"},
  {"a: for i in 0..<3\n  a: for j in 0..<3\n  end\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, 3, 1, "a loop with this label is already open"},
  {"a: for i in 0..<3\nend\nf :: proc()\n  for\n    break a\n  end\nend\n", 0, 0, 0, rio_ErrorKind_compile, 5, 11, 1, "no loop with this label"},
  {"for c in \"abc\"\n  c = 1\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, 3, 1, "cannot assign"},
  {"for x, i in 0..<3\nend\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "a range loop has no index"},
  {"n := 3\nfor x in n\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "for needs a range, array, slice or builder"},
  {"xs: [2]Int\nfor x, in xs\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, 8, 2, "index name expected"},
  {"xs: [2]Int\nfor x, i on xs\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, 10, 2, "'in' expected"},
  /* class: a word only after ::, ending its line (or before its [T]); * marks a class's exported fields, not a struct's */
  {"S :: struct\n  a*: Int\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, 4, 1, "a struct's fields are all public: * exports a class's field"},
  {"f :: proc(a*: Int)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "':' expected"},
  {"f :: proc()\n  B :: class\n    a: Int\n  end\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, 8, -1, "classes must be top-level"},
  {"class := 2\nT :: struct\n  class: Int\nend\nt := T{class = class}\nassert(t.class == 2)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"B :: class\n  a*, b: Int\nend\nB.sum :: proc() -> Int do return self.a + self.b\nx := B{a = 1, b = 2}\n{b} := x\nassert(x.sum() == 3 and b == 2)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  /* a field's marks (static, *) stay with it when a later field's type makes fields of its own */
  {"S :: struct\n  s: static String\n  f: proc(Int, Int, Int, Int) -> Bool\nend\nkept: String\nput :: proc(v: S)\n  kept = v.s\nend\nput(S{s = \"x\"})\nassert(kept == \"x\")\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"xs: [2]Int\nfor &x in xs\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, 5, 1, "for x in xs gives the elements themselves (changing x changes xs): drop the &"},
  /* do: one-line blocks, and blocks for names */
  {"if true do if true do log(1)\n", 0, 0, 0, rio_ErrorKind_compile, 1, 12, -1, "one-line blocks don't nest"},
  {"for i in 0..<3 do if i == 1 do break\n", 0, 0, 0, rio_ErrorKind_compile, 1, 19, -1, "one-line blocks don't nest"},
  {"if true do\n", 0, 0, 0, rio_ErrorKind_compile, 1, 9, -1, "a statement follows do"},
  {"x := 1 do log(x)\n", 0, 0, 0, rio_ErrorKind_compile, 1, 8, -1, "do follows if, for, proc, case or else"},
  {"do log(1)\n", 0, 0, 0, rio_ErrorKind_compile, 1, 4, -1, "a do block starts on a line of its own"},
  {"switch 1 do\n", 0, 0, 0, rio_ErrorKind_compile, 1, 10, -1, "a switch's cases start lines of their own"},
  {"switch 1\ncase 1 do log(1)\nlog(2)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, 1, -1, "a one-line case or else has just its line"},
  {"if true do log(1)\nelse\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, 1, -1, "a one-line if has no case or else"},
  {"if true do log(1); log(2)\n", 0, 0, 0, rio_ErrorKind_compile, 1, 18, -1, "a one-line block holds one statement"},
  {"f :: proc() -> Int do log(1)\n", 0, 0, 0, rio_ErrorKind_compile, 1, 20, -1, "missing return"},
  {"do\n  x := 1\nend\nlog(x)\n", 0, 0, 0, rio_ErrorKind_compile, 4, 5, -1, "undefined name"},
  /* a module's top level: each name declared once (procs may hide a global, and blocks a name) */
  {"a := 1\nb := 2\na := 3\n", 0, 0, 0, rio_ErrorKind_compile, 3, 1, -1, "declared already, at this module's top level"},
  {"f :: proc()\nend\nf := 1\n", 0, 0, 0, rio_ErrorKind_compile, 3, 1, -1, "declared already, at this module's top level"},
  {"N :: 4\nT :: struct\n  a: Int\nend\nN :: struct\n  b: Int\nend\n", 0, 0, 0, rio_ErrorKind_compile, 5, 1, -1, "declared already, at this module's top level"},
  /* a local can't hide another still in scope (a parameter too); a global or builtin, it may */
  {"f :: proc()\n  x := 1\n  x := 2\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, 3, -1, "declared already, as a local still in scope"},
  {"f :: proc(n: Int)\n  if n > 0\n    n := 2\n  end\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, 5, -1, "declared already, as a local still in scope"},
  {"for i in 0..<2\n  for i in 0..<2\n  end\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, 3, -1, "declared already, as a local still in scope"},
  {"x := 1\nf :: proc()\n  x := 2\n  max := 3\n  for i in 0..<x do log(i)\n  for i in 0..<max do log(i)\nend\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  /* name :: native proc: native code it must be, checked as it's compiled (on every machine): math, memory
     (arrays, fields), calls to native procs and host procs; not strings and the like, nor calls to procs
     that aren't native, each said where; native still a name anywhere else */
  {"f :: native proc(x: Int) -> Int do return x * 2\nassert(f(3) == 6)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"xs: [4]Int\nf :: native proc(i: Int) -> Int\n  xs[i] = i * 3\n  return xs[i] + 1\nend\nassert(f(2) == 7)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"P :: struct\n  x: Int\nend\nP.twice :: native proc() -> Int do return self.x * 2\nP.one :: static native proc() -> Int do return 1\np := P{x = 4}\nassert(p.twice() + P.one() == 9)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"g :: native proc(x: Int) -> Int do return x + 1\nf :: native proc(x: Int) -> Int do return g(x) * 2\nassert(f(1) == 4)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"native := 3\nnative :: proc() -> Int do return 1\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, ""},
  {"native := 3\nassert(native == 3)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"h :: callback proc(x: Int) -> Int do return x\nf :: native proc() -> Int\n  q := h\n  return q(2)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "native proc: this can't be native code"}, /* (a proc value's call) */
  {"f :: native proc() -> Int\n  t := \"hi\"\n  return t.len()\nend\nassert(f() == 2)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""}, /* (a string's length: memory) */
  /* whole values are native code, big ones too (copied in memory: copy, done in C, rio_jitOp; a small one in
     slots, made or passed: movn), as are small whole arrays stored into memory, as Rinc's floor demo did,
     and whole arrays' math (they once said what to do instead: a value at a time) */
  {"M :: struct\n  xs: [30]Int\nend\nf :: native proc(b: M) -> Int\n  c: M = b\n  c.xs[3] += 1\n  return c.xs[3]\nend\nm: M\nm.xs[3] = 4\nassert(f(m) == 5 and m.xs[3] == 4)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"xs: [8][2]Int\nf :: native proc(i: Int, a: Int)\n  xs[i] = {a, a + 1}\n  xs[0] = xs[i]\nend\nf(3, 5)\nassert(xs[0].y == 6)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"f :: native proc(k: Int) -> Int\n  a: [8]Int\n  for i in 0..<8 do a[i] = i\n  b := a * k + a\n  b /= 2\n  return b[7]\nend\nassert(f(3) == 14)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  /* (what it is that can't be native, said, at its line, with what to do instead where there's a way: a proc value's call) */
  {"h :: callback proc(x: Int) -> Int do return x\nf :: native proc() -> Int\n  q := h\n  return q(2)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "native proc: this can't be native code: a proc value called"},
  {"g :: proc(x: Int) -> Int do return x\nf :: native proc(x: Int) -> Int\n  y := x + 1\n  return g(y)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "native proc: it calls a proc that isn't native"},
  {"B :: struct\n  h: Int\nend\nf :: proc(b: &B)\nend\nv: B\nf(v)\n", 0, 0, 0, rio_ErrorKind_compile, 7, 3, 1, "this parameter is a reference: pass &x"},
  {"L :: struct\n  t: [9]String\nend\nf :: proc(l: L) -> String\n  return l.t[0]\nend\nx: L\nlog(f(x))\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  /* maybes: ?T */
  {"x: ??Int\n", 0, 0, 0, rio_ErrorKind_compile, 1, 6, -1, "this can already be nil"},
  {"U :: union\n  nil\n  Int\nend\nx: ?U\n", 0, 0, 0, rio_ErrorKind_compile, 5, 5, -1, "this can already be nil"},
  {"x: ?Int = 2\nlog(x + 1)\n", 0, 0, 0, rio_ErrorKind_compile, 2, 10, -1, "this may be nil: check first"},
  {"f :: proc(n: Int) -> Int\n  return n\nend\nx: ?Int = 2\nlog(f(x))\n", 0, 0, 0, rio_ErrorKind_compile, 5, 7, 1, "this may be nil: check first"},
  {"x: ?Int\nswitch x\ncase nil\n  log(1)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 5, 1, -1, "this switch has no case for Int"},
  {"x: ?Int = 3.5\n", 0, 0, 0, rio_ErrorKind_compile, 1, 11, -1, "type mismatch"},
  /* views passed in are borrowed: kept past the call, they'd maybe view the caller's own memory; a call's result views what went in */
  {"g := \"\"\nkeep :: proc(s: String)\n  g = s\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, 7, -1, "came in as a parameter"},
  {"g := \"\"\nkeep :: proc(s: String)\n  t := s\n  g = t\nend\n", 0, 0, 0, rio_ErrorKind_compile, 4, 7, -1, "came in as a parameter"},
  {"g := \"\"\nid :: proc(s: String) -> String\n  return s[1..]\nend\nf :: proc()\n  b: Blob[8]\n  g = id(b[].asString())\nend\n", 0, 0, 0, rio_ErrorKind_compile, 7, 7, 18, "view of the proc's own memory would outlive the call"},
  {"g := \"\"\nid :: proc(s: String) -> String\n  return s[1..]\nend\nf :: proc(s: String)\n  g = id(s)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 6, 7, 5, "came in as a parameter"},
  {"g: []Int\nkeep :: proc(xs: []Int)\n  g = xs\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, 7, -1, "came in as a parameter"},
  /* static views (docs/spec/types.md#static-views): claimed in the signature, checked at each call and store */
  {"g := \"\"\nkeep :: proc(s: static String)\n  g = s\nend\nkeep(\"abc\")\nh := \"xyz\"\nkeep(h)\nf :: proc(t: static String) do keep(t)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"g := \"\"\nkeep :: proc(s: static String)\n  g = s\nend\nf :: proc()\n  b: Blob[4]\n  keep(b[].asString())\nend\n", 0, 0, 0, rio_ErrorKind_compile, 7, -1, -1, "a static parameter"},
  {"g := \"\"\nkeep :: proc(s: static String)\n  g = s\nend\nf :: proc(t: String) do keep(t)\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "a static parameter"},
  {"f :: proc(n: static Int)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "static is for a view"},
  {"f :: proc(s: static &String)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "static is for a view"},
  {"g := \"\"\nkeep :: proc(s: static String)\n  g = s\nend\nk := keep\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "can't be a proc value yet"},
  {"S :: struct\n  name: static String\nend\ng := \"\"\nf :: proc(s: S) do g = s.name\nh :: proc() -> String\n  s := S{name = \"x\"}\n  return s.name\nend\nk: S\nk.name = \"y\"\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"S :: struct\n  name: static String\nend\nf :: proc(t: String)\n  s: S\n  s.name = t\nend\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "this field is static"},
  {"S :: struct\n  name: static String\nend\nf :: proc()\n  b: Blob[4]\n  s := S{name = b[].asString()}\nend\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "this field is static"},
  {"S :: struct\n  n: static Int\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "static is for a view"},
  {"g := \"\"\nname :: proc(s: String) -> static String\n  if s.len() > 2 do return \"long\"\n  return \"short\"\nend\nf :: proc(s: String) do g = name(s)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"id :: proc(s: String) -> static String\n  return s\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "result is static"},
  {"f :: proc() -> static String\n  b: Blob[4]\n  return b[].asString()\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "this returns a view of the proc's own memory"},
  {"B :: struct\n  xs: [4]Int\nend\ng: []Int\nB.keep :: proc(self: static) do g = self.xs[]\nb: B\nb.keep()\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"B :: struct\n  xs: [4]Int\nend\ng: []Int\nB.keep :: proc() do g = self.xs[]\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "came in as a parameter"},
  {"B :: struct\n  xs: [4]Int\nend\ng: []Int\nB.keep :: proc(self: static) do g = self.xs[]\nf :: proc()\n  l: B\n  l.keep()\nend\n", 0, 0, 0, rio_ErrorKind_compile, 8, -1, -1, "self: static"},
  {"B :: struct\n  xs: [4]Int\nend\ng: []Int\nB.keep :: proc(self: static) do g = self.xs[]\nf :: proc(p: &B) do p.keep()\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "self: static"},
  {"f :: proc(self: static)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "self: static is a method"},
  {"G :: struct[T]\n  items: static []T\nend\ng: []Int\nxs: [3]Int\nf :: proc(b: G[Int]) do g = b.items\nk := G{items = xs[]}\nf(k)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"G :: struct[T]\n  items: static []T\nend\nf :: proc()\n  ys: [3]Int\n  k := G{items = ys[]}\nend\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "this field is static"},
  {"B :: struct\n  h: Int\nend\nf :: proc(b: &B)\nend\nv: B\nf(&v.h)\n", 0, 0, 0, rio_ErrorKind_compile, 7, 3, 4, "type mismatch"},
  {"g :: proc() -> Int\n  return 1\nend\nr := &g()\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "& needs a variable, field or element that can be changed"},
  {"s := \"abc\"\nr := &s[0]\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "& needs a variable, field or element that can be changed"},
  {"K :: 5\nk := &K\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "& needs a variable, field or element that can be changed"},
  {"v := 1\nlog(&v)\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "&x only goes to a & parameter"},
  {"v := 1\nw := v\nw = &v\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "&x only goes to a & parameter"},
  {"v := 1\nh :: proc() -> Int\n  return &v\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "&x only goes to a & parameter"},
  {"v := 1\nw: Int = &v\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "a reference takes its type from its place"},
  {"v := 1\nr* := &v\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "a reference can't be exported"},
  {"a: [3]Float\nb: [3]Float\ns: []Float = a + b\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "a computed array has no home to view"},
  {"a: [3]Float\nfor x in a + a\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "a computed array has no home to view"},
  {"a: [3]Float\nt := (a + a)[0..<2]\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "a computed array has no home to view"},
  {"M :: struct\n  x: Float\n  n: Int\nend\nm: M\nm2 := m + m\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "structs don't do arithmetic"},
  {"a: [3]Float\nb: [2]Float\nc := a + b\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "type mismatch"},
  {"a: [3]Float\ni := 1\nc := a * i\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "type mismatch"},
  {"a: [3]Float\nc := a % a\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "integer operator on floats"},
  {"a: [3]Float\nw := a < a\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "only do + - * / %"},
  {"a: [20]Float\nc := a + a\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "too big for a temporary"},
  {"v: [2]Float\nlog(v.z)\n", 0, 0, 0, rio_ErrorKind_compile, 2, 7, 1, "no such element: the array is shorter"},
  {"v: [2]Float\nlog(v.xr)\n", 0, 0, 0, rio_ErrorKind_compile, 2, 7, 2, "use xyzw or rgba, not both"},
  {"v: [5]Float\nlog(v.x)\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "swizzles like .x .zy .rgba need 1-4 letters"},
  {"v: [2]Float\nv.xy = v\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "cannot assign"},
  {"big: [100]Int\nc := big\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "this copies a big array (over 16 words)"},
  {"B :: struct\n  xs: [20]Int\nend\nb: B\nc := b\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "this copies a big struct (over 16 words)"},
  /* a big value by value is the callee's, as a copy is, though it came by address: its views stay in */
  {"B :: struct\n  xs: [20]Int\nend\nf :: proc(b: B) -> []Int\n  return b.xs[]\nend\n", 0, 0, 0, rio_ErrorKind_compile, 5, 10, 6, "this returns a view of the proc's own memory"},
  {"g: []Int\nf :: proc(b: [20]Int)\n  g = b[]\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, 7, 3, "this view of the proc's own memory would outlive the call"},
  {"f :: proc() -> [17]Int\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "missing return"},
  {"B :: struct\n  xs: [20]Int\nend\nf :: proc(b: B) -> B do return b\nb: B\nb.xs[3] = 2\nc := f(f(b))\nassert(c.xs[3] == 2)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"buf: [4]Int\nf :: proc(o: [..]Int)\nend\nf(buf)\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "a builder view needs somewhere to keep its length"},
  {"t: Blob[..] = \"abc\"\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "can't build on read-only data"},
  {"fs: [4]Float\nb: [..]Int = fs\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "type mismatch"},
  {"buf: [4]Int\nb: [..]Int = buf\nlog(b[0])\n", 0, 0, 0, rio_ErrorKind_runtime, 3, 0, 0, "index 0 out of bounds (length 0)"},
  /* views of a proc's own memory: the next call rewrites it, so they can't be returned or kept */
  {"f :: proc() -> []Int\n  a: [4]Int\n  return a[]\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "this returns a view of the proc's own memory"},
  {"f :: proc() -> []Int\n  a: [4]Int\n  return a\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "this returns a view of the proc's own memory"},
  {"f :: proc(id: Int) -> String\n  buf: Blob[16]\n  b: Blob[..] = buf\n  _ = b.print(\"p \", id)\n  return b[].asString()\nend\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "this returns a view of the proc's own memory"},
  {"f :: proc() -> [..]Int\n  xs: [..4]Int\n  return xs\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "this returns a view of the proc's own memory"},
  {"ga: [4]Int\nf :: proc() -> [..]Int\n  b: [..]Int = ga\n  return b\nend\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "this returns a view of the proc's own memory"}, /* its length lives here */
  {"P :: struct\n  s: String\nend\nf :: proc() -> P\n  b: Blob[4]\n  return P{s = b[].asString()}\nend\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "this holds a view of the proc's own memory"},
  {"f :: proc() -> ?String\n  b: Blob[4]\n  return b[].asString()\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "this returns a view of the proc's own memory"},
  {"P :: struct\n  s: String\nend\ng :: proc(s: String) -> P do return P{s = s}\nf :: proc() -> P\n  b: Blob[4]\n  p := g(b[].asString())\n  return p\nend\n", 0, 0, 0, rio_ErrorKind_compile, 8, -1, -1, "this holds a view of the proc's own memory"}, /* (a call's result views what went in) */
  {"P :: struct\n  s: String\nend\ng :: proc(s: String) -> P do return P{s = s}\ngp: P\nf :: proc()\n  b: Blob[4]\n  gp = g(b[].asString())\nend\n", 0, 0, 0, rio_ErrorKind_compile, 8, -1, -1, "this holds a view of the proc's own memory, which would outlive the call"},
  {"B :: struct\n  b: Blob[4]\nend\nB.view :: proc() -> String do return self.b[].asString()\nf :: proc() -> String\n  x: B\n  return x.view()\nend\n", 0, 0, 0, rio_ErrorKind_compile, 7, -1, -1, "this returns a view of the proc's own memory"}, /* (self has memory of its own) */
  /* generic procs */
  {"g :: proc[T](x: &T) -> T do return x\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "a generic proc can't return a T yet"},
  {"g :: proc[T]() do log(1)\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "each type parameter is in a parameter's type"},
  {"g :: proc[T](x: &T) do log(x)\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "a T can't be printed yet"},
  {"g :: proc[T](xs: [4]T) do log(1)\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "a T goes here only as &T, []T or [..]T"},
  {"g :: proc[T](x: T) do log(1)\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "a T goes by reference: x: &T, or xs: []T"},
  {"g :: proc[T](xs: []T, less: proc(a, b: T) -> Bool) do log(1)\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "a T goes here only as &T, []T or [..]T"},
  {"g :: proc[T](x: &T)\n  y := x\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "a T can't be kept in a variable"},
  {"g :: proc[T](x: &T)\n  ys: [2]T\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "a T goes in a variable only as []T"},
  {"g :: proc[T](x: &T) do x = x\nf := g\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "a generic proc can't be a proc value"},
  {"g :: proc[T](a: []T, x: &T) -> Bool do return a[0] == x\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "a T can't be compared: pass in a proc that compares"},
  {"g :: proc[T](a: []T, x: &T) do a[0] = x\nn := [_]{\"a\"}\ns := \"b\"\ng(n[], &s)\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "this proc copies its T into memory it was given"},
  {"g :: proc[T](a: []T, x: &T) do a[0] = x\nh :: proc[U](a: []U, x: &U) do g(a, &x)\nn := [_]{\"a\"}\ns := \"b\"\nh(n[], &s)\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "this proc copies its T into memory it was given"},
  /* b.asString() of a local Blob[N] or builder: a view of the proc's memory, kept no longer than b[] is */
  {"keep: String\nf :: proc()\n  b: Blob[4]\n  keep = b.asString()\nend\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "own memory"},
  {"keep: String\nf :: proc()\n  b: Blob[..16]\n  keep = b.asString()\nend\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "own memory"},
  /* (found by fuzzing, under UBSan: a constant run past 32 words, and 32 or more parameter names in a group) */
  {"x := [55]Float{0}\nassert(x[54] == 0.0)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"f: proc(a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15, a16, a17, a18, a19, a20, a21, a22, a23, a24, a25, a26, a27, a28, a29, a30, a31, a32, a33, a34, a35, a36, a37, a38, a39, a40?: Int)\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "too many parameters"},
  /* an open string line's trailing spaces are left out (here, since rio fmt takes them off test.rio's) */
  {"ml := \"a   \t\n  \"b\"\nassert(ml == \"a\\nb\")\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"g :: proc[T](a: []T) do a.swap(0, 1)\nn := [_]{\"a\", \"b\"}\ng(n[])\nassert(n[0] == \"b\")\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"xs := [_]{1, 2}\nxs.swap(0, 2)\n", 0, 0, 0, rio_ErrorKind_runtime, 2, -1, -1, "index 2 out of bounds (length 2)"},
  {"L :: (proc[T](a: T) -> Bool)\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "a T goes here only as &T, []T or [..]T"},
  {"L :: (proc[T](a: &T) -> Bool)\nx: L\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "this type takes types: Name[T]"},
  {"L :: (proc[T](a: &T) -> Bool)\nx: L[Int, Int]\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "wrong number of types"},
  {"f :: proc(l: proc[T](a: &T)) do log(1)\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "a generic proc type is only named"},
  {"S :: struct[T]\n  x: T\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "a T goes in a field only in a []T, a [..]T, a ?&T or a proc type"},
  {"S :: struct[T]\n  x: [4]T\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "a T goes in a field only in a []T, a [..]T, a ?&T or a proc type"},
  {"S :: struct[T, U]\n  x: []T\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "each type parameter is in a field's type"},
  {"S :: struct[T]\n  x: []T\nend\ns: S\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "this type takes types: Name[T]"},
  {"g :: proc[T](xs: [..]T)\n  t := xs.pop()\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "a T can't be kept in a variable"},
  {"xs: [..4]Int\nok := xs.push(3)\nr := &xs.pop()\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "& needs a variable, field or element that can be changed"},
  {"g :: proc[T](xs: [..]T, ys: []T) -> Bool do return xs.pushAll(ys)\nb: [..4]String\nys := [_]{\"a\"}\nok := g(b, ys[])\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "this proc copies its T into memory it was given"},
  {"g :: proc[T](xs: [..]T) do xs.swapRemove(0)\nb: [..4]String\nok := b.push(\"a\")\ng(b)\nassert(b.len() == 0)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"g :: proc[T](xs: [..]T) do xs.remove(2)\nb: [..4]Int\ng(b)\n", 0, 0, 0, rio_ErrorKind_runtime, 1, -1, -1, "index 2 out of bounds (length 0)"},
  {"x := {}\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "can't tell which struct or array this is"},
  {"log({x = 1})\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "can't tell which struct or array this is"},
  {"x := [2]{1, 2, 3}\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "more values than the array holds"},
  {"x := [2]{}\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "[N]{} has no values to type it"},
  {"t :: proc[T](xs: []T) -> []T do return xs[3..]\na := [_]{1, 2}\nb := t(a[])\n", 0, 0, 0, rio_ErrorKind_runtime, 1, -1, -1, "slice out of bounds"},
  {"B :: struct[T]\n  items: []T\nend\nB.set :: proc[T](xs: []T) do self.items = xs\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "this view came in as a parameter"},
  {"B :: struct[T]\n  items: []T\nend\nmk :: proc[T](xs: []T) -> B[T] do return B{items = xs}\ng: B[Int]\nf :: proc()\n  a := [_]{1, 2}\n  g = mk(a[])\nend\n", 0, 0, 0, rio_ErrorKind_compile, 8, -1, -1, "this holds a view of the proc's own memory"},
  {"t :: proc[T](xs: []T) -> []T do return xs[1..]\ng: []Int\nf :: proc()\n  a := [_]{1, 2}\n  g = t(a[])\nend\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "this view of the proc's own memory would outlive the call"},
  {"S :: struct[K, V]\n  k: []K\n  v: []V\nend\nks := [_]{1}\ns := S{k = ks[]}\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "can't tell all of this struct's types from its fields"},
  {"S :: struct[K, V]\n  k: []K\n  v: []V\nend\ns := S{k = {1, 2}}\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "this field's type isn't known yet"},
  {"S :: struct[K]\n  a: []K\n  b: []K\nend\nx := [_]{1}\ny := [_]{1.5}\ns := S{a = x[], b = y[]}\n", 0, 0, 0, rio_ErrorKind_compile, 7, -1, -1, "type mismatch"},
  {"S :: struct[K]\n  a: []K\n  f: proc(x: &K) -> Bool\nend\nneg :: callback proc(x: &Int) -> Bool do return x < 0\nxs := [_]{-1}\ns := S{f = neg, a = xs[]}\nassert(s.f(&s.a[0]))\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"S :: struct[T]\n  x: []T\nend\na: S[Int]\nb: S[Float]\na = b\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "type mismatch"},
  {"S :: struct[T]\n  x: []T\nend\nS.n :: proc() -> Int do return 1\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "a generic struct's method names its types first, in order"},
  {"L :: (proc[T](a: &T) -> Bool)\nL.n :: proc[T]() do log(1)\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "methods go on types, and generic structs, not generic proc types"},
  {"S :: struct[T]\n  x: []T\nend\nS.put :: proc[T](i: Int, v: &T) do self.x[i] = v\nxs: [1]String\ns := S[String]{x = xs[]}\nv := \"a\"\ns.put(0, &v)\n", 0, 0, 0, rio_ErrorKind_compile, 8, -1, -1, "this proc copies its T into memory it was given"},
  {"S :: struct[T]\n  x: []T\nend\nS.get :: proc[T](i: Int) -> Int do return i\ns: S[Int]\nf := s.get\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "method calls need ()"},
  {"S :: struct[T]\n  x: []T\nend\ng :: proc[T](s: &S[T]) do log(s)\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "a T can't be printed yet"},
  {"S :: struct[T]\n  x: []T\nend\nR :: struct[T]\n  s: S[T]\n  n: Int\nend\nr: R[Float]\nxs := [_]{1.5}\nr.s.x = xs[]\nassert(r.s.x[0] == 1.5 and sizeOf(R[Int]) == sizeOf(R[Float]))\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"L :: (proc[T](a: &T) -> Bool)\nlt :: callback proc(a: &Int) -> Bool do return a < 0\nf: L[Int] = lt\nT :: Float\nx: T = 2\nn := -1\nassert(f(&n) and x == 2.0)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"g :: proc[T](a: []T, x: &T) do a[0] = x\nn := [_]{1}\nf := 2.5\ng(n[], &f)\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "type mismatch"},
  /* literals sized and typed by their values */
  {"x := [_]{}\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "[_]{} has no values to size it"},
  {"x := []{}\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "[]{} has no values to type it"},
  {"x := [_]{1, 2.5}\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "the elements take the first value's type"},
  {"x: [_]Int\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "[_] is for a literal"},
  {"f :: proc() -> []Int do return []{1, 2}\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "this returns a view of the proc's own memory"},
  {"W :: struct\n  b: Blob[4]\nend\nW.next :: proc() -> ?String do return self.b[].asString()\nf :: proc() -> String\n  for s in W{}\n    return s\n  end\n  return \"\"\nend\n", 0, 0, 0, rio_ErrorKind_compile, 7, -1, -1, "this returns a view of the proc's own memory"},
  {"g: []Int\nf :: proc()\n  a: [4]Int\n  g = a[]\nend\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "this view of the proc's own memory would outlive the call"},
  {"g: []Int\nf :: proc()\n  a: [4]Int\n  s := a[1..<3]\n  t := s\n  g = t\nend\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "this view of the proc's own memory would outlive the call"},
  {"f :: proc(out: &[]Int)\n  a: [4]Int\n  out = a[]\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "this view of the proc's own memory would outlive the call"},
  /* ...through a & argument's place, which a result may view; and a store that may not run (in an if), or one
     a loop's earlier code runs after, doesn't take back what a local held (tests/viewtest.py found these) */
  {"S :: struct\n  buf: [4]Int\nend\nf :: proc(s: &S) -> []Int do return s.buf[]\ng: []Int\nh :: proc()\n  s: S\n  g = f(&s)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 8, -1, -1, "this view of the proc's own memory would outlive the call"},
  {"S :: struct\n  buf: [4]Int\nend\nf :: proc(s: &S) -> []Int do return s.buf[]\ng: []Int\nh :: proc()\n  s: S\n  r := &s\n  g = f(&r)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 9, -1, -1, "this view of the proc's own memory would outlive the call"},
  {"g: []Int\nga: [4]Int\nh :: proc(c: Bool)\n  a: [4]Int\n  s := a[]\n  if c\n    s = ga[]\n  end\n  g = s\nend\n", 0, 0, 0, rio_ErrorKind_compile, 9, -1, -1, "this view of the proc's own memory would outlive the call"},
  {"g: []Int\nga: [4]Int\nh :: proc()\n  a: [4]Int\n  s := ga[]\n  for i in 0..<2\n    g = s\n    s = a[]\n  end\nend\n", 0, 0, 0, rio_ErrorKind_compile, 8, -1, -1, "a view of the proc's own memory, in a loop, into a variable from before it that held none"},
  {"g: []Int\nh :: proc(v: []Int)\n  s: []Int\n  for i in 0..<2\n    s = v\n  end\nend\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "a view that came in as a parameter, in a loop, into a variable from before it that held none"},
  /* what's read through a & parameter, self or a for element over a borrowed slice is the caller's: borrowed */
  {"S :: struct\n  buf: [4]Int\nend\ng: []Int\nf :: proc(s: &S)\n  g = s.buf[]\nend\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "this view came in as a parameter"},
  {"S :: struct\n  buf: [4]Int\nend\ng: []Int\nS.keep :: proc()\n  g = self.buf[]\nend\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "this view came in as a parameter"},
  {"g := \"\"\nf :: proc(names: []String)\n  for n in names do g = n\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "this view came in as a parameter"},
  /* locals and parameters holding views: checked as a whole, by what any part of them views */
  {"N :: struct\n  name: String\n  id: Int\nend\ng: N\nf :: proc()\n  b: Blob[4]\n  n := N{name = b[].asString(), id = 1}\n  g = n\nend\n", 0, 0, 0, rio_ErrorKind_compile, 9, -1, -1, "this holds a view of the proc's own memory, which would outlive the call"},
  {"N :: struct\n  name: String\n  id: Int\nend\ng: N\nf :: proc()\n  b: Blob[4]\n  n: N\n  n.name = b[].asString()\n  g = n\nend\n", 0, 0, 0, rio_ErrorKind_compile, 10, -1, -1, "this holds a view of the proc's own memory"},
  {"N :: struct\n  name: String\n  id: Int\nend\ng := \"\"\nf :: proc()\n  b: Blob[4]\n  n: N\n  n.name = b[].asString()\n  g = n.name\nend\n", 0, 0, 0, rio_ErrorKind_compile, 10, -1, -1, "this view of the proc's own memory would outlive the call"},
  {"N :: struct\n  name: String\n  id: Int\nend\ng := \"\"\nf :: proc()\n  b: Blob[4]\n  n: N\n  n.name = b[].asString()\n  m := n\n  g = m.name\nend\n", 0, 0, 0, rio_ErrorKind_compile, 11, -1, -1, "this view of the proc's own memory would outlive the call"},
  {"N :: struct\n  name: String\n  id: Int\nend\ng: N\nf :: proc(n: N)\n  g = n\nend\n", 0, 0, 0, rio_ErrorKind_compile, 7, -1, -1, "this holds a view that came in as a parameter"},
  {"N :: struct\n  name: String\n  id: Int\nend\ng := \"\"\nf :: proc(n: N)\n  g = n.name\nend\n", 0, 0, 0, rio_ErrorKind_compile, 7, -1, -1, "this view came in as a parameter"},
  {"N :: struct\n  name: String\n  id: Int\nend\ng := \"\"\nN.keep :: proc()\n  g = self.name\nend\n", 0, 0, 0, rio_ErrorKind_compile, 7, -1, -1, "this view came in as a parameter"},
  {"g := \"\"\nf :: proc()\n  b: Blob[4]\n  names: [2]String\n  names[1] = b[].asString()\n  g = names[1]\nend\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "this view of the proc's own memory would outlive the call"},
  {"g := \"\"\nf :: proc()\n  b: Blob[4]\n  names: [2]String\n  names[1] = b[].asString()\n  for n in names do g = n\nend\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "this view of the proc's own memory would outlive the call"},
  {"N :: struct\n  name: String\n  id: Int\nend\ng := \"\"\nf :: proc()\n  b: Blob[4]\n  n: N\n  for i in 0..<2\n    g = n.name\n    n.name = b[].asString()\n  end\nend\n", 0, 0, 0, rio_ErrorKind_compile, 11, -1, -1, "a view of the proc's own memory, in a loop, into a variable from before it that held none"},
  {"N :: struct\n  name: String\n  id: Int\nend\nfirst :: proc(n: N) -> String do return n.name\ng := \"\"\nf :: proc()\n  b: Blob[4]\n  g = first(N{name = b[].asString(), id = 1})\nend\n", 0, 0, 0, rio_ErrorKind_compile, 9, -1, -1, "this view of the proc's own memory would outlive the call"},
  /* a union's narrowed copy holds what the union does */
  {"U :: union\n  []Int\n  Int\nend\ng: []Int\nh :: proc()\n  a: [4]Int\n  u: U = a[]\n  if u is []Int do g = u\nend\n", 0, 0, 0, rio_ErrorKind_compile, 9, -1, -1, "this view of the proc's own memory would outlive the call"},
  {"U :: union\n  []Int\n  Int\nend\ng: []Int\nh :: proc()\n  a: [4]Int\n  u: U = 1\n  u = a[]\n  switch u\n  case []Int\n    g = u\n  end\nend\n", 0, 0, 0, rio_ErrorKind_compile, 12, -1, -1, "this view of the proc's own memory would outlive the call"},
  /* views of globals and parameters, and local views passed down or replaced, are fine */
  {"g: []Int\nga: [4]Int\nf :: proc(v: []Int) -> []Int\n  a: [4]Int\n  s := a[]\n  n := s.len()\n  s = ga[]\n  g = s\n  return v[1..]\nend\nsum :: proc(v: []Int) -> Int\n  return v.len()\nend\nh :: proc() -> Int\n  a: [4]Int\n  return sum(a[])\nend\nlog(f(ga).len(), h())\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  /* ...as are a loop's own locals, stores in a loop of what a local already holds, views returned through a &
     parameter of a global's place, and one of the caller's returned to it */
  {"S :: struct\n  buf: [4]Int\nend\ngs: S\ng: []Int\nfront :: proc(s: &S) -> []Int do return s.buf[0..<2]\nga :: proc() -> []Int do return gs.buf[]\nf :: proc(v: []Int) -> []Int\n  a: [4]Int\n  s := a[]\n  for i in 0..<2\n    t := a[]\n    s = t\n    s = ga()\n  end\n  g = front(&gs)\n  r := &gs\n  g = front(&r)\n  return v\nend\nlog(f(gs.buf[]).len(), g.len())\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  /* ...and locals and parameters holding views of global memory, or passed down */
  {"N :: struct\n  name: String\n  id: Int\nend\nU :: union\n  String\n  Int\nend\ng: N\ngs := \"\"\nlabel :: proc(n: N) -> String do return n.name\nf :: proc(n: N) -> String\n  b: Blob[4]\n  mine := N{name = b[].asString(), id = 1}\n  log(label(mine).len())\n  k := N{name = \"ada\", id = 2}\n  g = k\n  names: [2]String\n  names[0] = \"x\"\n  names[1] = \"z\"\n  gs = names[0]\n  u: U = \"y\"\n  if u is String do gs = u\n  return label(n)\nend\nlog(f(N{name = \"bo\", id = 3}), g.name, gs)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  /* the logical operators are words: the C forms point at themselves */
  {"a := true\nb := a && false\n", 0, 0, 0, rio_ErrorKind_compile, 2, 8, 2, "write and instead of &&"},
  {"a := true\nb := a || false\n", 0, 0, 0, rio_ErrorKind_compile, 2, 8, 2, "write or instead of ||"},
  {"a := true\nb := !a\n", 0, 0, 0, rio_ErrorKind_compile, 2, 6, 1, "write not instead of !"},
  {"x := 3\nb := not x\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "bad operand"},
  /* number literals: the error points at the whole number */
  {"x := 1_000_\n", 0, 0, 0, rio_ErrorKind_compile, 1, 6, 6, "_ goes between digits"},
  {"x := 1__0\n", 0, 0, 0, rio_ErrorKind_compile, 1, 6, 4, "_ goes between digits"},
  {"x := 0x\n", 0, 0, 0, rio_ErrorKind_compile, 1, 6, 2, "hex digits expected after 0x"},
  {"x := 0b102\n", 0, 0, 0, rio_ErrorKind_compile, 1, 6, 5, "binary digits are 0 and 1"},
  {"x := 0xFG\n", 0, 0, 0, rio_ErrorKind_compile, 1, 6, 4, "bad number"},
  {"x := 12px\n", 0, 0, 0, rio_ErrorKind_compile, 1, 6, 4, "bad number"},
  {"x := 2e\n", 0, 0, 0, rio_ErrorKind_compile, 1, 6, 2, "exponent digits expected"},
  {"x := 99_999_999_999\n", 0, 0, 0, rio_ErrorKind_compile, 1, 6, 14, "number too big for Int"},
  {"x := 0x1_0000_0000\n", 0, 0, 0, rio_ErrorKind_compile, 1, 6, 13, "number too big for Int"},
  {"x := 2147483648\n", 0, 0, 0, rio_ErrorKind_compile, 1, 6, 10, "the most is 2147483647"},
  {"x := 4_294_967_295\n", 0, 0, 0, rio_ErrorKind_compile, 1, 6, 13, "the most is 2147483647"},
  /* comments start with #: a C-style comment is an error that points at itself */
  {"x := 1 // note\n", 0, 0, 0, rio_ErrorKind_compile, 1, 8, 2, "comments start with #"},
  {"/* note */\nx := 1\n", 0, 0, 0, rio_ErrorKind_compile, 1, 1, 2, "comments start with #"},
  /* escapes: only \n \t \r \0 \\ \" \' (the backslash and its letter are the error) */
  {"s := \"ok\\n\"\nt := \"a\\qb\"\n", 0, 0, 0, rio_ErrorKind_compile, 2, 8, 2, "unknown escape"},
  {"c := '\\x'\n", 0, 0, 0, rio_ErrorKind_compile, 1, 6, -1, "\\x takes two hex digits"},
  {"c := '\\q'\n", 0, 0, 0, rio_ErrorKind_compile, 1, 6, -1, "unknown escape"},
  {"s := \"a\\x4\"\n", 0, 0, 0, rio_ErrorKind_compile, 1, 8, 4, "\\x takes two hex digits"},
  {"s := \"a\\xg1\"\n", 0, 0, 0, rio_ErrorKind_compile, 1, 8, 4, "\\x takes two hex digits"},
  /* a proc with a result returns on every path: the error is at its end */
  {"f :: proc(n: Int) -> Int\n  if n > 0\n    return 1\n  end\nend\n", 0, 0, 0, rio_ErrorKind_compile, 5, 1, 3, "missing return"},
  {"f :: proc() -> Int\n  for\n    break\n  end\nend\n", 0, 0, 0, rio_ErrorKind_compile, 5, 1, 3, "missing return"},
  {"#!/usr/bin/env rio\n# a script\nx := 1 # note\nlog(x, \"a # b\", '#') #\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  /* enums */
  {"E :: enum north, east\n", 0, 0, 0, rio_ErrorKind_compile, 1, 11, -1, "list an enum's values on the lines below it"},
  {"E :: enum\n  a = 1\n  b\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "an enum's values are 0, 1, 2 ... as listed"},
  {"E :: enum\n  a, b = 0\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "an enum's values are 0, 1, 2 ... as listed"},
  {"E :: enum\n  a\nend\nn := 1\nlog(E.fromInt(n))\n", 0, 0, 0, rio_ErrorKind_runtime, 5, 0, 0, "not a value of that enum"},
  {"E :: enum\n  a, b\nend\nn := -1\nlog(E.fromInt(n))\n", 0, 0, 0, rio_ErrorKind_runtime, 5, 0, 0, "not a value of that enum"},
  {"E :: enum\n  a\n  nil\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "nil can only come first"},
  {"Dir :: enum\n  north, east\nend\nd: Dir\nd = 1\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "type mismatch"},
  /* an enum is an Int where one goes, but not in operators, not by inference, not inside arrays or maybes */
  {"Dir :: enum\n  north, east\nend\nd := Dir.east\nd = 1\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "type mismatch"},
  {"Dir :: enum\n  north, east\nend\nds: [2]Dir\nns: []Int = ds\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "type mismatch"},
  {"Dir :: enum\n  north, east\nend\nm: ?Int = Dir.east\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, ""},
  {"Dir :: enum\n  north, east\nend\nxs: [2]Int\nm: ?Dir = Dir.east\nlog(xs[m])\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "index must be Int"}, /* (an enum indexes; a maybe of one doesn't) */
  {"Dir :: enum\n  north, east\nend\nxs: [2]Int\nlog(xs[Dir.east..])\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "slice bounds must be Int"},
  {"Dir :: enum\n  north, east\nend\nd: Dir\nx := .north\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "can't tell which enum this is"},
  /* (an enum is its Int where a number's wanted, but never the other way, and two enums' == is the same enum's) */
  {"Dir :: enum\n  north, east\nend\nd: Dir = 1\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "type mismatch"},
  {"Dir :: enum\n  north, east\nend\nDir.east\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "this value isn't used"}, /* (an expression, not a method's declaration begun: '::' expected) */
  {"Dir :: enum\n  north, east\nend\nd := Dir.east\nd += 1\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "type mismatch"},
  {"Dir :: enum\n  north, east\nend\nd: Dir = Dir.east + 0\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "type mismatch"},
  {"Dir :: enum\n  north, east\nend\nTile :: enum\n  nil, wall\nend\nlog(Dir.east == Tile.wall)\n", 0, 0, 0, rio_ErrorKind_compile, 7, -1, -1, "type mismatch"},
  {"Dir :: enum\n  north, east\nend\nTile :: enum\n  nil, wall\nend\nlog(Dir.east < Tile.wall)\n", 0, 0, 0, rio_ErrorKind_compile, 7, -1, -1, "type mismatch"},
  {"Dir :: enum\n  north, east\nend\nTile :: enum\n  nil, wall\nend\nlog(Dir.east + Tile.wall)\n", 0, 0, 0, rio_ErrorKind_compile, 7, -1, -1, "type mismatch"},
  {"Dir :: enum\n  north, east\nend\nd: Dir\nx := Dir.fromInt(9)\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "not a value of this enum"},
  {"Dir :: enum\n  north, east\nend\nd: Dir\nk := 7\nx := Dir.fromInt(k)\n", 0, 0, 0, rio_ErrorKind_runtime, 6, 0, 0, "not a value of that enum"},
  /* switch */
  {"Dir :: enum\n  north, east\nend\nd: Dir\nswitch d\ncase .north\nend\n", 0, 0, 0, rio_ErrorKind_compile, 7, -1, -1, "this switch has no case for .east"},
  {"Dir :: enum\n  north, east\nend\nd: Dir\nswitch d\ncase .north\ncase .north, .east\nend\n", 0, 0, 0, rio_ErrorKind_compile, 7, -1, -1, "this value already has a case"},
  {"Dir :: enum\n  north, east\nend\nd: Dir\nswitch d\nlog(1)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "a switch's body starts with case"},
  {"n := 1\nswitch n\ncase n\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "case values are constants"},
  {"n := 1\nswitch n\nelse\ncase 1\nend\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "the else of a switch comes last"},
  {"case 1\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "'case' outside an if or a switch"},
  {"n := 1\nif n == 1\nelse if n == 2\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "write case for another condition"},
  {"n := 1\nif n == 1\nelse\ncase n == 2\nend\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "the else comes last"},
  {"switch\nn := 1\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "a switch's body starts with case"},
  {"n := 1\nswitch\ncase n\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "condition must be Bool"},
  /* unions */
  {"A :: struct\n  x: Int\nend\nV :: union\n  A\n  A\nend\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "type listed twice"},
  {"A :: struct\n  x: Int\nend\nBig :: struct\n  d: [20]Int\nend\nV :: union\n  A, Big\nend\nv: V\nlog(v is A)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""}, /* (any sizes: each value takes the biggest's room) */
  {"A :: struct\n  x: Int\nend\nV :: diverse union\n  A\nend\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "undefined name"}, /* (diverse: just a name now) */
  {"A :: struct\n  x: Int\nend\nB :: struct\n  y: Float\nend\nU :: union\n  A, B\nend\nu: U\nu = 5\n", 0, 0, 0, rio_ErrorKind_compile, 11, -1, -1, "type mismatch"},
  {"A :: struct\n  x: Int\nend\nB :: struct\n  y: Float\nend\nU :: union\n  A, B\nend\nu: U\nu = nil\n", 0, 0, 0, rio_ErrorKind_compile, 11, -1, -1, "this union doesn't list nil"},
  {"A :: struct\n  x: Int\nend\nB :: struct\n  y: Float\nend\nU :: union\n  A, B\nend\nu: U\nlog(u is Int)\n", 0, 0, 0, rio_ErrorKind_compile, 11, -1, -1, "not one of this union's types"},
  {"A :: struct\n  x: Int\nend\nB :: struct\n  y: Float\nend\nU :: union\n  A, B\nend\nu: U\nlog(u.x)\n", 0, 0, 0, rio_ErrorKind_compile, 11, -1, -1, "a union's value is reachable inside switch"},
  {"A :: struct\n  x: Int\nend\nB :: struct\n  y: Float\nend\nU :: union\n  A, B\nend\nu: U\nswitch u\ncase A\n  u.x = 3\ncase B\nend\n", 0, 0, 0, rio_ErrorKind_compile, 13, -1, -1, "assign the whole union to change it"},
  {"A :: struct\n  x: Int\nend\nB :: struct\n  y: Float\nend\nU :: union\n  A, B\nend\nu: U\nswitch u\ncase A\nend\n", 0, 0, 0, rio_ErrorKind_compile, 13, -1, -1, "this switch has no case for B"},
  {"S :: union\n  [9]String, [8]String\nend\nf :: proc()\n  s: S\nend\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "a big struct, array or union (over 16 words) holding slices or strings must be global"},
  {"S :: union\n  [9]String, [8]String\nend\nf :: proc()\n  x: [8]String\n  s: S = x\nend\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "a big union (over 16 words) holding slices or strings must be global"},
  {"f :: proc()\n  b: [..4]String\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "a builder holding slices or strings must be global"},
  /* only x is T parts joined by && narrow: not under ||, !, or a comparison */
  {"A :: struct\n  x: Int\nend\nB :: struct\n  y: Float\nend\nU :: union\n  A, B\nend\nu: U\nt := true\nif t or u is A\n  log(u.x)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 13, -1, -1, "a union's value is reachable"},
  {"A :: struct\n  x: Int\nend\nB :: struct\n  y: Float\nend\nU :: union\n  nil\n  A, B\nend\nu: U\nt := true\nif not (u is B)\n  log(u.x)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 14, -1, -1, "a union's value is reachable"},
  {"A :: struct\n  x: Int\nend\nB :: struct\n  y: Float\nend\nU :: union\n  A, B\nend\nu: U\nt := true\nif (u is A) == true\n  log(u.x)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 13, -1, -1, "a union's value is reachable"},
  {"A :: struct\n  x: Int\nend\nB :: struct\n  y: Float\nend\nU :: union\n  A, B\nend\nu: U\nt := true\nif (u is A and t) or t\n  log(u.x)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 13, -1, -1, "a union's value is reachable"},
  /* the right side of an and is narrowed by the left side's x is T, but not an or's, and not past the and */
  {"A :: struct\n  x: Int\nend\nB :: struct\n  y: Float\nend\nU :: union\n  nil\n  A, B\nend\nu: U\nt := u is A or u.x > 0\n", 0, 0, 0, rio_ErrorKind_compile, 12, -1, -1, "a union's value is reachable"},
  {"A :: struct\n  x: Int\nend\nB :: struct\n  y: Float\nend\nU :: union\n  A, B\nend\nu: U\nt := u is A and u.x > 0\nlog(u.x)\n", 0, 0, 0, rio_ErrorKind_compile, 12, -1, -1, "a union's value is reachable"},
  {"A :: struct\n  x: Int\nend\nB :: struct\n  y: Float\nend\nU :: union\n  A, B\nend\nu: U\nt := u is A and (u.x > 0 or true) and u is Int\n", 0, 0, 0, rio_ErrorKind_compile, 11, -1, -1, "not one of this union's types"},
  /* [Enum]T */
  {"Dir :: enum\n  north, east\nend\nTile :: enum\n  nil\n  wall\nend\nc: [Dir]Int\nlog(c[0])\n", 0, 0, 0, rio_ErrorKind_compile, 9, -1, -1, "index this array with its enum"},
  {"Dir :: enum\n  north, east\nend\nTile :: enum\n  nil\n  wall\nend\nc: [Dir]Int\nlog(c[Tile.wall])\n", 0, 0, 0, rio_ErrorKind_compile, 9, -1, -1, "index this array with its enum"},
  {"Dir :: enum\n  north, east\nend\nTile :: enum\n  nil\n  wall\nend\nc: [Dir]Int\np: [2]Int\np = c\n", 0, 0, 0, rio_ErrorKind_compile, 10, -1, -1, "type mismatch"},
  {"Dir :: enum\n  north, east\nend\nTile :: enum\n  nil\n  wall\nend\nc: [Dir]Int\ns := c[1..<2]\n", 0, 0, 0, rio_ErrorKind_compile, 9, -1, -1, "slice this array with its enum's values"},
  {"Dir :: enum\n  north, east\nend\nTile :: enum\n  nil\n  wall\nend\nc: [Dir]Int\ns := c[0..]\n", 0, 0, 0, rio_ErrorKind_compile, 9, -1, -1, "slice this array with its enum's values"},
  {"Dir :: enum\n  north, east\nend\nTile :: enum\n  nil\n  wall\nend\nc: [Dir]Int\ns := c[.north..<.east]\nlog(s.len())\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"Dir :: enum\n  north, east\nend\nTile :: enum\n  nil\n  wall\nend\nc: [Dir]Int\ns := c[]\nlog(s.len())\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"x := 3\nassert(x == 3)\nassert(x < 2, \"x too big\")\n", 0, 0, 0, rio_ErrorKind_runtime, 3, 0, 0, "assertion failed: x too big"},
  {"assert(1 == 2)\n", 0, 0, 0, rio_ErrorKind_runtime, 1, 0, 0, "assertion failed"},
  {"assert(1)\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "condition must be Bool"},
  {"a: [3]Int\nlog(len(a))\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "len is a method: write x.len()"},
  {"a: [..3]Int\nlog(cap(a))\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "cap is a method: write x.cap()"},
  /* proc values: none that calls through a proc value, so calls through them can't recurse */
  {"inc :: callback proc(n: Int) -> Int\n  return n + 1\nend\napply :: proc(f: proc(Int) -> Int, n: Int) -> Int\n  return f(n)\nend\nw :: callback proc(n: Int) -> Int\n  return apply(inc, n)\nend\nlog(apply(w, 1))\n", 0, 0, 0, rio_ErrorKind_compile, 8, -1, -1, "a callback proc can't call through proc values"},
  {"inc :: proc(n: Int) -> Int\n  return n + 1\nend\napply :: proc(f: proc(Int) -> Int, n: Int) -> Int\n  return f(n)\nend\ng: proc(Int) -> Int\nf :: callback proc(n: Int) -> Int\n  return g(n)\nend\ng = f\n", 0, 0, 0, rio_ErrorKind_compile, 9, -1, -1, "a callback proc can't call through proc values"},
  {"inc :: proc(n: Int) -> Int\n  return n + 1\nend\napply :: proc(f: proc(Int) -> Int, n: Int) -> Int\n  return f(n)\nend\ntwo :: proc(a: Int, b: Int) -> Int\n  return a\nend\nlog(apply(two, 1))\n", 0, 0, 0, rio_ErrorKind_compile, 10, -1, -1, "this proc's parameters or result don't match"},
  {"inc :: callback proc(n: Int) -> Int\n  return n + 1\nend\napply :: proc(f: proc(Int) -> Int, n: Int) -> Int\n  return f(n)\nend\nr :: callback proc(n: &Int) -> Int\n  return n\nend\nx := r\ny := 2\nassert(x(&y) == 2 and apply(inc, 1) == 2)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"x: proc(proc(Int)) -> Int\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "a proc type can't take or return procs"},
  {"inc :: proc(n: Int) -> Int\n  return n + 1\nend\napply :: proc(f: proc(Int) -> Int, n: Int) -> Int\n  return f(n)\nend\nf: proc(Int) -> Int\nlog(f(1))\n", 0, 0, 0, rio_ErrorKind_runtime, 8, 0, 0, "this proc value isn't set"},
  {"x := 1\nelse\n", 0, 0, 0, rio_ErrorKind_compile, 2, 1, 4, "'else' without 'if'"},
  {"x := 1\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, 1, 3, "'end' without block"},
  {"x := 1\nreturn\n", 0, 0, 0, rio_ErrorKind_compile, 2, 1, 6, "return outside proc"},
  {"xs: [..2]Int\nxs.print(1)\n",0, 0, 0, rio_ErrorKind_compile, 2, 9, 1, "print needs a Blob builder"},
  {"b: Blob[..8]\nok := b.format(1, 2)\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "format needs its settings first: b.format({width = 4}, ...), or b.print(...)"},
  {"b: Blob[..8]\nok := b.format()\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "format needs its settings first: b.format({width = 4}, ...), or b.print(...)"},
  /* ranges */
  {"xs: [4]Int\ns := xs[1:3]\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "slices take ranges: a[i..<j], a[i..=j], a[i..], a[..<j], a[]"},
  {"xs: [4]Int\ns := xs[:]\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "slices take ranges"},
  {"xs: [4]Int\ns := xs[1..<]\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "a range needs its end"},
  {"r := 2..\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "a range's end is left out only in a slice"},
  {"r := 1.5..<3\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "a range is of Ints"},
  {"for i in 0..<3 by 0\nend\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "a loop's step can't be 0"},
  {"xs: [3]Int\nfor x in xs by 2\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "by steps a range"},
  {"z := 0\nfor i in 0..<3 by z\nend\n", 0, 0, 0, rio_ErrorKind_runtime, 2, 0, 0, "a loop's step is 0"},
  {"r := 0..<3\nr.len\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "method calls need ()"},
  {"by := 3\nf :: proc(by: Int) -> Int\n  return by * 2\nend\nlog(f(by))\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  /* proc values as elements */
  {"inc :: proc(n: Int) -> Int\n  return n + 1\nend\nops: [2]proc(Int) -> Int\nfirst :: callback proc(n: Int) -> Int\n  return ops[0](n)\nend\nops[1] = first\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "a callback proc can't call through proc values"},
  {"inc :: callback proc(n: Int) -> Int\n  return n + 1\nend\nops: [2]proc(Int) -> Int\nfirst :: callback proc(n: Int) -> Int\n  return ops[0](n)\nend\nlit := [2]proc(Int) -> Int{inc, first}\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "a callback proc can't call through proc values"},
  {"ops: [2]proc(Int) -> Int\ni := 1\nlog(ops[i](3))\n", 0, 0, 0, rio_ErrorKind_runtime, 3, 0, 0, "this proc value isn't set"},
  {"m: ?proc(Int) -> Int\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "a proc value can't be a maybe"},
  {"m: [2]proc(Int) -> proc(Int)\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "a proc type can't take or return procs"},
  /* bitfields */
  {"x: Int[3]\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "a bitfield (Int[n], Bool[1], or an enum's E[n]) is only a struct's field"},
  {"S :: struct\n  a: Int(4)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "a bitfield's bits go in square brackets: Int[n], Bool[1], E[n]"},
  {"S :: struct\n  a: [4]Int[3]\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "a bitfield (Int[n], Bool[1], or an enum's E[n]) is only a struct's field"},
  {"S :: struct\n  a: Int[0]\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "a bitfield is Int[n], n 1 to 31 bits (negative: signed)"},
  {"S :: struct\n  a: Int[32]\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "a bitfield is Int[n], n 1 to 31 bits (negative: signed)"},
  {"S :: struct\n  a: Int[4]\nend\ns: S\nr := &s.a\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "a bitfield has no address of its own"},
  {"S :: struct\n  a: Int[4]\nend\nf :: proc(n: &Int)\n  n = 1\nend\ns: S\nf(&s.a)\n", 0, 0, 0, rio_ErrorKind_compile, 8, -1, -1, "a bitfield has no address of its own"},
  {"E :: enum\n  a, b, c\nend\nS :: struct\n  k: E[1]\nend\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "too few bits for every value of this enum"},
  {"E :: enum\n  a, b, c\nend\nS :: struct\n  k: E[-2]\nend\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "an enum's bitfield is unsigned: E[n], n 1 to 31 bits"},
  {"S :: struct\n  on: Bool[2]\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "a Bool bitfield is Bool[1]"},
  {"E :: enum\n  a, b, c\nend\nx: E[2]\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "a bitfield (Int[n], Bool[1], or an enum's E[n]) is only a struct's field"},
  {"b: Bool[1]\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "a bitfield (Int[n], Bool[1], or an enum's E[n]) is only a struct's field"},
  {"E :: enum\n  a, b, c\nend\nS :: struct\n  k: E[2]\nend\ns: S\nr := &s.k\n", 0, 0, 0, rio_ErrorKind_compile, 8, -1, -1, "a bitfield has no address of its own"},
  {"E :: enum\n  a, b, c\nend\nS :: struct\n  k: E[2]\nend\ns: S\ns.k = 1\n", 0, 0, 0, rio_ErrorKind_compile, 8, -1, -1, "type mismatch"},
  {"S :: struct\n  on: Bool[1]\nend\ns: S\ns.on = 1\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "type mismatch"},
  {"E :: enum\n  a, b, c\nend\nS :: struct\n  k: E[2]\n  on: Bool[1]\n  n: Int[-5]\nend\ns := S{k = .c, on = true, n = -3}\ns.k = .b\nb: Blob[4]\nb.pack(0, s)\nt: S\nb.unpack(0, &t)\nassert(t.k == .b and t.on and t.n == -3 and b.getInt(0, 32) == 1 | 4 | 29 << 3)\nlog(t)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"E :: enum\n  a, b, c\nend\nS :: struct\n  k: E[2]\nend\nb: Blob[4]\nb[0] = 3\ns: S\nb.unpack(0, &s)\n", 0, 0, 0, rio_ErrorKind_runtime, 10, 0, 0, "unpacked a value its type doesn't have"},
  {"E :: enum\n  a, b, c\nend\nb: Blob[4]\nb[0] = 3\ne: E\nb.unpack(0, &e)\n", 0, 0, 0, rio_ErrorKind_runtime, 7, 0, 0, "unpacked a value its type doesn't have"},
  {"b: Blob[4]\nb[0] = 2\nx: Bool\nb.unpack(0, &x)\n", 0, 0, 0, rio_ErrorKind_runtime, 4, 0, 0, "unpacked a value its type doesn't have"},
  {"U :: union\n  Int\n  Float\nend\nb: Blob[8]\nb[0] = 2\nu: U\nb.unpack(0, &u)\n", 0, 0, 0, rio_ErrorKind_runtime, 8, 0, 0, "unpacked a value its type doesn't have"},
  {"E :: enum\n  a, b, c\nend\nb: Blob[12]\nb[8] = 5\nes: [3]E\nb.unpack(0, es[])\n", 0, 0, 0, rio_ErrorKind_runtime, 7, 0, 0, "unpacked a value its type doesn't have"},
  {"E :: enum\n  a, b, c\nend\nS :: struct\n  n: Int\n  es: [2]E\nend\nb: Blob[12]\nb[8] = 9\ns: S\nb.unpack(0, &s)\n", 0, 0, 0, rio_ErrorKind_runtime, 11, 0, 0, "unpacked a value its type doesn't have"},
  {"E :: enum\n  a, b, c\nend\nU :: union\n  nil\n  E\nend\nb: Blob[12]\nb[0] = 1\nb[4] = 2\nu: U\nb.unpack(0, &u)\nassert(u is E)\nok := false\nif u is E do ok = u == .c\nassert(ok)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  /* >>>: zeros in from the top */
  {"x := -8\nn := 1\nassert(x >>> n == 2147483644 and -8 >>> 1 == 2147483644 and x >>> 0 == -8 and 16 >>> 2 == 4)\nx >>>= 29\nassert(x == 7)\nassert(-1 >>> 31 == 1 and 1 + 8 >>> 1 == 5)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"f := 1.0 >>> 1\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "integer operator on floats"},
  /* proc type aliases, in parentheses */
  {"Less :: (proc(a, b: Int) -> Bool)\nEach* :: (proc(i: Int, k?: Int))\nlt :: callback proc(a, b: Int) -> Bool\n  return a < b\nend\nshow :: callback proc(i: Int, k?: Int)\nend\nf: Less = lt\nfs: [2]Less\nfs[1] = lt\ne: Each = show\ne(4)\nuse :: proc(l: Less) -> Bool\n  return l(1, 2)\nend\nassert(f(1, 2) and not fs[1](2, 1) and use(lt))\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"f :: proc(a, b: Int) -> Bool\n  return a < b\nend\nL :: (proc(a: Int) -> Bool)\ng: L = f\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "this proc's parameters or result don't match"},
  {"L :: (proc(a: &Int))\nbump :: callback proc(a: &Int) do a += 1\nf: L = bump\nx := 1\nf(&x)\nassert(x == 2)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"L :: (proc(a: &Int))\nbump :: callback proc(a: &Int) do a += 1\nf: L = bump\nx := 1\nf(x)\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "this parameter is a reference: pass &x"},
  /* end in index brackets: the last index */
  {"xs := [5]Int{1, 2, 3, 4, 5}\ns := xs[1..<4]\nb: [..8]Int\nok := b.push(7) and b.push(9)\nv: [..]Int = b\nassert(xs[end] == 5 and xs[end - 2..=end][0] == 3 and s[end] == 4 and \"hey\"[end] == 121 and xs[..<end].len() == 4 and b[end] == 9 and v[end] == 9)\nys := [3]Int{0, 1, 2}\nassert(ys[xs[end] - 3] == 2)\nf :: proc(a: []Int) -> Int\n  return a[end] + a[0]\nend\nassert(f(xs[]) == 6)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"log(end)\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "end means the last index only right inside an index's brackets: xs[end]"},
  {"g :: proc(n: Int) -> Int\n  return n\nend\nx := [2]Int{}\nlog(x[g(end)])\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "end means the last index only right inside an index's brackets: xs[end]"},
  {"x := 3\nlog(x[end])\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "end is the last index of an array, slice, String, Blob or builder"},
  {"e: []Int\nlog(e[end])\n", 0, 0, 0, rio_ErrorKind_runtime, 2, 0, 0, "index -1 out of bounds (length 0)"},
  {"D :: enum\n  n, e\nend\nc: [D]Int\nc[end] = 4\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "end is for an array indexed by Int: name the enum's value"},
  /* the u{...} escape: a code point, UTF-8 in a string */
  {"s := \"a\\u{E9}\\u{1F600}\\u{41}\"\nassert(s.len() == 8 and s[1] == 0xC3 and s[2] == 0xA9 and s[3] == 0xF0 and s[4] == 0x9F and s[5] == 0x98 and s[6] == 0x80 and s[7] == 65)\nassert(\'\\u{E9}\' == 233 and \'\\u{10FFFF}\' == 0x10FFFF and \"\\u{7FF}\\u{800}\\u{FFFF}\\u{10000}\".len() == 2 + 3 + 3 + 4)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"x := \"\\u{110000}\"\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "\\u{...} takes 1 to 6 hex digits"},
  {"x := \"\\u{DFFF}\"\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "\\u{...} takes 1 to 6 hex digits"},
  {"x := \"\\u{}\"\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "\\u{...} takes 1 to 6 hex digits"},
  {"x := \"\\u41\"\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "\\u{...} takes 1 to 6 hex digits"},
  {"x := \"\\u{1234567}\"\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "\\u{...} takes 1 to 6 hex digits"},
  {"x := \'\\u{D800}\'\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "\\u{...} takes 1 to 6 hex digits"},
  /* module core: the builtins, as core.name too (even hidden by a name of the program's) */
  {"abs :: proc(x: Int) -> Int\n  return 99\nend\nassert(abs(-3) == 99 and core.abs(-3) == 3)\nn: core.Int = 4\nassert(core.true and n == 4 and core.sizeOf(core.Int) == 4)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"import core.{max as biggest}\nimport core as c\nassert(biggest(2, 5) == 5 and c.min(2, 5) == 2)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"log(core.nope)\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "not exported by that module"},
  {"import core.{nope}\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "not exported by that module"},
  /* optional trailing parameters: name?: T */
  {"S :: struct\n  a: Int\nend\nf :: proc(x: Int, n?: Int, s?: S, m?: ?Int, t?: String, b?: Bool, g?: Float) -> Int\n  assert(n == 0 and s.a == 0 and m == nil and t.len() == 0 and not b and g == 0.0)\n  return x\nend\nassert(f(7) == 7)\nP :: struct\n  x: Int\nend\nP.add :: proc(by?: Int) -> Int\n  return self.x + by\nend\np := P{x = 2}\nassert(p.add() == 2 and p.add(3) == 5)\nh :: callback proc(a: Int, b?: Int) -> Int\n  return a * 10 + b\nend\nv: proc(a: Int, b?: Int) -> Int = h\nassert(v(3) == 30 and v(3, 4) == 34 and h(1, 2) == 12)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"f :: proc(a?: Int, b: Int)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "after an optional parameter (name?: T), the rest are optional too"},
  {"v: proc(a?: Int, b: Int)\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "after an optional parameter (name?: T), the rest are optional too"},
  {"f :: proc(a?: &Int)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "a & parameter can't be optional: it needs a place"},
  {"f :: proc(a: Int, b?: Int)\nend\nf()\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "wrong number of arguments"},
  {"f :: proc(a: Int, b?: Int)\nend\nf(1, 2, 3)\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "too many arguments"},
  {"S :: struct\n  a?: Int\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "only a parameter can be optional (name?: T)"},
  {"f :: proc(a: Int, b?: Int) -> Int\n  return a\nend\ng: proc(a, b: Int) -> Int = f\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "this proc's parameters or result don't match"},
  {"f :: callback proc(a: Int, b?: Int)\nend\nv: proc(a: Int, b?: Int) = f\nv()\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "wrong number of arguments"},
  /* sorting: keys are paths, checked as they're read; argSort's indices must be as many */
  {"P :: struct\n  a: Int\nend\nps: [3]P\nps.sort()\n", 0, 0, 0, rio_ErrorKind_compile, 5, 9, -1, "sorting structs takes keys: the fields to sort by, xs.sort(.a, .b)"},
  {"xs: [3][2]Int\nxs.sort()\n", 0, 0, 0, rio_ErrorKind_compile, 2, 9, -1, "sorting arrays takes keys: the elements to sort by, xs.sort([0])"},
  {"xs: [3]Bool\nxs.sort()\n", 0, 0, 0, rio_ErrorKind_compile, 2, 9, -1, "a Bool doesn't sort"},
  {"P :: struct\n  a: Int\n  b: Bool\nend\nps: [3]P\nps.sort(.a, >.b)\n", 0, 0, 0, rio_ErrorKind_compile, 6, 13, 3, "a Bool doesn't sort: a key is an Int, Float, String, Blob or enum"},
  {"P :: struct\n  q: [2]Int\nend\nps: [3]P\nps.sort(.q)\n", 0, 0, 0, rio_ErrorKind_compile, 5, 9, 2, "this key is an array: give its element to sort by"},
  {"P :: struct\n  q: [2]Int\nend\nps: [3]P\nps.sort(.q[2])\n", 0, 0, 0, rio_ErrorKind_compile, 5, 12, -1, "index out of bounds: past the array's length"},
  {"ys: [4][2]Int\nn := 1\nys.sort([n])\n", 0, 0, 0, rio_ErrorKind_compile, 3, 10, -1, "an index in a path is a constant: [2], [N - 1]"},
  {"P :: struct\n  a: Int\nend\nps: [3]P\nps.sort(.b)\n", 0, 0, 0, rio_ErrorKind_compile, 5, 10, 1, "no such field"},
  {"xs: [3]Int\nxs.sort(5)\n", 0, 0, 0, rio_ErrorKind_compile, 2, 9, -1, "a sort key is a path into the items: .field, [i] or .a.b[2]; > before one sorts it down"},
  {"P :: struct\n  a: Int\nend\nps: [3]P\nps.sort(.a + 1)\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "not a value"},
  {"s := \"abc\"\ns.sort()\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "can't sort this: it's read-only"},
  {"f :: proc[T](xs: []T)\n  xs.sort()\nend\nys: [2]Int\nf(ys[])\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "can't sort a T: its type is known only while running"},
  {"xs: [3]Int\nids: [3]Float\nxs.argSort(ids[])\n", 0, 0, 0, rio_ErrorKind_compile, 3, 12, -1, "argSort's indices are a []Int it fills: xs.argSort(indices[])"},
  {"xs: [3]Int\nids: [2]Int\nxs.argSort(ids[])\n", 0, 0, 0, rio_ErrorKind_runtime, 3, 0, 0, "argSort's indices aren't as many as the items"},
  {"f :: native proc(xs, ids: []Int)\n  xs.argSort(ids)\nend\nxs: [3]Int\nids: [2]Int\nf(xs[], ids[])\n", 0, 0, 0, rio_ErrorKind_runtime, 2, 0, 0, "argSort's indices aren't as many as the items"},
  {"S :: struct\n  p: [3]Int\nend\nassert(offsetOf(S, .p[2]) == 8 and bitOffsetOf(S, .p[1]) == 32)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"S :: struct\n  p: [3]Int\nend\nlog(offsetOf(S, .p[3]))\n", 0, 0, 0, rio_ErrorKind_compile, 4, 20, -1, "index out of bounds: past the array's length"},
  {"xs: [3][4]Int\nxs.sort(.xy, .zw, .xyzw, .x)\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "a sort takes 8 keys at most"},
  {"xs: [3][4]Int\nxs.sort(.xyzw, .zw, .xy)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"xs: [3][2]Bool\nxs.sort(.yx)\n", 0, 0, 0, rio_ErrorKind_compile, 2, 9, 3, "a Bool doesn't sort: a key is an Int, Float, String, Blob or enum"},
  {"xs: [3][2]Int\nxs.sort(.xz)\n", 0, 0, 0, rio_ErrorKind_compile, 2, 10, 2, "no such element: the array is shorter"},
  {"xs: [3][3]Int\nxs.sort(.xg)\n", 0, 0, 0, rio_ErrorKind_compile, 2, 10, 2, "use xyzw or rgba, not both"},
  {"xs: [3][5]Int\nxs.sort(.xy)\n", 0, 0, 0, rio_ErrorKind_compile, 2, 10, 2, "only a struct has fields"},
  {"S :: struct\n  p: [3]Int\nend\nlog(offsetOf(S, .p.xy))\n", 0, 0, 0, rio_ErrorKind_compile, 4, 20, 2, "a path here names one element: .x, not .xz"},
  /* sizeOf, offsetOf, bitOffsetOf */
  {"T :: struct\n  x: Float\n  y: Int[8]\n  z: Int[8]\nend\nS :: struct\n  a: Int[3]\n  b: Int[5]\n  c: Blob[6]\n  d: T\nend\nN :: sizeOf(S)\nb: Blob[N]\ns: S\nassert(N == 20 and b.len() == 20 and sizeOf(s) == 20 and sizeOf(s.d) == 8 and sizeOf(Blob[3]) == 4 and sizeOf([3]T) == 24)\nassert(offsetOf(S, .b) == 0 and bitOffsetOf(S, .b) == 3 and offsetOf(S, .c) == 4 and offsetOf(s, .d.z) == 17 and bitOffsetOf(S, .d.z) == 136)\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"T :: struct\n  x: Float\n  y: Int[8]\n  z: Int[8]\nend\nlog(offsetOf(T, .w))\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "no such field"},
  {"T :: struct\n  x: Float\n  y: Int[8]\n  z: Int[8]\nend\nlog(offsetOf(T, .x.y))\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "only a struct has fields"},
  {"log(offsetOf(Int, .a))\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "only a struct has fields"},
  {"T :: struct\n  x: Float\n  y: Int[8]\n  z: Int[8]\nend\nlog(offsetOf(T, 4))\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "offsetOf takes a struct and a field: offsetOf(S, .field)"},
  {"T :: struct\n  x: Float\n  y: Int[8]\n  z: Int[8]\nend\nlog(bitOffsetOf(T))\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "offsetOf takes a struct and a field: offsetOf(S, .field)"},
  {"xs: []Int\nlog(sizeOf(xs))\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "a view's bytes are its elements': s.len() * sizeOf(T)"},
  {"log(sizeOf(String))\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "a view's bytes are its elements': s.len() * sizeOf(T)"},
  {"log(sizeOf(Int, 2))\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "sizeOf takes a type or a value"},
  /* packing */
  {"b: Blob[8]\nn := 0\nb.unpack(0, n)\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "unpack changes what it's given: pass &x (or a slice, whose elements it fills)"},
  {"S :: struct\n  name: String\nend\ns: S\nb: Blob[16]\nb.pack(0, s)\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "only plain data packs: no views or proc values in it"},
  /* ...nothing holding an address goes into bytes or comes out of them, however it's held */
  {"S :: struct\n  name: String\nend\ns: S\nb: Blob[16]\nb.unpack(0, &s)\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "only plain data packs: no views or proc values in it"},
  {"S :: struct\n  name: String\nend\ns: S\nb: Blob[..16]\nb.pack(s)\n", 0, 0, 0, rio_ErrorKind_compile, 6, -1, -1, "only plain data packs: no views or proc values in it"},
  {"U :: union\n  String\n  Int\nend\nu: U = 1\nb: Blob[16]\nb.pack(0, u)\n", 0, 0, 0, rio_ErrorKind_compile, 7, -1, -1, "only plain data packs: no views or proc values in it"},
  {"m: ?[]Int\nb: Blob[16]\nb.unpack(0, &m)\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "only plain data packs: no views or proc values in it"},
  {"f :: proc() do log(1)\nps: [2]proc()\nb: Blob[16]\nb.pack(0, ps)\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "only plain data packs: no views or proc values in it"},
  {"g: proc()\nb: Blob[16]\nb.unpack(0, &g)\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "only plain data packs: no views or proc values in it"},
  {"xs: [4]Int\nS :: struct\n  v: [..]Int\nend\ns: S\nb: Blob[16]\nb.pack(0, s)\n", 0, 0, 0, rio_ErrorKind_compile, 7, -1, -1, "only plain data packs: no views or proc values in it"},
  {"xs: [..4]String\nb: Blob[64]\nb.unpack(0, &xs)\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "only plain data packs: no views or proc values in it"},
  {"ss: [2]String\nb: Blob[64]\nb.unpack(0, ss[])\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "only plain data packs: no views or proc values in it"},
  {"ss: [2][]Int\nb: Blob[64]\nb.pack(0, ss[0..<1])\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "only plain data packs: no views or proc values in it"},
  /* ...nor a builder whole: its length would come from bytes (its elements pack, through a view) */
  {"xs: [..4]Int\nb: Blob[64]\nb.unpack(0, &xs)\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "a builder's length can't come from bytes: pack and unpack its elements, xs[]"},
  {"xs: [..4]Int\nb: Blob[64]\nb.pack(0, xs)\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "a builder's length can't come from bytes"},
  {"S :: struct\n  n: Int\n  xs: [..4]Int\nend\ns: S\nb: Blob[64]\nb.unpack(0, &s)\n", 0, 0, 0, rio_ErrorKind_compile, 7, -1, -1, "a builder's length can't come from bytes"},
  {"xs: [2][..4]Int\nb: Blob[64]\nb.unpack(0, xs[])\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "a builder's length can't come from bytes"},
  {"xs: [..4]Int\nfine := xs.push(1)\nfine = xs.push(2)\nb: Blob[64]\nb.setInt(0, 32, 7)\nb.unpack(0, xs[])\nlog(xs.len(), xs[0], xs[1])\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
  {"b: Blob[8]\nn := b.getInt(0, 12)\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "the bits are 8, 16, 24 or 32 (negative: signed)"},
  {"b: Blob[8]\nb.pack(1)\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "pack(value) appends to a byte builder: a Blob takes pack(at, value)"},
  {"\"abcd\".setInt(0, 8, 1)\n", 0, 0, 0, rio_ErrorKind_compile, 1, -1, -1, "a String is read-only: pack and setInt need a Blob"},
  {"xs: [4]Int\nn := xs.getInt(0, 8)\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "no such method"},
  {"b: Blob[8]\nn := 5\nb.pack(n, n)\n", 0, 0, 0, rio_ErrorKind_runtime, 3, 0, 0, "pack out of bounds"},
  {"b: Blob[8]\nn := -1\nb.setInt(n, 8, 1)\n", 0, 0, 0, rio_ErrorKind_runtime, 3, 0, 0, "setInt out of bounds"},
  {"b: Blob[8]\nw := 12\nlog(b.getInt(0, w))\n", 0, 0, 0, rio_ErrorKind_runtime, 3, 0, 0, "getInt takes 8, 16, 24 or 32 bits"},
  {"b: Blob[..8]\n_ = b.push(1)\nn := 0\nb.unpack(0, &n)\n", 0, 0, 0, rio_ErrorKind_runtime, 4, 0, 0, "unpack out of bounds"},
  {"b: Blob[..8]\nok := b.format({wide = 4}, 2)\n", 0, 0, 0, rio_ErrorKind_compile, 2, -1, -1, "no such field"},
  {"S :: struct\n  x: Int\nend\nS.f :: proc()\n  self.f()\nend\n", 0, 0, 0, rio_ErrorKind_compile, 5, 8, 1, "recursion is not allowed"},
  {"S :: struct\n  x: Int\nend\nS.x :: proc()\nend\n", 0, 0, 0, rio_ErrorKind_compile, 4, 3, 1, "same name as a field"},
  {"S :: struct\n  x: Int\nend\nS.f :: proc()\nend\nS.f :: proc()\nend\n", 0, 0, 0, rio_ErrorKind_compile, 6, 3, 1, "method already defined"},
  {"S :: struct\n  x: Int\nend\nS.f :: proc()\nend\ns: S\ng := s.f\n", 0, 0, 0, rio_ErrorKind_compile, 7, 8, 1, "method calls need ()"},
  {"S :: struct\n  x: Int\nend\ns: S\ns.nope()\n", 0, 0, 0, rio_ErrorKind_compile, 5, 3, 4, "no such field or method"},
  {"xs: [..2]Int\npush(xs, 1)\n", 0, 0, 0, rio_ErrorKind_compile, 2, 1, 4, "undefined name"},
  {"V :: struct\n  x: Float\nend\nv := {x = 1}\n", 0, 0, 0, rio_ErrorKind_compile, 4, 6, 1, "can't tell which struct"},
  {"V :: struct\n  x: Float\nend\nlog({x = 1})\n", 0, 0, 0, rio_ErrorKind_compile, 4, 5, 1, "can't tell which struct"},
  {"V :: struct\n  x: Float\nend\nn: Int = {x = 1}\n", 0, 0, 0, rio_ErrorKind_compile, 4, 10, 1, "can't tell which struct"},
  {"V :: struct\n  x, y: Int\nend\nxs: [2]Int\nv := V{xs[0]}\n", 0, 0, 0, rio_ErrorKind_compile, 5, 8, 5, "only a name or a.b path"},
  {"V :: struct\n  x, y: Int\nend\nz := 1\nv := V{z}\n", 0, 0, 0, rio_ErrorKind_compile, 5, 8, 1, "no such field"},
  {"V :: struct\n  x, y: Int\nend\nx := 1\nv := V{x, x = 2}\n", 0, 0, 0, rio_ErrorKind_compile, 5, 11, 1, "field set twice"},
  {"V :: struct\n  x, y: Int\nend\nv: V\n{x} = v\n", 0, 0, 0, rio_ErrorKind_compile, 5, 5, 1, "':=' expected"},
  {"V :: struct\n  x, y: Int\nend\nv: V\n{x as} := v\n", 0, 0, 0, rio_ErrorKind_compile, 5, 6, 1, "name expected after 'as'"},
  {"{x} := 5\n", 0, 0, 0, rio_ErrorKind_compile, 1, 8, 1, "only a struct can be destructured"},
  {"V :: struct\n  x, y: Int\nend\nv: V\n{x, z} := v\n", 0, 0, 0, rio_ErrorKind_compile, 5, 11, 1, "no such field to destructure"},
  {"x := Float(3)\n", 0, 0, 0, rio_ErrorKind_compile, 1, 11, 1, "convert with x.toInt()"},
  {"S :: struct\n  a: Int\nend\nfor x in S{}\nend\n", 0, 0, 0, rio_ErrorKind_compile, 4, 10, 3, "for needs a range, array, slice or builder, or a struct with next() -> ?T"},
  {"S :: struct\n  a: Int\nend\nS.next :: proc() -> Int\n  return 1\nend\nfor x in S{}\nend\n", 0, 0, 0, rio_ErrorKind_compile, 7, 10, 3, "a loop's next returns a maybe: next :: proc() -> ?T"},
  {"S :: struct\n  a: Int\nend\nS.next :: proc(k: Int) -> ?Int\n  return nil\nend\nfor x in S{}\nend\n", 0, 0, 0, rio_ErrorKind_compile, 7, 10, 3, "a loop calls next with nothing: its parameters are optional, or none"},
  {"a := [2]Int{1, 4}\nlog(sqrt(a))\n", 0, 0, 0, rio_ErrorKind_compile, 2, 10, 1, "this takes Floats: convert an Int array with .toFloat()"},
  {"a := [2]Float{1, 4}\nb := [3]Float{1, 2, 3}\nlog(min(a, b))\n", 0, 0, 0, rio_ErrorKind_compile, 3, 12, 1, "type mismatch"},
  {"V :: struct\n  x, y: Float\nend\na := V{x = 1}\nb := a + a\n", 0, 0, 0, rio_ErrorKind_compile, 5, 10, -1, "structs don't do arithmetic: use an array of numbers, such as [2]Float (its .x and .y are its elements)"},
  {"V :: struct\n  x, y: Float\nend\na := V{x = 1}\na *= 2.0\n", 0, 0, 0, rio_ErrorKind_compile, 5, 6, -1, "structs don't do arithmetic: use an array of numbers, such as [2]Float (its .x and .y are its elements)"},
  {"V :: struct\n  x, y: Float\nend\na := V{x = 1}\nlog(a < a)\n", 0, 0, 0, rio_ErrorKind_compile, 5, 10, -1, "structs don't order: == and != compare them as wholes"},
  {"S :: struct\n  xs: []Int\nend\nlog(S{} == S{})\n", 0, 0, 0, rio_ErrorKind_compile, 4, -1, -1, "these don't compare with ==: something in them is a view"},
  {"P :: struct\n  f: proc()\nend\na: P\nlog(a == a)\n", 0, 0, 0, rio_ErrorKind_compile, 5, -1, -1, "these don't compare with =="},
  {"a: [2]Int\nb: [3]Int\nlog(a == b)\n", 0, 0, 0, rio_ErrorKind_compile, 3, -1, -1, "type mismatch"},
  {"n := 1\nx := if n > 0\n  1\nend\n", 0, 0, 0, rio_ErrorKind_compile, 4, 1, -1, "an if as a value needs an else"},
  {"n := 1\nx := if n > 0\n  log(1)\nelse\n  2\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, 3, 6, "this line has no value: a branch's last line is its value"},
  {"n := 1\nx := if n > 0\n  y := 1\nelse\n  2\nend\n", 0, 0, 0, rio_ErrorKind_compile, 4, 1, -1, "this branch has no value: its last line is its value (or it ends with return or break)"},
  {"n := 1\nx := switch n\ncase 1 do 2\nend\n", 0, 0, 0, rio_ErrorKind_compile, 4, 1, -1, "a switch as a value needs an else (or, on an enum or a union, a case for each)"},
  {"n := 1\nx := if n > 0\n  1\nelse\n  \"two\"\nend\n", 0, 0, 0, rio_ErrorKind_compile, 5, 3, -1, "type mismatch"},
  {"f :: proc(n: Int)\n  x := if n > 0\n    return\n  else\n    return\n  end\nend\n", 0, 0, 0, rio_ErrorKind_compile, 6, 3, -1, "no branch gives a value, so this has no type: write it (x: T = if ...)"},
  {"c := 0\nc += if c > 0\n  1\nelse\n  2\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, 6, -1, "an if or switch is a value only as all of one, right after :=, = or return"},
  {"P :: struct\n  x: Int\nend\nP.make :: static proc(x: Int) -> P\n  return P{x = x}\nend\nP.get :: proc() -> Int\n  return self.x\nend\np := P.make(1)\nlog(p.make(2))\n", 0, 0, 0, rio_ErrorKind_compile, 11, 7, 4, "a static proc is called on its type (T.name()), not a value"},
  {"P :: struct\n  x: Int\nend\nP.make :: static proc(x: Int) -> P\n  return P{x = x}\nend\nP.get :: proc() -> Int\n  return self.x\nend\nlog(P.get())\n", 0, 0, 0, rio_ErrorKind_compile, 10, 7, 3, "a method is called on a value (x.name()); one on its type is a static proc"},
  {"f :: static proc()\nend\n", 0, 0, 0, rio_ErrorKind_compile, 1, 6, 6, "static is for a proc on a type: T.name :: static proc"},
  {"P :: struct\n  x: Int\nend\nP.bad :: static proc() -> Int\n  return self.x\nend\n", 0, 0, 0, rio_ErrorKind_compile, 5, 10, 4, "undefined name"},
  {"P :: struct\n  x: Int\nend\nP.bad :: static proc() -> Int\n  return P.bad()\nend\n", 0, 0, 0, rio_ErrorKind_compile, 5, 12, 3, "recursion is not allowed"},
  {"s: ?String\nlog(s or 3)\n", 0, 0, 0, rio_ErrorKind_compile, 2, 11, -1, "type mismatch: or on a maybe takes its value type, or the same maybe"},
  {"i: ?Int\nlog(i or 2.5)\n", 0, 0, 0, rio_ErrorKind_compile, 2, 13, -1, "type mismatch: or on a maybe takes its value type, or the same maybe"},
  {"x: ?Int = 2\ny := x or \"s\"\n", 0, 0, 0, rio_ErrorKind_compile, 2, 11, -1, "type mismatch: or on a maybe takes its value type, or the same maybe"},
  {"m: ?Int = 7\nlog((m and m > 5) and not (m and m > 50))\n", 0, 0, 0, rio_ErrorKind_compile, 2, 30, -1, "this maybe is known to hold its value here (it was checked before): use it as one"},
  {"f :: proc(m: ?Int) -> Int\n  if not m do log(1)\n  return m + 1\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, 14, -1, "this may be nil: check first (if x != nil, then x is its value there)"},
  {"f :: proc(m: ?Int, a: Bool) -> Int\n  if a and not m do return 0\n  return m + 1\nend\n", 0, 0, 0, rio_ErrorKind_compile, 3, 14, -1, "this may be nil: check first (if x != nil, then x is its value there)"},
  {"f :: proc(m: ?Int, a: Bool) -> Int\n  if a\n    log(2)\n  case not m\n    return 0\n  end\n  return m + 1\nend\n", 0, 0, 0, rio_ErrorKind_compile, 7, 14, -1, "this may be nil: check first (if x != nil, then x is its value there)"},
  {"f :: proc(m: ?Int) -> Int\n  if not m do return 0\n  m = nil\n  return m + 1\nend\n", 0, 0, 0, rio_ErrorKind_compile, 4, 14, -1, "this may be nil: check first (if x != nil, then x is its value there)"},
  {"U :: union\n  nil\n  Int, String\nend\nf :: proc(x: U) -> Int\n  if x == nil do return 0\n  return x + 1\nend\n", 0, 0, 0, rio_ErrorKind_compile, 7, 14, -1, "type mismatch"},
  {"f := true\ng := f or 3\n", 0, 0, 0, rio_ErrorKind_compile, 2, 11, -1, "expected Bool (or, after and, any value)"},
  {"b: ?Bool = true\nif b\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, 4, 1, "a ?Bool isn't a condition: x or false is whether it's true, x is Bool whether it's there"},
  {"b: ?Bool\nlog(not b)\n", 0, 0, 0, rio_ErrorKind_compile, 2, 10, -1, "a ?Bool isn't a condition: x or false is whether it's true, x is Bool whether it's there"},
  {"s := 1.5.asString()\n", 0, 0, 0, rio_ErrorKind_compile, 1, 19, 1, "no such conversion"},
  {"x := \"1\".toInt(1)\n", 0, 0, 0, rio_ErrorKind_compile, 1, 16, 1, "the base is 2 to 36"},
  {"x := \"1\".toFloat(2)\n", 0, 0, 0, rio_ErrorKind_compile, 1, 18, 1, "toInt takes a base or nothing, toFloat nothing"},
  {"x := \"1\".toInt(2, 3)\n", 0, 0, 0, rio_ErrorKind_compile, 1, 19, 1, "toInt takes a base or nothing, toFloat nothing"},
  {"b := 37\nlog(\"1\".toInt(b))\n", 0, 0, 0, rio_ErrorKind_runtime, 2, 0, 0, "toInt's base is 2 to 36"},
  {"Int.toFloat :: proc() -> Float\n  return 0\nend\n", 0, 0, 0, rio_ErrorKind_compile, 1, 5, 7, "that conversion is built in"},
  /* ...or at the last token of an expression that can only be judged once it's complete */
  {"x := 1\n  y := 2.0 + \"s\"\n", 0, 0, 0, rio_ErrorKind_compile, 2, 14, 3, "type mismatch"},
  {"x := (1 + 2\n", 0, 0, 0, rio_ErrorKind_compile, 1, 11, 1, "unclosed bracket"},
  {"if true\n  x := 1\n", 0, 0, 0, rio_ErrorKind_compile, 2, 8, 1, "missing 'end'"},
  {"log(\"abc)\n", 0, 0, 0, rio_ErrorKind_compile, -1, -1, -1, "unclosed bracket"}, /* (a closing quote left out: the string ends with its line) */
  /* runtime errors report the line */
  {"xs: [4]Int\ni := 2\nf :: proc(n: Int) -> Int\n  return xs[n * 3]\nend\nlog(f(i))\n", 0, 0, 0, rio_ErrorKind_runtime, 4, 0, 0, "index 6 out of bounds (length 4)"},
  {"xs: [..2]Int\nfor j in 0..<3\n  _ = xs.push(j)\nend\nlog(xs.pop(), xs.pop(), xs.pop())\n", 0, 0, 0, rio_ErrorKind_runtime, 5, 0, 0, "pop from empty builder"},
  {"main :: proc()\n  a := 0\n  b := 5\n  log(b / a)\nend\n", 0, 0, 0, rio_ErrorKind_runtime, 4, 0, 0, "division by zero"},
  {"a: [3]Int\nn := 5\nb := a[1..<n]\n", 0, 0, 0, rio_ErrorKind_runtime, 3, 0, 0, "slice out of bounds"},
  {"xs: [2]Int\ni := 0\nfor xs[i] == 0\n  i += 1\nend\n", 0, 0, 0, rio_ErrorKind_runtime, 3, 0, 0, "index 2 out of bounds (length 2)"}, /* rotated loop condition */
  {"a: [3]Int\na[0] = 1\na[2] = 4\nb: [3]Int\nb[0] = 1\nb[2] = 1\nc := a / b\n", 0, 0, 0, rio_ErrorKind_runtime, 7, 0, 0, "division by zero"},
  /* a view of a block's array outlives the block: those slots must not be reused for t, or writing
     through s would forge t's address and length */
  {"s: []Int\nif true\n  a: [2]Int\n  s = a[]\nend\nif true\n  t: []Int = s\n  s[1] = 2000000000\n  s[0] = 4\n  log(t[100000000])\nend\n", 0, 0, 0, rio_ErrorKind_runtime, 10, 0, 0, "index 100000000 out of bounds (length 2)"},
  {"keep :: proc(v: []Int) -> []Int\n  return v\nend\nf :: proc() -> Int\n  s: []Int\n  if true\n    a: [2]Int\n    s = keep(a[])\n  end\n  if true\n    t: []Int = s\n    s[1] = 2000000000\n    return t[100000000]\n  end\n  return 0\nend\nlog(f())\n", 0, 0, 0, rio_ErrorKind_runtime, 13, 0, 0, "index 100000000 out of bounds (length 2)"},
  {"main :: proc()\n  again()\nend\n", 0, 0, 0, rio_ErrorKind_runtime, 2, 0, 0, "rio is already running"},
  {"main :: proc()\n  log(\"x\")\n  boom()\nend\n", 0, 0, 0, rio_ErrorKind_runtime, 3, 0, 0, "the host said no"},
  /* errors with no source position */
  {"N :: 10\n", "N", "2.5", 0, rio_ErrorKind_compile, 0, 0, 0, "-D N: value doesn't fit Int"},
  {"N :: 10\n", "9x", "1", 0, rio_ErrorKind_compile, 0, 0, 0, "-D: bad name 9x"},
  /* ?&T (docs/spec/types.md#references): a view of 0 or 1 thing, checked as slices are */
  {"S :: struct\n  hp: Int\nend\nE :: struct\n  t: ?&S\nend\nkept: E\nf :: proc()\n  s: S\n  kept.t = &s\nend\n", 0, 0, 0, rio_ErrorKind_compile, 10, 12, -1, "would outlive the call"},
  {"S :: struct\n  hp: Int\nend\nK :: struct\n  t: static ?&S\nend\nf :: proc()\n  s: S\n  k := K{t = &s}\nend\n", 0, 0, 0, rio_ErrorKind_compile, 9, 14, -1, "this field is static"},
  {"S :: struct\n  hp: Int\nend\nE :: struct\n  t: ?&S\nend\nf :: proc(e: E) -> Int\n  return e.t.hp\nend\n", 0, 0, 0, rio_ErrorKind_compile, 8, 14, -1, "this may be nil"},
  {"S :: struct\n  hp: Int\nend\nX :: struct\n  r: &S\nend\n", 0, 0, 0, rio_ErrorKind_compile, 5, 6, -1, "make it ?&T"},
  {"S :: struct\n  hp: Int\nend\nX :: struct\n  r: ??&S\nend\n", 0, 0, 0, rio_ErrorKind_compile, 5, 9, -1, "this can already be nil"},
  {"Node :: struct\n  n: Node\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, 6, -1, "a struct can't hold itself"},
  {"Node :: struct\n  kids: [][2]Node\nend\n", 0, 0, 0, rio_ErrorKind_compile, 2, 14, -1, "a struct can't hold itself"},
  {"S :: struct\n  hp: Int\nend\nf :: proc() -> []S\n  s: S\n  r: ?&S = &s\n  return r[]\nend\n", 0, 0, 0, rio_ErrorKind_compile, 7, 10, -1, "a view of the proc's own memory"},
  {"S :: struct\n  hp: Int\nend\nkept: []S\nf :: proc(p: &S)\n  r: ?&S = &p\n  kept = r[]\nend\n", 0, 0, 0, rio_ErrorKind_compile, 7, 10, -1, "came in as a parameter"},
  {"S :: struct\n  hp: Int\nend\ns: S\nr: ?&S = &s\nv := r[0..<1]\n", 0, 0, 0, rio_ErrorKind_compile, 6, 8, -1, "a ?&T is sliced whole"},
  {"S :: struct\n  hp: Int\nend\nE :: struct\n  t: ?&S\nend\nkept: [2]E\nf :: proc()\n  s: S\n  e := E{t = &s}\n  kept[0] = e\nend\n", 0, 0, 0, rio_ErrorKind_compile, 11, 13, -1, "holds a view of the proc's own memory"},
  {"S :: struct\n  hp: Int\nend\nE :: struct\n  t: ?&S\nend\nkept: E\nf :: proc(s: &S)\n  kept.t = &s\nend\n", 0, 0, 0, rio_ErrorKind_compile, 9, 12, -1, "came in as a parameter"},
  {"S :: struct\n  hp: Int\nend\nE :: struct\n  t: ?&S\nend\nkept: E\nf :: proc()\n  s: S\n  e := E{t = &s}\n  if r := e.t\n    kept.t = &r\n  end\nend\n", 0, 0, 0, rio_ErrorKind_compile, 12, 14, -1, "would outlive the call"},
  {"S :: struct\n  hp: Int\nend\nE :: struct\n  t: ?&S\nend\ng: [2]S\ne: E\ne.t = &g\n", 0, 0, 0, rio_ErrorKind_compile, 9, 7, -1, "type mismatch"},
  {"S :: struct\n  hp: Int\nend\nE :: struct\n  t: ?&S\nend\nb: Blob[..64]\ne: E\n_ = b.pack(e)\n", 0, 0, 0, rio_ErrorKind_compile, 9, 12, -1, "only plain data packs"},
  {"X :: struct[T]\n  r: ?&T\nend\nf :: proc[T](xs: []T, out: []X[T])\n  out[0] = {r = &xs[0]}\nend\n", 0, 0, 0, rio_ErrorKind_compile, 5, 12, -1, "came in as a parameter"},
  {"S :: struct\n  hp: Int\nend\nE :: struct\n  t: ?&S\nend\nm: ?Int\ne: E\nx := m and e.t\n", 0, 0, 0, rio_ErrorKind_compile, 9, 14, -1, "this can already be nil"},
  {"S :: struct\n  hp: Int\nend\nX :: struct\n  r: ?&Int\nend\nP :: struct\n  name: String\n  x: X\nend\nps: [2]P\nps.sort(.x.r.name)\n", 0, 0, 0, rio_ErrorKind_compile, 12, 14, -1, "only a struct has fields"},
  {"S :: struct\n  hp: Int\nend\nf :: proc() -> ?&S\n  s: S\n  return &s\nend\n", 0, 0, 0, rio_ErrorKind_compile, 6, 10, -1, "returns a view of the proc's own memory"},
  {"S :: struct\n  hp: Int\nend\nkept: ?&S\nf :: proc(t: ?&S)\n  kept = t\nend\n", 0, 0, 0, rio_ErrorKind_compile, 6, 10, -1, "came in as a parameter"},
  {"S :: struct\n  hp: Int\nend\nkept: [2]?&S\nf :: proc()\n  s: S\n  xs := [2]?&S{&s, nil}\n  kept = xs\nend\n", 0, 0, 0, rio_ErrorKind_compile, 8, 10, -1, "holds a view of the proc's own memory"},
  {"S :: struct\n  hp: Int\nend\nkeep :: proc(t: static ?&S)\nend\nf :: proc()\n  s: S\n  keep(&s)\nend\n", 0, 0, 0, rio_ErrorKind_compile, 8, 8, -1, "a static parameter"},
  {"S :: struct\n  hp: Int\nend\nE :: struct\n  t: ?&S\nend\na: E\nb: E\nlog(a == b)\n", 0, 0, 0, rio_ErrorKind_compile, 9, 11, -1, "these don't compare with =="},
  {"S :: struct\n  hp: Int\nend\nE :: struct\n  t: ?&S\nend\na: E\nb: E\nlog(a.t == b.t)\n", 0, 0, 0, rio_ErrorKind_compile, 9, 15, -1, "compares only with nil"},
  {"S :: struct\n  hp: Int\nend\nf :: host proc(t: ?&S)\n", 0, 0, 0, rio_ErrorKind_compile, 4, 20, -1, "a host proc can't take or give a ?&T"},
  {"x := 1\n", 0, 0, 4096, rio_ErrorKind_compile, 0, 0, 0, "not enough memory for the compiler"},
  /* success clears the previous error */
  {"x := 1\n", 0, 0, 0, rio_ErrorKind_none, 0, 0, 0, ""},
};

static rio_Usage usage; /* (where a compile's room went) */
static int reported; /* (errors reported to rio_setErrorFn's fn) */
static void countError(void *data, rio_Error e) { (void)e; (*(int *)data)++; }
static void boom(rio_Vm *v, rio_Val *a) { (void)a; rio_trap(v, "the host said no"); }
/* calls back into rio, which is refused: procs that never run at the same time share memory */
static void again(rio_Vm *v, rio_Val *a) {
  char m[128]; const char *e; size_t i;
  (void)a;
  if (rio_call(v, rio_findProc(v, "main")) == -1) {
    for (e = rio_error(v), i = 0; e[i] && i < sizeof m - 1; i++) m[i] = e[i];
    m[i] = 0; rio_trap(v, m);
  }
}

/* a source read through rio_compileStream, counting the passes over it (reads from its start) */
typedef struct { const char *src; uint32_t len; int passes; } HintSrc;
static int hintRead(void *ud, char *buf, uint32_t at, uint32_t n) {
  HintSrc *h = (HintSrc *)ud;
  if (at == 0) h->passes++;
  if (at >= h->len) return 0;
  if (n > h->len - at) n = h->len - at;
  memcpy(buf, h->src + at, n);
  return (int)n;
}
/* a source read through rio_compileStream, its reads counted: all, those that got fewer bytes than asked
   (its end), and those of one byte; the passes over it (reads from its start) */
typedef struct { const char *src; uint32_t len; int reads, short_, bytes1, passes; } CountSrc;
static int countRead(void *ud, char *buf, uint32_t at, uint32_t n) {
  CountSrc *t = (CountSrc *)ud;
  uint32_t got = at >= t->len ? 0 : n > t->len - at ? t->len - at : n;
  t->reads++;
  if (at == 0 && n) t->passes++;
  if (n && got < n) t->short_++;
  if (n == 1) t->bytes1++;
  memcpy(buf, t->src + at, got);
  return (int)got;
}
int main(void) {
  int i, fails = 0, n = (int)(sizeof cases / sizeof cases[0]), pass;
  for (pass = 0; pass < 2; pass++) /* with a code buffer, then with the code in mem */
  for (i = 0; i < n; i++) {
    const Case *c = &cases[i]; rio_Error e; int f;
    rio_init(&vm, mem, c->memsize ? c->memsize : sizeof mem, pass ? 0 : code, 4096);
    rio_addFfi(&vm, "boom", "", boom);
    rio_addFfi(&vm, "again", "", again);
    if (c->def) rio_define(&vm, c->def, c->defval);
    if (!rio_compile(&vm, c->src, (uint32_t)strlen(c->src)) && !rio_run(&vm)) {
      if ((f = rio_findProc(&vm, "main")) >= 0) rio_call(&vm, f);
    }
    e = rio_errorInfo(&vm);
    if (e.kind != c->kind || (c->line >= 0 && e.line != c->line) || (c->col >= 0 && e.col != c->col) ||
        (c->len >= 0 && e.len != c->len) || !strstr(e.msg, c->msg)) {
      printf("FAIL case %d%s: got kind %d %d:%d len %d \"%s\"; want kind %d %d:%d len %d \"%s\"\n",
             i, pass ? " (code in mem)" : "", e.kind, e.line, e.col, e.len, e.msg, c->kind, c->line, c->col, c->len, c->msg);
      fails++;
    }
  }
  n *= 2;
  { /* a line of over 4096 instructions: the packed line table takes long steps; the error is on line 4 */
    static char big[40000]; static rio_Instr bigcode[8192]; int k, len = sprintf(big, "xs: [2]Int\nx := 1\ni := 5\ny := x");
    rio_Error e;
    for (k = 0; k < 5000; k++) len += sprintf(big + len, " + x");
    len += sprintf(big + len, " + xs[i]\n");
    rio_init(&vm, mem, sizeof mem, bigcode, 8192);
    n++;
    if (rio_compile(&vm, big, (uint32_t)len)) { printf("FAIL long line: %s\n", rio_error(&vm)); fails++; }
    else {
      rio_run(&vm); e = rio_errorInfo(&vm);
      if (e.kind != rio_ErrorKind_runtime || e.line != 4) { printf("FAIL long line: kind %d line %d \"%s\"\n", e.kind, e.line, e.msg); fails++; }
    }
  }
  { /* code compiled into mem outgrows the eighth it starts with: it takes the string pool's free room, the strings moving
       up as it does, string literals (in the pool) right where it grows, and each one still right */
    static char src[200000];
    static unsigned char room[256 << 10];
    int k, len = sprintf(src, "count :: proc(a: Int, s: String) -> Int\n  n := a\n  for ch in s do n += ch\n  return n\nend\n"
                              "total := 0\nx := 1\ny := 2\n");
    long want = 0, x = 1;
    for (k = 0; k < 250; k++) {
      len += sprintf(src + len, "total += count(%d + total %% 7, \"s%dx\") + count(1, \"q%dr\")\n"
                                "x = (x + y * 3) %% 1000 + x * y %% 9\nx = (x + y * 3) %% 1000 + x * y %% 9\n"
                                "x = (x + y * 3) %% 1000 + x * y %% 9\n", k, k, k); /* (more code, no more constants) */
      want = want + k + want % 7 + 's' + 'x' + 1 + 'q' + 'r';
      { int d = k; do { want += 2 * ('0' + d % 10); d /= 10; } while (d); }
      { int r; for (r = 0; r < 3; r++) x = (x + 6) % 1000 + x * 2 % 9; }
    }
    len += sprintf(src + len, "assert(total == %ld and x == %ld, \"the strings, after the code took their room\")\n", want, x);
    rio_init(&vm, room, sizeof room, 0, 0);
    n++;
    if (rio_compile(&vm, src, (uint32_t)len)) { printf("FAIL code outgrowing its room: %s\n", rio_error(&vm)); fails++; }
    else if (rio_run(&vm)) { printf("FAIL code outgrowing its room, run: %s\n", rio_error(&vm)); fails++; }
    else if (vm.codeLen <= rio_limitsFor(sizeof room).code / 2) { /* (it starts with an eighth) */ printf("FAIL code outgrowing its room: only %u instructions\n", vm.codeLen); fails++; }
  }
  { /* the tables share their room: a program with more procs than a share of the room would give them (in 256 KB,
       300ish) compiles, its tables as the survey counts them */
    static char src[60000];
    static unsigned char room[256 << 10];
    int k, len = 0;
    for (k = 0; k < 400; k++) len += sprintf(src + len, "p%d :: proc() -> Int do return %d\n", k, k);
    len += sprintf(src + len, "total := 0\n");
    for (k = 0; k < 400; k += 50) len += sprintf(src + len, "total += p%d()\n", k);
    len += sprintf(src + len, "assert(total == %d, \"each proc there\")\n", 0 + 50 + 100 + 150 + 200 + 250 + 300 + 350);
    rio_init(&vm, room, sizeof room, 0, 0);
    n++;
    rio_trackUsage(&vm, &usage);
    if (rio_compile(&vm, src, (uint32_t)len)) { printf("FAIL more procs than the tables start with: %s\n", rio_error(&vm)); fails++; }
    else if (rio_run(&vm)) { printf("FAIL more procs than the tables start with, run: %s\n", rio_error(&vm)); fails++; }
    else if (usage.cap.procs != usage.used.procs || usage.used.procs != 400) { /* (the survey counted them: just that) */
      printf("FAIL more procs than the tables start with: room for %u procs, %u used\n", usage.cap.procs, usage.used.procs); fails++;
    }
    rio_trackUsage(&vm, 0);
    /* and an error past them: reported once (the try that ran out of procs reported nothing) */
    len += sprintf(src + len, "nope()\n");
    rio_init(&vm, room, sizeof room, 0, 0);
    rio_setErrorFn(&vm, countError, &reported);
    reported = 0;
    n++;
    if (!rio_compile(&vm, src, (uint32_t)len) || reported != 1 || !strstr(rio_error(&vm), "undefined name")) {
      printf("FAIL an error past more procs than the tables start with: reported %d, \"%s\"\n", reported, rio_error(&vm)); fails++;
    }
  }
  { /* a proc nothing calls, dropped, with a big local: compiled again with no room for that, so the
       program has as much free as without the proc (a library's procs a program doesn't use, say) */
    static const char *const with = "unused :: proc() -> Int\n  room: Blob[60000]\n  room[0] = 1\n  return room[0]\nend\nlog(1)\n";
    static const char *const without = "log(1)\n";
    static unsigned char room[256 << 10];
    uint32_t freeWith, freeWithout;
    rio_init(&vm, room, sizeof room, 0, 0);
    rio_trackUsage(&vm, &usage);
    n++;
    if (rio_compile(&vm, with, (uint32_t)strlen(with))) { printf("FAIL a dropped proc's big local: %s\n", rio_error(&vm)); fails++; }
    freeWith = usage.free;
    rio_init(&vm, room, sizeof room, 0, 0);
    rio_trackUsage(&vm, &usage);
    if (rio_compile(&vm, without, (uint32_t)strlen(without))) { printf("FAIL without a dropped proc: %s\n", rio_error(&vm)); fails++; }
    freeWithout = usage.free;
    rio_trackUsage(&vm, 0);
    if (freeWith + 1024 < freeWithout) { printf("FAIL a dropped proc's big local kept its room: %u free, %u without the proc\n", freeWith, freeWithout); fails++; }
  }
  { /* procs nothing calls, among ones that do: the check measuring the program finds them, and the
       compile drops each one's code as it ends, so a program that fits only without them fits (a
       library's procs a program doesn't use, say); those called, between them and after them, run */
    static char src[160 << 10];
    static unsigned char room[96 << 10];
    int len = 0, i;
    for (i = 0; i < 300; i++) { /* (each calling the one before: none called from code that runs) */
      len += sprintf(src + len, "dead%d :: proc(x: Int) -> Int\n  a := x * 3 + %d\n  b := a * a - x\n  if b > 100 do b -= a\n  return b + a * 2", i, i);
      len += sprintf(src + len, i ? " + dead%d(b)\nend\n" : "\nend\n", i - 1);
      if (i == 150) len += sprintf(src + len, "mid :: proc(x: Int) -> Int do return x * 2\n");
    }
    len += sprintf(src + len, "last :: proc(x: Int) -> Int do return mid(x) + 1\nif last(20) != 41 do log(1 / (last(20) - 41))\n");
    rio_init(&vm, room, sizeof room, 0, 0);
    n++;
    if (rio_compile(&vm, src, (uint32_t)len)) { printf("FAIL procs nothing calls, dropped: %s\n", rio_error(&vm)); fails++; }
    else if (rio_run(&vm)) { printf("FAIL procs nothing calls, dropped, run: %s\n", rio_error(&vm)); fails++; }
    { /* and one full of strings, nothing calling it: its body passed over, not compiled (its strings never
         made), so the strings take what they did without it */
      static char more[200 << 10];
      uint32_t without, with;
      int m = sprintf(more, "%s", src), j;
      rio_init(&vm, room, sizeof room, 0, 0);
      rio_trackUsage(&vm, &usage);
      n++;
      if (rio_compile(&vm, src, (uint32_t)len)) { printf("FAIL its strings, without: %s\n", rio_error(&vm)); fails++; }
      without = usage.strings;
      m += sprintf(more + m, "talk :: proc() -> Int\n  n := 0\n");
      for (j = 0; j < 100; j++) m += sprintf(more + m, "  n += \"a string nothing reads, number %03d\".len()\n", j);
      m += sprintf(more + m, "  return n\nend\n");
      rio_init(&vm, room, sizeof room, 0, 0);
      rio_trackUsage(&vm, &usage);
      if (rio_compile(&vm, more, (uint32_t)m)) { printf("FAIL its strings, with: %s\n", rio_error(&vm)); fails++; }
      with = usage.strings;
      rio_trackUsage(&vm, 0);
      if (with > without + 256) { printf("FAIL a proc nothing calls: its strings made all the same, %u bytes, %u without it\n", with, without); fails++; }
    }
  }
  { /* a long program, all of it run: the slot map sized to the slots a check counted, not to the code
       (packing the code takes 3 bytes each 8 instructions of it, not 2 an instruction), so a program
       whose code fills the room fits */
    static char src[160 << 10];
    static unsigned char room[88 << 10];
    int len = 0, i;
    for (i = 0; i < 260; i++) {
      len += sprintf(src + len, "live%d :: proc(x: Int) -> Int\n  a := x * 3 + %d\n  b := a * a - x\n  if b > 100 do b -= a\n  return b + a * 2", i, i);
      len += sprintf(src + len, i ? " + live%d(b %% 7)\nend\n" : "\nend\n", i - 1);
    }
    len += sprintf(src + len, "if live259(1) == 0 do log(1)\n");
    rio_init(&vm, room, sizeof room, 0, 0);
    n++;
    if (rio_compile(&vm, src, (uint32_t)len)) { printf("FAIL a long program's slot map: %s\n", rio_error(&vm)); fails++; }
    else if (rio_run(&vm)) { printf("FAIL a long program's slot map, run: %s\n", rio_error(&vm)); fails++; }
    { /* twice as long, in the same room: it doesn't fit, and the error says the room ran out (as the last
         try, its tables grown, had it), not the table the first try filled ("too many procs") */
      int k = len - (int)strlen("if live259(1) == 0 do log(1)\n");
      for (i = 260; i < 520; i++) {
        k += sprintf(src + k, "live%d :: proc(x: Int) -> Int\n  a := x * 3 + %d\n  b := a * a - x\n  if b > 100 do b -= a\n  return b + a * 2", i, i);
        k += sprintf(src + k, " + live%d(b %% 7)\nend\n", i - 1);
      }
      k += sprintf(src + k, "if live519(1) == 0 do log(1)\n");
      rio_init(&vm, room, sizeof room, 0, 0);
      n++;
      if (!rio_compile(&vm, src, (uint32_t)k)) { printf("FAIL a program too long for its room: compiled\n"); fails++; }
      else if (strstr(rio_error(&vm), "too many") || !(strstr(rio_error(&vm), "memory") || strstr(rio_error(&vm), "too large"))) { printf("FAIL a program too long for its room, said: %s\n", rio_error(&vm)); fails++; }
    }
  }
  { /* procs of some size (30 statements each), in a room the program fits only with each proc packed as it
       ends (plans/packed-procs.md): all its code at 8 bytes an instruction is more than the room has;
       packed as it goes (about 5), it fits, and runs */
    static char src[160 << 10];
    static unsigned char room[160 << 10]; /* (packed as they end: it fits; not, it runs out of room) */
    int len = 0, i, j;
    for (i = 0; i < 120; i++) {
      len += sprintf(src + len, "big%d :: proc(x: Int) -> Int\n  a := x + %d\n  b := 0\n", i, i);
      for (j = 0; j < 30; j++) len += sprintf(src + len, "  b = b * %d + a %% %d - x\n", j + 2, j + 3);
      len += sprintf(src + len, i ? "  return b + big%d(x %% 5)\nend\n" : "  return b\nend\n", i - 1);
    }
    len += sprintf(src + len, "if big119(3) == 12345 do log(1)\n");
    rio_init(&vm, room, sizeof room, 0, 0);
    n++;
    if (rio_compile(&vm, src, (uint32_t)len)) { printf("FAIL procs packed as they end: %s\n", rio_error(&vm)); fails++; }
    else if (rio_run(&vm)) { printf("FAIL procs packed as they end, run: %s\n", rio_error(&vm)); fails++; }
    else if (!vm.packProcs) { printf("FAIL procs packed as they end: it fit without\n"); fails++; }
    { /* the same program with room to spare: its code the same (packed as they end, whatever the room), so
         whether a program fits never depends on how much room its compiler had (Rinc's Maps, 2026-12-20: 1.7 KB
         more code where the room was short, as its library's files came from a card, not built in) */
      static unsigned char roomy[1 << 20];
      uint32_t tight = vm.codeLen;
      rio_init(&vm, roomy, sizeof roomy, 0, 0);
      n++;
      if (rio_compile(&vm, src, (uint32_t)len)) { printf("FAIL procs packed, with room: %s\n", rio_error(&vm)); fails++; }
      else if (vm.codeLen != tight || !vm.packProcs) { printf("FAIL procs packed, with room: %u code units, against %u in less room\n", vm.codeLen, tight); fails++; }
    }
    { /* packed procs made short again (rio_tightenPacked): their globals, and their own frames' slots, in short
         forms as unpacked code has them, so packed code is no bigger than the same program unpacked (a compile
         with scratch of its own: a jump around each proc). It was, by 1.6%: Rinc's Maps no longer fit (2026-12-20) */
      static char src2[64 << 10];
      static unsigned char mem2[1 << 20], scratch[1 << 20];
      uint32_t packed;
      int len2 = sprintf(src2, "total := 0\nkept: [64]Int\n");
      for (i = 0; i < 100; i++)
        len2 += sprintf(src2 + len2, "g%d :: proc(x: Int) -> Int\n  y := x * %d + total\n  kept[%d] = y + kept[%d]\n  total = total + y\n  return y\nend\n", i, i + 3, i % 64, (i + 1) % 64);
      for (i = 0; i < 100; i++) len2 += sprintf(src2 + len2, "_ = g%d(%d)\n", i, i);
      rio_init(&vm, mem2, sizeof mem2, 0, 0);
      n++;
      if (rio_compile(&vm, src2, (uint32_t)len2)) { printf("FAIL packed procs made short: %s\n", rio_error(&vm)); fails++; }
      else if (!vm.packProcs) { printf("FAIL packed procs made short: not packed\n"); fails++; }
      else {
#ifndef rio_PACK_PROCS_ALWAYS /* (there every compile packs, the unpacked one to measure against too: the usual build measures it) */
        packed = vm.codeLen;
        rio_init(&vm, mem2, sizeof mem2, 0, 0);
        if (rio_compileScratch(&vm, src2, (uint32_t)len2, scratch, sizeof scratch)) { printf("FAIL packed procs made short, unpacked: %s\n", rio_error(&vm)); fails++; }
        else if (vm.packProcs || packed > vm.codeLen) { printf("FAIL packed procs made short: %u code units packed, against %u unpacked\n", packed, vm.codeLen); fails++; }
#else
        (void)packed; (void)scratch;
#endif
      }
    }
  }
  { /* long strings, few names, in a room they fit once its tables are as the program uses them: the first try
       (its tables a share of the room) runs out of room in a string, and that's a room filling as any other:
       compiled again, sized as measured (Rinc's Maps, its many messages, 2026-12-05) */
    static char src[96 << 10];
    static unsigned char room[120 << 10]; /* (60 KB of strings: it fits from 108 KB; at first, 144) */
    int len = 0, i, j;
    for (i = 0; i < 300; i++) {
      len += sprintf(src + len, "s%d := \"", i);
      for (j = 0; j < 200; j++) src[len++] = (char)('a' + (i + j) % 26);
      len += sprintf(src + len, "\"\n");
    }
    len += sprintf(src + len, "if s%d.len() != 200 do log(0)\n", 299);
    rio_init(&vm, room, sizeof room, 0, 0);
    n++;
    if (rio_compile(&vm, src, (uint32_t)len)) { printf("FAIL long strings in a room they fit, sized: %s\n", rio_error(&vm)); fails++; }
    else if (rio_run(&vm)) { printf("FAIL long strings, run: %s\n", rio_error(&vm)); fails++; }
  }
  { /* an error past a table that filled, in a room too small to grow it: a program that fits only with its
       unused procs dropped (as the dropped procs' case above), which needs a check finding no error. With
       one, the check's error is said, at its line, once: not the table that filled, after compiling again
       and again with no room (Rinc's Paint against an older library, 2026-11-30) */
    static char src[160 << 10];
    static unsigned char room[96 << 10];
    int len = 0, i, line;
    for (i = 0; i < 300; i++) {
      len += sprintf(src + len, "dead%d :: proc(x: Int) -> Int\n  a := x * 3 + %d\n  b := a * a - x\n  if b > 100 do b -= a\n  return b + a * 2", i, i);
      len += sprintf(src + len, i ? " + dead%d(b)\nend\n" : "\nend\n", i - 1);
    }
    line = 300 * 6 + 1;
    len += sprintf(src + len, "nope()\n");
    rio_init(&vm, room, sizeof room, 0, 0);
    rio_setErrorFn(&vm, countError, &reported);
    reported = 0;
    n++;
    if (!rio_compile(&vm, src, (uint32_t)len) || reported != 1 || !strstr(rio_error(&vm), "undefined name") || rio_errorInfo(&vm).line != line) {
      printf("FAIL an error past a table that filled, in a small room: reported %d, line %d, \"%s\"\n", reported, rio_errorInfo(&vm).line, rio_error(&vm)); fails++;
    }
  }
  { /* the layout (plans/two-pass-compiler.md): a program whose tables a share of the room wouldn't hold, and
       most of whose procs nothing reaches, compiled with its tables exact and the unreached left out. The
       room's tight: the survey reads it three times (its first tables, too few procs; then no room for its
       records, the tables then as it used them), then the compile */
    static char src[160 << 10];
    static unsigned char room[96 << 10];
    HintSrc h;
    int len = 0, i;
    rio_Usage u;
    for (i = 0; i < 300; i++) {
      len += sprintf(src + len, "dead%d :: proc(x: Int) -> Int\n  a := x * 3 + %d\n  b := a * a - x\n  if b > 100 do b -= a\n  return b + a * 2", i, i);
      len += sprintf(src + len, i ? " + dead%d(b)\nend\n" : "\nend\n", i - 1);
    }
    len += sprintf(src + len, "zero := 0\nlast :: proc(x: Int) -> Int do return x + 1\nif last(20) != 21 do log(1 / zero)\n");
    rio_init(&vm, room, sizeof room, 0, 0);
    rio_trackUsage(&vm, &u);
    h.src = src; h.len = (uint32_t)len; h.passes = 0;
    n++;
    if (rio_compileStream(&vm, hintRead, &h) || rio_run(&vm)) { printf("FAIL the layout: %s\n", rio_error(&vm)); fails++; }
#ifdef rio_SURVEY_CHECK /* (a test build, each compile surveyed again first: a pass more) */
    h.passes--;
#endif
    if (h.passes != 4 || u.used.procs != u.cap.procs || u.used.symbols != u.cap.symbols || u.droppedProcs != 300) {
      printf("FAIL the layout: %d passes, procs %u of %u, symbols %u of %u, %u dropped\n", h.passes, u.used.procs, u.cap.procs, u.used.symbols, u.cap.symbols, u.droppedProcs); fails++;
    }
    /* (and the constants exactly what's written makes, the unreached procs' left out: theirs are 300; the
       slots, what's written needs: of the unreached, only their heads, a parameter and a result each, 600) */
    n++;
    if (u.cap.consts != (u.used.consts < 16 ? 16 : u.used.consts) || u.cap.slots > u.cap.consts + 600 + 64) {
      printf("FAIL the layout's constants and slots: constants %u of %u, slots %u for %u constants\n", u.used.consts, u.cap.consts, u.cap.slots, u.cap.consts); fails++;
    }
  }
  { /* reading a part at a time: a read that gets fewer bytes than it asked for has reached the text's end,
       so nothing reads past it again (a declaration's look ahead, near the end, read the end again each
       time), and the text's length isn't looked for unless a table fills (it read a byte at a time) */
    static char src[8 << 10];
    static unsigned char room[96 << 10];
    CountSrc t;
    int len = 0, k;
    for (k = 0; k < 120; k++) len += sprintf(src + len, "c%d :: %d\n", k, k);
    len += sprintf(src + len, "assert(c119 == 119, \"read\")\n");
    t.src = src; t.len = (uint32_t)len; t.reads = t.short_ = t.bytes1 = t.passes = 0;
    rio_init(&vm, room, sizeof room, 0, 0);
    rio_setSourceWindow(&vm, 512);
    n++;
    if (rio_compileStream(&vm, countRead, &t) || rio_run(&vm)) { printf("FAIL reading a part at a time: %s\n", rio_error(&vm)); fails++; }
    else if (t.short_ > t.passes || t.bytes1) { printf("FAIL reading a part at a time: %d reads, %d past what was read to the end, %d of a byte\n", t.reads, t.short_ - t.passes, t.bytes1); fails++; }
  }
  { /* the layout's constants: room for a literal to fold when its words are there already (it needs room
       for them, as it's folded, above what the constants come to), an unreached proc's left out */
    static const char *const src =
      "unused :: proc(x: Int) -> Int do return x * 1001 + 1002 * x - 1003 + 1004 * x + 1005 - 1006 * x + 1007\n"
      "h :: proc(x: Int) -> Int do return x * 21 + 22 * x - 23 + 24 * x + 25 - 26 * x + 27 * x - 28 + 29 * x - 30 + 31 * x - 32 + 33 * x\n"
      "f :: proc(i: Int) -> Int\n  xs := [8]Int{11, 12, 13, 14, 15, 16, 17, 18}\n  return xs[i]\nend\n"
      "total := h(91) + f(2)\n"
      "g :: proc(i: Int) -> Int\n  ys := [8]Int{11, 12, 13, 14, 15, 16, 17, 18}\n  return ys[i]\nend\n"
      "assert(total + g(1) == 14588, \"folded\")\n";
    static unsigned char room[64 << 10];
    HintSrc h;
    rio_Usage u;
    h.src = src; h.len = (uint32_t)strlen(src); h.passes = 0;
    rio_init(&vm, room, sizeof room, 0, 0);
    rio_trackUsage(&vm, &u);
    n++;
    if (rio_compileStream(&vm, hintRead, &h) || rio_run(&vm)) { printf("FAIL a literal folded into the layout's constants: %s\n", rio_error(&vm)); fails++; }
#ifdef rio_SURVEY_CHECK /* (a test build, each compile surveyed again first: a pass more) */
    h.passes--;
#endif
    if (h.passes != 2 || u.used.consts != 32) { /* (tried again, the room too small: the unreached proc's constants too) */
      printf("FAIL a literal folded into the layout's constants: %d passes, %u constants\n", h.passes, u.used.consts); fails++;
    }
    rio_trackUsage(&vm, 0);
  }
  { /* a program too big for its room: said before it's written, with how much more it needs (not, as the old
       tries had it, an error past where a table ran out) */
    static char src[96 << 10];
    static unsigned char room[64 << 10];
    int len = 0, k;
    for (k = 0; k < 300; k++)
      len += sprintf(src + len, "p%d :: proc(x: Int) -> Int\n  y := x * %d + 3\n  if y > 100 do y -= x\n  return y + x * 2\nend\n", k, k);
    len += sprintf(src + len, "t := 0\n");
    for (k = 0; k < 300; k++) len += sprintf(src + len, "t += p%d(%d)\n", k, k);
    rio_init(&vm, room, sizeof room, 0, 0);
    n++;
    if (!rio_compile(&vm, src, (uint32_t)len) || !strstr(rio_error(&vm), "out of compiler memory: the program needs ") ||
        !strstr(rio_error(&vm), " bytes more") || rio_errorInfo(&vm).line) {
      printf("FAIL a program too big for its room: \"%s\"\n", rio_error(&vm)); fails++;
    }
  }
  { /* explicit limits: tiny tables fail cleanly, and a scratch buffer too small for them is refused */
    static unsigned char scratch[1 << 16];
    static const char *many = "a := 1\nb := 2\nc := 3\nd := 4\ne := 5\nf := 6\ng := 7\nh := 8\n";
    rio_Limits l = rio_limitsFor(sizeof scratch);
    rio_Error e;
    l.symbols = 48; /* the builtins take 43 (core too: pi, tau, inf and nan among them), so the 6th global is one too many */
    rio_init(&vm, mem, sizeof mem, code, 4096);
    if (!rio_compileWith(&vm, many, (uint32_t)strlen(many), scratch, sizeof scratch, &l) ||
        !strstr((e = rio_errorInfo(&vm)).msg, "too many symbols") || e.line != 6) {
      printf("FAIL explicit limits: \"%s\"\n", rio_error(&vm)); fails++; n++;
    } else n++;
    l = rio_limitsFor(1 << 20);
    rio_init(&vm, mem, sizeof mem, code, 4096);
    if (!rio_compileWith(&vm, many, (uint32_t)strlen(many), scratch, sizeof scratch, &l) ||
        !strstr(rio_error(&vm), "scratch too small for these limits")) {
      printf("FAIL limits bigger than scratch: \"%s\"\n", rio_error(&vm)); fails++; n++;
    } else n++;
  }
  { /* a big local (above the slots: not one of them) used whole, with few slots and much memory: the view
       marks are read and written only within the slots they're kept for (past them they once reached far
       into other tables; a board faulted: Rinc's Music, 2026-11-29. The sanitizer's run sees any return) */
    static unsigned char scratch[1 << 16];
    static const char *big = "Big :: struct\n  a: [40]Int\n  b: [40]Int\nend\n"
                             "sum :: proc(v: &Big) -> Int do return v.a[0] + v.b[39]\n"
                             "make :: proc() -> Int\n  big: Big\n  big.a[0] = 3\n  big.b[39] = 4\n  copy: Big = big\n  return sum(&copy)\nend\n"
                             "got := make()\n";
    rio_Limits l = rio_limitsFor(sizeof scratch);
    l.slots = 2048; /* (memory's 1 MB: its top, where a big local goes, far past slot 2048) */
    rio_init(&vm, mem, sizeof mem, code, 4096);
    if (rio_compileWith(&vm, big, (uint32_t)strlen(big), scratch, sizeof scratch, &l) || rio_run(&vm)) {
      printf("FAIL a big local, few slots: \"%s\"\n", rio_error(&vm)); fails++; n++;
    } else n++;
  }
  { /* memory left as a host's last program left it (here all ones): the compiler's tables are carved from it, so
       each entry must be made whole, not trusted to be zero. A built-in struct's fields (Range's, Format's) once
       kept a stale bitfield's bits, and r.last read bits of the word (found through Rinc: 2026-12-13) */
    static const char *src = "Span :: struct\n  a: Int\n  b: Int\nend\n"
                             "Span.range :: proc(s: Int) -> Range do return self.a + s..<self.b + s\n"
                             "Span.width :: proc() -> Format do return Format{width = self.b, digits = self.a}\n"
                             "t := Span{a = 1, b = 3}\nr := t.range(0)\nf := t.width()\nmore := 2..<5\n"
                             "assert(r.first == 1 and r.last == 2 and t.range(1).last == 3 and more.last == 4)\n"
                             "assert(f.width == 3 and f.digits == 1 and f.places == 0)\n"
                             "apply :: proc(g: proc(Int) -> Int, x: Int) -> Int do return g(x)\n"
                             "twice :: callback proc(x: Int) -> Int do return x * 2\nassert(apply(twice, 4) == 8)\n";
    static unsigned char scratch[1 << 16];
    int how;
    for (how = 0; how < 2; how++, n++) { /* (the compiler in mem, then in a scratch of its own with limits) */
      rio_Limits l = rio_limitsFor(sizeof scratch);
      rio_init(&vm, mem, sizeof mem, code, 4096);
      memset(mem, 0xFF, sizeof mem);
      memset(scratch, 0xFF, sizeof scratch);
      if ((how ? rio_compileWith(&vm, src, (uint32_t)strlen(src), scratch, sizeof scratch, &l) : rio_compile(&vm, src, (uint32_t)strlen(src))) ||
          rio_run(&vm)) {
        printf("FAIL tables carved from memory not zeroed (%s): \"%s\"\n", how ? "limits" : "in mem", rio_error(&vm)); fails++;
      }
    }
  }
  { /* REPL indenting: open blocks and brackets, minus ends (a string ends with its line) */
    static const struct { const char *src; int want; } ind[] = {
      {"f :: proc()\n", 1}, {"f :: proc()\n  if x\n", 2}, {"f :: proc()\n  if x\n  end\n", 1},
      {"V :: struct\n  x: Int\n", 1}, {"switch s\ncase A\n", 1}, {"if a\nelse\n", 1},
      {"x := f(1,\n", 1}, {"s := (\"a(bc\n", 1}, {"s := \"a)b(\"\nif (x\n", 2}, {"# if x\nif y # (\n", 1},
      {"outer: for i in 0..<3\n", 1}, {"for x in xs\n  for y in ys\n", 2}, {"T.m :: proc()\n", 1}, {"end\n", 0},
      {"if a do log(1)\n", 0}, {"f :: proc() do g()\n", 0}, {"do\n", 1}, {"for x in xs do\n", 0}, {"undo := 1\nif undo\n", 1},
    };
    size_t i;
    for (i = 0; i < sizeof ind / sizeof ind[0]; i++, n++) {
      int got = rio_replIndent(ind[i].src, (uint32_t)strlen(ind[i].src));
      if (got != ind[i].want) { printf("FAIL indent %d (want %d): %s\n", got, ind[i].want, ind[i].src); fails++; }
    }
    n++;
    if (!rio_replOutdent("end", 3) || !rio_replOutdent("else", 4) || !rio_replOutdent("case", 4) || rio_replOutdent("if", 2)) {
      printf("FAIL outdent\n"); fails++;
    }
  }
  if (!fails) printf("all %d error tests passed\n", n);
  return fails != 0;
}
