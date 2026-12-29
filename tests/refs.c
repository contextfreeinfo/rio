/* rio_setReferences' tests: a program's files, one with '|' just after a name (the cursor), renamed as an
   editor would rename it from the places one check finds (rio_refsTarget, after a check cut there, then
   rio_setReferences' check), against the files as they should be after; and the renamed program checked
   again, with no error. Then: a check stopped at each place and done again finds the same places; a
   small room (its tables grown as they fill, the program read once) finds them the same, each told once; a
   name that's a builtin's isn't one to look for. */
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "rio.h"

#define FILES 4
#define TEXT (16 << 10)
#define PLACES 128

static int fails, n;
static rio_Usage usage; /* (the small rooms' checks: how often each read the program) */
static const char *names[FILES];         /* (file 0: the main source; the others its modules, by name) */
static char texts[FILES][TEXT];            /* (as they are: '|' taken out) */
static int lens[FILES], cutFile = -1, cutLen;
static unsigned char small[16 << 10], room[96 << 10];

static int loader(void *ud, const char *path, int kind, rio_Source *o) {
  int i;
  (void)ud;
  (void)kind;
  for (i = 1; i < FILES && names[i]; i++)
    if (!strcmp(names[i], path)) {
      o->src = texts[i];
      o->len = (uint32_t)(i == cutFile ? cutLen : lens[i]);
      o->endsCheck = i == cutFile;
      return 0;
    }
  return 1;
}

/* the places found, by index (a check read again tells them again: the same, at the same index) */
static struct {
  int file, at, len, how, told;
} places[PLACES];
static int placesTold, placeMismatch;
static void place(void *ud, int index, const char *file, uint32_t at, int line, int col, int len, int how) {
  int f = 0, i, l = 1, c = 1;
  (void)ud;
  if (file) /* (a module's: its name, .rio) */
    for (f = 1; f < FILES && names[f] && (strncmp(names[f], file, strlen(names[f])) || strcmp(file + strlen(names[f]), ".rio")); f++) {}
  if (index < 0 || index >= PLACES || f >= FILES || (!names[f] && f)) {
    printf("  (a place in %s?)\n", file ? file : "main");
    placeMismatch++;
    return;
  }
  for (i = 0; i < (int)at && i < lens[f]; i++) { /* (its line and column, as the text has them) */
    if (texts[f][i] == '\n') l++, c = 1;
    else c++;
  }
  if (line != l || col != c) placeMismatch++;
  if (places[index].told && (places[index].file != f || places[index].at != (int)at || places[index].len != len || places[index].how != how))
    placeMismatch++;
  places[index].file = f;
  places[index].at = (int)at;
  places[index].len = len;
  places[index].how = how;
  places[index].told = 1;
  placesTold++;
}

static int asks, stopAt;
static int stopCheck(rio_Vm *v) {
  (void)v;
  return ++asks == stopAt;
}

static int check(rio_Vm *v, int file, int len, unsigned char *at, uint32_t size) {
  cutFile = file > 0 ? file : -1;
  cutLen = len;
  return rio_check(v, texts[0], (uint32_t)(file == 0 ? len : lens[0]), 0, 0, at, size);
}

/* the files (main first, then name, text pairs; 0 ends them), '|' after the name to rename */
static rio_Refs refs;
static int setUp(const char *const *src, int *cursorFile, int *cursorAt) {
  int f;
  memset((void *)names, 0, sizeof names);
  *cursorFile = -1;
  for (f = 0; f < FILES; f++) {
    const char *t = f ? src[2 * f - 1] : src[0], *bar;
    if (f && !t) break;
    names[f] = f ? t : "";
    t = f ? src[2 * f] : t;
    bar = strchr(t, '|');
    if (bar) {
      *cursorFile = f;
      *cursorAt = (int)(bar - t);
      memcpy(texts[f], t, (size_t)(bar - t));
      strcpy(texts[f] + (bar - t), bar + 1);
    } else strcpy(texts[f], t);
    lens[f] = (int)strlen(texts[f]);
  }
  return *cursorFile;
}

/* the declaration of the name at the cursor: a check cut after its line (its own declaration found
   then), or else at its start, as an editor's go to definition */
static int target(rio_Vm *v, int f, int at) {
  int lineStart = at, lineEnd = at, line = 1, i;
  while (lineStart > 0 && texts[f][lineStart - 1] != '\n') lineStart--;
  while (lineEnd < lens[f] && texts[f][lineEnd] != '\n') lineEnd++;
  if (lineEnd < lens[f]) lineEnd++;
  for (i = 0; i < lineStart; i++) line += texts[f][i] == '\n';
  memset(&refs, 0, sizeof refs);
  i = check(v, f, lineEnd, room, sizeof room);
  if (getenv("REFS_DEBUG")) printf("  (cut check: %d %s)\n", i, rio_error(v));
  if (rio_refsTarget(v, texts[f] + lineStart, (uint32_t)(at - lineStart), line, &refs) == 1) return 1;
  (void)check(v, f, lineStart, room, sizeof room);
  return rio_refsTarget(v, texts[f] + lineStart, (uint32_t)(at - lineStart), line, &refs) != 0;
}

/* every place found, in order (by file, then place), "file:at:how" */
static void placesSaid(char *out, size_t size) {
  int i, j, k = 0, order[PLACES], len = 0;
  out[0] = 0;
  for (i = 0; i < refs.found && i < PLACES; i++) order[k++] = i;
  for (i = 1; i < k; i++)
    for (j = i; j > 0 && (places[order[j]].file * 100000 + places[order[j]].at) < (places[order[j - 1]].file * 100000 + places[order[j - 1]].at); j--) {
      int t = order[j];
      order[j] = order[j - 1];
      order[j - 1] = t;
    }
  for (i = 0; i < k; i++)
    len += snprintf(out + len, size - (size_t)len, "%s%d:%d:%d", i ? " " : "", places[order[i]].file, places[order[i]].at, places[order[i]].how);
}

/* the places found, for the name at the cursor (refs: the declaration): their count, -1 an error, -2 none to look for */
static int find(rio_Vm *v, int cursorFile, int cursorAt, unsigned char *at, uint32_t size) {
  int r, (*stop)(rio_Vm *) = v->checkStop;
  rio_setCheckStop(v, 0); /* (the references' check stopped, not these) */
  r = target(v, cursorFile, cursorAt);
  rio_setCheckStop(v, stop);
  if (!r) return -2;
  memset(places, 0, sizeof places);
  placesTold = placeMismatch = 0;
  refs.fn = place;
  rio_setReferences(v, &refs);
  r = check(v, -1, 0, at, size);
  rio_setReferences(v, 0);
  if (r == rio_CHECK_STOPPED) return -3;
  return r ? -1 : refs.found;
}

/* renamed to nu: each file, the places from the last first */
static void renamed(const char *nu, char out[FILES][TEXT]) {
  int f, i, j;
  for (f = 0; f < FILES; f++) strcpy(out[f], texts[f]);
  for (i = refs.found - 1; i >= 0; i--) { /* (places come in order in a file, mostly: each found, the latest first) */
    int best = -1;
    for (j = 0; j < refs.found; j++)
      if (places[j].told >= 0 && (best < 0 || places[j].file > places[best].file ||
                                  (places[j].file == places[best].file && places[j].at > places[best].at)))
        best = j;
    if (best < 0) break;
    {
      char what[128], *t = out[places[best].file];
      const char *old = refs.name;
      size_t tail;
      int a = places[best].at, len = places[best].len;
      switch (places[best].how) {
      case rio_Ref_newIs: snprintf(what, sizeof what, "%s = ", nu); break;
      case rio_Ref_isNew: snprintf(what, sizeof what, " = %s", nu); break;
      case rio_Ref_newAs: snprintf(what, sizeof what, "%s as ", nu); break;
      case rio_Ref_asNew: snprintf(what, sizeof what, " as %s", nu); break;
      case rio_Ref_oldIs: snprintf(what, sizeof what, "%s = ", old); break;
      case rio_Ref_path: snprintf(what, sizeof what, "%.*s", len, t + a); break; /* (left as it is) */
      default: snprintf(what, sizeof what, "%s", nu);
      }
      tail = strlen(t + a + len);
      memmove(t + a + strlen(what), t + a + len, tail + 1);
      memcpy(t + a, what, strlen(what));
      places[best].told = -1;
    }
  }
}

/* src (main's text, then a module's name and text, ...; 0), the name at its '|' renamed to nu: want,
   each file's text after (main's, then each module's, 0 ending them) */
static void renames(const char *what, const char *const *src, const char *nu, const char *const *want) {
  static char out[FILES][TEXT];
  rio_Vm v;
  int f, at, r, i;
  n++;
  rio_init(&v, small, sizeof small, 0, 0);
  rio_setLoader(&v, loader, 0);
  if (setUp(src, &f, &at) < 0) {
    printf("FAIL %d: %s: no '|'\n", n, what);
    fails++;
    return;
  }
  r = find(&v, f, at, room, sizeof room);
  if (r < 0 || placeMismatch) {
    char said[1024];
    placesSaid(said, sizeof said);
    printf("  (places: %s)\n", said);
    printf("FAIL %d: %s: found %d (%d mismatched): %s\n", n, what, r, placeMismatch, rio_error(&v));
    fails++;
    return;
  }
  renamed(nu, out);
  for (i = 0; i < FILES && names[i]; i++)
    if (!want[i] || strcmp(out[i], want[i])) {
      char said[1024];
      placesSaid(said, sizeof said);
      printf("FAIL %d: %s: file %d renamed:\n%s\n  want:\n%s\n  places: %s\n", n, what, i, out[i], want[i] ? want[i] : "(none)", said);
      fails++;
      return;
    }
  for (i = 0; i < FILES && names[i]; i++) { /* (renamed, it's still a program: checked whole, no error) */
    strcpy(texts[i], out[i]);
    lens[i] = (int)strlen(texts[i]);
  }
  if (check(&v, -1, 0, room, sizeof room)) {
    printf("FAIL %d: %s: renamed, it doesn't check: %s (line %d)\n", n, what, rio_error(&v), rio_errorInfo(&v).line);
    fails++;
  }
}

#define MAIN(...) ((const char *const[]){__VA_ARGS__, 0})
#define WANT(...) ((const char *const[]){__VA_ARGS__, 0})

static const char shapes[] = "Box* :: struct\n  w, h: Int\nend\narea* :: proc(b: Box) -> Int\n  return b.w * b.h\nend\n";

int main(void) {
  /* locals, parameters and shadowing */
  renames("a local, not the global it hides", MAIN("count := 0\nf :: proc(n: Int) -> Int\n  count := n\n  count += 1\n  return count|\nend\ncount = f(count)\n"),
          "total", WANT("count := 0\nf :: proc(n: Int) -> Int\n  total := n\n  total += 1\n  return total\nend\ncount = f(count)\n"));
  renames("the global, not a local hiding it", MAIN("count| := 0\nf :: proc(n: Int) -> Int\n  count := n\n  return count\nend\ncount = f(count) + count\n"),
          "total", WANT("total := 0\nf :: proc(n: Int) -> Int\n  count := n\n  return count\nend\ntotal = f(total) + total\n"));
  renames("a parameter", MAIN("f :: proc(n: Int, m: Int) -> Int\n  n2 := n * m\n  return n2 + n|\nend\nlog(f(2, 3))\n"),
          "k", WANT("f :: proc(k: Int, m: Int) -> Int\n  n2 := k * m\n  return n2 + k\nend\nlog(f(2, 3))\n"));
  renames("a local in one proc, not another's of the same name",
          MAIN("f :: proc() -> Int\n  i := 1\n  return i\nend\ng :: proc() -> Int\n  i| := 2\n  return i * i\nend\nlog(f() + g())\n"),
          "j", WANT("f :: proc() -> Int\n  i := 1\n  return i\nend\ng :: proc() -> Int\n  j := 2\n  return j * j\nend\nlog(f() + g())\n"));
  renames("a loop's variable", MAIN("t := 0\nfor i in 0..<4\n  t += i|\nend\nfor i in 0..<2 do t -= i\nlog(t)\n"),
          "k", WANT("t := 0\nfor k in 0..<4\n  t += k\nend\nfor i in 0..<2 do t -= i\nlog(t)\n"));
  renames("x := x + 1: the local, not the global", MAIN("x := 1\nf :: proc() -> Int\n  x| := x + 1\n  return x\nend\nlog(f(), x)\n"),
          "y", WANT("x := 1\nf :: proc() -> Int\n  y := x + 1\n  return y\nend\nlog(f(), x)\n"));
  renames("a narrowed name: the variable", MAIN("u: ?Int = 3\nif u is Int\n  log(u + 1)\nend\nu| = nil\n"),
          "v", WANT("v: ?Int = 3\nif v is Int\n  log(v + 1)\nend\nv = nil\n"));

  /* fields, by their struct's type */
  renames("a field, not a local of the same name",
          MAIN("P :: struct\n  x: Int\nend\nQ :: struct\n  x: Int\nend\nx := 3\np := P{x = x}\nq := Q{x = 1}\nlog(p.x|, q.x, x)\n"),
          "across", WANT("P :: struct\n  across: Int\nend\nQ :: struct\n  x: Int\nend\nx := 3\np := P{across = x}\nq := Q{x = 1}\nlog(p.across, q.x, x)\n"));
  renames("a local, not a field of the same name", MAIN("P :: struct\n  x: Int\nend\nx := 3\np := P{x = x|}\nlog(p.x, x)\n"),
          "y", WANT("P :: struct\n  x: Int\nend\ny := 3\np := P{x = y}\nlog(p.x, y)\n"));
  renames("a field a value stands for", MAIN("P :: struct\n  x, y: Int\nend\nx := 3\np := P{x, y = 1}\nlog(p.x|)\n"),
          "across", WANT("P :: struct\n  across, y: Int\nend\nx := 3\np := P{across = x, y = 1}\nlog(p.across)\n"));
  renames("a value standing for a field", MAIN("P :: struct\n  x, y: Int\nend\nx| := 3\np := P{x, y = 1}\nlog(p.x, x)\n"),
          "z", WANT("P :: struct\n  x, y: Int\nend\nz := 3\np := P{x = z, y = 1}\nlog(p.x, z)\n"));
  renames("a field a path stands for", MAIN("P :: struct\n  x: Int\nend\nQ :: struct\n  x: Int\nend\nq := Q{x = 2}\np := P{q.x}\nlog(p.x|)\n"),
          "across", WANT("P :: struct\n  across: Int\nend\nQ :: struct\n  x: Int\nend\nq := Q{x = 2}\np := P{across = q.x}\nlog(p.across)\n"));
  renames("a path's last name standing for a field", MAIN("P :: struct\n  x: Int\nend\nQ :: struct\n  x: Int\nend\nq := Q{x = 2}\np := P{q.x}\nlog(q.x|)\n"),
          "across", WANT("P :: struct\n  x: Int\nend\nQ :: struct\n  across: Int\nend\nq := Q{across = 2}\np := P{x = q.across}\nlog(q.across)\n"));
  renames("a field destructured", MAIN("P :: struct\n  x, y: Int\nend\np := P{x = 1, y = 2}\n{x, y as b} := p\nlog(x, b, p.x|)\n"),
          "across", WANT("P :: struct\n  across, y: Int\nend\np := P{across = 1, y = 2}\n{across as x, y as b} := p\nlog(x, b, p.across)\n"));
  renames("a name destructured from a field", MAIN("P :: struct\n  x, y: Int\nend\np := P{x = 1, y = 2}\n{x, y} := p\nlog(x| + y, p.x)\n"),
          "a", WANT("P :: struct\n  x, y: Int\nend\np := P{x = 1, y = 2}\n{x as a, y} := p\nlog(a + y, p.x)\n"));
  renames("a generic struct's field", MAIN("Box :: struct[T]\n  v: []T\nend\nxs := [_]{1}\nss := [_]{\"s\"}\nb := Box{v = xs[]}\nc := Box{v = ss[]}\nlog(b.v|.len(), c.v)\n"),
          "value", WANT("Box :: struct[T]\n  value: []T\nend\nxs := [_]{1}\nss := [_]{\"s\"}\nb := Box{value = xs[]}\nc := Box{value = ss[]}\nlog(b.value.len(), c.value)\n"));

  /* enums, procs, types, constants, methods */
  renames("an enum's value", MAIN("Color :: enum\n  red\n  green\nend\nc := Color.red|\nif c == .green do c = .red\nswitch c\ncase .red do log(1)\nelse\nend\nn := [Color]Int{.red = 1, .green = 2}\nlog(n)\n"),
          "crimson", WANT("Color :: enum\n  crimson\n  green\nend\nc := Color.crimson\nif c == .green do c = .crimson\nswitch c\ncase .crimson do log(1)\nelse\nend\nn := [Color]Int{.crimson = 1, .green = 2}\nlog(n)\n"));
  renames("a proc", MAIN("twice :: callback proc(n: Int) -> Int do return n * 2\nlater :: proc() -> Int\n  return twice(1) + twice(2)\nend\nf := twice|\nlog(later(), f(3))\n"),
          "double", WANT("double :: callback proc(n: Int) -> Int do return n * 2\nlater :: proc() -> Int\n  return double(1) + double(2)\nend\nf := double\nlog(later(), f(3))\n"));
  renames("a type", MAIN("P :: struct\n  x: Int\nend\nmake :: proc(x: Int) -> P do return P{x = x}\nps: [4]P|\nps[0] = make(1)\nq: ?P = nil\nlog(ps[0].x, q == nil)\n"),
          "Pt", WANT("Pt :: struct\n  x: Int\nend\nmake :: proc(x: Int) -> Pt do return Pt{x = x}\nps: [4]Pt\nps[0] = make(1)\nq: ?Pt = nil\nlog(ps[0].x, q == nil)\n"));
  renames("a constant", MAIN("N :: 4\nM :: N * 2\nxs: [N]Int\nys := [N]{1, 2, 3, 4}\nlog(xs.len(), N|, M, ys)\n"),
          "SIZE", WANT("SIZE :: 4\nM :: SIZE * 2\nxs: [SIZE]Int\nys := [SIZE]{1, 2, 3, 4}\nlog(xs.len(), SIZE, M, ys)\n"));
  renames("a method and a static proc", MAIN("P :: struct\n  x: Int\nend\nP.of :: static proc(x: Int) -> P do return P{x = x}\nP.grow :: proc(n: Int) -> Int do return self.x + n\np := P.of(1)\nlog(p.grow|(2), P.of(3).grow(1))\n"),
          "plus", WANT("P :: struct\n  x: Int\nend\nP.of :: static proc(x: Int) -> P do return P{x = x}\nP.plus :: proc(n: Int) -> Int do return self.x + n\np := P.of(1)\nlog(p.plus(2), P.of(3).plus(1))\n"));
  renames("a static proc", MAIN("P :: struct\n  x: Int\nend\nP.of :: static proc(x: Int) -> P do return P{x = x}\np := P.of|(1)\nlog(p, P.of(2))\n"),
          "make", WANT("P :: struct\n  x: Int\nend\nP.make :: static proc(x: Int) -> P do return P{x = x}\np := P.make(1)\nlog(p, P.make(2))\n"));

  /* modules: qualified names, imports, aliases */
  renames("a module's proc, from where it's used", MAIN("import shapes\nb := shapes.Box{w = 2, h = 3}\nlog(shapes.area|(b))\n", "shapes", shapes),
          "size", WANT("import shapes\nb := shapes.Box{w = 2, h = 3}\nlog(shapes.size(b))\n",
                       "Box* :: struct\n  w, h: Int\nend\nsize* :: proc(b: Box) -> Int\n  return b.w * b.h\nend\n"));
  renames("a module's field, in the module", MAIN("import shapes\nb := shapes.Box{w = 2, h = 3}\nlog(shapes.area(b), b.w)\n", "shapes",
                                                  "Box* :: struct\n  w|, h: Int\nend\narea* :: proc(b: Box) -> Int\n  return b.w * b.h\nend\n"),
          "width", WANT("import shapes\nb := shapes.Box{width = 2, h = 3}\nlog(shapes.area(b), b.width)\n",
                        "Box* :: struct\n  width, h: Int\nend\narea* :: proc(b: Box) -> Int\n  return b.width * b.h\nend\n"));
  renames("a module's name given with as", MAIN("import shapes as sh\nb := sh.Box{w = 2, h = 3}\nlog(sh|.area(b))\n", "shapes", shapes),
          "geo", WANT("import shapes as geo\nb := geo.Box{w = 2, h = 3}\nlog(geo.area(b))\n", shapes));
  renames("a name imported by name", MAIN("import shapes.{area, Box}\nb := Box{w = 2, h = 3}\nlog(area|(b))\n", "shapes", shapes),
          "size", WANT("import shapes.{size, Box}\nb := Box{w = 2, h = 3}\nlog(size(b))\n",
                       "Box* :: struct\n  w, h: Int\nend\nsize* :: proc(b: Box) -> Int\n  return b.w * b.h\nend\n"));
  renames("a name imported as another", MAIN("import shapes.{area as a, Box}\nb := Box{w = 2, h = 3}\nlog(a|(b))\n", "shapes", shapes),
          "measure", WANT("import shapes.{area as measure, Box}\nb := Box{w = 2, h = 3}\nlog(measure(b))\n", shapes));
  renames("the name a name's imported as is another", MAIN("import shapes.{area as a, Box}\nb := Box{w = 2, h = 3}\nlog(a(b))\n", "shapes",
                                                           "Box* :: struct\n  w, h: Int\nend\narea|* :: proc(b: Box) -> Int\n  return b.w * b.h\nend\n"),
          "size", WANT("import shapes.{size as a, Box}\nb := Box{w = 2, h = 3}\nlog(a(b))\n",
                       "Box* :: struct\n  w, h: Int\nend\nsize* :: proc(b: Box) -> Int\n  return b.w * b.h\nend\n"));

  { /* a module imported under its path's name: its name there is its file's (how: path), left as it is */
    rio_Vm v;
    int f, at, r, i, path = 0;
    static const char *const src[] = {"import shapes\nlog(shapes|.area(shapes.Box{w = 1, h = 1}))\n", "shapes", shapes, 0};
    n++;
    rio_init(&v, small, sizeof small, 0, 0);
    rio_setLoader(&v, loader, 0);
    setUp(src, &f, &at);
    r = find(&v, f, at, room, sizeof room);
    for (i = 0; i < r; i++) path += places[i].how == rio_Ref_path;
    if (r != 3 || path != 1 || places[0].how != rio_Ref_path || places[0].at != 7) {
      printf("FAIL %d: a module's path name: %d places, %d its path's\n", n, r, path);
      fails++;
    }
  }

  { /* a builtin, or nothing: none to look for. Nor a word in a comment or a string, nor a member not found (the
       start of xy, at x): not whatever's declared on that line of that name, as an unknown name is */
    static const char *const srcs[][2] = {{"xs := [_]{1, 2}\nlog|(xs.len())\n", 0}, {"count := 0 # count|\nlog(count)\n", 0},
                                          {"count := 0\nlog(\"count|\", count)\n", 0},
                                          {"P :: struct\n  xy: Int\nend\nx := P{xy = 1}.x|y\nlog(x)\n", 0}};
    static const char *const what[] = {"a builtin", "a word in a comment", "a word in a string", "a member not found"};
    int k;
    for (k = 0; k < 4; k++) {
      rio_Vm v;
      int f, at, r;
      n++;
      rio_init(&v, small, sizeof small, 0, 0);
      rio_setLoader(&v, loader, 0);
      setUp(srcs[k], &f, &at);
      if ((r = find(&v, f, at, room, sizeof room)) != -2) {
        printf("FAIL %d: %s to look for (%d places)\n", n, what[k], r);
        fails++;
      }
    }
  }

  { /* the declaration's file, as the check names it (rio_refsFile): a module's; the main file's, none */
    rio_Vm v;
    int f, at;
    const char *file;
    static const char *const src[] = {"import shapes\nlog(shapes.area|(shapes.Box{w = 1, h = 1}))\n", "shapes", shapes, 0};
    static const char *const own[] = {"w| := 3\nlog(w)\n", 0};
    n++;
    rio_init(&v, small, sizeof small, 0, 0);
    rio_setLoader(&v, loader, 0);
    setUp(src, &f, &at);
    file = target(&v, f, at) ? rio_refsFile(&v, &refs) : 0;
    if (!file || strcmp(file, "shapes.rio")) {
      printf("FAIL %d: a module proc's file: %s\n", n, file ? file : "(none)");
      fails++;
    }
    setUp(own, &f, &at);
    if (!target(&v, f, at) || rio_refsFile(&v, &refs)) {
      printf("FAIL %d: the main file's: a file named\n", n);
      fails++;
    }
  }

  { /* stopped at each ask, then done again: the same places; and in a room so small the tables grow (the
       program read again): the same */
    static unsigned char tiny[24 << 10];
    static char src[16 << 10], want[4096], seen[4096];
    static const char *srcs[4];
    rio_Vm v;
    int f, at, r, k, total, len = 0, i, bad = 0;
    len += snprintf(src + len, sizeof src - len, "import shapes\nWide :: struct\n");
    for (i = 0; i < 200; i++) len += snprintf(src + len, sizeof src - len, "  f%d: Int\n", i); /* (more fields than a check's first tables) */
    len += snprintf(src + len, sizeof src - len, "end\nw: Wide\nb := shapes.Box{w = 1, h = 2}\n");
    for (i = 0; i < 40; i++) len += snprintf(src + len, sizeof src - len, "p%d :: proc(a: Int) -> Int\n  t := a + w.f%d\n  return t + shapes.area(b)\nend\n", i, i * 3);
    len += snprintf(src + len, sizeof src - len, "log(shapes.area|(b))\n");
    srcs[0] = src;
    srcs[1] = "shapes";
    srcs[2] = shapes;
    srcs[3] = 0;
    n++;
    rio_init(&v, small, sizeof small, 0, 0);
    rio_setLoader(&v, loader, 0);
    setUp(srcs, &f, &at);
    rio_setCheckStop(&v, stopCheck);
    asks = stopAt = 0;
    r = find(&v, f, at, room, sizeof room);
    total = asks;
    placesSaid(want, sizeof want);
    if (r != 42 || total < 4 || placeMismatch) {
      printf("  (%s in %s)\n", rio_error(&v), rio_errorInfo(&v).file ? rio_errorInfo(&v).file : "main");
      printf("FAIL %d: references of a big program: %d places, %d asks, %d mismatched: %s\n", n, r, total, placeMismatch, want);
      fails++;
    } else
      for (k = 1; k <= total; k++) {
        asks = 0;
        stopAt = k;
        r = find(&v, f, at, room, sizeof room);
        if (r != -3 && !bad++) printf("FAIL %d: references stopped at ask %d of %d: %d\n", n, k, total, r);
        asks = stopAt = 0;
        r = find(&v, f, at, room, sizeof room);
        placesSaid(seen, sizeof seen);
        if ((r != 42 || strcmp(seen, want) || placeMismatch) && !bad++)
          printf("FAIL %d: references after a stop at ask %d: %d\n  %s\n  want %s\n", n, k, r, seen, want);
      }
    rio_setCheckStop(&v, 0);
    asks = stopAt = 0;
    n++;
    rio_trackUsage(&v, &usage);
    r = find(&v, f, at, tiny, sizeof tiny);
    placesSaid(seen, sizeof seen);
    if (r != 42 || strcmp(seen, want) || placeMismatch || placesTold != 42 || !usage.again || usage.reads > 1) {
      printf("FAIL %d: references in a small room (each told once: %d told; read %u times, again %u): %d %s\n", n, placesTold, usage.reads,
             usage.again, r, seen);
      fails++;
    }
    if (bad) fails++;
  }

  { /* a room the tables fit in, just, with a big proc's code and strings: its tables grown as they fill, the
       program read once */
    static char src[12 << 10];
    static const char *srcs[4];
    rio_Vm v;
    int f, at, r, len = 0, i;
    len += snprintf(src + len, sizeof src - len, "import shapes\nb := shapes.Box{w = 1, h = 2}\n");
    for (i = 0; i < 120; i++) len += snprintf(src + len, sizeof src - len, "aLongGlobal%d := %d\nRec%d :: struct\n  al%d, be%d: Int\nend\n", i, i, i, i, i);
    len += snprintf(src + len, sizeof src - len, "big :: proc(a: Int) -> Int\n  t := 0\n");
    for (i = 0; i < 60; i++) len += snprintf(src + len, sizeof src - len, "  if a == %d do log(\"the string number %d, long enough to fill\", a + t)\n", i, i);
    len += snprintf(src + len, sizeof src - len, "  return t\nend\nlog(shapes.area|(b))\n");
    srcs[0] = src;
    srcs[1] = "shapes";
    srcs[2] = shapes;
    srcs[3] = 0;
    n++;
    rio_init(&v, small, sizeof small, 0, 0);
    rio_setLoader(&v, loader, 0);
    setUp(srcs, &f, &at);
    rio_trackUsage(&v, &usage);
    r = find(&v, f, at, room, 35 << 10);
    if (r != 2 || usage.reads > 1) {
      printf("FAIL %d: references with a big proc, the room tight: %d (%s), read %u times\n", n, r, rio_error(&v), usage.reads);
      fails++;
    }
  }

  if (!fails) printf("all %d references tests passed\n", n);
  return fails != 0;
}
