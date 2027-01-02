/* rio_check's tables, grown as they fill: a check reads the program once (its main source asked for from its
   start once, and rio_Usage's reads 1), its tables laid out anew and the top-level statement it filled in read
   again (rio_Usage's again). For programs that each fill one kind of table (symbols, names, types, fields, procs,
   params, slots, nesting, expressions, modules, and the room code and strings share), checked in rooms from the
   smallest each fits in up: each fits in every bigger room too, reads once, and finds just what a check in a
   roomy room finds (its error, the names offered at its end, how full each table got); in the smallest, its
   tables grew; and a room just too small fails at once, out of compiler memory, read once too. (How full each
   got is the same only with no error: a table that fills in a statement already wrong isn't grown.) The constants,
   in mem (all of it, the host's share), say too many constants at once. An error near the end, and several
   errors told (rio_setErrorFn), are found the same in a small room: each told once */
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <string.h>
#include "rio.h"

static unsigned char mem[16 << 10], roomy[1 << 20], small[256 << 10];
static char src[96 << 10];
static uint32_t srcLen;
static int fails, n, starts;

/* the main source, a part at a time: how often it's asked for from its start (a read of the program) */
static int readSrc(void *ud, char *buf, uint32_t at, uint32_t len) {
  (void)ud;
  if (at == 0) starts++;
  if (at >= srcLen) return 0;
  if (len > srcLen - at) len = srcLen - at;
  memcpy(buf, src + at, len);
  return (int)len;
}

/* modules m0, m1, ...: a name each */
static char modText[64][64];
static int loader(void *ud, const char *path, int kind, rio_Source *o) {
  int k;
  (void)ud;
  (void)kind;
  if (path[0] != 'm' || sscanf(path + 1, "%d", &k) != 1 || k < 0 || k >= 64) return 1;
  snprintf(modText[k], sizeof modText[k], "value%d* :: %d\nTwice%d* :: struct\n  a, b: Int\nend\n", k, k, k);
  o->src = modText[k];
  o->len = (uint32_t)strlen(modText[k]);
  return 0;
}

static char offers[8192];
static void offer(void *ud, const char *name, int nameLen, int kind, const char *detail, int detailLen) {
  size_t at = strlen(offers);
  (void)ud;
  (void)detail;
  (void)detailLen;
  if (at + (size_t)nameLen + 4 < sizeof offers) snprintf(offers + at, sizeof offers - at, "%.*s:%d ", nameLen, name, kind);
}

static char said[4096];
static void errorSaid(void *ud, rio_Error e) {
  size_t at = strlen(said);
  (void)ud;
  if (at + 128 < sizeof said) snprintf(said + at, sizeof said - at, "%d:%d %s|", e.line, e.col, e.msg);
}

/* what a check found: its result, error, the names offered at the end (completing word), and its tables' use */
typedef struct {
  int r;
  char error[160], offers[8192], said[4096];
  rio_Limits used;
  uint32_t reads, again;
  int starts;
} Found;
static rio_Vm vm;
static void check(unsigned char *room, uint32_t size, const char *word, int many, Found *f) {
  rio_Usage u;
  memset(&u, 0, sizeof u);
  rio_init(&vm, mem, sizeof mem, 0, 0);
  rio_setLoader(&vm, loader, 0);
  rio_setSourceWindow(&vm, 512);
  rio_trackUsage(&vm, &u);
  said[0] = 0;
  rio_setErrorFn(&vm, many ? errorSaid : 0, 0);
  starts = 0;
  f->r = rio_check(&vm, 0, 0, readSrc, 0, room, size);
  f->starts = starts;
  snprintf(f->error, sizeof f->error, "%s", rio_error(&vm));
  snprintf(f->said, sizeof f->said, "%s", said);
  offers[0] = 0;
  if (!f->r || many) rio_complete(&vm, word, (uint32_t)strlen(word), offer, 0);
  snprintf(f->offers, sizeof f->offers, "%s", offers);
  f->used = u.used;
  f->used.slots -= u.cap.consts; /* (slots count from the constants' end: as many as the room has, a 16th of it at most) */
  f->reads = u.reads;
  f->again = u.again;
}

static int sameUse(const rio_Limits *a, const rio_Limits *b) {
  return a->symbols == b->symbols && a->nameBytes == b->nameBytes && a->types == b->types && a->fields == b->fields &&
         a->procs == b->procs && a->params == b->params && a->consts == b->consts && a->slots == b->slots &&
         a->blocks == b->blocks && a->exprDepth == b->exprDepth && a->modules == b->modules;
}

/* the program in src: in rooms from the smallest it fits in, against a roomy one's check */
static void rooms(const char *what, const char *word, int many) {
  static Found want, got;
  uint32_t lo = 8 << 10, hi = sizeof small, size, least;
  int bad = 0;
  check(roomy, sizeof roomy, word, many, &want);
  n++;
  if (want.reads > 1 || want.starts != 1) {
    printf("FAIL %d: %s, a roomy check: %d %s (reads %u, again %u, from its start %d)\n", n, what, want.r, want.error, want.reads, want.again, want.starts);
    fails++;
    return;
  }
  while (lo < hi) { /* (the smallest room it fits in, to 256 bytes) */
    size = (lo + hi) / 2 & ~255u;
    check(small, size, word, many, &got);
    if (got.r == want.r && !strcmp(got.error, want.error) && !strcmp(got.said, want.said)) hi = size;
    else lo = size + 256;
  }
  least = lo;
  n++;
  check(small, least, word, many, &got);
  if (least >= sizeof small || !got.again) {
    printf("FAIL %d: %s: its tables should grow in the smallest room it fits (%u bytes): %u again\n", n, what, least, got.again);
    fails++;
  }
  for (size = least; size < least + (24 << 10) && size <= sizeof small; size += 256) {
    check(small, size, word, many, &got);
    if (got.r != want.r || strcmp(got.error, want.error) || strcmp(got.offers, want.offers) || strcmp(got.said, want.said) ||
        (!want.r && !sameUse(&got.used, &want.used)) || got.reads > 1 || got.starts != 1) {
      if (!bad++) {
        printf("FAIL %d: %s in %u bytes (the least %u): %d %s, read %u times (again %u), from its start %d\n", n, what, size, least, got.r,
               got.error, got.reads, got.again, got.starts);
        if (strcmp(got.offers, want.offers)) printf("  offered %.200s\n  want    %.200s\n", got.offers, want.offers);
        if (strcmp(got.said, want.said)) printf("  said %.200s\n  want %.200s\n", got.said, want.said);
        if (!want.r && !sameUse(&got.used, &want.used))
          printf("  used %u %u %u %u %u %u %u %u %u %u %u\n  want %u %u %u %u %u %u %u %u %u %u %u\n", got.used.symbols, got.used.nameBytes,
                 got.used.types, got.used.fields, got.used.procs, got.used.params, got.used.consts, got.used.slots, got.used.blocks,
                 got.used.exprDepth, got.used.modules, want.used.symbols, want.used.nameBytes, want.used.types, want.used.fields,
                 want.used.procs, want.used.params, want.used.consts, want.used.slots, want.used.blocks, want.used.exprDepth,
                 want.used.modules);
      }
    }
  }
  if (bad) fails++;
  n++;
  check(small, least - 256, word, many, &got);
  if (!got.r || !strstr(many ? got.said : got.error, "out of compiler memory") || got.reads > 1 || got.starts != 1) {
    printf("FAIL %d: %s, a room just too small (%u bytes): %d %s, read %u times, from its start %d\n", n, what, least - 256, got.r,
           got.error, got.reads, got.starts);
    fails++;
  }
}

#define ADD(...) (srcLen += (uint32_t)snprintf(src + srcLen, sizeof src - srcLen, __VA_ARGS__))

int main(void) {
  int i, j;

  srcLen = 0; /* symbols: many constants' names */
  ADD("# symbols\n");
  for (i = 0; i < 1500; i++) ADD("k%d :: %d\n", i, i % 7);
  ADD("last :: k1499 + 1\n");
  rooms("many names", "k149", 0);

  srcLen = 0; /* names: long ones */
  ADD("# names\n");
  for (i = 0; i < 300; i++) ADD("aNameLongEnoughToTakeMostOfTheNameTableQuicklyNumber%d :: %d\n", i, i);
  rooms("long names", "aNameLongEnoughToTakeMostOfTheNameTableQuicklyNumber29", 0);

  srcLen = 0; /* types and their fields */
  ADD("# types\n");
  for (i = 0; i < 400; i++) ADD("T%d :: struct\n  x, y: Int\n  next: [%d]Int\nend\n", i, i + 1);
  ADD("t: T399\n");
  rooms("many types", "T39", 0);

  srcLen = 0; /* fields: wide structs */
  ADD("# fields\n");
  for (i = 0; i < 24; i++) {
    ADD("Wide%d :: struct\n", i);
    for (j = 0; j < 50; j++) ADD("  f%d: Int\n", j);
    ADD("end\n");
  }
  ADD("w: Wide23\nx := w.f49\n");
  rooms("wide structs", "x := w.f4", 0);

  srcLen = 0; /* procs */
  ADD("# procs\n");
  for (i = 0; i < 700; i++) ADD("p%d :: proc() -> Int\n  return %d\nend\n", i, i);
  ADD("log(p699())\n");
  rooms("many procs", "p69", 0);

  srcLen = 0; /* params */
  ADD("# params\n");
  for (i = 0; i < 160; i++) ADD("q%d :: proc(a, b, c, d, e, f, g, h, i, j: Int) -> Int\n  return a + j\nend\n", i);
  ADD("log(q159(1, 2, 3, 4, 5, 6, 7, 8, 9, 10))\n");
  rooms("many params", "q15", 0);

  srcLen = 0; /* slots: a proc's many locals, and globals */
  ADD("# slots\n");
  for (i = 0; i < 40; i++) {
    ADD("s%d :: proc(a: Int) -> Int\n", i);
    for (j = 0; j < 60; j++) ADD("  v%d := a + %d\n", j, j);
    ADD("  return v59\nend\n");
  }
  for (i = 0; i < 400; i++) ADD("g%d := %d\n", i, i % 5);
  rooms("many locals", "s3", 0);

  srcLen = 0; /* nesting: blocks deep in a proc */
  ADD("# blocks\ndeep :: proc(a: Int) -> Int\n  t := 0\n");
  for (i = 0; i < 90; i++) ADD("%*sif a > %d\n", 2 + 2 * i, "", i);
  ADD("%*st = 1\n", 2 + 2 * 90, "");
  for (i = 89; i >= 0; i--) ADD("%*send\n", 2 + 2 * i, "");
  ADD("  return t\nend\nafter := deep(3)\n");
  rooms("nesting", "aft", 0);

  srcLen = 0; /* expressions: deep ones */
  ADD("# expressions\n");
  ADD("e := ");
  for (i = 0; i < 300; i++) ADD("(1 + ");
  ADD("1");
  for (i = 0; i < 300; i++) ADD(")");
  ADD("\nafterwards := e\n");
  rooms("a deep expression", "afterw", 0);

  srcLen = 0; /* modules */
  ADD("# modules\n");
  for (i = 0; i < 60; i++) ADD("import m%d\n", i);
  ADD("sum := m59.value59 + m0.value0\nlast: m59.Twice59\n");
  rooms("many modules", "m5", 0);

  srcLen = 0; /* the room code and strings share: a statement's many strings */
  ADD("# strings\nwords :: proc(a: Int)\n");
  for (i = 0; i < 200; i++) ADD("  if a == %d do log(\"the string number %d, long enough to fill the room strings share quickly\")\n", i, i);
  ADD("end\nwords(3)\n");
  rooms("a statement's strings", "wor", 0);


  srcLen = 0; /* errors, near the end and several told, in a program of every kind */
  ADD("# errors\nimport m1\nimport m2\n");
  for (i = 0; i < 300; i++) ADD("r%d :: proc(a, b: Int) -> Int\n  t%d := a + b + %d\n  return t%d\nend\n", i, i, i, i);
  ADD("bad1 :: proc() -> Int\n  return \"one\"\nend\n");
  for (i = 0; i < 200; i++) ADD("W%d :: struct\n  u, v: Int\nend\n", i);
  ADD("bad2 := r1(1)\nbad2 = \"two\"\n");
  ADD("bad3 := nothing + 1\n");
  rooms("errors told", "r29", 1);
  rooms("the first error", "r29", 0);

  { /* the constants: all mem holds (the host's share): too many said at once */
    // 15 spare bytes: rio_init aligns mem to 16 and needs 1024 after that, wherever tiny lands.
    static unsigned char tiny[1024 + 15];
    Found f;
    rio_Usage u;
    srcLen = 0;
    ADD("# constants\n");
    for (i = 0; i < 300; i++) ADD("c%d := [3]Int{%d, %d, %d}\n", i, i * 3 + 100000, i * 3 + 100001, i * 3 + 100002);
    memset(&u, 0, sizeof u);
    if (rio_init(&vm, tiny, sizeof tiny, 0, 0)) {
      printf("FAIL %d: too many constants: rio_init refused %u bytes\n", n + 1, (unsigned)sizeof tiny);
      fails++;
    }
    rio_setLoader(&vm, loader, 0);
    rio_trackUsage(&vm, &u);
    starts = 0;
    f.r = rio_check(&vm, 0, 0, readSrc, 0, roomy, sizeof roomy);
    n++;
    if (!f.r || !strstr(rio_error(&vm), "too many constants") || u.reads > 1 || u.again || starts != 1) {
      printf("FAIL %d: too many constants for mem: %d %s (reads %u, again %u, from its start %d)\n", n, f.r, rio_error(&vm), u.reads, u.again, starts);
      fails++;
    }
  }

  if (!fails) printf("all %d check room tests passed\n", n);
  return fails != 0;
}
