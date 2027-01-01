/* rio_complete's tests: a REPL session with some names in it, then text with the cursor at '|', and the
   names offered there. want: each name offered, in order, with its kind's letter (k keyword, v var, c
   const, t type, p proc, m method, f field, M module, e enum value) and detail when it has one
   (name:k or name:k:detail), space-separated; or with has, just some that must be among them (and
   !name: must not be) */
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <string.h>
#include "rio.h"

static unsigned char mem[1 << 20], scratch[256 << 10];
static rio_Instr code[8192];
static rio_Vm vm;
static char got[8192];
static size_t gotLen;
static int fails, n;

static void twice(rio_Vm *v, rio_Val *a) {
  (void)v;
  a[0].f = a[0].f * 2;
}

/* a library whose procs' bodies use every block form, for a check that skips them (declsOnly): its
   declarations after them must still be found */
#define BODIES \
  "Tail* :: struct\n  head, rest: Int\nend\n" \
  "twist* :: proc(n: Int) -> Int\n  t := 0\n  for i in 0..<n\n    if i % 2 == 0 do continue\n" \
  "    switch i % 3\n    case 0\n      t += 1\n    case 1 do t += 2\n    else\n      t -= 1\n    end\n" \
  "    do\n      u := i * 2\n      t += u\n    end\n  end\n" \
  "  w := if t > 3\n    1\n  case t > 1\n    2\n  else\n    3\n  end\n  x := 1; do\n    t += x\n  end\n"
#define BODIES_END \
  "  return t + w\nend\nshort* :: proc(n: Int) -> Int do return n + 1\n" \
  "helper :: proc[T](xs: []T, f: proc(Int) -> Int) -> Int\n  return f(xs.len())\nend\nquiet :: proc() do return\n" \
  "double :: proc(n: Int) -> Int\n  return n * 2\nend\nseed* := double(3)\n" \
  "after* :: proc(n: Int) -> Int\n  return twist(n) + short(n)\nend\nAfter* :: struct\n  late: Int\nend\n"
static const char *const files[][2] = {
  {"shapes", "Box* :: struct\n  w, h: Int\nend\narea* :: proc(b: Box) -> Int\n  return b.w * b.h\nend\nSIDES* :: 4\nhidden :: 1\n"},
  {"locks", "Lock* :: class\n  code: Int\n  open*: Bool\nend\nLock.try* :: proc(n: Int) -> Bool do return n == self.code\n"},
  {"bodies", BODIES BODIES_END},
  {"badbodies", BODIES "  t = \"not an Int\"\n" BODIES_END},
};
static const char *bigLib; /* (a library made by the test: "big") */
static int cutPart; /* ("part.rio": the file being edited, cut where its cursor is, the check's end) */
static const char *partText = "early :: 1\n"; /* (its text, up to the cursor) */
static int declsOnly; /* (the loader's sources: declarations only, for a check) */
static int loader(void *ud, const char *path, int kind, rio_Source *o) {
  size_t i;
  (void)ud;
  (void)kind;
  o->declsOnly = declsOnly;
  if (cutPart && !strcmp(path, "part.rio")) { /* (its text up to the cursor: early's there, middle's after) */
    o->src = partText;
    o->len = (uint32_t)strlen(partText);
    o->declsOnly = 0;
    o->endsCheck = 1;
    return 0;
  }
  if (bigLib && !strcmp(path, "big")) {
    o->src = bigLib;
    o->len = (uint32_t)strlen(bigLib);
    return 0;
  }
  for (i = 0; i < sizeof files / sizeof files[0]; i++)
    if (!strcmp(files[i][0], path)) {
      o->src = files[i][1];
      o->len = (uint32_t)strlen(files[i][1]);
      o->isDir = 0;
      o->name = 0;
      return 0;
    }
  return 1;
}

static void item(void *ud, const char *name, int nameLen, int kind, const char *detail, int detailLen) {
  (void)ud;
  if (gotLen > sizeof got - 256) return; /* (full: the rest left out) */
  gotLen +=(size_t)snprintf(got + gotLen, sizeof got - gotLen, "%s%.*s:%c%s%.*s", gotLen ? " " : "", nameLen, name, "kvctpmfMe"[kind],
                             detailLen ? ":" : "", detailLen, detail);
}

/* rio_lookupAt's first: "name detail line textAt" */
static char found[256];
static void foundAt(void *ud, const char *name, int nameLen, int kind, const char *detail, int detailLen, const char *file, int line, int textAt) {
  (void)ud;
  (void)kind;
  (void)file;
  if (!found[0]) snprintf(found, sizeof found, "%.*s %.*s %d %d", nameLen, name, detailLen, detail, line, textAt);
}

/* the names offered at text's '|' (where the word starts: at the word's start, with its length) */
static int complete(const char *text) {
  static char t[1024];
  const char *bar = strchr(text, '|');
  size_t at = (size_t)(bar - text);
  memcpy(t, text, at);
  strcpy(t + at, bar + 1);
  gotLen = 0;
  got[0] = 0;
  return rio_complete(&vm, t, (uint32_t)at, item, 0);
}

static void exact(const char *text, const char *want) {
  n++;
  complete(text);
  if (strcmp(got, want)) {
    printf("FAIL %d: \"%s\"\n  want %s\n  got  %s\n", n, text, want, got);
    fails++;
  }
}

/* has a name (name:k or name:k:detail, the whole item, or just name: as a name's start) */
static int offered(const char *item) {
  const char *p = got;
  size_t len = strlen(item);
  while ((p = strstr(p, item)) != 0) {
    if ((p == got || p[-1] == ' ') && (p[len] == 0 || p[len] == ' ' || p[len] == ':' || item[len - 1] == ':')) return 1;
    p += len;
  }
  return 0;
}

static void has(const char *text, const char *want) {
  char w[512], *s;
  n++;
  complete(text);
  strcpy(w, want);
  for (s = strtok(w, " "); s; s = strtok(0, " ")) {
    int no = *s == '!';
    if (offered(s + no) == !no) continue;
    printf("FAIL %d: \"%s\": %s%s\n  got %s\n", n, text, s + no, no ? " offered" : " not offered", got);
    fails++;
    return;
  }
}

/* a check stopped (rio_setCheckStop): stop says 1 at its stopAt'th ask (0: never), counting them */
static int asks, stopAt;
static int stopCheck(rio_Vm *v) {
  (void)v;
  return ++asks == stopAt;
}
/* what a check found: its result, its error, and the names completion offers after it at text's end */
static int errorsSaid; /* (rio_setErrorFn's: each error, as a language server's goes on after it) */
static void errorSaid(void *ud, rio_Error e) {
  (void)ud;
  (void)e;
  errorsSaid++;
}
static void checkFound(rio_Vm *v, int r, const char *text, char *out, size_t size) {
  rio_Error e = rio_errorInfo(v);
  gotLen = 0;
  got[0] = 0;
  rio_complete(v, text, (uint32_t)strlen(text), item, 0);
  snprintf(out, size, "%d [%s] %d:%d %s | %s", r, rio_error(v), e.line, e.col, e.file ? e.file : "", got);
}

static void eval(const char *src) {
  if (rio_replEval(&vm, src, (uint32_t)strlen(src))) {
    printf("FAIL setup: %s: %s\n", src, rio_error(&vm));
    fails++;
  }
}

int main(void) {
  int at;
  rio_init(&vm, mem, sizeof mem, code, 8192);
  rio_setLoader(&vm, loader, 0);
  rio_addFfi(&vm, "twice", "f>f", twice);
  if (rio_replBegin(&vm, scratch, sizeof scratch, 0)) {
    printf("FAIL begin: %s\n", rio_error(&vm));
    return 1;
  }
  eval("Point :: struct\n  x: Float\n  y: Float\nend\n");
  eval("Point.len2 :: proc() -> Float\n  return self.x * self.x + self.y * self.y\nend\n");
  eval("Point.at :: static proc(x: Float, y?: Float) -> Point\n  return Point{x = x, y = y}\nend\n");
  eval("Dir :: enum\n  north, east, south, west\nend\n");
  eval("Line :: struct\n  from, to: Point\n  dir: Dir\nend\n");
  eval("pts: [..8]Point\nline: Line\ncounts: [Dir]Int\nbytes: Blob[..64]\nfixed: Blob[4]\nname :=\"rio\"\nr := 0..<10\nflag := true\n");
  eval("mid :: callback proc(a: Point, b: &Point) -> Point\n  return Point{x = (a.x + b.x) / 2, y = (a.y + b.y) / 2}\nend\n");
  eval("pointer := mid\nposition := Point{x = 1, y = 2}\n");
  eval("import shapes\nN :: 16\n");
  eval("import locks\nSafe :: class\n  code: Int\nend\nlk: locks.Lock\n");

  eval("aim :: proc(d: Dir) -> Int do return d.toInt()\n");
  /* what's expected: a name's type from its expression (compiled names'), a struct literal's fields (the
     ones not named yet), .value where an enum is */
  exact("f :: proc()\n  s := line\n  s.|", "from:f:Point to:f:Point dir:f:Dir");
  exact("f :: proc()\n  s := mid(position, &position)\n  s.|", "x:f:Float y:f:Float len2:m:proc() -> Float");
  exact("f :: proc()\n  s := line.from\n  t := s\n  t.|", "x:f:Float y:f:Float len2:m:proc() -> Float");
  exact("x := Point{|", "x:f:Float y:f:Float");
  exact("x := Point{x = 1, |", "y:f:Float");
  exact("x := Point{\n  y = 2,\n  |", "x:f:Float");
  exact("x := mid({|", "x:f:Float y:f:Float");
  exact("x := mid(position, {y = 1, |", "x:f:Float");
  exact("b: Line = {|", "from:f:Point to:f:Point dir:f:Dir");
  exact("x := Line{from = {|", "x:f:Float y:f:Float");
  exact("line.to = {|", "x:f:Float y:f:Float");
  exact("x := aim(.|", "north:e:Dir east:e:Dir south:e:Dir west:e:Dir");
  exact("line.dir = .|", "north:e:Dir east:e:Dir south:e:Dir west:e:Dir");
  exact("x := Line{dir = .|", "north:e:Dir east:e:Dir south:e:Dir west:e:Dir");
  exact("x := aim(.e|", "east:e:Dir");
  exact("x := [4]Dir{.|", "north:e:Dir east:e:Dir south:e:Dir west:e:Dir"); /* (an array's literal written out: its element's) */
  exact("x := [..8]Dir{.north, .|", "north:e:Dir east:e:Dir south:e:Dir west:e:Dir");
  exact("x := []Point{{x = 1, y = 2}, {|", "x:f:Float y:f:Float");
  exact("x := twice(.|", ""); /* (no enum expected: nothing) */
  has("x := Point{x = |", "position:v !y:"); /* (a field's value: an expression's names) */
  /* x.: fields, then methods, then the built-in ones */
  exact("position.|", "x:f:Float y:f:Float len2:m:proc() -> Float");
  exact("position.l|", "len2:m:proc() -> Float");
  exact("line.|", "from:f:Point to:f:Point dir:f:Dir");
  exact("line.from.|", "x:f:Float y:f:Float len2:m:proc() -> Float");
  exact("line.dir.|", "toInt:m:built in");
  exact("pts[0].|", "x:f:Float y:f:Float len2:m:proc() -> Float");
  exact("mid(position, position).|", "x:f:Float y:f:Float len2:m:proc() -> Float");
  exact("pointer(position, position).y|", "y:f:Float");
  exact("Point.at(1).|", "x:f:Float y:f:Float len2:m:proc() -> Float");
  exact("pts.|", "len:m:built in cap:m:built in swap:m:built in push:m:built in pop:m:built in clear:m:built in remove:m:built in "
                 "swapRemove:m:built in pushAll:m:built in");
  exact("pts.p|", "push:m:built in pop:m:built in pushAll:m:built in");
  exact("pts[1..<3].|", "len:m:built in cap:m:built in swap:m:built in sort:m:built in argSort:m:built in");
  exact("pts.pop().|", "x:f:Float y:f:Float len2:m:proc() -> Float");
  has("bytes.|", "len:m push:m format:m print:m pack:m getInt:m toInt:m toFloat:m asString:m !toBool:");
  exact("fixed.as|", "asString:m:built in"); /* (a Blob[N]) */
  has("fixed.|", "len:m swap:m sort:m argSort:m pack:m asString:m !toInt: !push:");
  has("name.|","len:m swap:m pack:m toInt:m asString:m !push: !sort:");
  has("name[0].|", "toInt:m toFloat:m toBool:m");
  has("counts.|", "len:m toInt:m toFloat:m !push:");
  exact("r.|", "first:f:Int last:f:Int len:m:built in has:m:built in");
  exact("flag.|", "toInt:m:built in toBool:m:built in");
  exact("position.x.to|", "toInt:m:built in toFloat:m:built in");
  exact("(position).|", "");
  exact("nothing.|", "");
  exact("3.|", "");
  has("x := 1..|", "nil:k position:v !len:m !x:"); /* (and not x, being declared) */ /* (a range: not a dot) */

  /* Type.: an enum's values, a type's static procs; module.: its exported names */
  exact("Dir.|", "north:e:Dir east:e:Dir south:e:Dir west:e:Dir fromInt:m:built in has:m:built in");
  exact("Dir.s|", "south:e:Dir");
  exact("Point.|", "at:m:proc(Float, ?Float) -> Point");
  exact("shapes.|", "SIDES:c:Int area:p:proc(Box) -> Int Box:t:struct");
  exact("shapes.Box.|", "");
  exact("locks.|", "Lock:t:class");
  exact("lk.|", "open:f:Bool try:m:proc(Int) -> Bool"); /* (another module's class: its exported fields) */
  exact("k := locks.Lock{|", "open:f:Bool");
  exact("k: locks.Lock = {open = true, |", "");  /* (its fields marked *, in a literal outside: just those) */
  exact("f :: proc(s: Safe)\n  s.|", "code:f:Int"); /* (its own: all of them) */
  has("core.|", "log:p sqrt:p true:c !Point: !shapes:");

  /* names in scope, the newest of each, and the words that fit */
  has("po|", "position:v:Point pointer:v:proc(Point, &Point) -> Point !pts:");
  has("|", "if:k for:k switch:k do:k return:k import:k include:k Point:t:struct mid:p:proc(Point, &Point) -> Point twice:p:proc(Float) -> Float "
           "N:c:Int shapes:M:module sqrt:p:built in true:c:Bool !end: !else: !case: !and: !nil:");
  has("x := |", "nil:k not:k if:k switch:k position:v N:c !for: !return: !import:");
  has("x := position |", "and:k or:k is:k !in: !do: !position:");
  has("if position.x > 1 |", "and:k do:k !in:");
  has("for i in 0..<N |", "by:k do:k in:k and:k");
  has("x := counts[|", "end:k nil:k counts:v");
  has("x := counts[(|", "nil:k !end:");
  has("x: |", "Point:t Dir:t Int:t String:t shapes:M !position: !if: !nil:");
  has("x: []|", "Point:t !position:");
  has("x: [..8]P|", "Point:t !position:");
  has("f :: proc(a: &|", "Point:t !position:");
  has("f :: proc() -> |", "Point:t !position:");
  has("T :: |", "proc:k struct:k class:k enum:k union:k static:k callback:k host:k N:c");
  has("T.f :: static |", "proc:k host:k callback:k !struct:");
  has("T :: host |", "proc:k struct:k");
  has("if flag do |", "return:k break:k continue:k !end: !and: position:v");
  has("x := \"po|", "!position:");
  has("# po|", "!position:");
  exact("x := 1|", "");
  has("for item in pts do log(it|", "item:v");

  /* inside a block: its words; and names the text declares that aren't compiled yet */
  has("if flag\n  |", "end:k else:k case:k break:k continue:k !import:");
  has("f :: proc(width: Int, other?: Point)\n  wi|", "width:v");
  has("f :: proc(width: Int, other?: Point)\n  |", "width:v other:v position:v end:k");
  has("for item, index in pts\n  it|", "item:v");
  has("f :: proc(left, top, wide: Float)\n  |", "left:v top:v wide:v");
  has("f :: proc()\n  log(left, top)\n  |", "!left: !top:");
  has("for item, index in pts\n  in|", "index:v");
  has("total := 0\nsum :: proc() -> Int\nShape :: struct\n|", "total:v sum:p Shape:t");
  exact("position := 4\nposi|", "position:v:Point"); /* (compiled: once, as the symbol) */
  exact("f :: proc(p: Point)\n  p.|", "x:f:Float y:f:Float len2:m:proc() -> Float");
  exact("f :: proc(p: &Point)\n  p.y|", "y:f:Float");
  exact("q := Point{x = 1, y = 2}\nq.x|", "x:f:Float");
  exact("f :: proc(b: Blob[..])\n  b.as|", "asString:m:built in");
  exact("f :: proc(b: Blob[..16], c: Blob[2])\n  c.as|", "asString:m:built in");
  exact("f :: proc(ps: [..8]Point)\n  ps[0].y|", "y:f:Float");
  exact("f :: proc(ps: []Point)\n  ps.l|", "len:m:built in");
  exact("Point.sum :: proc() -> Float\n  return self.|", "x:f:Float y:f:Float len2:m:proc() -> Float");

  /* where the word starts */
  n++;
  if ((at = complete("x := position.le|")) != 14) {
    printf("FAIL %d: the word starts at %d\n", n, at);
    fails++;
  }
  { /* anywhere at all in some text, broken or not: no trouble (the sanitizers' builds watch) */
    static const char *const texts[] = {
      "f :: proc(p: &Point, xs?: []Int) -> [..4]Point\n  for a, b in xs do log(a.)\n  q := pts[end - 1..].pop().len2() # x.\n"
      "  s := \"a.b\\\" .c\" + 'x' + name[0].to\n  return ((((]]]] .. ..< x..=y .\nend\n",
      ".", "..", "x.", ").", "].", "(.", "[.", "a[.", "a(.", "\"", "'", "#", "::", ": ", "-> ", "&", "?:", "]]]].", "))).", "a.b.c.d.e.",
    };
    size_t t, i;
    for (t = 0; t < sizeof texts / sizeof texts[0]; t++)
      for (i = 0; i <= strlen(texts[t]); i++) {
        gotLen = 0;
        rio_complete(&vm, texts[t], (uint32_t)i, item, 0);
        rio_complete(0, texts[t], (uint32_t)i, item, 0);
      }
    n++;
  }

  { /* a check (rio_check), as an editor's: a small vm, a program with far more memory than it has, cut
       at the start of the cursor's line; then completing there, from its tables */
    static unsigned char small[16 << 10], room[48 << 10], many[96 << 10];
    static char src[64 << 10];
    static const char *const cut = "Point :: struct\n  x, y: Float\nend\nbig: [200000]Int\nhuge: Blob[300000]\n"
                                   "f :: proc(p: Point, n: Int) -> Float\n  q := p\n  for i in 0..<n\n    w := big[i]\n";
    rio_Vm cv;
    size_t len = 0;
    int i, r;
    rio_init(&cv, small, sizeof small, 0, 0);
    r = rio_check(&cv, cut, (uint32_t)strlen(cut), 0, 0, room, sizeof room);
    n++;
    if (r != -1 || !strstr(rio_error(&cv), "missing 'end'")) {
      printf("FAIL %d: a check cut in a proc: %d %s\n", n, r, rio_error(&cv));
      fails++;
    }
    gotLen = 0;
    got[0] = 0;
    {
      static char text[1024];
      snprintf(text, sizeof text, "    q."); /* (the cursor's line: the rest is in the tables) */
      rio_complete(&cv, text, (uint32_t)strlen(text), item, 0);
    }
    n++;
    if (strcmp(got, "x:f:Float y:f:Float")) {
      printf("FAIL %d: completing after a check: %s\n", n, got);
      fails++;
    }
    gotLen = 0;
    got[0] = 0;
    {
      static char text[1024];
      snprintf(text, sizeof text, "    ");
      rio_complete(&cv, text, (uint32_t)strlen(text), item, 0);
    }
    n++;
    if (!offered("w:v:Int") || !offered("i:v:Int") || !offered("q:v:Point") || !offered("huge:v:Blob[300000]") || !offered("end:k") || offered("x:")) {
      printf("FAIL %d: a check's scope: %s\n", n, got);
      fails++;
    }
    r = rio_check(&cv, "big: [200000]Int\nlog(big[3])\n", 29, 0, 0, room, sizeof room); /* (whole: nothing to run, nothing written) */
    n++;
    if (r || rio_run(&cv) == 0) {
      printf("FAIL %d: a whole check: %d, and runnable after\n", n, r);
      fails++;
    }
    for (i = 0; i < 60; i++) { /* (far more code than the scratch holds: kept a statement at a time; each proc
                                  calls the one before, and the last is called, so none is dropped as unused) */
      int j;
      if (i) len += (size_t)snprintf(src + len, sizeof src - len, "p%d :: proc(a: Int) -> Int\n  b := a + p%d(a)\n", i, i - 1);
      else len += (size_t)snprintf(src + len, sizeof src - len, "p%d :: proc(a: Int) -> Int\n  b := a\n", i);
      for (j = 0; j < 20; j++) len += (size_t)snprintf(src + len, sizeof src - len, "  if b > %d\n    b = b * 3 - a / %d\n  end\n", j, j + 1);
      len += (size_t)snprintf(src + len, sizeof src - len, "  return b\nend\n");
    }
    len += (size_t)snprintf(src + len, sizeof src - len, "log(p59(1))\n");
    rio_init(&cv, small, sizeof small, 0, 0);
    r = rio_compileScratch(&cv, src, (uint32_t)len, many, sizeof many);
    n++;
    if (r != -1 || !strstr(rio_error(&cv), "out of memory")) { /* (the code fits scratch, taking the string pool's room, but not mem) */
      printf("FAIL %d: a long program's code should outgrow mem when compiled: %d %s\n", n, r, rio_error(&cv));
      fails++;
    }
    rio_init(&cv, small, sizeof small, 0, 0);
    r = rio_check(&cv, src, (uint32_t)len, 0, 0, many, sizeof many);
    n++;
    if (r) {
      printf("FAIL %d: a check of a long program: %s\n", n, rio_error(&cv));
      fails++;
    }
  }

  { /* a check taking an imported library's declarations only (rio_Source's declsOnly): its procs' bodies
       skipped, every block form in them, its declarations after them still there; an error in a body not
       reported (it is, compiled whole); and a library too big to check whole, checked */
    static unsigned char small[16 << 10], room[48 << 10];
    static char lib[160 << 10];
    static const char *const uses = "import bodies\nb: bodies.Tail\nk := bodies.after(2)\na: bodies.After\nz := bodies.seed + 1\n";
    static const char *const usesBad = "import badbodies\nb: badbodies.Tail\nk := badbodies.after(2)\n";
    static const char *const usesBig = "import big\nk := big.last(2)\nc: big.Cell\n";
    rio_Vm cv;
    size_t len = 0;
    int i, j, r;
    rio_init(&cv, small, sizeof small, 0, 0);
    rio_setLoader(&cv, loader, 0);
    declsOnly = 0;
    r = rio_check(&cv, uses, (uint32_t)strlen(uses), 0, 0, room, sizeof room);
    n++;
    if (r) {
      printf("FAIL %d: the block forms' library, checked whole: %s\n", n, rio_error(&cv));
      fails++;
    }
    declsOnly = 1;
    r = rio_check(&cv, uses, (uint32_t)strlen(uses), 0, 0, room, sizeof room);
    n++;
    if (r) {
      printf("FAIL %d: the block forms' library, declarations only: %s\n", n, rio_error(&cv));
      fails++;
    }
    gotLen = 0;
    got[0] = 0;
    rio_complete(&cv, "b.", 2, item, 0);
    n++;
    if (strcmp(got, "head:f:Int rest:f:Int")) {
      printf("FAIL %d: completing from a library of declarations only: %s\n", n, got);
      fails++;
    }
    declsOnly = 0;
    r = rio_check(&cv, usesBad, (uint32_t)strlen(usesBad), 0, 0, room, sizeof room);
    n++;
    if (r != -1 || !strstr(rio_error(&cv), "mismatch")) {
      printf("FAIL %d: an error in a library's body, checked whole: %d %s\n", n, r, rio_error(&cv));
      fails++;
    }
    declsOnly = 1;
    r = rio_check(&cv, usesBad, (uint32_t)strlen(usesBad), 0, 0, room, sizeof room);
    n++;
    if (r) {
      printf("FAIL %d: an error in a library's body, declarations only: %s\n", n, rio_error(&cv));
      fails++;
    }
    len += (size_t)snprintf(lib + len, sizeof lib - len, "Cell* :: struct\n  at, value: Int\nend\n");
    for (i = 0; i < 2; i++) { /* (procs of long bodies, each more code than the check's room) */
      len += (size_t)snprintf(lib + len, sizeof lib - len, "p%d* :: proc(a: Int) -> Int\n  b := a\n  s := \"\"\n", i);
      for (j = 0; j < 800; j++) len += (size_t)snprintf(lib + len, sizeof lib - len, "  if b > %d\n    b = b * 3 - a / %d\n    s = \"x%d\"\n  end\n", j, j + 1, j);
      len += (size_t)snprintf(lib + len, sizeof lib - len, "  return b%s\nend\n", i ? "" : "");
    }
    len += (size_t)snprintf(lib + len, sizeof lib - len, "last* :: proc(a: Int) -> Int\n  return p3(a)\nend\n");
    bigLib = lib;
    declsOnly = 0;
    r = rio_check(&cv, usesBig, (uint32_t)strlen(usesBig), 0, 0, room, sizeof room);
    n++;
    if (r != -1) {
      printf("FAIL %d: a library too big to check whole: %d %s\n", n, r, rio_error(&cv));
      fails++;
    }
    declsOnly = 1;
    r = rio_check(&cv, usesBig, (uint32_t)strlen(usesBig), 0, 0, room, sizeof room);
    n++;
    if (r) {
      printf("FAIL %d: a library too big to check whole, declarations only: %s\n", n, rio_error(&cv));
      fails++;
    }
    gotLen = 0;
    got[0] = 0;
    rio_complete(&cv, "k := big.", 9, item, 0);
    n++;
    if (!offered("last:p") || offered("p0:") == 0 || offered("hidden")) {
      printf("FAIL %d: a big library's exports: %s\n", n, got);
      fails++;
    }
    len = 0; /* (a library of many private procs, which no other module can call: skipped whole, it fits) */
    len += (size_t)snprintf(lib + len, sizeof lib - len, "Cell* :: struct\n  at, value: Int\nend\n");
    for (i = 0; i < 400; i++)
      len += (size_t)snprintf(lib + len, sizeof lib - len, "q%d :: proc(a: Int, b: Int, c: Int, d: Int) -> Int\n  return a + b + c + d\nend\n", i);
    len += (size_t)snprintf(lib + len, sizeof lib - len, "last* :: proc(a: Int) -> Int\n  return q399(a, a, a, a)\nend\n");
    r = rio_check(&cv, usesBig, (uint32_t)strlen(usesBig), 0, 0, room, sizeof room);
    n++;
    if (r) {
      printf("FAIL %d: a library of many private procs, declarations only: %s\n", n, rio_error(&cv));
      fails++;
    }
    bigLib = 0;
    declsOnly = 0;
  }

  { /* a check of a part being edited (rio_Source's endsCheck), cut at its cursor: it ends there, so what
       comes after it in the file that includes it, using the part's names past the cut, isn't reached */
    static unsigned char small[16 << 10], room[48 << 10];
    static const char *const main = "first :: 0\ninclude \"part.rio\"\nlater := middle + early\n";
    rio_Vm cv;
    int r;
    rio_init(&cv, small, sizeof small, 0, 0);
    rio_setLoader(&cv, loader, 0);
    cutPart = 1;
    r = rio_check(&cv, main, (uint32_t)strlen(main), 0, 0, room, sizeof room);
    cutPart = 0;
    n++;
    if (r) {
      printf("FAIL %d: a check of a part cut where it's edited: %s\n", n, rio_error(&cv));
      fails++;
    }
    gotLen = 0;
    got[0] = 0;
    rio_complete(&cv, "x := ", 5, item, 0);
    n++;
    if (!offered("early:c") || !offered("first:c") || offered("later")) {
      printf("FAIL %d: completing in a part cut where it's edited: %s\n", n, got);
      fails++;
    }
  }

  { /* a part being edited, the main source taken as declarations only (rio_checkMainDeclsOnly): an error in
       a body of main's not reported; main's private procs kept, as its parts use them */
    static unsigned char small[16 << 10], room[48 << 10];
    static const char *const main = "first :: 0\nhelper :: proc() -> Int\n  return 2\nend\n"
                                    "wrong :: proc() -> Int\n  return \"not an Int\"\nend\ninclude \"part.rio\"\n";
    rio_Vm cv;
    int r;
    rio_init(&cv, small, sizeof small, 0, 0);
    rio_setLoader(&cv, loader, 0);
    cutPart = 1;
    partText = "early := helper()\n";
    r = rio_check(&cv, main, (uint32_t)strlen(main), 0, 0, room, sizeof room);
    n++;
    if (r != -1 || !strstr(rio_error(&cv), "mismatch")) {
      printf("FAIL %d: main's body, checked whole: %d %s\n", n, r, rio_error(&cv));
      fails++;
    }
    rio_checkMainDeclsOnly(&cv, 1);
    r = rio_check(&cv, main, (uint32_t)strlen(main), 0, 0, room, sizeof room);
    rio_checkMainDeclsOnly(&cv, 0);
    n++;
    if (r) {
      printf("FAIL %d: a part edited, main as declarations only: %s\n", n, rio_error(&cv));
      fails++;
    }
    gotLen = 0;
    got[0] = 0;
    rio_complete(&cv, "x := ", 5, item, 0);
    n++;
    if (!offered("early:v") || !offered("helper:p") || !offered("wrong:p")) {
      printf("FAIL %d: completing in a part, main as declarations only: %s\n", n, got);
      fails++;
    }
    cutPart = 0;
    partText = "early :: 1\n";
  }

  { /* a check whose first sizes are too small for one table (a struct of many fields; many strings): checked
       again with more room for it, from the others, as a compile is */
    static unsigned char small[16 << 10], room[48 << 10];
    static char src[32 << 10];
    rio_Vm cv;
    size_t len = 0;
    int i, r;
    len += (size_t)snprintf(src + len, sizeof src - len, "Wide :: struct\n");
    for (i = 0; i < 500; i++) len += (size_t)snprintf(src + len, sizeof src - len, "  f%d: Int\n", i);
    len += (size_t)snprintf(src + len, sizeof src - len, "end\nw: Wide\n");
    rio_init(&cv, small, sizeof small, 0, 0);
    r = rio_check(&cv, src, (uint32_t)len, 0, 0, room, sizeof room);
    n++;
    if (r) {
      printf("FAIL %d: a check of a struct of many fields: %s\n", n, rio_error(&cv));
      fails++;
    }
    len = 0;
    for (i = 0; i < 800; i++) len += (size_t)snprintf(src + len, sizeof src - len, "log(\"s%d\")\n", i);
    rio_init(&cv, small, sizeof small, 0, 0);
    r = rio_check(&cv, src, (uint32_t)len, 0, 0, room, sizeof room);
    n++;
    if (r) {
      printf("FAIL %d: a check of many strings: %s\n", n, rio_error(&cv));
      fails++;
    }
  }

  { /* a check stopped (rio_setCheckStop) at each place it asks, in a program of imports (whole, and
       declarations only), a table filling (read again), and an error near its end: each says
       rio_CHECK_STOPPED, with no error and no tables (completion offers the text's names alone); and the
       check done again after it, not stopped, finds exactly what one never stopped does. Going on after
       errors too (rio_setErrorFn): a stopped check reports nothing */
    static unsigned char small[16 << 10], room[48 << 10];
    static char src[64 << 10], want[sizeof got + 256], seen[sizeof got + 256];
    rio_Vm cv;
    size_t len = 0;
    int i, j, r, k, total, pass, bad = 0, stops = 0;
    len += (size_t)snprintf(src + len, sizeof src - len, "import bodies\nimport shapes\nWide :: struct\n");
    for (i = 0; i < 300; i++) len += (size_t)snprintf(src + len, sizeof src - len, "  f%d: Int\n", i); /* (more fields than a check's first tables) */
    len += (size_t)snprintf(src + len, sizeof src - len, "end\nw: Wide\nb: bodies.Tail\n");
    for (i = 0; i < 30; i++) {
      len += (size_t)snprintf(src + len, sizeof src - len, "p%d :: proc(a: Int) -> Int\n  b := a + %s\n", i, i ? "1" : "bodies.seed");
      for (j = 0; j < 10; j++) len += (size_t)snprintf(src + len, sizeof src - len, "  if b > %d\n    b = b * 3 - a / %d\n  end\n", j, j + 1);
      len += (size_t)snprintf(src + len, sizeof src - len, "  return b\nend\n");
    }
    len += (size_t)snprintf(src + len, sizeof src - len, "late :: proc(s: shapes.Box) -> Int\n  return s.w + \"oops\"\nend\nlast := p29(2)\n");
    rio_init(&cv, small, sizeof small, 0, 0);
    rio_setLoader(&cv, loader, 0);
    for (pass = 0; pass < 4; pass++) { /* (bodies whole, then declarations only; then each going on after errors) */
      declsOnly = pass & 1;
      rio_setErrorFn(&cv, pass >= 2 ? errorSaid : 0, 0);
      rio_setCheckStop(&cv, stopCheck);
      asks = stopAt = 0;
      errorsSaid = 0;
      r = rio_check(&cv, src, (uint32_t)len, 0, 0, room, sizeof room);
      checkFound(&cv, r, "x := w.", want, sizeof want);
      total = asks;
      j = errorsSaid;
      n++;
      if (r != -1 || !strstr(want, "mismatch") || !strstr(want, "f299:f") || total < 8 || (pass >= 2 && !j)) {
        printf("FAIL %d: a check to stop, not stopped (pass %d, %d asks): %s\n", n, pass, total, want);
        fails++;
        continue;
      }
      for (k = 1; k <= total + 1; k++) {
        asks = 0;
        stopAt = k;
        errorsSaid = 0;
        r = rio_check(&cv, src, (uint32_t)len, 0, 0, room, sizeof room);
        checkFound(&cv, r, "x := w.", seen, sizeof seen);
        if (k <= total && (r != rio_CHECK_STOPPED || strcmp(seen, "1 [] 0:0  | ") || errorsSaid > j)) { /* (nothing found; no error said past those before the stop) */
          if (!bad++) printf("FAIL %d: a check stopped at ask %d of %d (pass %d): %s\n", n, k, total, pass, seen);
          continue;
        }
        if (k > total && strcmp(seen, want)) { /* (asked no more often than that: never stopped) */
          if (!bad++) printf("FAIL %d: a check not stopped at ask %d of %d (pass %d): %s\n", n, k, total, pass, seen);
          continue;
        }
        stops += k <= total;
        asks = stopAt = 0; /* (again, not stopped: as if it never had been) */
        errorsSaid = 0;
        r = rio_check(&cv, src, (uint32_t)len, 0, 0, room, sizeof room);
        checkFound(&cv, r, "x := w.", seen, sizeof seen);
        if (strcmp(seen, want) || asks != total || errorsSaid != j) {
          if (!bad++) printf("FAIL %d: the check after one stopped at ask %d of %d (pass %d): %s\n  want %s\n", n, k, total, pass, seen, want);
        }
      }
    }
    if (bad) fails++;
    else if (stops < 32) {
      printf("FAIL %d: a check stopped at too few places: %d\n", n, stops);
      fails++;
    }
    rio_setCheckStop(&cv, 0);
    rio_setErrorFn(&cv, 0, 0);
    declsOnly = 0;
  }

  { /* rio_lookupAt: the name exactly, and where it's declared (the main source: no file; its line) */
    static unsigned char small[16 << 10], room[48 << 10];
    static const char *const src = "Point :: struct\n  across: Int\n  down: Int\nend\nfar :: proc(p: Point) -> Int\n  q := p\n";
    rio_Vm cv;
    rio_init(&cv, small, sizeof small, 0, 0);
    (void)rio_check(&cv, src, (uint32_t)strlen(src), 0, 0, room, sizeof room);
    found[0] = 0;
    rio_lookupAt(&cv, "  q.down", 8, foundAt, 0);
    n++;
    if (strcmp(found, "down Int 3 -1")) {
      printf("FAIL %d: lookup of a field: %s\n", n, found);
      fails++;
    }
    found[0] = 0;
    rio_lookupAt(&cv, "  x := far", 10, foundAt, 0);
    n++;
    if (strcmp(found, "far proc(Point) -> Int 5 -1")) {
      printf("FAIL %d: lookup of a proc: %s\n", n, found);
      fails++;
    }
    found[0] = 0;
    rio_lookupAt(&cv, "  x := far(q).acr", 17, foundAt, 0);
    n++;
    if (found[0]) {
      printf("FAIL %d: no lookup of part of a name: %s\n", n, found);
      fails++;
    }
  }

  /* no compiler: just the words and the text's names */
  n++;
  gotLen = 0;
  got[0] = 0;
  rio_complete(0, "abc := 1\na", 10, item, 0);
  if (strcmp(got, "abc:v")) {
    printf("FAIL %d: no vm: %s\n", n, got);
    fails++;
  }

  if (!fails) printf("all %d completion tests passed\n", n);
  return fails != 0;
}
