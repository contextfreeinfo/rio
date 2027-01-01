/* images: compile, save, load into a fresh vm, run; ffi binding by name; bad images */
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <string.h>
#include "rio.h"

static unsigned char mem[1 << 18], mem2[1 << 19], img[1 << 16];
static rio_Instr code[4096], code2[4096];
static int fails, ntests;
static char logged[256];

static void out(void *ud, const char *s, int n) { (void)ud; if (strlen(logged) + (size_t)n + 2 < sizeof logged) { strncat(logged, s, (size_t)n); strcat(logged, "|"); } }
static void f_add(rio_Vm *v, rio_Val *a) { (void)v; a[0].i = a[0].i + a[1].i; }
static void f_half(rio_Vm *v, rio_Val *a) { (void)v; a[0].f = a[0].f / 2; }
static void f_other(rio_Vm *v, rio_Val *a) { (void)v; (void)a; }
static void f_ab(rio_Vm *v, rio_Val *a) { /* (s: {a, b}): a * 10 + b, b zero if the image's struct lacks it */
  struct { int32_t a, b; } s;
  rio_getStruct(v, a, &s, sizeof s);
  a[0].i = s.a * 10 + s.b;
}
static void f_ident(rio_Vm *v, rio_Val *a) { (void)v; (void)a; } /* (n -> n) */
static void f_res(rio_Vm *v, rio_Val *a) { /* (n -> {a, b}): a n, b 9, as much as the image's struct holds */
  struct { int32_t a, b; } s;
  s.a = a[2].i;
  s.b = 9;
  rio_putStruct(v, a, &s, sizeof s);
}
static void f_put(rio_Vm *v, rio_Val *a) { /* (s: &{a, b}): a 5, b 9, as much as the image's struct holds */
  struct { int32_t a, b; } s;
  s.a = 5;
  s.b = 9;
  rio_putStruct(v, a, &s, sizeof s);
}
static void f_add3(rio_Vm *v, rio_Val *a) { (void)v; a[0].i = a[0].i + a[1].i + a[2].i * 100 + a[3].i * 1000 + a[4].i * 10000; } /* (add, gaining a String and an Int) */

/* an image going to and from img2 a part at a time: a write fails at stopAt (0: none); a read gets at
   most "most" bytes a call (it asks again for the rest), and fails past len */
static unsigned char img2[1 << 16];
static struct { uint32_t at, stopAt, len, most; } stream;
static int toStream(void *ud, const void *bytes, uint32_t n) {
  (void)ud;
  if (stream.stopAt && stream.at + n > stream.stopAt) return 1;
  memcpy(img + stream.at, bytes, n);
  stream.at += n;
  return 0;
}
static int fromStream(void *ud, void *bytes, uint32_t n) {
  uint32_t got = 0;
  (void)ud;
  while (got < n) {
    uint32_t k = n - got < stream.most ? n - got : stream.most;
    if (stream.at + k > stream.len) return 1;
    memcpy((unsigned char *)bytes + got, img2 + stream.at, k);
    stream.at += k;
    got += k;
  }
  return 0;
}

static void check(int ok, const char *what, rio_Vm *vm) {
  ntests++;
  if (!ok) { fails++; printf("FAIL: %s (%s)\n", what, vm ? rio_error(vm) : ""); }
}
/* compile src in a vm of memsize bytes with add and half, save the image; 0 on failure */
static uint32_t save(const char *src, uint32_t memsize) {
  rio_Vm vm; uint32_t n;
  rio_init(&vm, mem, memsize, code, 4096);
  rio_addFfi(&vm, "add", "ii>i", f_add); rio_addFfi(&vm, "half", "f>f", f_half); rio_addFfi(&vm, "other", "", f_other);
  if (rio_compile(&vm, src, (uint32_t)strlen(src))) { printf("FAIL: compile: %s\n", rio_error(&vm)); fails++; return 0; }
  n = rio_saveImage(&vm, 0, 0);
  check(n > 0 && rio_saveImage(&vm, img, n - 1) == 0, "save needs room for the whole image", &vm);
  check(rio_saveImage(&vm, img, sizeof img) == n, "save writes the size it reported", &vm);
  return n;
}

int main(void) {
  const char *src =
    "msg := \"hi\"\ncount* := 0\n"
    "twice :: proc(x: Int) -> Int\n  return add(x, x)\nend\n"
    "bump* :: proc(by: Int)\n  count += by\nend\n"
    "main :: proc()\n  log(msg, twice(20), half(3.0))\n  xs: [2]Int\n  i := count\n  log(xs[i])\nend\n";
  rio_Vm vm; uint32_t n; int fn; unsigned char ver;
  /* round trip, with the ffi functions registered in another order */
  n = save(src, sizeof mem);
  rio_init(&vm, mem2, sizeof mem2, code2, 4096);
  rio_setLog(&vm, out, 0);
  rio_addFfi(&vm, "half", "f>f", f_half); rio_addFfi(&vm, "add", "ii>i", f_add);
  check(rio_loadImage(&vm, img, n) == 0, "load", &vm);
  check(rio_run(&vm) == 0 && (fn = rio_findProc(&vm, "main")) >= 0 && rio_call(&vm, fn) == 0, "run main", &vm);
  check(!strcmp(logged, "hi 40 1.5|0|"), "output after binding ffi by name", &vm);
  check(rio_findProc(&vm, "bump") >= 0 && rio_findGlobal(&vm, "count") != 0, "exports after load", &vm);
  fn = rio_findProc(&vm, "bump"); rio_procArgs(&vm, fn)[0].i = 5;
  check(rio_call(&vm, fn) == 0 && *(int32_t *)rio_findGlobal(&vm, "count") == 5, "call with args after load", &vm);
  check(rio_call(&vm, rio_findProc(&vm, "main")) != 0 && !strcmp(rio_error(&vm), "13: runtime error: index 5 out of bounds (length 2)"), "runtime error line", &vm);
  /* a fresh vm reloads the same image again from scratch */
  check(rio_loadImage(&vm, img, n) == 0 && rio_call(&vm, rio_findProc(&vm, "main")) == 0, "reload resets memory", &vm);
  /* ffi binding: only what the code calls must be there, as it was or with more parameters at its end */
  rio_init(&vm, mem2, sizeof mem2, code2, 4096);
  rio_addFfi(&vm, "add", "ii>i", f_add);
  check(rio_loadImage(&vm, img, n) == -1 && strstr(rio_error(&vm), "calls half, which the host didn't register"), "a called ffi function is missing", &vm);
  rio_init(&vm, mem2, sizeof mem2, code2, 4096);
  rio_addFfi(&vm, "add", "ii>i", f_add); rio_addFfi(&vm, "half", "i>f", f_half);
  check(rio_loadImage(&vm, img, n) == -1 && strstr(rio_error(&vm), "calls half, whose sig on this host doesn't fit the image's"), "an ffi sig differs", &vm);
  rio_init(&vm, mem2, sizeof mem2, code2, 4096);
  rio_addFfi(&vm, "add", "ii", f_add); rio_addFfi(&vm, "half", "f>f", f_half);
  check(rio_loadImage(&vm, img, n) == -1 && strstr(rio_error(&vm), "calls add, whose sig"), "an ffi result differs", &vm);
  rio_init(&vm, mem2, sizeof mem2, code2, 4096);
  rio_addFfi(&vm, "add", "i>i", f_add); rio_addFfi(&vm, "half", "f>f", f_half);
  check(rio_loadImage(&vm, img, n) == -1 && strstr(rio_error(&vm), "calls add, whose sig"), "an ffi proc with fewer parameters", &vm);
  logged[0] = 0;
  rio_init(&vm, mem2, sizeof mem2, code2, 4096);
  rio_setLog(&vm, out, 0);
  rio_addFfi(&vm, "other", "ff>s", f_other); rio_addFfi(&vm, "add", "iisi>i", f_add3); rio_addFfi(&vm, "half", "f>f", f_half);
  check(rio_loadImage(&vm, img, n) == 0 && rio_run(&vm) == 0 && rio_call(&vm, rio_findProc(&vm, "main")) == 0 && !strcmp(logged, "hi 40 1.5|0|"),
        "an uncalled ffi function's sig may differ, and a called one gain parameters, passed as zeros", &vm);
  { /* a struct, by address: an image made when it had fewer fields at its end fits, read with zeros for them */
    static const char *ssrc = "S :: struct\n  a: Int\nend\nf :: host proc(s: S) -> Int\nlog(f(S{a = 4}))\n";
    rio_Vm a;
    static unsigned char ma[1 << 18], si[1 << 16];
    uint32_t m;
    rio_init(&a, ma, sizeof ma, code, 4096);
    rio_addFfi(&a, "f", "{a:Int}>i", f_ab);
    check(rio_compile(&a, ssrc, (uint32_t)strlen(ssrc)) == 0 && (m = rio_saveImage(&a, si, sizeof si)) > 0, "compile with a struct parameter", &a);
    logged[0] = 0;
    rio_init(&vm, mem2, sizeof mem2, code2, 4096);
    rio_setLog(&vm, out, 0);
    rio_addFfi(&vm, "f", "{a:Int,b:Int}>i", f_ab);
    check(rio_loadImage(&vm, si, m) == 0 && rio_run(&vm) == 0 && !strcmp(logged, "40|"), "a struct with a field more on the host: zero", &vm);
    rio_init(&vm, mem2, sizeof mem2, code2, 4096);
    rio_addFfi(&vm, "f", "{b:Int,a:Int}>i", f_ab);
    check(rio_loadImage(&vm, si, m) == -1 && strstr(rio_error(&vm), "calls f, whose sig"), "a struct's fields differ", &vm);
    rio_init(&vm, mem2, sizeof mem2, code2, 4096);
    rio_addFfi(&vm, "f", "{a:Float}>i", f_ab);
    check(rio_loadImage(&vm, si, m) == -1 && strstr(rio_error(&vm), "calls f, whose sig"), "a struct's field's type differs", &vm);
  }
  { /* &T: an image made when the struct had fewer fields: the host writes only what it holds */
    static const char *rsrc = "S :: struct\n  a: Int\nend\ns: S\nafter := 77\nf :: host proc(s: &S)\nf(&s)\nlog(s.a, after)\n";
    rio_Vm a;
    static unsigned char ma[1 << 18], si[1 << 16];
    uint32_t m;
    rio_init(&a, ma, sizeof ma, code, 4096);
    rio_addFfi(&a, "f", "&{a:Int}", f_put);
    check(rio_compile(&a, rsrc, (uint32_t)strlen(rsrc)) == 0 && (m = rio_saveImage(&a, si, sizeof si)) > 0, "compile with a &T host proc", &a);
    logged[0] = 0;
    rio_init(&vm, mem2, sizeof mem2, code2, 4096);
    rio_setLog(&vm, out, 0);
    rio_addFfi(&vm, "f", "&{a:Int,b:Int}", f_put);
    check(rio_loadImage(&vm, si, m) == 0 && rio_run(&vm) == 0 && !strcmp(logged, "5 77|"), "a &struct with a field more on the host: only what's there written", &vm);
  }
  { /* a struct result: an image made when it had fewer fields gets what it holds; a union's must match */
    static const char *rsrc = "S :: struct\n  a: Int\nend\nf :: host proc(n: Int) -> S\ns := f(4)\nlog(s.a)\n";
    rio_Vm a;
    static unsigned char ma[1 << 18], si[1 << 16];
    uint32_t m;
    rio_init(&a, ma, sizeof ma, code, 4096);
    rio_addFfi(&a, "f", "i>{a:Int}", f_res);
    check(rio_compile(&a, rsrc, (uint32_t)strlen(rsrc)) == 0 && (m = rio_saveImage(&a, si, sizeof si)) > 0, "compile with a struct result", &a);
    logged[0] = 0;
    rio_init(&vm, mem2, sizeof mem2, code2, 4096);
    rio_setLog(&vm, out, 0);
    rio_addFfi(&vm, "f", "i>{a:Int,b:Int}", f_res);
    check(rio_loadImage(&vm, si, m) == 0 && rio_run(&vm) == 0 && !strcmp(logged, "4|"), "a struct result with a field more on the host", &vm);
    rio_init(&vm, mem2, sizeof mem2, code2, 4096);
    rio_addFfi(&vm, "f", "i>{b:Int}", f_res);
    check(rio_loadImage(&vm, si, m) == -1 && strstr(rio_error(&vm), "calls f, whose sig"), "a struct result whose fields differ", &vm);
  }
  { /* a host module's source, registered: images keep its hash, and a host proc that doesn't fit says so */
    static const char *msrc = "import m\nlog(m.f(2))\n";
    static const char *mod1 = "f* :: host proc(n: Int) -> Int\n", *mod2 = "f* :: host proc(n: Float) -> Int\n";
    rio_Vm a;
    static unsigned char ma[1 << 18], si[1 << 16];
    uint32_t m;
    char want[64];
    rio_init(&a, ma, sizeof ma, code, 4096);
    rio_addFfi(&a, "m.f", "i>i", f_add);
    rio_addSource(&a, "m", mod1, (uint32_t)strlen(mod1));
    check(rio_compile(&a, msrc, (uint32_t)strlen(msrc)) == 0 && (m = rio_saveImage(&a, si, sizeof si)) > 0, "compile with a registered module source", &a);
    logged[0] = 0;
    rio_init(&vm, mem2, sizeof mem2, code2, 4096);
    rio_setLog(&vm, out, 0);
    rio_addFfi(&vm, "m.f", "i>i", f_add);
    rio_addSource(&vm, "m", mod1, (uint32_t)strlen(mod1));
    check(rio_loadImage(&vm, si, m) == 0 && rio_run(&vm) == 0 && !strcmp(logged, "2|"), "the same source: it loads", &vm);
    rio_init(&vm, mem2, sizeof mem2, code2, 4096);
    rio_addFfi(&vm, "m.f", "f>i", f_add);
    rio_addSource(&vm, "m", mod2, (uint32_t)strlen(mod2));
    snprintf(want, sizeof want, "(made with m %08x, this host's is %08x)", (unsigned)rio_hashText(mod1, (uint32_t)strlen(mod1)),
             (unsigned)rio_hashText(mod2, (uint32_t)strlen(mod2)));
    check(rio_loadImage(&vm, si, m) == -1 && strstr(rio_error(&vm), "calls m.f, whose sig") && strstr(rio_error(&vm), want),
          "another source: the host proc that doesn't fit, and both sources' hashes", &vm);
  }
  { /* an enum parameter by name: values added at its end fit (an older image never passes them), another order doesn't */
    static const char *esrc = "E :: enum\n  a, b\nend\nf :: host proc(e: E) -> Int\nlog(f(.b))\n";
    rio_Vm a;
    static unsigned char ma[1 << 18], si[1 << 16];
    uint32_t m;
    rio_init(&a, ma, sizeof ma, code, 4096);
    rio_addFfi(&a, "f", "Enum{a,b}>i", f_half);
    check(rio_compile(&a, esrc, (uint32_t)strlen(esrc)) == 0 && (m = rio_saveImage(&a, si, sizeof si)) > 0, "compile with an enum parameter by name", &a);
    logged[0] = 0;
    rio_init(&vm, mem2, sizeof mem2, code2, 4096);
    rio_setLog(&vm, out, 0);
    rio_addFfi(&vm, "f", "Enum{a,b,c}>i", f_ident);
    check(rio_loadImage(&vm, si, m) == 0 && rio_run(&vm) == 0 && !strcmp(logged, "1|"), "an enum with a value more on the host", &vm);
    rio_init(&vm, mem2, sizeof mem2, code2, 4096);
    rio_addFfi(&vm, "f", "Enum{b,a}>i", f_ident);
    check(rio_loadImage(&vm, si, m) == -1 && strstr(rio_error(&vm), "calls f, whose sig"), "an enum in another order", &vm);
  }
  /* memory and code room */
  rio_init(&vm, mem2, sizeof mem / 2, code2, 4096);
  rio_addFfi(&vm, "add", "ii>i", f_add); rio_addFfi(&vm, "half", "f>f", f_half);
  check(rio_loadImage(&vm, img, n) == -1 && strstr(rio_error(&vm), "needs more memory"), "too little memory", &vm);
  rio_init(&vm, mem2, sizeof mem2, code2, 16);
  rio_addFfi(&vm, "add", "ii>i", f_add); rio_addFfi(&vm, "half", "f>f", f_half);
  check(rio_loadImage(&vm, img, n) == -1 && strstr(rio_error(&vm), "code too large"), "too little code room", &vm);
  /* damaged images */
  rio_init(&vm, mem2, sizeof mem2, code2, 4096);
  rio_addFfi(&vm, "add", "ii>i", f_add); rio_addFfi(&vm, "half", "f>f", f_half);
  check(rio_loadImage(&vm, img, n - 1) == -1 && strstr(rio_error(&vm), "wrong size"), "truncated", &vm);
  check(rio_loadImage(&vm, img, 10) == -1 && strstr(rio_error(&vm), "too short"), "too short", &vm);
  img[0] = 'X';
  check(rio_loadImage(&vm, img, n) == -1 && strstr(rio_error(&vm), "not a rio image"), "bad magic", &vm);
  img[0] = 'R'; ver = img[4]; img[4] = 99;
  check(rio_loadImage(&vm, img, n) == -1 && strstr(rio_error(&vm), "unsupported version"), "bad version", &vm);
  img[4] = ver; img[52]++;
  check(rio_loadImage(&vm, img, n) == -1 && strstr(rio_error(&vm), "bad header"), "inconsistent header", &vm);
  img[52]--;
  check(rio_loadImage(&vm, img, n) == 0 && rio_run(&vm) == 0, "restored image loads", &vm);
  /* code in mem: no code buffer when compiling, loading, or either */
  {
    rio_Vm a; static unsigned char ma[1 << 18]; uint32_t m;
    rio_init(&a, ma, sizeof ma, 0, 0);
    rio_addFfi(&a, "add", "ii>i", f_add); rio_addFfi(&a, "half", "f>f", f_half);
    check(rio_compile(&a, src, (uint32_t)strlen(src)) == 0, "compile with the code in mem", &a);
    m = rio_saveImage(&a, img, sizeof img);
    check(m > 0 && m < n, "an image with the code in mem (the code is part of the block)", &a);
    logged[0] = 0;
    rio_init(&vm, mem2, sizeof mem2, 0, 0);
    rio_setLog(&vm, out, 0); rio_addFfi(&vm, "add", "ii>i", f_add); rio_addFfi(&vm, "half", "f>f", f_half);
    check(rio_loadImage(&vm, img, m) == 0 && rio_run(&vm) == 0 && rio_call(&vm, rio_findProc(&vm, "main")) == 0 &&
          !strcmp(logged, "hi 40 1.5|0|"), "load and run with the code in mem", &vm);
    logged[0] = 0;
    rio_init(&vm, mem2, sizeof mem2, code2, 4096);
    rio_setLog(&vm, out, 0); rio_addFfi(&vm, "add", "ii>i", f_add); rio_addFfi(&vm, "half", "f>f", f_half);
    check(rio_loadImage(&vm, img, m) == 0 && rio_run(&vm) == 0 && rio_call(&vm, rio_findProc(&vm, "main")) == 0 && !strcmp(logged, "hi 40 1.5|0|"),
          "a vm with a code buffer runs an image whose code is in mem", &vm);
    n = save(src, sizeof mem); /* code buffer */
    rio_init(&vm, mem2, sizeof mem2, 0, 0);
    rio_addFfi(&vm, "add", "ii>i", f_add); rio_addFfi(&vm, "half", "f>f", f_half);
    check(rio_loadImage(&vm, img, n) == -1 && strstr(rio_error(&vm), "separate buffer"), "an image with its code apart needs a code buffer", &vm);
    rio_init(&vm, mem2, sizeof mem2, code2, 4096);
    rio_addFfi(&vm, "add", "ii>i", f_add); rio_addFfi(&vm, "half", "f>f", f_half);
    check(rio_loadImage(&vm, img, n) == 0 && rio_run(&vm) == 0, "back to a code buffer", &vm);
  }
  { /* the source in mem itself, at its top (where a host with no other room reads a file): the same image
       as from a source elsewhere, and room for the program's memory too, down to the source's last byte */
    static unsigned char img2[1 << 16];
    static const char big[] = "a: [16000]Int\na[15999] = 7\nlog(a[15999])\n"; /* (64 KB of the 128: over the source too) */
    uint32_t len = (uint32_t)strlen(src), k, n2;
    char *at;
    rio_init(&vm, mem2, 1 << 17, 0, 0);
    rio_addFfi(&vm, "add", "ii>i", f_add); rio_addFfi(&vm, "half", "f>f", f_half);
    check(rio_compile(&vm, src, len) == 0, "compile from outside mem", &vm);
    n = rio_saveImage(&vm, img2, sizeof img2);
    memset(mem2, 0, sizeof mem2);
    rio_init(&vm, mem2, 1 << 17, 0, 0);
    rio_addFfi(&vm, "add", "ii>i", f_add); rio_addFfi(&vm, "half", "f>f", f_half);
    at = (char *)mem2 + (1 << 17) - len;
    memcpy(at, src, len);
    check(rio_compile(&vm, at, len) == 0, "compile from the top of mem", &vm);
    n2 = rio_saveImage(&vm, img, sizeof img);
    check(n2 == n && !memcmp(img, img2, n), "the same image", &vm);
    logged[0] = 0;
    rio_setLog(&vm, out, 0);
    check(rio_run(&vm) == 0 && rio_call(&vm, rio_findProc(&vm, "main")) == 0 && !strcmp(logged, "hi 40 1.5|0|"), "and it runs", &vm);
    k = (uint32_t)strlen(big);
    rio_init(&vm, mem2, 1 << 17, 0, 0);
    at = (char *)mem2 + (1 << 17) - k;
    memcpy(at, big, k);
    logged[0] = 0;
    rio_setLog(&vm, out, 0);
    check(rio_compile(&vm, at, k) == 0 && rio_run(&vm) == 0 && !strcmp(logged, "7|"), "a program's memory over where its source was", &vm);
    memcpy(mem2, big, k); /* (at the bottom: no room below it) */
    rio_init(&vm, mem2, 1 << 17, 0, 0);
    check(rio_compile(&vm, (char *)mem2 + 16, k) != 0 && strstr(rio_error(&vm), "not enough memory"), "a source at the bottom of mem", &vm);
  }
  /* saving */
  check(rio_saveImage(&vm, img, sizeof img) == 0, "no saving after running", &vm);
  n = save("x := 1\n", sizeof mem);
  check(n > 0, "a tiny program", 0);
  { /* an image a part at a time (as to and from a file), the code in mem (as a host short of memory has
       it): written in the parts it comes in, read back in odd sizes */
    uint32_t size = 1 << 17, k;
    rio_init(&vm, mem2, size, 0, 0);
    rio_addFfi(&vm, "add", "ii>i", f_add); rio_addFfi(&vm, "half", "f>f", f_half);
    check(rio_compile(&vm, src, (uint32_t)strlen(src)) == 0, "compile, the code in mem", &vm);
    stream.at = 0; stream.stopAt = 0;
    n = rio_writeImage(&vm, toStream, &stream);
    check(n > 0 && n == stream.at && n == rio_saveImage(&vm, 0, 0), "write an image in parts", &vm);
    memcpy(img2, img, n);
    check(rio_saveImage(&vm, img, sizeof img) == n && !memcmp(img, img2, n), "the same bytes as saving it whole", &vm);
    stream.at = 0; stream.stopAt = 40;
    check(rio_writeImage(&vm, toStream, &stream) == 0, "a write that fails stops it", &vm);
    for (k = 1; k <= 7; k += 6) {
      rio_init(&vm, mem2, size, 0, 0);
      rio_setLog(&vm, out, 0);
      rio_addFfi(&vm, "half", "f>f", f_half); rio_addFfi(&vm, "add", "ii>i", f_add);
      stream.at = 0; stream.len = n; stream.most = k == 1 ? n : 7;
      logged[0] = 0;
      check(rio_readImage(&vm, fromStream, &stream, n) == 0 && rio_run(&vm) == 0 && rio_call(&vm, rio_findProc(&vm, "main")) == 0 &&
            !strcmp(logged, "hi 40 1.5|0|"), "read an image in parts, and run it", &vm);
    }
    stream.at = 0; stream.len = n - 1; stream.most = n;
    check(rio_readImage(&vm, fromStream, &stream, n) == -1 && strstr(rio_error(&vm), "can't read"), "an image cut short", &vm);
    stream.at = 0; stream.len = n;
    check(rio_readImage(&vm, fromStream, &stream, n + 4) == -1 && strstr(rio_error(&vm), "wrong size"), "the wrong length", &vm);
    rio_init(&vm, mem2, size, 0, 0);
    rio_addFfi(&vm, "add", "ii>i", f_add);
    stream.at = 0;
    check(rio_readImage(&vm, fromStream, &stream, n) == -1 && strstr(rio_error(&vm), "didn't register"), "a called ffi function is missing, read in parts", &vm);
  }
#ifndef rio_JIT_THUMB
  { /* an image made where native procs stay bytecode (a desktop's -web, -export), loaded where they're only
       measured (rio_jitMeasure: a web player, a desktop): they run as bytecode, as where they were made */
    static const char *nsrc = "twice :: native proc(n: Int) -> Int\n  return n * 2\nend\nlog(twice(21))\n";
    rio_Vm a;
    static unsigned char ma[1 << 18], ni[1 << 16];
    uint32_t m;
    rio_init(&a, ma, sizeof ma, code, 4096);
    check(rio_compile(&a, nsrc, (uint32_t)strlen(nsrc)) == 0 && (m = rio_saveImage(&a, ni, sizeof ni)) > 0, "compile with a native proc, as bytecode", &a);
    logged[0] = 0;
    rio_init(&vm, mem2, sizeof mem2, code2, 4096);
    rio_setLog(&vm, out, 0);
    rio_jitMeasure(&vm);
    check(rio_loadImage(&vm, ni, m) == 0 && rio_run(&vm) == 0 && !strcmp(logged, "42|"), "its image loaded and run where native procs are only measured", &vm);
  }
#endif
  if (!fails) printf("all %d image tests passed\n", ntests);
  return fails != 0;
}
