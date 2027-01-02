/* host: host procs in modules, auto-imports, and declarations checked against the host and the
   builtins. argv[1]: core.rio, which must compile and declare every builtin. hst's host procs take and
   return structs: registered from hst.h, the C header rio -H made of tests/hst.rio (its source too) */
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "compiler.h" /* (rio_builtinNames) */
#include "hst.h"

static unsigned char mem[1 << 20];
static rio_Instr code[8192];
static rio_Vm vm;
static char out[1024];
static size_t outn;
static int fails, n, cleared;

/* package modules the loader has: host modules written out, and ones that use them */
static const char *files[][2] = {
  {"hm", "add* :: host proc(a, b: Int) -> Int\ncls* :: host proc(color: Int)\n"},
  {"hbad", "add* :: host proc(a: Int, b: Float) -> Int\ncls* :: host proc(color: Int)\n"},
  {"hres", "add* :: host proc(a, b: Int)\ncls* :: host proc(color: Int)\n"},
  {"hmiss", "add* :: host proc(a, b: Int) -> Int\n"},
  {"hpriv", "add :: host proc(a, b: Int) -> Int\ncls* :: host proc(color: Int)\n"},
  {"hnest", "f :: proc()\n  add :: host proc(a, b: Int) -> Int\nend\n"},
  {"user", "import pc\ntwiceSum* :: proc(x: Int) -> Int\n  return pc.add(x, x)\nend\n"},
  {"hsrc", "Color* :: enum\n  black, red\nend\nTWO* :: 2\nadd* :: host proc(a, b: Int) -> Int\ncls* :: host proc(color: Color)\n"},
  {"hsbad", "add* :: host proc(a, b: Int) -> Int\ncls* :: host proc(color: Float)\n"},
  {"user2", "double* :: proc(x: Int) -> Int\n  return hsrc.add(x, hsrc.TWO) + x - hsrc.TWO\nend\n"},
  {"mathy","sqrt* :: host proc(x: Float) -> Float\nInt* :: host struct\nhalf* :: proc(x: Int) -> Int\n  return x / 2\nend\n"},
  /* structs going to host procs, by address */
  {"hsb", "add* :: host proc(a, b: Int) -> Int\ncls* :: host proc(on: Bool)\n"},
  {"hopt", "add* :: host proc(a: Int, b?: Int) -> Int\ncls* :: host proc(color?: Int)\n"},
  {"hsx", "P* :: struct\n  a, b: Int\nend\nadd* :: host proc(p: P) -> Int\ncls* :: host proc(color: Int)\n"},
  {"hsw", "P* :: struct\n  a: Int\n  b: Float\nend\nf* :: host proc(p: P)\n"},
  {"hsr", "f* :: host proc(n: Int)\n"},
  {"hse", "E* :: enum\n  b, a\nend\nf* :: host proc(e: E)\n"},
  {"hsq", "P* :: struct\n  b: Int\nend\nf* :: host proc(n: Int) -> P\n"},
  {"hsv2", "P* :: struct\n  s: String\nend\nf* :: host proc(n: Int) -> P\n"},
  /* host procs that keep what's passed (static): a view that lasts, then */
  {"hkeep", "keep* :: host proc(s: static String)\nkeepAll* :: host proc(n: Int, xs: static []Int)\n"},
};
static int loader(void *ud, const char *path, int kind, rio_Source *o) {
  size_t i; (void)ud;
  if (!(kind & rio_LoadKind_package)) return 1;
  for (i = 0; i < sizeof files / sizeof files[0]; i++) {
    if (strcmp(files[i][0], path)) continue;
    o->src = files[i][1]; o->len = (uint32_t)strlen(files[i][1]); o->isDir = 0; o->name = 0;
    return 0;
  }
  return 1;
}
static void logfn(void *ud, const char *s, int len) { (void)ud; memcpy(out + outn, s, (size_t)len); outn += (size_t)len; out[outn++] = '\n'; out[outn] = 0; }
static void add(rio_Vm *v, rio_Val *a) { (void)v; a[0].i = a[0].i + a[1].i; }
static void cls(rio_Vm *v, rio_Val *a) { (void)v; cleared = a[0].i; }
static void scale(rio_Vm *v, rio_Val *a) { (void)v; a[0].f = a[0].f * (float)a[1].i; }
static void draw(rio_Vm *v, rio_Val *a) { /* (id, o: hst.Opts): logged */
  hst_Opts o;
  rio_getStruct(v, a + 1, &o, sizeof o);
  outn += (size_t)sprintf(out + outn, "%d: %d %d %g %d %d %d %d %.*s %d %d\n", a[0].i, o.at.x, o.at.y, o.scale, hst_Opts_kind(&o),
                          hst_Opts_flip(&o), hst_Opts_lean(&o), o.tag[0], (int)o.name.len, o.name.len ? (const char *)rio_viewBytes(v, o.name) : "",
                          o.ps[1].x, o.ps[1].y);
  a[0].i = a[0].i * 10;
}
static void mark(rio_Vm *v, rio_Val *a) { /* (p: hst.Pos, n) */
  hst_Pos p;
  rio_getStruct(v, a, &p, sizeof p);
  outn += (size_t)sprintf(out + outn, "mark %d %d %d\n", p.x, p.y, a[2].i);
}
static void nothing(rio_Vm *v, rio_Val *a) { (void)v; (void)a; }
static void fill(rio_Vm *v, rio_Val *a) { /* (p: &hst.Pos, by) */
  hst_Pos p;
  rio_getStruct(v, a, &p, sizeof p);
  p.x += a[2].i;
  p.y += a[2].i * 2;
  rio_putStruct(v, a, &p, sizeof p);
}
static void where(rio_Vm *v, rio_Val *a) { /* (-> hst.Pos: where it goes in a[0], a[1]; i, k after) */
  hst_Pos p;
  p.x = a[2].i;
  p.y = a[2].i * 2 + a[3].i;
  rio_putStruct(v, a, &p, sizeof p);
}
static void box(rio_Vm *v, rio_Val *a) { (void)v; a[0].i = a[0].i * 10000 + a[1].i * 1000 + a[2].i * 100 + a[3].i * 10 + a[4].i; } /* (pos, size, c: 5 words) */
static void span(rio_Vm *v, rio_Val *a) { int32_t x = a[0].i, y = a[1].i; (void)v; a[0].i = x + y; a[1].i = x * y; } /* (a, b -> [2]Int) */
static void mid(rio_Vm *v, rio_Val *a) { (void)v; a[0].f = (a[0].f + a[1].f) * a[2].f; } /* (a: [2]Float, f) */
static void Pos_at(rio_Vm *v, rio_Val *a) { /* (hst.Pos.at, a static host proc: x, y -> hst.Pos) */
  hst_Pos p;
  p.x = a[2].i;
  p.y = a[3].i;
  rio_putStruct(v, a, &p, sizeof p);
}
static void gridOf(rio_Vm *v, rio_Val *a) { /* (n -> hst.Grid: over 16 words, where it goes in a[0], a[1]) */
  hst_Grid g;
  int i;
  for (i = 0; i < 20; i++) g.cells[i] = a[2].i + i;
  g.n = a[2].i;
  rio_putStruct(v, a, &g, sizeof g);
}
static void gridSum(rio_Vm *v, rio_Val *a) { /* (g: hst.Grid -> Int) */
  hst_Grid g;
  int i, s;
  rio_getStruct(v, a, &g, sizeof g);
  for (s = g.n, i = 0; i < 20; i++) s += g.cells[i];
  a[0].i = s;
}
static void find(rio_Vm *v, rio_Val *a) { /* (i -> ?Int) */
  hst_find_Result r;
  r.has = a[2].i > 0;
  r.value = a[2].i * 3;
  rio_putStruct(v, a, &r, sizeof r);
}
static void paint(rio_Vm *v, rio_Val *a) { (void)v; a[0].i *= 10; } /* (s: hst.Shape, a word, as Enum{dot,box} names it) */
static void count(rio_Vm *v, rio_Val *a) { /* (n: &Int) */
  int32_t k;
  rio_getStruct(v, a, &k, sizeof k);
  k++;
  rio_putStruct(v, a, &k, sizeof k);
}
static void grow(rio_Vm *v, rio_Val *a) { /* (s: &[2]Int, by) */
  int32_t s[2];
  rio_getStruct(v, a, s, sizeof s);
  s[0] += a[2].i; s[1] += a[2].i;
  rio_putStruct(v, a, s, sizeof s);
}
static void measure(rio_Vm *v, rio_Val *a) { /* (n, size?: &[2]Int -> Int: size left out, its address and size 0) */
  int32_t s[2];
  s[0] = a[0].i; s[1] = a[0].i + 1;
  rio_putStruct(v, a + 1, s, sizeof s);
  a[0].i *= 2;
}
/* rio_setErrorFn's: each error's line, and how many */
static int errorLines[16], errorCount;
static void oneError(void *userData, rio_Error e) {
  (void)userData;
  if (errorCount < 16) errorLines[errorCount] = e.line;
  errorCount++;
}

/* compile and run src (auto: a module to auto-import, or NULL); expect output (NULL: don't check), or
   an error: kind, file (NULL = main), line, message */
static void t(const char *auto_, const char *src, const char *printed, int kind, const char *file, int line, const char *msg) {
  static const char *const hostModules[] = {"pc", "hm", "hbad", "hres", "hmiss", "hpriv", "hnest", "hsrc", "hsbad", "hsb", "hsx", "hopt"};
  rio_Error e;
  size_t i;
  n++; outn = 0; out[0] = 0; cleared = -1;
  rio_init(&vm, mem, sizeof mem, code, 8192);
  rio_setLog(&vm, logfn, 0);
  rio_setLoader(&vm, loader, 0);
  for (i = 0; i < sizeof hostModules / sizeof hostModules[0]; i++) { /* (names must outlive the compile) */
    static char names[16][2][32];
    snprintf(names[i][0], sizeof names[i][0], "%s.add", hostModules[i]);
    snprintf(names[i][1], sizeof names[i][1], "%s.cls", hostModules[i]);
    rio_addFfi(&vm, names[i][0], "ii>i", add);
    rio_addFfi(&vm, names[i][1], "i", cls);
  }
  rio_addFfi(&vm, "scale", "fi>f", scale); /* a global one */
#define HST(name, sig) rio_addFfi(&vm, "hst." #name, sig, name);
  hst_HOST_PROCS(HST) /* (each as hst.h has it, and its source with them) */
#undef HST
  rio_addSource(&vm, "hst", hst_SOURCE, sizeof hst_SOURCE - 1);
  rio_addFfi(&vm, "hsq.f", "i>{a:Int}", nothing);
  rio_addFfi(&vm, "hsv2.f", "i>{s:String}", nothing);
  rio_addFfi(&vm, "hsr.f", "&i", nothing);
  rio_addFfi(&vm, "hse.f", "Enum{a,b}", nothing);
  rio_addFfi(&vm, "hsw.f", "{a:Int,b:Int}", nothing);
  rio_addFfi(&vm, "hsv.f", "{a:Int}", nothing); /* (no source: a module made from it can't say which struct) */
  rio_addFfi(&vm, "hkeep.keep", "s", nothing);
  rio_addFfi(&vm, "hkeep.keepAll", "i[i]", nothing);
  if (auto_) rio_autoImport(&vm, auto_);
  if (!rio_compile(&vm, src, (uint32_t)strlen(src))) rio_run(&vm);
  e = rio_errorInfo(&vm);
  if (e.kind != kind || (printed && strcmp(out, printed)) || (kind && (e.line != line || !strstr(e.msg, msg) ||
      (file ? !e.file || strcmp(e.file, file) : e.file != 0)))) {
    printf("FAIL %d: \"%s\": got kind %d file %s line %d \"%s\" printed \"%s\"\n", n, src, e.kind, e.file ? e.file : "(main)", e.line, e.msg, out);
    fails++;
  }
}
#define OK(src, printed) t(0, src, printed, rio_ErrorKind_none, 0, 0, 0)
#define BAD(src, file, line, msg) t(0, src, 0, rio_ErrorKind_compile, file, line, msg)

/* a REPL session with pc auto-imported: there in every input */
static void repl(void) {
  static unsigned char scratch[256 << 10];
  static const char *const inputs[][2] = {
    {"pc.cls(4)\n", ""}, {"pc.add(1, 2)\n", "3\n"}, {"f :: proc() -> Int\n  return pc.add(5, 5)\nend\n", ""}, {"f()\n", "10\n"},
    {"import pc.{add}\n", ""}, {"add(2, 2)\n", "4\n"},
  };
  size_t i;
  rio_init(&vm, mem, sizeof mem, code, 8192);
  rio_setLog(&vm, logfn, 0);
  rio_addFfi(&vm, "pc.add", "ii>i", add);
  rio_addFfi(&vm, "pc.cls", "i", cls);
  rio_autoImport(&vm, "pc");
  n++;
  if (rio_replBegin(&vm, scratch, sizeof scratch, 0)) { printf("FAIL: repl: %s\n", rio_error(&vm)); fails++; return; }
  for (i = 0; i < sizeof inputs / sizeof inputs[0]; i++) {
    outn = 0; out[0] = 0; cleared = -1;
    n++;
    if (rio_replEval(&vm, inputs[i][0], (uint32_t)strlen(inputs[i][0])) || strcmp(out, inputs[i][1])) {
      printf("FAIL: repl \"%s\": printed \"%s\" (%s)\n", inputs[i][0], out, rio_error(&vm));
      fails++;
    }
    if (i == 0 && cleared != 4) { printf("FAIL: repl: pc.cls wasn't called\n"); fails++; }
  }
}

/* a REPL session with hsrc auto-imported from its source: its enum and constant there in every input */
static void replSource(void) {
  static unsigned char scratch[256 << 10];
  static const char *const inputs[][2] = {
    {"c := hsrc.Color.red\n", ""}, {"hsrc.cls(c)\n", ""}, {"log(c, hsrc.add(hsrc.TWO, 2))\n", "red 4\n"},
    {"f :: proc() -> hsrc.Color\n  return hsrc.Color.black\nend\n", ""}, {"log(f())\n", "black\n"},
  };
  size_t i;
  rio_init(&vm, mem, sizeof mem, code, 8192);
  rio_setLog(&vm, logfn, 0);
  rio_setLoader(&vm, loader, 0);
  rio_addFfi(&vm, "hsrc.add", "ii>i", add);
  rio_addFfi(&vm, "hsrc.cls", "i", cls);
  rio_autoImport(&vm, "hsrc");
  n++;
  if (rio_replBegin(&vm, scratch, sizeof scratch, 0)) { printf("FAIL: repl from source: %s\n", rio_error(&vm)); fails++; return; }
  for (i = 0; i < sizeof inputs / sizeof inputs[0]; i++) {
    outn = 0; out[0] = 0; cleared = -1;
    n++;
    if (rio_replEval(&vm, inputs[i][0], (uint32_t)strlen(inputs[i][0])) || strcmp(out, inputs[i][1])) {
      printf("FAIL: repl \"%s\": printed \"%s\" (%s)\n", inputs[i][0], out, rio_error(&vm));
      fails++;
    }
    if (i == 1 && cleared != 1) { printf("FAIL: repl from source: hsrc.cls wasn't called with red\n"); fails++; }
  }
}

/* core.rio compiles, and names every builtin: as `name*` or `.name*` (some only in its comments) */
static void core(const char *path) {
  FILE *f = fopen(path, "rb");
  static char src[1 << 16];
  size_t len;
  int i;
  n++;
  if (!f) { printf("FAIL: can't read %s\n", path); fails++; return; }
  len = fread(src, 1, sizeof src - 1, f);
  fclose(f);
  src[len] = 0;
  rio_init(&vm, mem, sizeof mem, code, 8192);
  if (rio_compile(&vm, src, (uint32_t)len)) { printf("FAIL: core.rio: %s\n", rio_error(&vm)); fails++; return; }
  for (i = 0; i < rio_Builtin_count; i++) {
    const char *name = rio_builtinNames[i], *p = src;
    size_t nl = strlen(name);
    int found = 0;
    n++;
    while (!found && (p = strstr(p, name))) {
      found = (p == src || !(rio_isAlpha(p[-1]) || rio_isDigit(p[-1]))) && p[nl] == '*';
      p += nl;
    }
    if (!found) { printf("FAIL: core.rio doesn't declare the builtin %s\n", name); fails++; }
  }
  /* its built-in structs, declared as plain ones: the same fields, in order, of the same types, as a
     zeroed Format prints them (0, 0.0, false, ...), and a Range packs (it prints as first..=last) */
  {
    static const char use[] = "\nlog(Format{})\nrangeBytes: Blob[8]\nrangeBytes.pack(0, Range{first = 3, last = 9})\n"
                              "log(rangeBytes.getInt(0, 32), rangeBytes.getInt(4, 32))\n";
    char builtin[256];
    n++;
    outn = 0; out[0] = 0;
    rio_init(&vm, mem, sizeof mem, code, 8192);
    rio_setLog(&vm, logfn, 0);
    if (rio_compile(&vm, use, (uint32_t)strlen(use)) || rio_run(&vm)) { printf("FAIL: the builtin Format: %s\n", rio_error(&vm)); fails++; return; }
    snprintf(builtin, sizeof builtin, "%s", out);
    if (len + sizeof use > sizeof src) { printf("FAIL: core.rio is too long to check\n"); fails++; return; }
    memcpy(src + len, use, sizeof use);
    outn = 0; out[0] = 0;
    rio_init(&vm, mem, sizeof mem, code, 8192);
    rio_setLog(&vm, logfn, 0);
    if (rio_compile(&vm, src, (uint32_t)strlen(src)) || rio_run(&vm)) { printf("FAIL: core.rio's Format: %s\n", rio_error(&vm)); fails++; return; }
    if (strcmp(out, builtin)) { printf("FAIL: core.rio's Format isn't the builtin's: %s vs %s", out, builtin); fails++; }
  }
}

/* rio_hostHeader: C for host procs the host doesn't have (only declared), and they can't be called */
static void header(void) {
  static unsigned char scratch[256 << 10];
  static char text[4096];
  static const char *src = "P* :: struct\n  a: Int\n  on: Bool[1]\nend\nf* :: host proc(p: P, n: Int) -> Float\ng* :: host proc()\nh* :: host proc(s: String, p: P)\n";
  n++;
  rio_init(&vm, mem, sizeof mem, code, 8192);
  if (!rio_hostHeader(&vm, src, (uint32_t)strlen(src), scratch, sizeof scratch, "m", text, sizeof text) ||
      !strstr(text, "typedef struct {\n  int32_t a;\n  uint32_t bits4;\n} m_P;\n") || !strstr(text, "#define m_P_LAYOUT \"{a:Int,on:Int[1]}\"\n") ||
      !strstr(text, "#define m_f_SIG m_P_LAYOUT \"i>f\"\n") || !strstr(text, "#define m_g_SIG \"\"\n") ||
      !strstr(text, "#define m_h_SIG \"s\" m_P_LAYOUT\n")) {
    printf("FAIL: rio_hostHeader: %s\n%s\n", rio_error(&vm), text);
    fails++;
  }
  n++;
  rio_init(&vm, mem, sizeof mem, code, 8192);
  { /* a struct holding []Self: its layout stops there, not going round */
    const char *s = "T* :: struct\n  n: Int\n  kids: []T\nend\nsee* :: host proc(t: &T)\n";
    if (!rio_hostHeader(&vm, s, (uint32_t)strlen(s), scratch, sizeof scratch, "m", text, sizeof text) || !strstr(text, "#define m_T_LAYOUT \"{n:Int,kids:[]Self}\"\n")) {
      printf("FAIL: rio_hostHeader: a struct holding []Self: %s\n%s\n", rio_error(&vm), text);
      fails++;
    }
  }
  n++;
  rio_init(&vm, mem, sizeof mem, code, 8192);
  { /* a call to a proc only declared: checked, never run (a Rio proc wrapping a host one) */
    const char *s = "g :: host proc(x: Int) -> Int\nh* :: proc() -> Int\n  return g(1) + 1\nend\n";
    if (!rio_hostHeader(&vm, s, (uint32_t)strlen(s), scratch, sizeof scratch, "m", text, sizeof text) || !strstr(text, "m_g_SIG")) {
      printf("FAIL: rio_hostHeader: a call to a proc only declared: %s\n", rio_error(&vm));
      fails++;
    }
    n++;
    rio_init(&vm, mem, sizeof mem, code, 8192);
    s = "g :: host proc(x: Int) -> Int\nh* :: proc() -> Int\n  return g(\"no\")\nend\n";
    if (rio_hostHeader(&vm, s, (uint32_t)strlen(s), scratch, sizeof scratch, "m", text, sizeof text) || !strstr(rio_error(&vm), "mismatch")) {
      printf("FAIL: rio_hostHeader: a call to a proc only declared, its arguments checked: %s\n", rio_error(&vm));
      fails++;
    }
  }
  n++;
  rio_init(&vm, mem, sizeof mem, code, 8192);
  if (rio_hostHeader(&vm, src, (uint32_t)strlen(src), scratch, sizeof scratch, "m", text, 40) || !strstr(rio_error(&vm), "too little room")) {
    printf("FAIL: rio_hostHeader: too little room: %s\n", rio_error(&vm));
    fails++;
  }
}

int main(int argc, char **argv) {
  /* host procs registered under a module name: a module made from them, with nothing to parse */
  OK("import pc\nlog(pc.add(2, 3))\npc.cls(7)\nlog(pc.add(pc.add(1, 1), 0))\n", "5\n2\n");
  OK("import pc.{add, cls as clear}\nclear(add(4, 5))\n", "");
  OK("import user\nlog(user.twiceSum(21))\n", "42\n");                                  /* used by another module */
  BAD("log(add(1, 2))\n", 0, 1, "undefined name");                                       /* not global */
  BAD("log(pc.add(1, 2))\n", 0, 1, "undefined name");                                    /* not without an import */
  BAD("import pc.{nope}\n", 0, 1, "not exported by that module");
  BAD("import nohost\n", 0, 1, "module not found: nohost");
  /* auto-imports: everywhere, as if imported */
  t("pc", "log(pc.add(1, 2))\n", "3\n", rio_ErrorKind_none, 0, 0, 0);
  t("pc", "import user\nlog(user.twiceSum(2))\n", "4\n", rio_ErrorKind_none, 0, 0, 0);
  t("nope", "log(1)\n", 0, rio_ErrorKind_compile, 0, 0, "auto-import nope: the host registered no procs under that name");
  /* an auto-import the loader has a source for: compiled from it first (its enums, constants, and its host
     procs as declared, an enum for an Int), then everywhere */
  t("hsrc", "c := hsrc.Color.red\nhsrc.cls(c)\nlog(c, hsrc.add(hsrc.TWO, 1))\n", "red 3\n", rio_ErrorKind_none, 0, 0, 0);
  if (cleared != 1) { printf("FAIL: hsrc.cls got %d\n", cleared); fails++; }
  t("hsrc", "import user2\nlog(user2.double(4))\n", "8\n", rio_ErrorKind_none, 0, 0, 0);
  t("hsrc", "log(1)\nnope()\n", 0, rio_ErrorKind_compile, 0, 2, "undefined name");
  t("hsrc", "hsrc.cls(1)\n", 0, rio_ErrorKind_compile, 0, 1, "");
  t("hsbad", "log(1)\n", 0, rio_ErrorKind_compile, "hsbad.rio", 2, "doesn't match the host's hsbad.cls: proc(Int)");
  /* a module source for host procs: its declarations are checked against what's registered */
  OK("import hm\nlog(hm.add(20, 22))\nhm.cls(3)\n", "42\n");
  BAD("import hbad\n", "hbad.rio", 1, "doesn't match the host's hbad.add: proc(Int, Int) -> Int");
  BAD("import hres\n", "hres.rio", 1, "doesn't match the host's hres.add: proc(Int, Int) -> Int");
  BAD("import hmiss\n", "hmiss.rio", 1, "this module doesn't declare the host proc hmiss.cls");
  BAD("import hpriv\nlog(hpriv.add(1, 2))\n", 0, 2, "not exported by that module");
  BAD("import hnest\n", "hnest.rio", 2, "host declarations go at the top level");
  /* a global host proc, declared in the main module */
  OK("scale* :: host proc(x: Float, times: Int) -> Float\nlog(scale(1.5, 4))\n", "6.0\n");
  BAD("scale :: host proc(x: Float) -> Float\n", 0, 1, "doesn't match the host's scale: proc(Float, Int) -> Float");
  /* structs going to host procs, by address (hst.h's C structs read them): from a variable, a literal, an
     element, a parameter, a call's result, with arguments computed after them */
  OK("import hst\no := hst.Opts{at = {x = 1, y = 2}, scale = 1.5, kind = .box, flip = true, lean = -3, name = \"hi\"}\no.tag[0] = 65\n"
     "o.ps[1] = {x = 7, y = 8}\nlog(hst.draw(7, o))\n", "7: 1 2 1.5 1 1 -3 65 hi 7 8\n70\n");
  OK("import hst\nlog(hst.draw(1, hst.Opts{kind = .box, scale = 2.0, at = {y = -3}}))\n", "1: 0 -3 2 1 0 0 0  0 0\n10\n");
  OK("import hst\nlog(hst.draw(4, {kind = .box, name = \"implied\"}))\n", "4: 0 0 0 1 0 0 0 implied 0 0\n40\n"); /* (a literal's type from the parameter) */
  OK("import hst\nos: [3]hst.Opts\nos[2].at.x = 5\nos[2].flip = true\ni := 2\nn := hst.draw(i, os[i]) + hst.draw(i - 1, os[i - 1])\nlog(n)\n",
     "2: 5 0 0 0 1 0 0  0 0\n1: 0 0 0 0 0 0 0  0 0\n30\n");
  OK("import hst\nf :: proc(o: hst.Opts, k: Int) -> Int\n  return hst.draw(k, o)\nend\nlog(f(hst.Opts{name = \"x\"}, 3))\n", "3: 0 0 0 0 0 0 0 x 0 0\n30\n");
  OK("import hst\nsq :: proc(n: Int) -> Int\n  return n * n\nend\npos :: proc(x: Int) -> hst.Pos\n  return {x = x, y = sq(x)}\nend\n"
     "hst.mark({x = 1, y = 2}, sq(3) + sq(4))\nhst.mark(pos(3), sq(2))\nlog(hst.draw(sq(2), {at = pos(sq(2)), lean = sq(2) - 20}))\n",
     "mark 1 2 25\nmark 3 9 4\n4: 4 16 0 0 0 -16 0  0 0\n40\n");
  OK("import hst\np := hst.Pos{x = 5, y = 6}\nr := &p\nhst.mark(r, 1)\n", "mark 5 6 1\n"); /* (through a reference) */
  /* big values: a result over 16 words, filled in where the caller says; a big parameter (by value, so by
     address on the Rio side too) passed on; and both through a proc value */
  OK("import hst\ng := hst.gridOf(2)\nlog(g.n, g.cells[19], hst.gridSum(g), hst.gridSum(hst.gridOf(1)))\n", "2 21 232 211\n");
  OK("import hst\nf :: proc(g: hst.Grid) -> Int do return hst.gridSum(g) + g.n\nlog(f(hst.gridOf(0)))\n", "190\n");
  OK("import hst\ns: proc(hst.Grid) -> Int = hst.gridSum\nm: proc(Int) -> hst.Grid = hst.gridOf\nlog(s(m(1)), m(3).cells[0])\n", "211 3\n");
  BAD("import hst\nlog(hst.draw(1, hst.Pos{}))\n", 0, 2, "type mismatch");
  BAD("import hsx\n", "hsx.rio", 4, "doesn't match the host's hsx.add: proc(Int, Int) -> Int");
  BAD("import hsw\n", "hsw.rio", 5, "doesn't match the host's hsw.f: proc({a:Int,b:Int})");
  BAD("import hsv\nhsv.f(1)\n", 0, 2, "this host proc takes a struct: declare it");
  OK("import hsb\nhsb.cls(true)\n", ""); /* (a Bool for an Int) */
  if (cleared != 1) { printf("FAIL: hsb.cls(true) got %d\n", cleared); fails++; }
  OK("import hopt\nlog(hopt.add(5), hopt.add(5, 2))\nhopt.cls()\n", "5 7\n"); /* optional, as declared: left out, zero */
  if (cleared != 0) { printf("FAIL: hopt.cls() got %d\n", cleared); fails++; }
  /* a host proc's static parameter: it keeps what's passed, so a call gives a literal's, a constant's or a global's view */
  OK("import hkeep\ng := \"hi\"\nxs := [2]Int{1, 2}\nhkeep.keep(g)\nhkeep.keep(\"lit\")\nhkeep.keepAll(1, xs[])\nf :: proc() do hkeep.keepAll(2, xs[])\nf()\nlog(1)\n", "1\n");
  BAD("import hkeep\nf :: proc()\n  b: Blob[4]\n  hkeep.keep(b[].asString())\nend\n", 0, 4, "a static parameter");
  BAD("import hkeep\nf :: proc()\n  xs: [2]Int\n  hkeep.keepAll(1, xs[])\nend\n", 0, 4, "a static parameter");
  BAD("import hkeep\nf :: proc(t: String) do hkeep.keep(t)\n", 0, 2, "a static parameter");
  BAD("import hkeep\np: proc(s: String) = hkeep.keep\n", 0, 2, "can't be a proc value");
  OK("import hst\nlog(hst.draw(9))\n", "9: 0 0 0 0 0 0 0  0 0\n90\n"); /* (a struct left out: zeros) */
  { /* a registered source comes back as it went in; one never registered, NULL */
    uint32_t len = 0;
    const char *s = rio_hostSource(&vm, "hst", &len);
    n++;
    if (!s || len != sizeof hst_SOURCE - 1 || memcmp(s, hst_SOURCE, len) || rio_hostSource(&vm, "nope", &len) ||
        rio_hashText(s, len) != hst_HASH) {
      printf("FAIL: rio_hostSource\n");
      fails++;
    }
  }
  { /* every error (rio_setErrorFn): on after each, in a proc too; a failed declaration's name not one */
    const char *s = "x := 1\ny := nope\nf :: proc(a: Int) -> Int\n  b := a + \"s\"\n  return b\nend\nlog(f(2))\n"
                    "P :: struct\n  q: Intt\nend\nz: Int = \"no\"\ng :: proc() -> Int\n  return 3\nend\nlog(g(), x)\nw := what + 1\n";
    static const int want[] = {2, 4, 9, 11, 16};
    int k, ok;
    rio_init(&vm, mem, sizeof mem, code, 8192);
    errorCount = 0;
    rio_setErrorFn(&vm, oneError, 0);
    ok = rio_compile(&vm, s, (uint32_t)strlen(s)) != 0 && errorCount == 5 && rio_errorInfo(&vm).line == 2;
    for (k = 0; ok && k < 5; k++) ok = errorLines[k] == want[k];
    if (!ok) {
      printf("FAIL: rio_setErrorFn: %d errors, the first at %d: %s\n", errorCount, errorCount ? errorLines[0] : 0, rio_error(&vm));
      fails++;
    }
    n++;
    rio_init(&vm, mem, sizeof mem, code, 8192); /* (without it: just the first, as before) */
    errorCount = 0;
    if (!rio_compile(&vm, s, (uint32_t)strlen(s)) || errorCount || rio_errorInfo(&vm).line != 2) {
      printf("FAIL: no rio_setErrorFn: %s\n", rio_error(&vm));
      fails++;
    }
    n++;
  }
  /* &T: the host changes the caller's place (rio_putStruct): a local, a global, an element, a field, an Int */
  OK("import hst\np := hst.Pos{x = 1, y = 2}\nhst.fill(&p, 10)\nlog(p)\n", "Pos{x = 11, y = 22}\n");
  OK("import hst\nf :: proc() -> Int\n  ps: [3]hst.Pos\n  o: hst.Opts\n  i := 2\n  hst.fill(&ps[i], 1)\n  hst.fill(&o.at, 3)\n  n := 5\n"
     "  hst.count(&n)\n  hst.count(&n)\n  return ps[2].y * 1000 + o.at.y * 10 + n\nend\nlog(f())\n", "2067\n");
  BAD("import hst\np: hst.Pos\nhst.fill(p, 1)\n", 0, 3, "this parameter is a reference: pass &x");
  BAD("import hst\nn := 1\nhst.fill(&n, 1)\n", 0, 3, "type mismatch");
  OK("import hst\ns: [2]Int = {1, 2}\nss: [3][2]Int\nhst.grow(&s, 3)\nhst.grow(&ss[1], 5)\nlog(s, ss[1])\n", "{4, 5} {5, 5}\n"); /* (&[2]Int: &(ii)) */
  OK("import hst\ns: [2]Int\nlog(hst.measure(5, &s), s, hst.measure(6))\n", "10 {5, 6} 12\n"); /* (optional: left out, nothing written) */
  BAD("import hst\ns: [2]Int\nhst.grow(s, 1)\n", 0, 3, "this parameter is a reference: pass &x");
  BAD("import hst\ns: [3]Int\nhst.grow(&s, 1)\n", 0, 3, "type mismatch");
  BAD("import hsr\n", "hsr.rio", 1, "doesn't match the host's hsr.f: proc(&Int)");
  /* an enum by its values' names (Enum{...}): one, or a struct's field, in another order doesn't match */
  OK("import hst\nlog(hst.paint(.box), hst.paint(hst.Shape.dot))\n", "10 0\n");
  BAD("import hse\n", "hse.rio", 4, "doesn't match the host's hse.f: proc(Enum{a,b})");
  /* results that are structs or maybes: written where the call says, before its arguments */
  OK("import hst\nlog(hst.where(3), hst.where(3, 1).y, hst.find(2), hst.find(0))\n", "Pos{x = 3, y = 6} 7 6 nil\n");
  OK("import hst\nat := hst.Pos.at\nlog(hst.Pos.at(3, 4), at(5, 6).y)\n", "Pos{x = 3, y = 4} 6\n"); /* (a static host proc: the host's Pos_at) */
  OK("import hst\np: [2]Int = {1, 2}\nps := [2][2]Int{{9, 9}, {3, 4}}\nf := [2]Float{1.5, 2.5}\nlog(hst.box(p, ps[1], 5), hst.box({6, 7}, p + 1, 0), hst.mid(f, 2), hst.mid({1, 2}, 0.5))\n",
     "12345 67230 8.0 1.5\n"); /* (points and sizes: their words, as the host's i i) */
  OK("import hst\ns := hst.span(2, 3)\nlog(s, s.y, hst.box(hst.span(1, 1), s * 2, 1), hst.span(4, 5) + 1)\n", "{5, 6} 6 22121 {10, 21}\n"); /* (and back) */
  BAD("import hst\nlog(hst.box({1, 2, 3}, {3, 4}, 5))\n", 0, 2, "more values than the array holds");
  BAD("P :: struct\n  x: Int\nend\nP.make :: static host proc() -> P\n", 0, 4, "the host has no proc for this: a static host proc Type.name is the host's Type_name");
  OK("import hst\nf :: proc(n: Int) -> Int\n  s := 0\n  for i in 0..<n\n    p := hst.where(i, hst.where(1).y)\n    s += p.y\n    v := hst.find(i)\n    if v is Int\n      s += v * 100\n    end\n  end\n  return s\nend\nlog(f(3))\n",
     "912\n");
  BAD("import hsq\n", "hsq.rio", 4, "doesn't match the host's hsq.f: proc(Int) -> {a:Int}");
  BAD("import hsv2\n", "hsv2.rio", 4, "a host proc returns what a proc may, with no views in it");
  /* host procs as proc values: a struct passed, a struct or maybe returned, an optional left out, as when
     called by name; one proc each, however many times they're used */
  OK("import hst\ndrawing: proc(id: Int, o?: hst.Opts) -> Int = hst.draw\nw := hst.where\nf: proc(i: Int) -> ?Int = hst.find\n"
     "g := hst.where\nlog(drawing(2, {scale = 1.5}), drawing(3), w(4).y, w(4, 1).y, f(5), f(0), g(1))\n",
     "2: 0 0 1.5 0 0 0 0  0 0\n3: 0 0 0 0 0 0 0  0 0\n20 30 8 9 15 nil Pos{x = 1, y = 2}\n");
  OK("import hst\neach :: proc(f: proc(i: Int, k?: Int) -> hst.Pos) -> Int\n  return f(2).y + f(2, 10).y\nend\nlog(each(hst.where))\n", "18\n");
  BAD("import hst\nc := hst.count\n", 0, 2, "a proc with & parameters can't be a value");
  BAD("import hst\nf: proc(i: Int) -> Int = hst.find\n", 0, 2, "this proc's parameters or result don't match");
  BAD("import hsv\nf := hsv.f\n", 0, 2, "this host proc takes a struct: declare it");
  t("hsrc", "hsrc.cls(.red)\n", "", rio_ErrorKind_none, 0, 0, 0); /* (an enum value's type from the parameter) */
  if (cleared != 1) { printf("FAIL: hsrc.cls(.red) got %d\n", cleared); fails++; }
  header();
  /* builtins: declared with their parameters and results */
  OK("abs* :: host proc(x: Int) -> Int\nmin :: host proc(a, b: Float) -> Float\nlog(abs(-3), min(1.5, 2.5))\n", "3 1.5\n");
  OK("assert* :: host proc(condition: Bool, why: String)\nhexBlob :: host proc(d: String) -> Blob\n", "");
  OK("Int.toFloat* :: host proc() -> Float\n(Blob[..]).push :: host proc(byte: Int) -> Bool\n(Blob[..]).clear :: host proc()\nlog(3.toFloat())\n", "3.0\n");
  OK("import mathy\nlog(mathy.sqrt(16.0), mathy.half(9))\nx: mathy.Int = 4\nlog(x)\n", "4.0 4\n4\n"); /* re-exported */
  BAD("abs :: host proc(x: String) -> Int\n", 0, 1, "doesn't match the builtin: type mismatch");
  BAD("abs :: host proc(x: Int) -> Float\n", 0, 1, "doesn't match the builtin: it gives Int");
  BAD("sqrt :: host proc(x: Float)\n", 0, 1, "doesn't match the builtin: it gives Float");
  BAD("min :: host proc(a, b, c: Int) -> Int\n", 0, 1, "doesn't match the builtin: wrong number of arguments");
  BAD("nope :: host proc(x: Int)\n", 0, 1, "the host has no proc by this name, and no builtin has it");
  BAD("Int.toFloat :: host proc() -> Int\n", 0, 1, "doesn't match the builtin: it gives Float");
  BAD("Int.nope :: host proc() -> Int\n", 0, 1, "doesn't match the builtin: no such method");
  BAD("(Blob[..]).push :: host proc(s: String) -> Bool\n", 0, 1, "doesn't match the builtin: type mismatch");
  BAD("x := 1\nf :: proc()\n  abs :: host proc(x: Int) -> Int\nend\n", 0, 3, "host declarations go at the top level");
  /* builtin types */
  OK("Int* :: host struct\nFloat* :: host struct\nx: Int = 2\nlog(x)\n", "2\n");
  BAD("Nope :: host struct\n", 0, 1, "the host has no type by this name");
  BAD("P :: struct\n  x: Int\nend\nQ :: host struct\n", 0, 4, "the host has no type by this name");
  BAD("Int.x :: host struct\n", 0, 1, "'proc' expected");
  /* host means something only before proc or struct: elsewhere it's a name, as diverse is anywhere */
  OK("host := 1\ndiverse := 2\nlog(host + diverse)\n", "3\n");
  BAD("f :: @host proc()\n", 0, 1, "expected expression");
  BAD("x := 1 + host proc()\n", 0, 1, "undefined name");
  BAD("(Int).f :: proc()\nend\n", 0, 1, "a method on a type without a name is a builtin");
  /* proc types name their parameters, grouped as in proc definitions (names are for reading) */
  OK("sum :: callback proc(a, b: Int, c: Float) -> Int\n  return a + b + c.toInt()\nend\nf: proc(x, y: Int, z: Float) -> Int = sum\nlog(f(1, 2, 3.5))\n", "6\n");
  repl();
  replSource();
  if (argc > 1) core(argv[1]);
  else { printf("FAIL: no core.rio given\n"); fails++; }
  if (fails) printf("%d of %d host tests failed\n", fails, n);
  else printf("all %d host tests passed\n", n);
  return fails ? 1 : 0;
}
