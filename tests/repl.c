/* REPL and break tests: a scripted session through the API */
#include <stdio.h>
#include <string.h>
#include "rio.h"

static unsigned char mem[1 << 20], scratch[256 << 10];
static rio_Instr code[8192];
static rio_Vm vm;
static char out[4096];
static size_t outn;
static int fails, n;

static void logfn(void *ud, const char *s, int len) { (void)ud; memcpy(out + outn, s, (size_t)len); outn += (size_t)len; out[outn++] = '\n'; out[outn] = 0; }
static void stop(rio_Vm *v, rio_Val *a) { (void)a; rio_interrupt(v); }

/* files read a part at a time, as a host's storage gives them: part.rio and helper.rio (long enough to
   need more than one 64-byte window) */
static const char partSrc[] = "# a part, included into the REPL's piece: its names the piece's own\n"
                              "fromPart := 40 + 2   # (a line or two, to read across the window)\n";
static const char helperSrc[] = "# a module, imported: its names through it\n"
                                "twice* :: proc(x: Int) -> Int\n  return x * 2   # (and on, past the window)\nend\n";
static int streamRead(void *ud, char *buf, uint32_t at, uint32_t len) {
  const char *s = (const char *)ud; uint32_t total = (uint32_t)strlen(s), k = 0;
  while (at + k < total && k < len) { buf[k] = s[at + k]; k++; }
  return (int)k;
}
static int streamLoader(void *ud, const char *path, int kind, rio_Source *o) {
  (void)ud; (void)kind;
  memset(o, 0, sizeof *o);
  if (!strcmp(path, "part.rio")) o->readData = (void *)partSrc;
  else if (!strcmp(path, "helper.rio") || !strcmp(path, "helper")) o->readData = (void *)helperSrc;
  else return 1;
  o->read = streamRead;
  return 0;
}

/* eval src; expect result r, printed output (NULL = don't check) and error substring (NULL = none) */
static void eval(const char *src, int r, const char *printed, const char *err) {
  int got;
  outn = 0; out[0] = 0;
  got = rio_replEval(&vm, src, (uint32_t)strlen(src));
  n++;
  if (got != r || (printed && strcmp(out, printed)) || (err ? !strstr(rio_error(&vm), err) : got < 0)) {
    printf("FAIL %d: eval \"%s\" -> %d, printed \"%s\", error \"%s\"\n", n, src, got, out, rio_error(&vm));
    fails++;
  }
}

int main(void) {
  rio_Val *a; int f;
  rio_init(&vm, mem, sizeof mem, code, 8192);
  rio_setLog(&vm, logfn, 0);
  rio_addFfi(&vm, "stop", "", stop);
  if (rio_replBegin(&vm, scratch, sizeof scratch, 0)) { printf("FAIL begin: %s\n", rio_error(&vm)); return 1; }

  eval("x := 40\n", 0, "", 0);
  eval("x + 2\n", 0, "42\n", 0);                                   /* bare expressions print */
  eval("# just a comment\n", 0, "", 0);
  eval("Light :: enum\n  off, on\nend\n", 0, "", 0);
  eval("lt: Light = .on\n", 0, "", 0);
  eval("lt\n", 0, "on\n", 0);                                   /* enums print by name */
  eval("Light.on\n", 0, "on\n", 0);                             /* a type's value alone: shown, not a method's declaration begun */
  eval("Light.off == lt\n", 0, "false\n", 0);
  eval("x + 1 # with a comment\n", 0, "41\n", 0);
  eval("x.toFloat() / 8.0 == 5\n", 0, "true\n", 0);
  eval("f :: proc(n: Int) -> Int\n", rio_ReplResult_more, "", 0);             /* unfinished: ask for more */
  eval("f :: proc(n: Int) -> Int\n  return n * x\n", rio_ReplResult_more, "", 0);
  eval("f :: proc(n: Int) -> Int\n  return n * x\nend\n", 0, "", 0);
  eval("f(2)\n", 0, "80\n", 0);
  eval("x := \"again\"\nx\n", 0, "again\n", 0);                             /* a name declared again: fine here, not in a file */
  eval("x := 40\n", 0, "", 0);
  eval("x := 1 +\n", rio_ReplResult_more, "", 0);
  eval("v := (1 + 2\n", rio_ReplResult_more, "", 0);
  eval("log(\"open\n", rio_ReplResult_more, "", 0);
  eval("if x > 0\n", rio_ReplResult_more, "", 0);
  eval("Pt :: struct\n", rio_ReplResult_more, "", 0);                        /* type blocks too */
  eval("Ck :: class  # a class\n", rio_ReplResult_more, "", 0);
  eval("Ck :: class[T]\n", rio_ReplResult_more, "", 0);
  eval("Ck :: class\n  n*: Int\nend\nck := Ck{n = 2}\nck.n\n", 0, "2\n", 0);
  eval("Pt :: struct\n  x: Int\n", rio_ReplResult_more, "", 0);
  eval("Pt :: struct\n  x: Int\nend\n", 0, "", 0);
  eval("Pt{x = 5}.x\n", 0, "5\n", 0);
  eval("switch x\ncase 40 do log(1)\n", rio_ReplResult_more, "", 0);         /* (a one-line case, unfinished, */
  eval("switch x\ncase 40 do log(1)\nelse\n  log(2)\nend\n", 0, "1\n", 0);   /* then finished) */
  eval("w := switch x\ncase 40 do 4\n", rio_ReplResult_more, "", 0);         /* switch as a value */
  eval("w := switch x\ncase 40 do 4\nelse\n  0\nend\nw\n", 0, "4\n", 0);
  eval("Ab :: enum\n  a\n", rio_ReplResult_more, "", 0);
  eval("Un :: union\n  Int\n", rio_ReplResult_more, "", 0);
  eval("z := nope\n", -1, "", "undefined name");                  /* a compile error... */
  eval("z\n", -1, "", "undefined name");                           /* ...declares nothing */
  eval("if x\nend\n", -1, "", "condition must be Bool");           /* wrong, not unfinished */
  eval("V :: struct\n  a, b: Int\nend\n", 0, "", 0);
  eval("V.sum :: proc() -> Int\n  return self.a + self.b\nend\n", 0, "", 0);
  eval("v := V{a = 1, b = 2}\nv.sum()\n", 0, "3\n", 0);
  eval("s := \"hi\"\n", 0, "", 0);
  eval("s\n", 0, "hi\n", 0);                                       /* strings outlive the piece that made them */
  eval("names: [..4]String\nnames.push(s)\nnames.push(\"there\")\n", 0, "true\ntrue\n", 0); /* push returns a Bool, so it prints */
  eval("log(names[0], names[1])\n", 0, "hi there\n", 0);
  eval("xs: [3]Int\nk := 5\nxs[k] = 1\n", -1, "", "3: runtime error: index 5 out of bounds (length 3)");
  eval("k\n", 0, "5\n", 0);                                        /* runtime errors keep what already ran */
  eval("for\n  stop()\nend\n", -1, "", "runtime error: interrupted");
  eval("x\n", 0, "40\n", 0);                                       /* and the session carries on */

  /* the host can see and call what the session defined */
  n++;
  if ((f = rio_findProc(&vm, "f")) < 0) { printf("FAIL: rio_findProc\n"); fails++; }
  else {
    a = rio_procArgs(&vm, f); a[0].i = 5;
    if (rio_call(&vm, f) || rio_procResult(&vm, f)->i != 200) { printf("FAIL: rio_call -> %d\n", rio_procResult(&vm, f)->i); fails++; }
  }
  n++;
  if (!rio_findGlobal(&vm, "x") || *(int *)rio_findGlobal(&vm, "x") != 40) { printf("FAIL: rio_findGlobal\n"); fails++; }

  /* break outside a REPL too */
  {
    const char *src = "i := 0\nfor\n  i += 1\n  if i == 1000\n    stop()\n  end\nend\n";
    n++;
    rio_init(&vm, mem, sizeof mem, code, 8192);
    rio_addFfi(&vm, "stop", "", stop);
    if (rio_compile(&vm, src, (uint32_t)strlen(src)) || !rio_run(&vm) || !strstr(rio_error(&vm), "interrupted")) {
      printf("FAIL: interrupt a compiled program: \"%s\"\n", rio_error(&vm)); fails++;
    }
  }
  { /* a REPL whose loader's files are read a part at a time (a host's storage): the window for them is
       set aside as it begins, when the host asks for one (rio_setSourceWindow), since the line table
       grows down from where it goes; an include and a module, read through a 64-byte window */
    n++;
    rio_init(&vm, mem, sizeof mem, code, 8192);
    rio_setLog(&vm, logfn, 0);
    rio_setLoader(&vm, streamLoader, 0);
    rio_setSourceWindow(&vm, 64);
    if (rio_replBegin(&vm, scratch, sizeof scratch, 0)) { printf("FAIL: begin, with a window: %s\n", rio_error(&vm)); fails++; }
    else {
      eval("include \"part.rio\"\nimport helper\n", 0, "", 0);
      eval("fromPart + helper.twice(fromPart)\n", 0, "126\n", 0);
    }
  }
  if (!fails) printf("all %d repl tests passed\n", n);
  return fails != 0;
}
