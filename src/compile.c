/* compile.c - compiling a whole program: sizing and carving the compiler's tables, the built-in names,
   and finishing: sharing proc frames, packing the line table, and laying out the final memory. */
#include "compiler.h"
#ifndef rio_NO_COMPILER

int rio_define(rio_Vm *vm, const char *name, const char *value) {
  if (vm->defineCount >= rio_MAX_DEFINES || !name) return -1;
  vm->defines[vm->defineCount].name = name;
  vm->defines[vm->defineCount++].value = value;
  return 0;
}

/* ------------------------------------------------------------------ limits */

static uint32_t rio_clamp(uint32_t v, uint32_t lo, uint32_t hi) { return v < lo ? lo : v > hi ? hi : v; }

rio_Limits rio_limitsFor(uint32_t bytes) {
  rio_Limits l;
  uint32_t fixed, perSymbol, budget = bytes / 5 * 3;
  l.exprDepth = rio_clamp(bytes / 1024, 32, 256);
  l.blocks = rio_clamp(bytes / 2048, 16, 64);
  l.slots = rio_clamp(bytes / 8, 2048, 65536);
  fixed = (uint32_t)sizeof(rio_Compiler) + l.exprDepth * (uint32_t)(sizeof(rio_Expr) + sizeof(rio_PendingOp)) +
          l.blocks * (uint32_t)sizeof(rio_Block) + l.slots / 8 + 64;
  /* per symbol: its entry, ~12 bytes of name, a share of fields, types, procs and params, and two
     constant words (programs use about two constants per symbol) */
  perSymbol = (uint32_t)(sizeof(rio_Symbol) + 12 + sizeof(rio_Field) / 2 + sizeof(rio_Type) / 4 + sizeof(rio_ProcDef) / 4 +
                         sizeof(rio_Param) + 8);
  l.symbols = rio_clamp(budget > fixed ? (budget - fixed) / perSymbol : 0, 64, 65535);
  l.consts = rio_clamp(l.symbols * 2, 128, 16384);
  if (l.slots < l.consts + 1024) l.slots = rio_clamp(l.consts + 1024, 2048, 65536);
  l.nameBytes = rio_clamp(l.symbols * 12, 512, 65535);
  l.fields = rio_clamp(l.symbols / 2, 16, 65535);
  l.types = rio_clamp(l.symbols / 4, 16, 65535); /* (a host module of enums and structs, as Rinc's pc, takes a good share in a small session) */
  l.procs = rio_clamp(l.symbols / 3, 8, 65535); /* (a third, from a quarter's share: the rest from the string pool) */
  l.params = rio_clamp(l.symbols, 16, 65535); /* (host procs take many: Rinc's pc has more params than symbols) */
  l.modules = rio_clamp(l.symbols / 32, 8, 1024);
  l.code = rio_clamp(bytes / 32, 256, 65535); /* a quarter of the bytes, when the code lives in mem */
  return l;
}

/* n items of size bytes from *at, aligned; returns where they start */
static uint32_t rio_carve(uint32_t *at, uint32_t n, uint32_t size, uint32_t align) {
  uint32_t start = (*at + align - 1) & ~(align - 1);
  *at = start + n * size;
  return start;
}

/* Lays the tables out after the rio_Compiler header (c NULL: just measures). Returns the end offset,
   where the string pool starts. finishing: the program will be finished (rio_finish), which needs the
   slot map, 2 bytes a slot; a REPL and a check never finish, so theirs goes to the string pool. */
static uint32_t rio_layout(rio_Compiler *c, const rio_Limits *l, int finishing) {
  uint32_t at = (uint32_t)sizeof(rio_Compiler);
  uint8_t *base = (uint8_t *)c;
  uint32_t syms = rio_carve(&at, l->symbols, sizeof(rio_Symbol), 4);
  uint32_t types = rio_carve(&at, l->types, sizeof(rio_Type), 4);
  uint32_t fields = rio_carve(&at, l->fields, sizeof(rio_Field), 2);
  uint32_t procDefs = rio_carve(&at, l->procs, sizeof(rio_ProcDef), 4);
  uint32_t params = rio_carve(&at, l->params, sizeof(rio_Param), 4);
  uint32_t blocks = rio_carve(&at, l->blocks, sizeof(rio_Block), 2);
  uint32_t values = rio_carve(&at, l->exprDepth, sizeof(rio_Expr), 4);
  uint32_t ops = rio_carve(&at, l->exprDepth, sizeof(rio_PendingOp), 8);
  uint32_t modules = rio_carve(&at, l->modules, sizeof(rio_Module), 2);
  uint32_t names = rio_carve(&at, l->nameBytes, 1, 1);
  /* the bit sets, from exposed to paramViews, are zeroed together */
  uint32_t exposed = rio_carve(&at, (l->slots + 7) / 8, 1, 1);
  uint32_t constIsString = rio_carve(&at, (l->consts + 7) / 8, 1, 1);
  uint32_t constIsAddr = rio_carve(&at, (l->consts + 7) / 8, 1, 1);
  uint32_t localViews = rio_carve(&at, (l->slots + 7) / 8, 1, 1);
  uint32_t paramViews = rio_carve(&at, (l->slots + 7) / 8, 1, 1);
  uint32_t staticParams = rio_carve(&at, (l->params + 7) / 8, 1, 1);
  uint32_t staticFields = rio_carve(&at, (l->fields + 7) / 8, 1, 1);
  uint32_t staticResults = rio_carve(&at, (l->procs + 7) / 8, 1, 1);
  uint32_t staticSelves = rio_carve(&at, (l->procs + 7) / 8, 1, 1);
  uint32_t slotMap = rio_carve(&at, finishing ? l->slots : 0, 2, 2);
  uint32_t code = rio_carve(&at, l->code, sizeof(rio_Instr), 8);
  if (c) {
    c->syms = (rio_Symbol *)(void *)(base + syms);
    c->types = (rio_Type *)(void *)(base + types);
    c->fields = (rio_Field *)(void *)(base + fields);
    c->procDefs = (rio_ProcDef *)(void *)(base + procDefs);
    c->params = (rio_Param *)(void *)(base + params);
    c->blocks = (rio_Block *)(void *)(base + blocks);
    c->values = (rio_Expr *)(void *)(base + values);
    c->ops = (rio_PendingOp *)(void *)(base + ops);
    c->names = (char *)base + names;
    c->exposed = base + exposed;
    c->constIsString = base + constIsString;
    c->constIsAddr = base + constIsAddr;
    c->localViews = base + localViews;
    c->paramViews = base + paramViews;
    c->staticParams = base + staticParams;
    c->staticFields = base + staticFields;
    c->staticResults = base + staticResults;
    c->staticSelves = base + staticSelves;
    c->slotMap = (uint16_t *)(void *)(base + slotMap);
    c->modules = (rio_Module *)(void *)(base + modules);
    c->scratchCode = (rio_Instr *)(void *)(base + code);
    memset(c->exposed, 0, staticSelves + (l->procs + 7) / 8 - exposed); /* (the bit sets, exposed to staticSelves) */
  }
  return (at + 15) & ~15u;
}

uint32_t rio_limitsSize(const rio_Limits *l) { return rio_layout(0, l, 1) + 16; }

/* ------------------------------------------------------------------ starting */

/* Sets up the compiler's state in scratch, or overlaid on mem when scratch is NULL. repl: for a REPL
   session (the code goes elsewhere). */
/* below: with the compiler in mem, where its room ends (0: the end of mem), as when the source is up there */
int rio_startCompiler(rio_Vm *vm, void *scratch, uint32_t size, const rio_Limits *lim, int repl, uint32_t below) {
  int inMem = !scratch, codeInScratch = !vm->hostCode && !repl;
  uintptr_t pad;
  rio_Compiler *c;
  rio_Limits l;
  uint32_t used;
  vm->ready = 0;
  vm->compiler = 0;
  vm->inRepl = 0;
  vm->errorKind = rio_ErrorKind_none;
  vm->errorText[0] = 0;
  vm->linesSize = 0;
  vm->procs = 0;
  vm->jitFns = 0;
  vm->jitUsed = vm->jitCount = 0;
  vm->freeAt = 0;
  if (!below || below > vm->memSize) below = vm->memSize;
  if (lim) l = *lim;
  else if (vm->checking) { /* (a check: the code and strings of a statement at a time; the tables, as big as
                               leaves room for them, the source's window and its copies) */
    uint32_t k, room = (vm->sourceWindow ? vm->sourceWindow : 2048) * 2 + 4096;
    if (vm->retryLimits) { /* (again, a table having filled: rio_compileText's sizes, if they leave that room) */
      l = *vm->retryLimits;
      l.code = rio_clamp(size / 128, 256, 65535);
      if (rio_layout(0, &l, 0) + 16 + room + 64 > size) {
        rio_setError(vm, rio_ErrorKind_compile, 0, 0, 0, "scratch too small for these limits");
        return -1;
      }
    } else {
      l = rio_limitsFor(size / 4); /* (the smallest: if none fits, the error says so) */
      for (k = size + size / 2; k > size / 4; k -= size / 32) {
        l = rio_limitsFor(k);
        l.code = rio_clamp(size / 128, 256, 65535);
        l.slots = rio_clamp(size / 16, 2048, 65536); /* (a check has no slot map: that's for finishing; nor shared
                                                         frames, so each proc's locals add up) */
        /* (an editor's check takes in its host's modules, as Rinc's pc: more types, fields and params a
           symbol than a program of its own, and shorter names) */
        l.types = l.symbols / 3;
        l.procs = l.symbols / 2; /* (a studio app's own procs: nearly half its names) */
        l.fields = l.symbols * 3 / 4;
        l.params = l.symbols * 3 / 2;
        l.nameBytes = rio_clamp(l.symbols * 10, 512, 65535);
        if (l.slots < l.consts + 1024) l.slots = l.consts + 1024;
        if (rio_layout(0, &l, 0) + 16 + room + 64 <= size) break;
      }
    }
  } else { /* the tables scale to half the room; the code (when it's compiled into scratch) starts with an
              eighth, and takes more from the string pool's free room as it needs it (rio_moreCode) */
    uint32_t n = inMem ? below : size;
    l = vm->retryLimits ? *vm->retryLimits : rio_limitsFor(codeInScratch ? n / 2 : n); /* (again: as the last try's use said) */
    l.code = rio_limitsFor(n).code / 2;
  }
  if (!codeInScratch) l.code = 0;
  if (vm->checking && l.consts * 4 + 256 > vm->memSize) l.consts = vm->memSize > 512 ? (vm->memSize - 256) / 4 : 16; /* (a check: its constants are all mem holds) */
  if (l.code > 65535) l.code = 65535;
  if (l.consts < 16) l.consts = 16;
  if (l.slots > 65536) l.slots = 65536;
  if (inMem) { /* overlay: everything above the constants is free until the program runs */
    if (l.consts * 4 + 1024 > below) {
      rio_setError(vm, rio_ErrorKind_compile, 0, 0, 0, "not enough memory for the compiler");
      return -1;
    }
    scratch = vm->mem + l.consts * 4;
    size = below - l.consts * 4;
  }
  pad = (16 - ((uintptr_t)scratch & 15)) & 15;
  used = rio_layout(0, &l, !repl && !vm->checking) + 16;
  if (l.slots < l.consts + 64 || l.consts * 4 + 256 > vm->memSize || size < pad + used + 64) {
    rio_setError(vm, rio_ErrorKind_compile, 0, 0, 0, inMem ? "not enough memory for the compiler" : "scratch too small for these limits");
    return -1;
  }
  c = vm->compiler = (rio_Compiler *)(void *)((uint8_t *)scratch + pad);
  memset(c, 0, sizeof *c);
  c->limits = l;
  c->room = size - (uint32_t)pad;
  c->source = inMem ? vm->memSize - below : 0;
  used = rio_layout(c, &l, !repl && !vm->checking);
  c->pool = (uint8_t *)c + used;
  c->poolCap = c->lineTableTop = (size - (uint32_t)pad - used) & ~3u;
  vm->constCap = l.consts;
  vm->top = vm->checking ? 0x10000000u : vm->memSize; /* (a check's program has no memory: just addresses, 256 MB of them) */
  vm->constCount = 1; /* word 0 stays 0 */
  vm->codeLen = vm->framedAt = 0; /* (none of it in the run form yet: rio_codeFrames) */
  vm->framedProcs = 0;
  vm->procCount = 0;
  ((rio_Val *)vm->mem)[0].u = 0;
  if (codeInScratch) {
    vm->code = c->scratchCode;
    vm->codeCap = l.code;
  } else if (vm->hostCode) {
    vm->code = vm->hostCode;
    vm->codeCap = vm->hostCodeCap;
  }
  return 0;
}

/* Format, b.format's settings, as if declared (docs/spec/builtins.md#format):
     Format :: struct
       width, digits, places, base, textWidth: Int
     end */
/* a built-in struct of Int fields (Format, Range: rio_TypeId_format, rio_TypeId_range, made in that order) */
static void rio_builtinStruct(rio_Vm *vm, const char *name, const char *const *names, int n) {
  rio_Compiler *c = vm->compiler;
  int t = rio_newType(vm, rio_TypeKind_struct, 0, 0, (uint32_t)(4 * n)), i;
  rio_Type *st = rio_type(vm, t);
  st->firstField = (uint16_t)c->fieldCount;
  for (i = 0; i < n; i++) {
    int f = rio_newField(vm);
    rio_Field *fd;
    if (f < 0) return;
    fd = rio_field(vm, f);
    fd->name = (uint16_t)rio_addName(vm, names[i], (int)strlen(names[i]));
    fd->nameLen = (uint16_t)strlen(names[i]);
    fd->type = rio_TypeId_int;
    fd->offset = (uint16_t)(4 * i);
    st->fieldCount++;
  }
  rio_addSymbol(vm, name, (int)strlen(name), rio_SymKind_type, t, 0);
}
static void rio_formatType(rio_Vm *vm) {
  static const char *const format[] = {"width", "digits", "places", "base", "textWidth"}, *const range[] = {"first", "last"},
                           *const random[] = {"s0", "s1", "s2", "s3"};
  rio_builtinStruct(vm, "Format", format, 5);
  rio_builtinStruct(vm, "Range", range, 2);
  rio_builtinStruct(vm, "Random", random, 4); /* (xoshiro128**'s state: random.h) */
}

/* the built-in types and names, the host's ffi functions, and the -D defines. sources: auto-imports may
   come from the loader's sources (rio_openAutoImports), else they're made from the host procs */
void rio_setupCompiler(rio_Vm *vm, int sources) {
  static const uint8_t kinds[] = {rio_TypeKind_void, rio_TypeKind_int, rio_TypeKind_float, rio_TypeKind_byte,
                                  rio_TypeKind_slice, rio_TypeKind_slice, rio_TypeKind_bool};
  static const uint8_t sizes[] = {0, 4, 4, 1, 8, 8, 4};
  static const char *const typeNames[] = {"Int", "Float", "String", "Blob", "Bool"};
  static const uint8_t typeIds[] = {rio_TypeId_int, rio_TypeId_float, rio_TypeId_string, rio_TypeId_blob, rio_TypeId_bool};
  rio_Compiler *c = vm->compiler;
  int i;
  c->liveSlots = c->freeSlot = c->slotHigh = vm->constCap;
  c->curProc = -1;
  c->lastLabel = rio_NONE;
  c->targetType = -1;
  c->switchCount = 0;
  c->valueBlockCount = 0;
  c->curModule = 0;
  c->moduleCount = 2;
  memset(c->modules, 0, 2 * sizeof(rio_Module));
  for (i = 0; i < rio_TypeId_builtinCount; i++) {
    c->types[i].kind = kinds[i];
    c->types[i].size = sizes[i];
    c->types[i].elem = rio_TypeId_byte; /* (String and Blob: of bytes) */
    c->types[i].hasRefs = i == rio_TypeId_string || i == rio_TypeId_blob;
  }
  c->typeCount = rio_TypeId_builtinCount;
  for (i = 0; i < 5; i++) rio_addSymbol(vm, typeNames[i], (int)strlen(typeNames[i]), rio_SymKind_type, typeIds[i], 0);
  rio_formatType(vm);
  rio_addSymbol(vm, "true", 4, rio_SymKind_const, rio_TypeId_bool, 1);
  rio_addSymbol(vm, "false", 5, rio_SymKind_const, rio_TypeId_bool, 0);
  for (i = 0; i < rio_Builtin_count; i++)
    if (i < rio_Builtin_push || i == rio_Builtin_cap || (i >= rio_Builtin_hexBlob && i <= rio_Builtin_bitOffsetOf)) /* the rest are methods */
      rio_addSymbol(vm, rio_builtinNames[i], (int)strlen(rio_builtinNames[i]), rio_SymKind_builtin, 0, i);
  c->coreSymCount = c->symCount; /* (the builtins, so far: module core, reached as core.name too) */
  rio_addSymbol(vm, "core", 4, rio_SymKind_module, 0, 0);
  for (i = 0; i < vm->ffiCount; i++) { /* the ffi functions' sigs: param types, then > and the result's */
    rio_Ffi *f = &vm->ffi[i];
    rio_FfiDef *def = &c->ffi[i];
    const char *g;
    def->firstParam = (uint16_t)c->paramCount;
    def->paramCount = def->optional = def->resultLayout = 0;
    def->resultType = rio_TypeId_void;
    f->argWords = f->resultWords = f->declared = f->pad = 0;
    for (g = f->sig; *g; g++) {
      int isResult = *g == '>', ch = isResult ? g[1] : *g, ref = *g == '&';
      if (isResult && (g[1] == '{' || g[1] == 'U')) { /* a struct or union result: written where the call says, first */
        def->resultLayout = (uint16_t)(g + 1 - f->sig + 1);
        def->resultType = rio_TypeId_void; /* (until it's declared) */
        f->argWords = (uint8_t)(f->argWords + 2);
        f->resultWords = 0;
        break;
      }
      if (ref) { /* &i, &f, &{...}, &(ii): a place, by its address and size (rio_putStruct writes it) */
        int t, n = 1;
        if (g[1] == '{') g++; /* (as a struct, below) */
        else {
          if (g[1] == '(') { /* (&(ii): a [2]Int, its letters, all i or all f) */
            for (n = 0; g[2 + n] == g[2]; n++) {}
            if (g[2 + n] != ')' || n < 1 || n > 8) rio_FAIL(, "bad ffi signature: &( takes 1 to 8 of i or of f, then )");
            g++;
          }
          t = g[1] == 'i' ? rio_TypeId_int : g[1] == 'f' ? rio_TypeId_float : -1;
          if (t < 0) rio_FAIL(, "bad ffi signature: & takes i, f, {...} or (ii)");
          if (*g == '(') { t = rio_arrayOf(vm, t, (uint32_t)n); g += n; } /* (to the ')': the g++ below passes it) */
          if (c->paramCount >= (int)c->limits.params) rio_FAIL_FULL(, rio_Table_params, "too many params: the host procs' don't fit the compiler's tables (give it more room)");
          c->params[c->paramCount].refType = (uint16_t)t;
          c->params[c->paramCount].addr = 0;
          c->params[c->paramCount++].type = rio_TypeId_int; /* (the address word) */
          def->paramCount++;
          f->argWords = (uint8_t)(f->argWords + 2);
          g++;
          continue;
        }
      }
      if (*g == '{' || (*g == 'E' && !isResult)) { /* a struct, by address, or an enum, a word: its layout, checked against the
                                                     declaration's (rio_declareHostProc) */
        int depth = 0, isEnum = *g == 'E';
        const char *at = g;
        if (c->paramCount >= (int)c->limits.params) rio_FAIL_FULL(, rio_Table_params, "too many params: the host procs' don't fit the compiler's tables (give it more room)");
        if (isEnum && ref) rio_FAIL(, "bad ffi signature: & takes i, f or {...}");
        c->params[c->paramCount].refType = ref ? rio_REF_LAYOUT : 0;
        c->params[c->paramCount].addr = (uint32_t)(at - f->sig);
        c->params[c->paramCount++].type = rio_TypeId_void; /* (until it's declared) */
        def->paramCount++;
        f->argWords = (uint8_t)(f->argWords + (isEnum ? 1 : 2));
        while (*g && *g != '{') g++; /* (Enum{: to its brace) */
        for (; *g; g++) {
          depth += *g == '{';
          depth -= *g == '}';
          if (!depth) break;
        }
        if (!*g) rio_FAIL(, "bad ffi signature");
        continue;
      }
      int t = ch == 'i' ? rio_TypeId_int : ch == 'f' ? rio_TypeId_float : ch == 's' ? rio_TypeId_string : ch == 'b' ? rio_TypeId_blob : -1;
      if (ch == 'B' && !isResult) t = rio_builderViewOf(vm, rio_TypeId_byte); /* (a Blob[..], 3 words: where its length is, where its bytes start, its capacity) */
      if (ch == '[' && !isResult) { /* [x]: a slice of x (i, f, s or b), 2 words: where its elements start, how many;
                                       [ii] (2 to 8 of i or f): of [2]Int, points */
        int e = g[1] == 'i' ? rio_TypeId_int : g[1] == 'f' ? rio_TypeId_float : g[1] == 's' ? rio_TypeId_string : g[1] == 'b' ? rio_TypeId_blob : -1, n = 1;
        while (e >= 0 && (g[1] == 'i' || g[1] == 'f') && g[1 + n] == g[1] && n < 9) n++;
        if (e < 0 || g[1 + n] != ']' || n > 8) rio_FAIL(, "bad ffi signature: [ takes i, f, s or b (or 2 to 8 of i or f), then ]");
        t = rio_sliceOf(vm, n > 1 ? rio_arrayOf(vm, e, (uint32_t)n) : e);
        g += 1 + n;
      }
      if (t < 0) rio_FAIL(, "bad ffi signature");
      if (isResult) {
        int n = 1;
        while ((t == rio_TypeId_int || t == rio_TypeId_float) && g[1 + n] == g[1]) n++; /* (>ii: a point or size, [2]Int) */
        if (n > 1 && (g[1 + n] || n > 8)) rio_FAIL(, "bad ffi signature");
        def->resultType = (uint16_t)(n > 1 ? rio_arrayOf(vm, t, (uint32_t)n) : t);
        f->resultWords = (uint8_t)rio_typeWords(vm, def->resultType);
        break;
      }
      if (c->paramCount >= (int)c->limits.params) rio_FAIL_FULL(, rio_Table_params, "too many params: the host procs' don't fit the compiler's tables (give it more room)");
      c->params[c->paramCount].refType = 0;
      c->params[c->paramCount++].type = (uint16_t)t;
      def->paramCount++;
      f->argWords = (uint8_t)(f->argWords + rio_typeWords(vm, t));
    }
    if (!strchr(f->name, '.')) rio_addSymbol(vm, f->name, (int)strlen(f->name), rio_SymKind_ffi, 0, i); /* (pc.cls: in module pc) */
  }
  c->autoSourceCount = 0;
  if (sources) vm->sourcesUsed = 0; /* (the registered sources this program takes: for its image) */
  for (i = 0; i < vm->autoImportCount; i++) { /* host modules visible everywhere, as if imported */
    const char *name = vm->autoImports[i];
    int n = (int)strlen(name), m;
    rio_Source s;
    memset(&s, 0, sizeof s);
    if (sources && !rio_load(vm, name, rio_LoadKind_package, &s)) { /* (compiled first, from its source) */
      c->autoSources[c->autoSourceCount++] = i;
      continue;
    }
    m = rio_hostModule(vm, name, n);
    if (rio_failed(vm)) return;
    if (m < 0) {
      char text[rio_ERROR_BUF_SIZE];
      int len = rio_appendText(text, 0, "auto-import ");
      len = rio_appendText(text, len, name);
      len = rio_appendText(text, len, ": the host registered no procs under that name");
      text[len] = 0;
      rio_failAt(vm, 0, 0, 0, text);
      c->failMessage = 0;
      return;
    }
    rio_addSymbol(vm, name, n, rio_SymKind_module, 0, m);
  }
  c->firstDefine = c->symCount;
  for (i = 0; i < vm->defineCount; i++) {
    const char *name = vm->defines[i].name;
    int j, n = (int)strlen(name);
    rio_Expr e;
    for (j = 0; j < n; j++)
      if (!(rio_isAlpha(name[j]) || (j && rio_isDigit(name[j])))) break;
    if (!n || j < n) {
      char text[rio_ERROR_BUF_SIZE];
      int len = rio_appendText(text, 0, "-D: bad name ");
      len = rio_appendText(text, len, name);
      text[len] = 0;
      rio_failAt(vm, 0, 0, 0, text);
      c->failMessage = 0;
      return;
    }
    e = rio_defineValue(vm, i, -1);
    rio_addSymbol(vm, name, n, rio_SymKind_const, e.type, e.value);
  }
  c->curModule = c->curFile = 1; /* the main source */
  c->modules[1].state = rio_ModuleState_compiling;
  c->modules[1].declsOnly = (uint8_t)(vm->checking && vm->mainDeclsOnly);
}

/* the error just made, to rio_setErrorFn's fn (unless it's an undefined name whose declaration failed),
   and kept if it's the first */
static void rio_keepError(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  rio_Error e = rio_errorInfo(vm);
  int i;
  for (i = 0; i < c->failedNameCount; i++) { /* (undefined name near 'name') */
    size_t n = strlen(c->failedNames[i]);
    if (!strncmp(e.msg, "undefined name near '", 21) && !strncmp(e.msg + 21, c->failedNames[i], n) && !strcmp(e.msg + 21 + n, "'")) return;
  }
  if (!c->errorsKept++) {
    memcpy(c->firstError, vm->errorText, sizeof c->firstError);
    c->firstErrorAt[0] = vm->errorKind; c->firstErrorAt[1] = vm->errorLine; c->firstErrorAt[2] = vm->errorCol;
    c->firstErrorAt[3] = vm->errorLen; c->firstErrorAt[4] = vm->errorMsgAt;
  }
  vm->errorFn(vm->errorData, e);
}

/* after an error in a top-level statement that started on line: back at the top level, from the next
   line that starts at column 1 with something other than end, else or case (a failed proc's end is its
   own). 0 if it can't go on */
static int rio_recover(rio_Vm *vm, int line, const char *name, int nameLen) {
  rio_Compiler *c = vm->compiler;
  int tries = 0;
  if (c->full && vm->retryAllowed && !c->errorsKept) { /* (a table full, first: compiled again with room for it) */
    vm->retryQuiet = 1;
    return 0;
  }
  rio_keepError(vm);
  if (name && c->failedNameCount < 8 && nameLen < 32) {
    memcpy(c->failedNames[c->failedNameCount], name, (size_t)nameLen);
    c->failedNames[c->failedNameCount++][nameLen] = 0;
  }
  c->tok = c->failTok;
  c->peek = c->failPeek;
  for (;;) {
    c->failed = 0;
    vm->errorKind = rio_ErrorKind_none;
    c->failMessage = 0;
    if (c->tok.kind == rio_Tok_eof) break;
    if (c->tok.newline && c->tok.col == 1 && c->tok.line > line && c->tok.kind != rio_Tok_end && c->tok.kind != rio_Tok_else &&
        c->tok.kind != rio_Tok_case)
      break;
    rio_next(vm);
    if (rio_failed(vm)) { /* (a token that doesn't lex: past it, if it can be) */
      if (++tries > 64) return 0;
      c->tok = c->failTok;
      c->peek = c->failPeek;
      if (c->tok.line <= line) line = c->tok.line; /* (the next line still starts over) */
      rio_lex(vm, &c->peek);
      rio_next(vm);
      if (rio_failed(vm)) return 0;
    }
  }
  c->blockCount = c->valueCount = c->opCount = c->switchCount = c->valueBlockCount = c->unreachable = 0;
  c->afterOneLine = 0;
  c->curProc = -1;
  c->targetType = -1;
  c->lineOverride = 0;
  c->exporting = 0;
  c->literalCount = 0;
  c->keepUsed = 0;
  return 1;
}

/* statements until the source ends, going back to each file that imported or included one */
void rio_compileAll(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  uint32_t live = c->liveSlots, symCount = c->symCount; /* (as the top-level statement now going began: rio_recover's) */
  int line = 0, nameLen = 0;
  char name[32];
  while (!rio_failed(vm)) {
    if (c->tok.kind != rio_Tok_eof) {
      if (!c->blockCount && c->curProc < 0) { /* (a top-level statement: what it'd go back to, its name if it declares one) */
        live = c->liveSlots;
        symCount = c->symCount;
        line = c->tok.line;
        nameLen = c->tok.kind == rio_Tok_id && c->peek.kind == rio_Tok_colonColon && c->tok.len < 32 ? c->tok.len : 0;
        if (nameLen) memcpy(name, c->tok.text, (size_t)nameLen);
      }
      c->keepUsed = 0; /* (names kept through the statement before: done with) */
      if (vm->checking && !c->blockCount && c->curProc < 0) { /* (a check: the code so far, its lines and strings, aren't needed) */
        vm->codeLen = vm->framedAt = 0;
        vm->framedProcs = 0;
        c->lastLabel = 0;
        c->poolCap = c->lineTableTop;
        c->poolUsed = 0; /* (its strings too: nothing reads them, but by where they were) */
        c->lineCount = c->lastLine = c->lastLinePc = 0;
      }
      if (!c->blockCount && c->curProc < 0) rio_sinkStatement(vm);
      rio_statement(vm);
      if (rio_failed(vm) && vm->errorFn && !c->resumeCount && c->curFile == 1 && !(c->full && vm->retryAllowed) && rio_recover(vm, c->failTok.newline && c->failTok.col == 1 ? c->failTok.line - 1 : c->failTok.line, nameLen ? name : 0, nameLen)) {
        c->liveSlots = c->freeSlot = live; /* (what the top-level statement had going: gone, its names too) */
        c->symCount = symCount;
      }
      continue;
    }
    if (c->blockCount) rio_fail(vm, rio_msgMissingEnd);
    if (rio_failed(vm)) break;
    if (!c->resumeCount) {
      rio_makeThunks(vm); /* (host procs used as proc values: each one's proc, now nothing else is open) */
      break;
    }
    if (vm->checking && c->modules[c->curFile].endsCheck) break; /* (the file being edited, cut: the check's end) */
    rio_endFile(vm);
  }
  if (rio_failed(vm) && c->full && vm->retryAllowed && !c->errorsKept) vm->retryQuiet = 1; /* (compiled again: not reported) */
  else if (rio_failed(vm) && vm->errorFn) { /* (the last error, then the first, as rio_error's) */
    rio_keepError(vm);
    if (c->errorsKept) {
      memcpy(vm->errorText, c->firstError, sizeof c->firstError);
      vm->errorKind = c->firstErrorAt[0]; vm->errorLine = c->firstErrorAt[1]; vm->errorCol = c->firstErrorAt[2];
      vm->errorLen = c->firstErrorAt[3]; vm->errorMsgAt = c->firstErrorAt[4]; vm->errorFile = 0;
    }
  } else if (c->errorsKept) { /* (errors before, none since: it fails, with the first) */
    memcpy(vm->errorText, c->firstError, sizeof c->firstError);
    vm->errorKind = c->firstErrorAt[0]; vm->errorLine = c->firstErrorAt[1]; vm->errorCol = c->firstErrorAt[2];
    vm->errorLen = c->firstErrorAt[3]; vm->errorMsgAt = c->firstErrorAt[4]; vm->errorFile = 0;
    c->failed = 1;
  }
}

/* ------------------------------------------------------------------ finishing */

/* a proc's runtime entry, from what the compiler knows */
void rio_fillRuntimeProc(rio_Vm *vm, rio_Proc *out, int proc) {
  rio_Compiler *c = vm->compiler;
  rio_ProcDef *p = &c->procDefs[proc];
  uint32_t paramWords = 0;
  int j;
  for (j = 0; j < p->paramCount; j++) paramWords += (uint32_t)rio_paramWords(vm, &c->params[p->firstParam + j]);
  out->entry = p->entry;
  out->end = p->end;
  out->native = (uint8_t)p->wantsNative;
  out->frameStart = p->frameStart;
  out->frameEnd = p->frameEnd;
  if (p->resultType && rio_byAddress(rio_type(vm, p->resultType))) paramWords++; /* (where it goes: a parameter, after them) */
  out->paramsEnd = (uint16_t)(p->frameStart + paramWords);
  out->result = (uint16_t)(p->resultAt / 4);
  out->resultWords = (uint8_t)(p->resultType && !rio_byAddress(rio_type(vm, p->resultType)) ? rio_typeWords(vm, p->resultType) : 0);
}


/* (procs packed as they end: plans/packed-procs.md, below) */
static uint32_t rio_packedLen(rio_Compiler *c, int k);
static uint32_t *rio_recordUnits(rio_Compiler *c, int k);
static uint32_t rio_packedAt1(const uint32_t *units, uint32_t at, uint32_t len, rio_Instr *out);
static void rio_relocatePacked(rio_Vm *vm, const uint16_t *map, uint32_t lo, uint32_t hi);

/* where each proc's shared frame goes, and the depth of calls: see rio_shareFrames. Returns the top of
   the shared area (in slots from its start) into *top, and the longest chain of calls. */
static uint32_t rio_placeFrames(rio_Vm *vm, uint32_t *top) {
  rio_Compiler *c = vm->compiler;
  uint32_t i, s, depth = 0, n = (uint32_t)vm->procCount;
  *top = 0;
  /* two passes: procs that never call through a proc value first (every proc used as a value is one),
     then the rest, which may call any proc used as a value */
  for (i = 0; i < 2 * n; i++) {
    int k = (int)(i % n), j, pc;
    rio_ProcDef *p = &c->procDefs[k];
    uint32_t start = 0, callDepth = 0;
    if ((i < n) == (p->callsValues != 0)) continue;
    if (p->defined == 2) { /* (dropped: no code: its frame, shared, at the bottom, taking no room) */
      p->shared = !vm->inRepl && p->frameEnd > p->frameStart;
      p->sharedStart = p->sharedEnd = 0;
      p->depth = 0;
      continue;
    }
    for (pc = p->packed ? 0 : p->entry; pc < (p->packed ? (int)rio_packedLen(c, k) : p->end);) { /* above everything it can call */
      rio_Instr got;
      const rio_Instr *in = &got;
      if (p->packed) pc += (int)rio_packedAt1(rio_recordUnits(c, k), (uint32_t)pc, rio_packedLen(c, k), &got);
      else in = &vm->code[pc++];
      if (in->op == rio_Op_calli) {
        for (j = 0; j < vm->procCount; j++) {
          rio_ProcDef *callee = &c->procDefs[j];
          if (!callee->usedAsValue) continue;
          if (callee->sharedEnd > start) start = callee->sharedEnd;
          if (callee->depth > callDepth) callDepth = callee->depth;
        }
        continue;
      }
      if (in->op != rio_Op_call) continue;
      j = in->c; /* (a call names its proc's number) */
      if (c->procDefs[j].sharedEnd > start) start = c->procDefs[j].sharedEnd;
      if (c->procDefs[j].depth > callDepth) callDepth = c->procDefs[j].depth;
    }
    p->shared = !vm->inRepl && p->frameEnd > p->frameStart;
    for (s = p->frameStart; p->shared && s < p->frameEnd; s++)
      if (rio_bitGet(c->exposed, s)) p->shared = 0; /* an address is taken: it keeps its memory */
    p->sharedStart = (uint16_t)start;
    p->sharedEnd = (uint16_t)(start + (p->shared ? p->frameEnd - p->frameStart : 0));
    p->depth = (uint16_t)(callDepth + 1);
    if (p->sharedEnd > *top) *top = p->sharedEnd;
    if (p->depth > depth) depth = p->depth;
  }
  return depth;
}

/* Procs that are never running at the same time share memory. No recursion means the call graph is known
   and has no cycles, and callees are compiled first. A proc's frame moves into the shared area, just above
   the shared frames of everything it can call, unless a slot of it ever has its address taken: those must
   keep their memory for good (a view of them may live on). The slots that stay are packed together,
   starting right after the constants actually used (the room reserved for constants is only needed while
   compiling), the starting data of top-level variables first (rio_literalData: at the top of that room,
   moved down with its words); every operand, address constant and table that names a slot is
   renumbered. Returns the longest chain of calls, which sizes the return stack. */
static uint32_t rio_shareFrames(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  rio_Val *R = (rio_Val *)vm->mem;
  uint16_t *map = c->slotMap;
  uint32_t lo = vm->constCap, hi = c->slotHigh, s, keep, top, i;
  uint32_t start = vm->inRepl ? lo : vm->constCount; /* where the slots that stay start */
  uint32_t data = vm->inRepl ? 0 : c->limits.consts - lo; /* (starting data: kept with the constants) */
  uint32_t depth = rio_placeFrames(vm, &top);
  int k, pc;
  if (!top && start == lo) { /* nothing moves */
    vm->constCap = lo + data;
    if (c->packing) rio_relocatePacked(vm, 0, lo, hi);
    return depth;
  }
  /* the map: slots that stay, packed from start; then the shared frames, after them */
  for (s = lo; s < hi; s++) map[s] = 0;
  for (k = 0; k < vm->procCount; k++)
    for (s = c->procDefs[k].frameStart; c->procDefs[k].shared && s < c->procDefs[k].frameEnd; s++) map[s] = 1;
  for (s = lo, keep = start; s < hi; s++)
    if (!map[s]) map[s] = (uint16_t)keep++;
  for (k = 0; k < vm->procCount; k++) {
    rio_ProcDef *p = &c->procDefs[k];
    for (s = p->frameStart; p->shared && s < p->frameEnd; s++) map[s] = (uint16_t)(keep + p->sharedStart + (s - p->frameStart));
  }
#define rio_MAP_SLOT(x) ((uint32_t)(x) >= lo && (uint32_t)(x) < hi ? map[x] : (x))
#define rio_MAP_ADDR(a) \
  ((uint32_t)(a) / 4 >= lo && (uint32_t)(a) / 4 < hi ? (uint32_t)map[(a) / 4] * 4 + ((a) & 3) : (uint32_t)(a))
  for (pc = 0; pc < (int)vm->codeLen; pc++) { /* operands */
    rio_Instr *in = &vm->code[pc];
    int which;
    if (in->op == rio_Op_data) { /* slice's has a slot, and a builder op's may (a T's size) */
      int prev = pc ? vm->code[pc - 1].op : 0;
      if (prev == rio_Op_slice || ((prev == rio_Op_lidx || prev == rio_Op_pusha || prev == rio_Op_pushs || prev == rio_Op_popa ||
                                    prev == rio_Op_lrem || prev == rio_Op_lswap) && in->a))
        in->a = (uint16_t)rio_MAP_SLOT(in->a);
      continue;
    }
    which = rio_slotOperands(in->op);
    if (which & 1) in->a = (uint16_t)rio_MAP_SLOT(in->a);
    if (which & 2) in->b = (uint16_t)rio_MAP_SLOT(in->b);
    if (which & 4) in->c = (uint16_t)rio_MAP_SLOT(in->c);
  }
  for (i = 1; i < vm->constCount; i++) /* address constants */
    if (rio_bitGet(c->constIsAddr, i)) R[i].u = rio_MAP_ADDR(R[i].u);
  for (s = lo; s < lo + data; s++) { /* starting data, down to its place (and its Strings' marks) */
    int isString = rio_bitGet(c->constIsString, s);
    R[map[s]] = R[s];
    rio_bitClear(c->constIsString, s);
    if (isString) rio_bitSet(c->constIsString, map[s]);
  }
  for (s = start; s < lo; s++) rio_bitClear(c->exposed, s); /* unused constant room */
  for (s = lo; s < hi; s++) { /* address-taken marks follow their slots, which only move down */
    int wasExposed = rio_bitGet(c->exposed, s);
    rio_bitClear(c->exposed, s);
    if (wasExposed && map[s] < keep) rio_bitSet(c->exposed, map[s]);
  }
  for (k = 0; k < c->symCount; k++) /* variables */
    if (c->syms[k].kind == rio_SymKind_var) c->syms[k].value = (int32_t)rio_MAP_ADDR(c->syms[k].value);
  for (k = 0; k < vm->procCount; k++) { /* frames and results */
    rio_ProcDef *p = &c->procDefs[k];
    if (p->frameEnd > p->frameStart) {
      uint32_t n = p->frameEnd - p->frameStart;
      p->frameStart = map[p->frameStart];
      p->frameEnd = (uint16_t)(p->frameStart + (p->defined == 2 ? 0 : n)); /* (a dropped one's: empty) */
    }
    if (p->resultAt) p->resultAt = rio_MAP_ADDR(p->resultAt);
  }
  if (c->packing) rio_relocatePacked(vm, map, lo, hi);
#undef rio_MAP_SLOT
#undef rio_MAP_ADDR
  c->slotHigh = c->liveSlots = c->freeSlot = keep + top;
  vm->constCap = start + data;
  return depth;
}

/* Packs the pc -> line table in place, from the 4-byte (pc, line) entries written while compiling. It's
   read only for runtime errors (and by the C backend), so it trades lookup speed for size: one byte for a
   step of 0-14 instructions and -4..+11 lines, which is nearly every entry, else four bytes:
   0xF0 | step >> 8, step & 255, then the line (low byte first). rio_markLine keeps steps under 4096, and no
   entry grows, so packing in place never overtakes what's still to be read. Returns the size. */
static uint32_t rio_packLines(rio_Compiler *c) {
  uint8_t *table = c->pool + c->poolCap;
  uint32_t i, size = 0, pc = 0;
  int line = 0, lineStep;
  uint16_t entry[2];
  for (i = 0; i < c->lineCount; i++) {
    uint32_t step;
    memcpy(entry, table + i * 4, 4);
    step = entry[0] - pc;
    lineStep = (int)entry[1] - line;
    if (step <= 14 && lineStep >= -4 && lineStep <= 11) table[size++] = (uint8_t)(step << 4 | (uint32_t)(lineStep + 4));
    else {
      table[size++] = (uint8_t)(0xF0 | step >> 8);
      table[size++] = (uint8_t)step;
      table[size++] = (uint8_t)entry[1];
      table[size++] = (uint8_t)(entry[1] >> 8);
    }
    pc = entry[0];
    line = entry[1];
  }
  return size;
}

/* the names the host can look up (rio_findProc, rio_findGlobal): main and the main file's names marked
   name*, or when built with rio_EXPORTS_ALL every top-level proc and global of the main file. Not a
   generic proc: the host couldn't say what its T is (Rio modules can still use it). */
static int rio_isHostName(rio_Compiler *c, rio_Symbol *y) {
  if ((y->kind != rio_SymKind_proc && y->kind != rio_SymKind_var) || y->module != 1) return 0;
  if (y->kind == rio_SymKind_proc && c->procDefs[y->value].typeParams) return 0;
#ifdef rio_EXPORTS_ALL
  (void)c;
  return 1;
#else
  return y->exported || (y->nameLen == 4 && !memcmp(c->names + y->name, "main", 4));
#endif
}

/* ------------------------------------------------------------------ the survey (plans/two-pass-compiler.md) */

/* A survey reads the program through with the counting sink (codegen.c's emitter), the same front as a
   compile: a record for each proc as it ends, and its callees as it calls them; when the source ends, the
   roots, what they reach, and the frames laid out as rio_placeFrames lays them out. The compile after it
   (the real sink) checks what it writes against it: each proc as it ends (rio_surveyEnd), the tables
   (rio_surveyTables), what it drops (rio_surveyReach) and its shared frames (rio_surveyFrames). */

void rio_setSurvey(rio_Vm *vm, rio_Survey *survey) { vm->survey = survey; }

/* the record of proc k, while surveying (0: no room for it: the survey isn't made) */
static rio_SurveyProc *rio_surveyRecord(rio_Vm *vm, int k) {
  rio_Survey *s = vm->survey;
  return s && vm->compiler->counting && k >= 0 && (uint32_t)k < s->procCap ? &s->procs[k] : 0;
}

/* the compile's number against the survey's (of proc k, or the program's when k is -1): a difference is
   the compile's error, a compiler bug */
static void rio_surveySame(rio_Vm *vm, const char *what, int k, uint32_t counted, uint32_t written) {
  rio_Survey *s = vm->survey;
  char *o = s->differs;
  int n;
  s->checked++;
  if (counted == written || rio_failed(vm)) return;
  s->differsProc = k;
  n = rio_appendText(o, 0, "survey: ");
  if (k >= 0) {
    n = rio_appendText(o, n, "proc ");
    n += rio_formatInt(o + n, k);
    n = rio_appendText(o, n, "'s ");
  }
  n = rio_appendText(o, n, what);
  n = rio_appendText(o, n, ": counted ");
  n += rio_formatInt(o + n, (int32_t)counted);
  n = rio_appendText(o, n, ", written ");
  n += rio_formatInt(o + n, (int32_t)written);
  o[n] = 0;
  rio_fail(vm, o);
}

void rio_surveyBegin(rio_Vm *vm, int k) {
  rio_Compiler *c = vm->compiler;
  rio_SurveyProc *r = rio_surveyRecord(vm, k);
  c->procConsts = vm->constCount;
  c->procStrings = c->poolUsed;
  c->procLines = c->lineCount;
  c->procCallsValue = 0;
  if (!r) return;
  memset(r, 0, sizeof *r);
  r->at = c->stmtAt;
  r->file = (uint8_t)c->curFile;
  r->calls = (uint16_t)vm->survey->callCount;
}

/* (its frame ends at slotHigh, its code at codeLen) */
void rio_surveyEnd(rio_Vm *vm, int k) {
  rio_Compiler *c = vm->compiler;
  rio_ProcDef *p = &c->procDefs[k];
  rio_SurveyProc got, *r;
  if (!vm->survey || (!c->counting && !c->surveyed)) return;
  if (!c->counting && (uint32_t)k >= vm->survey->procCount) { /* (a proc it didn't have) */
    rio_surveySame(vm, "procs", -1, vm->survey->procCount, (uint32_t)k + 1);
    return;
  }
  got.instrs = (uint16_t)(p->end - p->entry);
  got.frame = (uint16_t)(p->frameEnd - p->frameStart);
  got.consts = (uint16_t)(vm->constCount - c->procConsts);
  got.strings = c->poolUsed - c->procStrings;
  got.lines = (uint16_t)(c->lineCount - c->procLines);
  got.flags = (uint8_t)((p->wantsNative ? rio_SurveyFlag_native : 0) | (c->procCallsValue ? rio_SurveyFlag_callsValue : 0) |
                        (p->callsValues ? rio_SurveyFlag_callsValues : 0)); /* (its own frame: not yet known, rio_surveyFinish) */
  if (c->counting) { /* (recorded) */
    if (!(r = rio_surveyRecord(vm, k))) return;
    r->instrs = got.instrs;
    r->frame = got.frame;
    r->consts = got.consts;
    r->strings = got.strings;
    r->lines = got.lines;
    r->flags |= got.flags;
    r->callees = (uint16_t)(vm->survey->callCount - r->calls);
    return;
  }
  r = &vm->survey->procs[k]; /* (checked) */
  rio_surveySame(vm, "instructions", k, r->instrs, got.instrs);
  rio_surveySame(vm, "frame", k, r->frame, got.frame);
  rio_surveySame(vm, "constants", k, r->consts, got.consts);
  rio_surveySame(vm, "string bytes", k, r->strings, got.strings);
  rio_surveySame(vm, "line entries", k, r->lines, got.lines);
  rio_surveySame(vm, "flags", k, r->flags & 0x31u, got.flags); /* (native, callsValue, callsValues) */
}

static uint32_t rio_packRange(rio_Vm *vm, uint32_t from, uint32_t to, int proc);
/* (proc k ended, its code checked: the counting sink packs it, to know its size, and lets go of it) */
void rio_surveyUnits(rio_Vm *vm, int k) {
  rio_SurveyProc *r = rio_surveyRecord(vm, k);
  if (r) r->units = (uint16_t)rio_packRange(vm, vm->compiler->procDefs[k].entry, vm->compiler->procDefs[k].end, k);
}

/* (curProc calls k: the counting sink's) */
void rio_surveyCall(rio_Vm *vm, int k) {
  rio_Compiler *c = vm->compiler;
  rio_Survey *s = vm->survey;
  rio_SurveyProc *from = rio_surveyRecord(vm, c->curProc), *to = rio_surveyRecord(vm, k);
  uint32_t i;
  if (c->curProc < 0) { /* (top-level code's: a root) */
    if (to) to->flags |= rio_SurveyFlag_top;
    return;
  }
  if (!from) return;
  for (i = from->calls; i < s->callCount && i < s->callCap; i++) /* (its calls so far: once each) */
    if (s->calls[i] == k) return;
  if (s->callCount < s->callCap) s->calls[s->callCount] = (uint16_t)k;
  s->callCount++;
}

static int rio_isHostName(rio_Compiler *c, rio_Symbol *y);

/* where proc k's frame ends in the shared area, as laid out so far (none: where it starts) */
static uint32_t rio_sharedEnd(const rio_SurveyProc *r) {
  int shared = (r->flags & rio_SurveyFlag_reached) && r->frame && !(r->flags & rio_SurveyFlag_ownFrame);
  return r->sharedAt + (shared ? r->frame : 0u);
}

/* The frames laid out as rio_placeFrames lays out what's written: each reached proc's above the frames
   of everything it can call (a call through a value: any callback), in two rounds, the procs that never
   call through a value first; a proc not reached at the bottom, taking no room */
static void rio_surveyLayout(rio_Survey *s) {
  uint32_t n = s->procCount, i, j, top = 0, deepest = 0;
  for (i = 0; i < 2 * n; i++) {
    rio_SurveyProc *p = &s->procs[i % n];
    uint32_t start = 0, depth = 0, end;
    if ((i < n) == ((p->flags & rio_SurveyFlag_callsValues) != 0)) continue;
    p->sharedAt = p->depth = 0;
    if (!(p->flags & rio_SurveyFlag_reached)) continue;
    for (j = 0; (p->flags & rio_SurveyFlag_callsValue) && j < n; j++) {
      const rio_SurveyProc *q = &s->procs[j];
      if (!(q->flags & rio_SurveyFlag_value)) continue;
      if (rio_sharedEnd(q) > start) start = rio_sharedEnd(q);
      if (q->depth > depth) depth = q->depth;
    }
    for (j = p->calls; j < (uint32_t)p->calls + p->callees; j++) {
      const rio_SurveyProc *q = &s->procs[s->calls[j]];
      if (rio_sharedEnd(q) > start) start = rio_sharedEnd(q);
      if (q->depth > depth) depth = q->depth;
    }
    p->sharedAt = (uint16_t)start;
    p->depth = (uint16_t)(depth + 1);
    if ((end = rio_sharedEnd(p)) > top) top = end;
    if (p->depth > deepest) deepest = p->depth;
  }
  s->sharedTop = top;
  s->depth = deepest;
}

/* The survey, the source read to its end: the program's totals; the roots (what's a callback, the host's
   names, what top-level code calls), what they reach through the calls, and what that is; the layout */
/* the tables as the program filled them, so far (all of it, when the source has ended) */
static void rio_surveyUse(rio_Vm *vm, rio_Survey *s) {
  rio_Compiler *c = vm->compiler;
  uint32_t data = c->limits.consts - vm->constCap;
  s->cap = c->limits;
  s->used = c->high; /* (symbols, names, blocks, expressions; the rest here) */
  s->used.types = (uint32_t)c->typeCount;
  s->used.fields = (uint32_t)c->fieldCount;
  s->used.procs = (uint32_t)vm->procCount;
  s->used.params = (uint32_t)c->paramCount;
  s->used.consts = vm->constCount + data > c->constsMost ? vm->constCount + data : c->constsMost;
  s->used.slots = c->slotHigh > c->slotsMost ? c->slotHigh : c->slotsMost;
  s->used.modules = (uint32_t)c->moduleCount;
  s->used.code = rio_codeAt(vm);
  s->scratchMost = c->scratchMost;
  s->stoppedAt = c->curFile == 1 ? c->tok.at : 0;
}

static void rio_surveyFinish(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  rio_Survey *s = vm->survey;
  uint32_t n = (uint32_t)vm->procCount, k, j, changed;
  s->procCount = n; /* (read to the end: s->used is all of it) */
  if (n > s->procCap || s->callCount > s->callCap || s->callCount > 0xFFFF) { /* (no room for them all: not made) */
    c->full = s->procCap ? rio_Table_procs : rio_Table_room;
    return;
  }
  s->procCount = n;
  s->instrs = rio_codeAt(vm);
  s->consts = vm->constCount;
  s->data = c->limits.consts - vm->constCap;
  s->strings = c->poolUsed;
  s->lines = c->lineCount;
  s->held = vm->codeLen > c->held ? vm->codeLen : c->held;
  for (k = 0; k < n; k++) { /* (a frame's own when any slot of it has its address taken: by the proc, or by a caller
                               passing it something by address, after it ended) */
    rio_ProcDef *p = &c->procDefs[k];
    if (p->usedAsValue) s->procs[k].flags |= rio_SurveyFlag_value;
    for (j = p->frameStart; j < p->frameEnd; j++)
      if (rio_bitGet(c->exposed, j)) s->procs[k].flags |= rio_SurveyFlag_ownFrame;
  }
  for (k = 0; k < (uint32_t)c->symCount; k++)
    if (c->syms[k].kind == rio_SymKind_proc && rio_isHostName(c, &c->syms[k])) s->procs[c->syms[k].value].flags |= rio_SurveyFlag_host;
  for (k = 0; k < n; k++)
    if (s->procs[k].flags & (rio_SurveyFlag_value | rio_SurveyFlag_host | rio_SurveyFlag_top)) s->procs[k].flags |= rio_SurveyFlag_reached;
  do { /* (callees come before their callers: from the last, most is reached in one round) */
    changed = 0;
    for (k = n; k-- > 0;) {
      const rio_SurveyProc *p = &s->procs[k];
      if (!(p->flags & rio_SurveyFlag_reached)) continue;
      for (j = p->calls; j < (uint32_t)p->calls + p->callees; j++)
        if (!(s->procs[s->calls[j]].flags & rio_SurveyFlag_reached)) s->procs[s->calls[j]].flags |= rio_SurveyFlag_reached, changed = 1;
    }
  } while (changed);
  s->reached = 0;
  s->reachedInstrs = s->instrs;
  s->reachedStrings = s->strings;
  for (k = 0; k < n; k++) {
    if (s->procs[k].flags & rio_SurveyFlag_reached) s->reached++;
    else { /* (not written: its code, and the jump around it) */
      s->reachedInstrs -= s->procs[k].instrs + 1u;
      s->reachedStrings -= s->procs[k].strings;
    }
  }
  rio_surveyLayout(s);
  s->made = 1;
}

/* the compile's tables, the source read to its end, against the survey's (all the instructions, and the
   line entries, only when procs weren't packed as they ended: that moves code and adds entries) */
static void rio_surveyTables(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  rio_Survey *s = vm->survey;
#ifdef rio_SURVEY_CHECK /* (a test build: every compile that works is checked) */
  if (!c->surveyed && !vm->checking && !rio_failed(vm)) rio_FAIL(, "survey: not made (an error only the survey had, or no room for its records)");
#endif
  if (!c->surveyed || rio_failed(vm)) return;
  rio_surveySame(vm, "procs", -1, s->procCount, (uint32_t)vm->procCount);
  rio_surveySame(vm, "constants", -1, s->consts, vm->constCount);
  rio_surveySame(vm, "starting data", -1, s->data, c->limits.consts - vm->constCap);
  rio_surveySame(vm, "string bytes", -1, s->strings, c->poolUsed);
  if (c->packing) return;
  rio_surveySame(vm, "instructions", -1, s->instrs, vm->codeLen);
  rio_surveySame(vm, "line entries", -1, s->lines, c->lineCount);
}

/* what the compile keeps (rio_dropUnused: defined 2, dropped), against what the survey reached */
static void rio_surveyReach(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  int k;
  if (!c->surveyed || rio_failed(vm)) return;
  for (k = 0; k < vm->procCount; k++)
    rio_surveySame(vm, "reached", k, (vm->survey->procs[k].flags & rio_SurveyFlag_reached) != 0, c->procDefs[k].defined != 2);
}

/* the compile's shared frames (rio_placeFrames), against the survey's layout, when the compile dropped what
   the survey didn't reach (it may keep them all, with no room to cut them out) */
static void rio_surveyFrames(rio_Vm *vm, uint32_t depth) {
  rio_Compiler *c = vm->compiler;
  rio_Survey *s = vm->survey;
  uint32_t top = 0;
  int k;
  if (!c->surveyed || rio_failed(vm)) return;
  for (k = 0; k < vm->procCount; k++) {
    if (((s->procs[k].flags & rio_SurveyFlag_reached) != 0) != (c->procDefs[k].defined != 2)) return;
    if (c->procDefs[k].sharedEnd > top) top = c->procDefs[k].sharedEnd;
  }
  for (k = 0; k < vm->procCount; k++) {
    rio_surveySame(vm, "shared frame's start", k, s->procs[k].sharedAt, c->procDefs[k].sharedStart);
    rio_surveySame(vm, "shared frame's end", k, rio_sharedEnd(&s->procs[k]), c->procDefs[k].sharedEnd);
    rio_surveySame(vm, "depth of calls", k, s->procs[k].depth, c->procDefs[k].depth);
  }
  rio_surveySame(vm, "shared frames' top", -1, s->sharedTop, top);
  rio_surveySame(vm, "depth of calls", -1, s->depth, depth);
}

/* Lays out the final memory: the block of strings, exports, the line table, procs and modules goes just
   below the big arrays (and the code, when it lives in mem, just below that); string constants get their
   real addresses; everything the compiler used is zeroed.
     compiling:  [consts][ compiler state + string pool ........................................]
     running:    [consts][ frames/globals | return stack ][ ... ][code][strings+tables][arrays ] */
/* how full compiling got (rio_Usage), while the compiler's tables are still there */
static void rio_noteCompile(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  rio_Usage *u = vm->usage;
  int k;
  if (!u || !c) return;
  memset(u, 0, sizeof *u);
  u->cap = c->limits;
  u->used = c->high;
  u->used.types = (uint32_t)c->typeCount;
  u->used.fields = (uint32_t)c->fieldCount;
  u->used.procs = (uint32_t)vm->procCount;
  u->used.params = (uint32_t)c->paramCount;
  u->used.consts = vm->constCount;
  u->used.slots = c->slotHigh;
  u->used.modules = (uint32_t)c->moduleCount;
  u->used.code = vm->code == c->scratchCode ? (c->codeHigh ? c->codeHigh : vm->codeLen) + c->packedInstrs : 0;
  for (k = 0; k < vm->procCount; k++) u->droppedProcs += c->procDefs[k].defined == 2;
  u->droppedCode = c->codeHigh ? c->codeHigh - vm->codeLen : 0;
  if (u->used.code) { /* (the most it could have had: what it has, and the pool's free middle, which it shares) */
    uint32_t most = vm->codeCap + (c->poolCap - c->poolUsed) / (uint32_t)sizeof(rio_Instr) + c->packedInstrs; /* (and the procs packed as they ended) */
    u->cap.code = most > 65535 ? 65535 : most;
  }
  u->room = c->room;
  u->source = c->source;
  u->window = c->carved;
  u->strings = c->poolUsed + (c->lineTableTop - c->poolCap); /* (the strings, and the line table growing down from the top) */
  u->stringCap = c->lineTableTop;
  u->mem = vm->memSize;
  u->wanted = c->bigWanted;
  u->left = c->bigLeft;
}

/* Packs the finished code into the run form (internal.h: rio_codeFrames): each instruction short, 4 bytes,
   when its op has a short form and its operands fit (rio_SHORT_OPS), else wide, 8 (two units), then its
   data word (two more); pcs count units, a proc's slots are named from its frame, a call names its proc
   by number. A short jump whose target turns out too far is made wide, and the pcs worked out again,
   until none is (a wide one never goes back, so it ends). In place, front to back: an instruction goes
   no later than it was. The new pcs, kept sparsely (each 8th instruction's, and a bit an instruction, set
   for a short one: rio_packedAt), go in the slot map (done with, once frames are shared), or the pool's
   free middle; without room for them, the compile's out of room (its size never depends on room). Which are short: x 1, while it works (no
   op with a short form uses x). */
/* instruction i's new pc, from the pcs of each 8th (at) and the bits of the short ones (shortBits) */
static uint32_t rio_packedAt(const uint16_t *at, const uint8_t *shortBits, uint32_t i) {
  uint32_t b = shortBits[i >> 3] & ((1u << (i & 7)) - 1), pc = at[i >> 3] + (i & 7) * 2;
  for (; b; b &= b - 1) pc--;
  return pc;
}
/* the frame instruction i is in starts at (0: top-level code), the procs searched from *p on (in order) */
static int32_t rio_baseAt(rio_Compiler *c, int procCount, int *p, uint32_t i) {
  while (*p < procCount && c->procDefs[*p].end <= i) (*p)++;
  return *p < procCount && c->procDefs[*p].entry <= i ? c->procDefs[*p].frameStart : 0;
}
/* code[from, to) packed in place (from units + from * 2): the whole program's code at the end (proc -1), or
   with procs packed as they end (plans/packed-procs.md) the top-level code there, and each proc (proc)
   as it ends: its own frame's slots in short forms named from its frame (as at the end: frames move
   whole), any other slot only in a wide form, and every wide form's slots from mem's start, made its
   frame's at the end (rio_relocatePacked); its jumps from its start. Returns its units */
static uint32_t rio_packRange(rio_Vm *vm, uint32_t from, uint32_t to, int proc) {
  rio_Compiler *c = vm->compiler;
  uint32_t n = to - from, i, k, pc = 0, tmp = (c->poolUsed + 1) & ~1u, changed, groups = (n >> 3) + 1;
  uint32_t *units = (uint32_t *)(void *)vm->code + from * 2;
  rio_Instr *code = vm->code + from;
  uint32_t lo = proc >= 0 ? c->procDefs[proc].frameStart : 0, hi = proc >= 0 ? c->procDefs[proc].frameEnd : 0; /* (its frame) */
  uint16_t *at = proc < 0 && groups * 3 <= c->limits.slots * 2 ? c->slotMap : tmp + groups * 3 <= c->poolCap ? (uint16_t *)(void *)(c->pool + tmp) : 0;
  if (proc >= 0 && groups * 3 + 2 > c->scratchMost) c->scratchMost = groups * 3 + 2;
  uint8_t *shortBits = (uint8_t *)(at + groups);
  int p;
#define rio_AT_OF(i) rio_packedAt(at, shortBits, (uint32_t)(i))
#define rio_SHORT_NOW(i) (code[i].op != rio_Op_data && rio_shortOf[code[i].op] && code[i].x) /* (x: its short op) */
#define rio_BASE_AT(i) (proc >= 0 ? (int32_t)lo : c->packing ? 0 : rio_baseAt(c, vm->procCount, &p, from + (i)))
  if (!at) rio_FAIL_FULL(0, rio_Table_room, "out of compiler memory"); /* (no room for its pcs: again with more; never all
                                                                          of it wide, so its size doesn't depend on room) */
  for (i = 0, p = 0; i < n; i++) { /* the form its operands allow (a jump's target taken as near, for now) */
    rio_Instr *in = &code[i];
    int32_t base = rio_BASE_AT(i);
    int s, tries;
    if (in->op == rio_Op_data || in->x || !rio_shortOf[in->op] || (i + 1 < n && in[1].op == rio_Op_data)) continue;
    for (tries = 0; tries < 2 && !in->x; tries++) { /* (then, an op whose operands commute, them swapped) */
      if (tries) {
        uint16_t t = in->b;
        if (!rio_commutes(in->op)) break;
        in->b = in->c, in->c = t;
      }
      for (s = rio_shortOf[in->op]; s < rio_Op_s_end && !in->x; s = s < rio_Op_s_more ? rio_Op_s_more : s + 1) { /* each form */
        const char *kinds = rio_shortKinds[s - 128];
        int ok = rio_wideOf[s - 128] == in->op;
        for (k = 0; k < 3 && ok; k++) {
          int32_t v = k == 0 ? in->a : k == 1 ? in->b : in->c;
          if (kinds[k] == 'S') ok = v - base >= -rio_SHORT_BIAS && v - base < rio_SHORT_BIAS && (proc < 0 || ((uint32_t)v >= lo && (uint32_t)v < hi));
          else if (kinds[k] == 'I' || kinds[k] == 'K') ok = v < 256;
          else if (kinds[k] == 'P') ok = v < 256;
        }
        if (ok) in->x = (uint8_t)s;
      }
      if (tries && !in->x) {
        uint16_t t = in->b;
        in->b = in->c, in->c = t;
      }
    }
  }
  do { /* the pcs; a short jump too far made wide */
    memset(shortBits, 0, groups);
    for (i = 0, pc = 0; i < n; i++) {
      if (!(i & 7)) at[i >> 3] = (uint16_t)pc;
      if (rio_SHORT_NOW(i)) shortBits[i >> 3] |= (uint8_t)(1u << (i & 7));
      pc += rio_SHORT_NOW(i) ? 1 : 2;
      if (pc > 65535) rio_FAIL(0, "the program's code is too long"); /* (pcs are 16 bits) */
    }
    if (!(n & 7)) at[n >> 3] = (uint16_t)pc;
    changed = 0;
    for (i = 0; i < n; i++)
      if (rio_SHORT_NOW(i) && rio_isJump(code[i].op)) {
        int32_t d = (int32_t)rio_AT_OF(code[i].c - from) - (int32_t)rio_AT_OF(i);
        if (d < -128 || d > 127) code[i].x = 0, changed = 1;
      }
  } while (changed);
  for (i = 0, p = 0; i < n; i++) { /* written, front to back */
    rio_Instr in = code[i];
    uint32_t base = (uint32_t)rio_BASE_AT(i);
    if (in.op == rio_Op_data) { /* (its slot, if it names one, stays counted from mem's start) */
      memcpy(units + rio_AT_OF(i), &in, sizeof in);
      continue;
    }
    if (rio_shortOf[in.op] && in.x) {
      const char *kinds = rio_shortKinds[in.x - 128];
      uint32_t v[3];
      uint8_t out[4] = {0, 0, 0, 0};
      v[0] = in.a; v[1] = in.b; v[2] = in.c;
      out[0] = in.x;
      for (k = 0; k < 3; k++) {
        int f = rio_shortField(kinds, (int)k) + 1;
        if (kinds[k] == 'G') out[2] = (uint8_t)v[k], out[3] = (uint8_t)(v[k] >> 8); /* (from mem's start) */
        else if (kinds[k] != '-')
          out[f] = (uint8_t)(kinds[k] == 'S' ? v[k] - base + rio_SHORT_BIAS : kinds[k] == 'J' ? rio_AT_OF(v[k] - from) - rio_AT_OF(i) :
                             v[k]); /* (I, K, P: as they are; a call names its proc's number) */
      }
      memcpy(units + rio_AT_OF(i), out, 4);
      continue;
    }
    {
      int which = rio_slotOperands(in.op);
      uint16_t shift = (uint16_t)(proc >= 0 ? 0 : rio_FRAME_BIAS - base); /* (a proc packed as it ends: from mem's start, for now) */
      if (which & 1) in.a = (uint16_t)(in.a + shift);
      if (which & 2) in.b = (uint16_t)(in.b + shift);
      if (which & 4) in.c = (uint16_t)(in.c + shift);
      if (rio_isJump(in.op)) in.c = (uint16_t)rio_AT_OF(in.c - from);
      memcpy(units + rio_AT_OF(i), &in, sizeof in);
    }
  }
  for (p = 0; proc < 0 && !c->packing && p < vm->procCount; p++) { /* (packed as they ended: laid out after, rio_placePacked) */
    c->procDefs[p].entry = (uint16_t)rio_AT_OF(c->procDefs[p].entry);
    c->procDefs[p].end = (uint16_t)rio_AT_OF(c->procDefs[p].end);
  }
#undef rio_AT_OF
#undef rio_SHORT_NOW
#undef rio_BASE_AT
  return pc;
}
static void rio_placePacked(rio_Vm *vm, uint32_t topInstrs);
static void rio_pack(rio_Vm *vm) {
  uint32_t topInstrs = vm->codeLen, units = rio_packRange(vm, 0, vm->codeLen, -1);
  if (rio_failed(vm)) return;
  vm->codeLen = vm->framedAt = units;
  if (vm->compiler->packing) rio_placePacked(vm, topInstrs);
  vm->framedProcs = vm->procCount;
}

/* ------------------------------------------------------------------ procs packed as they end (plans/packed-procs.md) */

/* a record in the store, from its top: [its units][its lines (pc from its start, line)][its header: its
   instructions, units, lines, proc]; each part a multiple of 8 bytes */
static uint8_t *rio_recordTop(rio_Compiler *c, int k) { return c->pool - (uint32_t)c->procDefs[k].entry * 8u; }
static void rio_recordHead(rio_Compiler *c, int k, uint16_t h[4]) { memcpy(h, rio_recordTop(c, k) - 8, 8); }
static uint32_t rio_recordBytes(const uint16_t h[4]) { return ((h[1] * 4u + 7u) & ~7u) + ((h[2] * 4u + 7u) & ~7u) + 8u; }
static uint32_t rio_packedLen(rio_Compiler *c, int k) { uint16_t h[4]; memcpy(h, c->pool - (uint32_t)c->procDefs[k].entry * 8u - 8, 8); return h[1]; }
static uint32_t *rio_recordUnits(rio_Compiler *c, int k) {
  uint16_t h[4];
  rio_recordHead(c, k, h);
  return (uint32_t *)(void *)(rio_recordTop(c, k) - rio_recordBytes(h));
}

/* proc k, ended (its code [entry, end) in the array): packed, into the store, its lines with it, and the
   array rewound to its start (and the jump around it, skip, gone too when it's just before) */
void rio_packProc(rio_Vm *vm, int k, int skip) {
  rio_Compiler *c = vm->compiler;
  rio_ProcDef *p = &c->procDefs[k];
  uint32_t from = p->entry, n = p->end - p->entry, units, lines = 0, codeBytes, lineBytes, bytes, j, cap;
  uint8_t *dst;
  uint16_t e[2], h[4];
  units = rio_packRange(vm, from, p->end, k);
  if (rio_failed(vm)) return;
  if (c->surveyed && (uint32_t)k < vm->survey->procCount) rio_surveySame(vm, "packed units", k, vm->survey->procs[k].units, units);
  while (lines < c->lineCount) { /* (its lines: the newest, at the table's bottom) */
    memcpy(e, c->pool + c->poolCap + lines * 4, 4);
    if (e[0] < from) break;
    lines++;
  }
  if ((!lines || (memcpy(e, c->pool + c->poolCap + (lines - 1) * 4, 4), e[0] != from)) && lines < c->lineCount) {
    /* (no line of its own at its start, as a one-line proc's on the line before's: that line, made its own) */
    memcpy(e, c->pool + c->poolCap + lines * 4, 4);
    if (c->poolCap - c->poolUsed < 4) rio_FAIL_FULL(, rio_Table_room, "out of compiler memory");
    memmove(c->pool + c->poolCap - 4, c->pool + c->poolCap, lines * 4);
    e[0] = (uint16_t)from;
    c->poolCap -= 4;
    memcpy(c->pool + c->poolCap + lines * 4, e, 4);
    c->lineCount++;
    lines++;
  }
  codeBytes = (units * 4 + 7) & ~7u;
  lineBytes = (lines * 4 + 7) & ~7u;
  bytes = codeBytes + lineBytes + 8;
  while ((uint32_t)(c->pool - (uint8_t *)vm->code) < c->storeBytes + bytes + from * 8) /* (room under the store, above what code stays) */
    if (!rio_moreCode(vm)) rio_FAIL_FULL(, rio_Table_room, "code too large");
  dst = c->pool - c->storeBytes - bytes;
  memmove(dst, (uint8_t *)vm->code + from * 8, units * 4);
  for (j = 0; j < lines; j++) { /* (oldest first, from its start) */
    memcpy(e, c->pool + c->poolCap + (lines - 1 - j) * 4, 4);
    e[0] = (uint16_t)(e[0] - from);
    memcpy(dst + codeBytes + j * 4, e, 4);
  }
  c->poolCap += lines * 4;
  c->lineCount -= lines;
  h[0] = (uint16_t)n, h[1] = (uint16_t)units, h[2] = (uint16_t)lines, h[3] = (uint16_t)k;
  memcpy(dst + bytes - 8, h, 8);
  p->entry = (uint16_t)(c->storeBytes / 8);
  p->end = 0;
  p->packed = 1;
  c->storeBytes += bytes;
  c->packedInstrs += n;
  vm->codeLen = skip >= 0 && (uint32_t)skip + 1 == from ? (uint32_t)skip : from;
  while (c->lineCount) { /* (the lines of what's gone with it: the jump around it) */
    memcpy(e, c->pool + c->poolCap, 4);
    if (e[0] < vm->codeLen) break;
    c->poolCap += 4;
    c->lineCount--;
  }
  c->lastLine = 0xFFFFFFFFu; /* (the next code's line noted afresh) */
  cap = (uint32_t)(c->pool - c->storeBytes - (uint8_t *)vm->code) / (uint32_t)sizeof(rio_Instr);
  vm->codeCap = cap > 65535 ? 65535 : cap;
}

/* a packed proc's instruction at units[at] (of len), in the wide form as far as finding calls goes (its op,
   and a call's proc in c): how many units it takes */
static uint32_t rio_packedAt1(const uint32_t *units, uint32_t at, uint32_t len, rio_Instr *out) {
  uint32_t n = rio_unitsAt(units, at, len);
  memset(out, 0, sizeof *out);
  if (n > 1) memcpy(out, units + at, sizeof *out);
  else {
    uint8_t sh[4];
    const char *kinds;
    int k;
    memcpy(sh, units + at, 4);
    kinds = rio_shortKinds[sh[0] - 128];
    out->op = rio_wideOf[sh[0] - 128];
    for (k = 0; k < 3; k++)
      if (kinds[k] == 'P') { /* (a call's proc, by number) */
        uint16_t v = sh[rio_shortField(kinds, k) + 1];
        if (k == 0) out->a = v; else if (k == 1) out->b = v; else out->c = v;
      }
  }
  return n;
}

/* the slots each packed proc names, made its frame's and the program's as frames are shared: its wide
   forms' from mem's start, made its frame's; G fields and data words' renumbered (map: none, if none moved) */
static void rio_relocatePacked(rio_Vm *vm, const uint16_t *map, uint32_t lo, uint32_t hi) {
  rio_Compiler *c = vm->compiler;
  int k;
#define rio_MAP(x) (map && (uint32_t)(x) >= lo && (uint32_t)(x) < hi ? (uint32_t)map[x] : (uint32_t)(x))
  for (k = 0; k < vm->procCount; k++) {
    rio_ProcDef *p = &c->procDefs[k];
    uint16_t h[4];
    uint32_t *u, at = 0, n, j;
    if (!p->packed || p->defined == 2) continue;
    rio_recordHead(c, k, h);
    u = rio_recordUnits(c, k);
    while (at < h[1]) {
      n = rio_unitsAt(u, at, h[1]);
      if (n == 1) { /* a short form: a G or K field, from mem's start (a K under 256 may be a global's, when the
                       constants are few; slots only move down) */
        uint8_t sh[4];
        const char *kinds;
        memcpy(sh, u + at, 4);
        kinds = rio_shortKinds[sh[0] - 128];
        for (j = 0; j < 3; j++)
          if (kinds[j] == 'G') {
            uint32_t v = rio_MAP((uint32_t)sh[2] | (uint32_t)sh[3] << 8);
            sh[2] = (uint8_t)v, sh[3] = (uint8_t)(v >> 8);
          } else if (kinds[j] == 'K') {
            int f = rio_shortField(kinds, (int)j) + 1;
            sh[f] = (uint8_t)rio_MAP(sh[f]);
          }
        memcpy(u + at, sh, 4);
      } else {
        rio_Instr in;
        int which;
        memcpy(&in, u + at, sizeof in);
        which = rio_slotOperands(in.op);
        if (which & 1) in.a = (uint16_t)(rio_MAP(in.a) - p->frameStart + rio_FRAME_BIAS);
        if (which & 2) in.b = (uint16_t)(rio_MAP(in.b) - p->frameStart + rio_FRAME_BIAS);
        if (which & 4) in.c = (uint16_t)(rio_MAP(in.c) - p->frameStart + rio_FRAME_BIAS);
        memcpy(u + at, &in, sizeof in);
        if (n == 4) { /* its data word: a slice's slot, and a builder op's (a T's size), from mem's start */
          rio_Instr d;
          memcpy(&d, u + at + 2, sizeof d);
          if (in.op == rio_Op_slice || ((in.op == rio_Op_lidx || in.op == rio_Op_pusha || in.op == rio_Op_pushs || in.op == rio_Op_popa ||
                                         in.op == rio_Op_lrem || in.op == rio_Op_lswap) && d.a))
            d.a = (uint16_t)rio_MAP(d.a);
          memcpy(u + at + 2, &d, sizeof d);
        }
      }
      at += n;
    }
  }
#undef rio_MAP
}

/* the room between the code (units, from the array's start) and the store under the pool: the store moved
   down onto the code, and the gap given to the pool (its strings moved down, the line table where it is),
   for the lines and the tables the end makes */
static void rio_givePool(rio_Vm *vm, uint32_t units) {
  rio_Compiler *c = vm->compiler;
  uint8_t *code = (uint8_t *)vm->code + ((units * 4u + 15u) & ~15u), *store = c->pool - c->storeBytes;
  uint32_t d = store > code ? (uint32_t)(store - code) & ~15u : 0, i;
  if (!d) return;
  memmove(store - d, store, c->storeBytes);
  memmove(c->pool - d, c->pool, c->poolUsed);
  c->pool -= d;
  c->poolCap += d;
  c->lineTableTop += d;
  for (i = 0; i < (uint32_t)c->literalCount && i < sizeof c->literals / sizeof c->literals[0]; i++) c->literals[i].poolCap += d;
  rio_repointToken(c, &c->tok);
  rio_repointToken(c, &c->peek);
  rio_repointToken(c, &c->failTok);
  rio_repointToken(c, &c->failPeek);
}

/* the packed procs laid out after the top-level code (packed at the end, its units codeLen, topInstrs
   instructions), in their order: their lines onto the table after the top-level code's, and modules'
   procs as ranges of instructions; their units together at the store's top (the newest lowest), moved down
   after the top-level code, and put in their order (all of them turned round, then each one back); entries
   and ends; their wide jumps from the program's start. A proc dropped at the end: empty, where it'd be */
static void rio_placePacked(rio_Vm *vm, uint32_t topInstrs) {
  rio_Compiler *c = vm->compiler;
  uint32_t *units = (uint32_t *)(void *)vm->code, top = vm->codeLen, instr = topInstrs, block = 0, i, j, pos;
  uint8_t *w;
  uint16_t h[4], e[2];
  int k, m;
  rio_givePool(vm, top); /* (the room the procs left, under the store, for their lines) */
  w = c->pool;
  for (m = 2; m < c->moduleCount; m++) { /* (each module's procs, as instructions: from the ones before them) */
    rio_Module *md = &c->modules[m];
    uint32_t from = topInstrs, to = topInstrs;
    for (k = 0; k < md->procTo && k < vm->procCount; k++) {
      uint32_t n = 0;
      if (c->procDefs[k].packed && c->procDefs[k].defined != 2) rio_recordHead(c, k, h), n = h[0];
      if (k < md->procFrom) from += n;
      to += n;
    }
    md->procFrom = (uint16_t)from;
    md->procTo = (uint16_t)to;
  }
  for (k = 0; k < vm->procCount; k++) { /* lines */
    uint8_t *lines;
    if (!c->procDefs[k].packed || c->procDefs[k].defined == 2) continue;
    rio_recordHead(c, k, h);
    lines = (uint8_t *)rio_recordUnits(c, k) + ((h[1] * 4u + 7u) & ~7u);
    for (j = 0; j < h[2]; j++) {
      if (c->poolCap - c->poolUsed < 4) rio_FAIL_FULL(, rio_Table_room, "out of compiler memory");
      memcpy(e, lines + j * 4, 4);
      e[0] = (uint16_t)(e[0] + instr);
      c->poolCap -= 4;
      memcpy(c->pool + c->poolCap, e, 4);
      c->lineCount++;
    }
    instr += h[0];
  }
  for (k = 0; k < vm->procCount; k++) { /* their units, together at the top (oldest highest) */
    uint32_t *u;
    if (!c->procDefs[k].packed || c->procDefs[k].defined == 2) continue;
    rio_recordHead(c, k, h);
    u = rio_recordUnits(c, k);
    w -= h[1] * 4u;
    memmove(w, u, h[1] * 4u);
    c->procDefs[k].end = h[1]; /* (its units, for now) */
    block += h[1];
  }
  if (top + block > 65535) rio_FAIL(, "the program's code is too long"); /* (pcs are 16 bits) */
  memmove(units + top, w, block * 4u);
  for (i = top, j = top + block; i + 1 < j; i++, j--) { uint32_t t = units[i]; units[i] = units[j - 1]; units[j - 1] = t; }
  for (k = 0, pos = top; k < vm->procCount; k++) {
    rio_ProcDef *p = &c->procDefs[k];
    uint32_t n = p->packed && p->defined != 2 ? p->end : 0, at;
    for (i = pos, j = pos + n; i + 1 < j; i++, j--) { uint32_t t = units[i]; units[i] = units[j - 1]; units[j - 1] = t; }
    p->entry = (uint16_t)pos;
    p->end = (uint16_t)(pos + n);
    for (at = pos; at < pos + n;) { /* (its wide jumps: from the program's start) */
      uint32_t len = rio_unitsAt(units, at, pos + n);
      if (len > 1) {
        rio_Instr in;
        memcpy(&in, units + at, sizeof in);
        if (rio_isJump(in.op)) in.c = (uint16_t)(in.c + pos), memcpy(units + at, &in, sizeof in);
      }
      at += len;
    }
    pos += n;
  }
  vm->codeLen = vm->framedAt = pos;
  c->storeBytes = 0;
}

/* Procs nothing can call are left out (docs/spec/host.md#unused-procs): a library's whole surface
   compiles, and an app keeps the code of what it uses. What runs is top-level code, the procs the host can
   look up (rio_isHostName), and procs used as values (or declared callbacks); then whatever they call, and
   so on. Callees come before their callers in the code (declared before use, no recursion), so a pass back
   to front finds nearly all of them; passes repeat until none is new. A dropped proc keeps its number
   (proc values and the host hold numbers), its code empty; its frame is given no room (rio_placeFrames).
   Jumps, calls, procs, modules and the line table are renumbered. Not in a REPL (what's typed next may
   call anything). The cuts, (start, new start, length) each, sorted, go in the slot map, done with until
   frames are shared; without room for them, nothing is dropped. */
static uint32_t rio_afterCuts(const uint16_t *cuts, int count, uint32_t pc) {
  int lo = 0, hi = count;
  while (lo < hi) { /* (the first cut starting past pc) */
    int m = (lo + hi) / 2;
    if (cuts[3 * m] <= pc) lo = m + 1;
    else hi = m;
  }
  if (!lo) return pc;
  lo--;
  if (pc < (uint32_t)cuts[3 * lo] + cuts[3 * lo + 2]) return cuts[3 * lo + 1]; /* (inside it: where it was) */
  return pc - ((uint32_t)cuts[3 * lo] - cuts[3 * lo + 1]) - cuts[3 * lo + 2];
}

static void rio_dropUnused(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  uint16_t *cuts = c->slotMap;
  uint32_t n = vm->codeLen, pc, to, removed = 0, i, w;
  int k, j, changed, count = 0;
  c->codeHigh = n;
  if (vm->inRepl || !vm->procCount) return;
  for (k = 0; k < vm->procCount; k++) c->procDefs[k].defined = c->procDefs[k].usedAsValue ? 1 : 2; /* (2: not called yet) */
  for (k = 0; k < c->symCount; k++)
    if (c->syms[k].kind == rio_SymKind_proc && rio_isHostName(c, &c->syms[k])) c->procDefs[c->syms[k].value].defined = 1;
  if (c->packing) { /* (procs packed as they ended: called from the top-level code, then from the ones called) */
    for (pc = 0; pc < n; pc++)
      if (vm->code[pc].op == rio_Op_call && c->procDefs[vm->code[pc].c].defined == 2) c->procDefs[vm->code[pc].c].defined = 1;
    do {
      changed = 0;
      for (k = vm->procCount - 1; k >= 0; k--) {
        uint32_t at = 0, len;
        rio_Instr in;
        if (!c->procDefs[k].packed || c->procDefs[k].defined != 1) continue;
        for (len = rio_packedLen(c, k); at < len;) {
          at += rio_packedAt1(rio_recordUnits(c, k), at, len, &in);
          if (in.op == rio_Op_call && c->procDefs[in.c].defined == 2) c->procDefs[in.c].defined = 1, changed = 1;
        }
      }
    } while (changed && !rio_failed(vm));
    for (k = 0; k < vm->procCount; k++)
      if (rio_uncalled(vm, k) && c->procDefs[k].defined == 1 && !c->procDefs[k].packed && c->procDefs[k].entry == c->procDefs[k].end) rio_FAIL_FULL(, rio_Table_dropped, "a dropped proc called");
    rio_surveyReach(vm);
    for (k = 0; k < vm->procCount && k < 1024; k++) /* (the room their big locals had: given back by compiling again) */
      if (c->procDefs[k].defined == 2 && c->procDefs[k].bigBytes && !vm->skipBig) {
        vm->dropBig[k / 32] |= 1u << (k % 32);
        vm->droppedBig += c->procDefs[k].bigBytes;
      }
    return;
  }
  do { /* each call from code that runs (the procs that may be dropped are in the code's order) */
    changed = 0;
    for (pc = n, j = vm->procCount - 1; pc-- > 0;) {
      rio_ProcDef *callee;
      if (vm->code[pc].op != rio_Op_call) continue;
      while (j >= 0 && (c->procDefs[j].usedAsValue || c->procDefs[j].entry > pc)) j--;
      if (j >= 0 && pc < c->procDefs[j].end && c->procDefs[j].defined == 2) continue; /* (in one not called yet) */
      callee = &c->procDefs[vm->code[pc].c];
      if (callee->defined == 2) callee->defined = 1, changed = 1;
    }
  } while (changed && !rio_failed(vm));
  for (k = 0; k < vm->procCount; k++) /* (one compiled without its code, as a hint had it, called after all: again, keeping them) */
    if (rio_uncalled(vm, k) && c->procDefs[k].defined == 1 && c->procDefs[k].entry == c->procDefs[k].end) rio_FAIL_FULL(, rio_Table_dropped, "a dropped proc called"); /* (its code dropped: a callback's kept) */
  rio_surveyReach(vm);
  for (k = 0; k < vm->procCount; k++) count += c->procDefs[k].defined == 2;
  if (!count && c->surveyed) rio_surveySame(vm, "reached instructions", -1, vm->survey->reachedInstrs, vm->codeLen);
  if (!count || rio_failed(vm)) return;
  for (k = 0; k < vm->procCount && k < 1024; k++) /* (the room their big locals had: given back by compiling again) */
    if (c->procDefs[k].defined == 2 && c->procDefs[k].bigBytes && !vm->skipBig) {
      vm->dropBig[k / 32] |= 1u << (k % 32);
      vm->droppedBig += c->procDefs[k].bigBytes;
    }
  if ((uint32_t)count * 3 > c->limits.slots) { /* (no room for the cuts: all kept) */
    for (k = 0; k < vm->procCount; k++) c->procDefs[k].defined = 1;
    return;
  }
  for (k = 0, j = 0; k < vm->procCount; k++) { /* the cuts: each one's code, and the jump around it */
    rio_ProcDef *p = &c->procDefs[k];
    uint32_t start = p->entry;
    if (p->defined != 2) continue;
    if (start && vm->code[start - 1].op == rio_Op_jmp && vm->code[start - 1].c == p->end) start--;
    cuts[3 * j] = (uint16_t)start;
    cuts[3 * j + 1] = (uint16_t)(start - removed);
    cuts[3 * j + 2] = (uint16_t)(p->end - start);
    removed += p->end - start;
    j++;
  }
  for (pc = 0, to = 0, j = 0; pc < n;) { /* the code, closed up */
    if (j < count && pc == cuts[3 * j]) {
      pc += cuts[3 * j + 2];
      j++;
      continue;
    }
    vm->code[to++] = vm->code[pc++];
  }
  vm->codeLen = to;
  for (i = 0; i < to; i++) { /* jumps and calls (calls name their proc's entry, while compiling) */
    rio_Instr *in = &vm->code[i];
    if (in->op != rio_Op_data && rio_isJump(in->op)) in->c = (uint16_t)rio_afterCuts(cuts, count, in->c); /* (calls name procs by number: as they are) */
  }
  for (k = 0; k < vm->procCount; k++) {
    rio_ProcDef *p = &c->procDefs[k];
    p->entry = (uint16_t)rio_afterCuts(cuts, count, p->entry);
    p->end = (uint16_t)rio_afterCuts(cuts, count, p->end);
  }
  for (k = 0; k < c->moduleCount; k++) {
    c->modules[k].codeStart = (uint16_t)rio_afterCuts(cuts, count, c->modules[k].codeStart);
    c->modules[k].codeEnd = (uint16_t)rio_afterCuts(cuts, count, c->modules[k].codeEnd);
  }
  for (i = 0, w = 0; i < c->lineCount; i++) { /* the line table (oldest at the top): an entry whose code all
                                                 went gives way to the next, at the same place */
    uint16_t entry[2], last[2];
    memcpy(entry, c->pool + c->lineTableTop - 4 * (i + 1), 4);
    entry[0] = (uint16_t)rio_afterCuts(cuts, count, entry[0]);
    if (w) {
      memcpy(last, c->pool + c->lineTableTop - 4 * w, 4);
      if (last[0] == entry[0]) w--;
    }
    memcpy(c->pool + c->lineTableTop - 4 * (w + 1), entry, 4);
    w++;
  }
  c->lineCount = w;
  c->poolCap = c->lineTableTop - 4 * w;
  if (c->surveyed) rio_surveySame(vm, "reached instructions", -1, vm->survey->reachedInstrs, vm->codeLen);
}

static void rio_finish(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  rio_Val *R = (rio_Val *)vm->mem;
  rio_Export *x;
  uint32_t depth, firstFree;
  uint32_t i, n = 0, p, exportsAt, linesAt, procsAt, modulesAt, size, base, lineSize, codeSize = 0, codeAt = 0;
  uint32_t moduleCount = (uint32_t)(c->moduleCount - 2) * (c->packing ? 2u : 1u), fileNamesAt; /* (packed procs: a range of its top-level code, then of its procs) */
  int k;
  rio_dropUnused(vm);
  if (rio_failed(vm)) return;
  depth = rio_shareFrames(vm);
  rio_surveyFrames(vm, depth);
  if (rio_failed(vm)) return;
  firstFree = vm->constCap * 4; /* after sharing, slots start right after the constants */
  rio_noteCompile(vm);
  rio_pack(vm); /* (into the run form: rio_codeFrames) */
  c->freeSlot = c->slotHigh;
  vm->callStackAt = (uint32_t)rio_allocSlots(vm, 2 * (depth + 1)) * 4; /* the return stack: the longest chain of calls (each: where it returns, its caller's frame) */
  vm->freeAt = c->slotHigh * 4;
  /* the block, built in the pool after the strings: exported names, then module file names */
  p = c->poolUsed;
  for (k = 0; k < c->symCount; k++) {
    rio_Symbol *y = &c->syms[k];
    if (!rio_isHostName(c, y)) continue;
    if (y->nameLen > c->poolCap - p) rio_FAIL_FULL(, rio_Table_room, "out of compiler memory");
    memcpy(c->pool + p, c->names + y->name, y->nameLen);
    p += y->nameLen;
    n++;
  }
  fileNamesAt = p;
  for (k = 2; k < c->moduleCount; k++) {
    uint32_t len = (uint32_t)strlen(c->names + c->modules[k].file) + 1;
    if (len > c->poolCap - p) rio_FAIL_FULL(, rio_Table_room, "out of compiler memory");
    memcpy(c->pool + p, c->names + c->modules[k].file, len);
    p += len;
  }
  { /* the line table was written top-down: reverse it in place so it ascends by pc */
    uint8_t *a = c->pool + c->poolCap, *z = c->pool + c->lineTableTop - 4, t[4];
    for (; a < z; a += 4, z -= 4) {
      memcpy(t, a, 4);
      memcpy(a, z, 4);
      memcpy(z, t, 4);
    }
  }
  lineSize = rio_packLines(c);
  /* block layout: strings and names | exports | pc->line table | per-proc table | modules */
  exportsAt = rio_align4(p);
  linesAt = exportsAt + n * (uint32_t)sizeof(rio_Export);
  procsAt = rio_align4(linesAt + lineSize);
  modulesAt = rio_align4(procsAt + (uint32_t)vm->procCount * (uint32_t)sizeof(rio_Proc));
  size = modulesAt + moduleCount * (uint32_t)sizeof(rio_ModuleCode);
  if (linesAt > c->poolCap || size > c->lineTableTop) rio_FAIL_FULL(, rio_Table_room, "out of compiler memory");
  if (vm->top < size || ((vm->top - size) & ~3u) < c->slotHigh * 4) rio_FAIL(, "out of memory");
  base = (vm->top - size) & ~3u;
  if (vm->code == c->scratchCode) { /* the code lives in mem: just below the block */
    codeSize = vm->codeLen * 4u; /* (units) */
    if (base < codeSize || ((base - codeSize) & ~7u) < c->slotHigh * 4) rio_FAIL(, "out of memory");
    codeAt = (base - codeSize) & ~7u;
  }
  x = (rio_Export *)(void *)(c->pool + exportsAt);
  p = c->poolUsed;
  for (k = 0; k < c->symCount; k++) {
    rio_Symbol *y = &c->syms[k];
    if (!rio_isHostName(c, y)) continue;
    x->nameAt = base + p;
    x->nameLen = y->nameLen;
    x->kind = y->kind;
    x->pad = 0;
    x->value = y->value;
    p += y->nameLen;
    x++;
  }
  memmove(c->pool + linesAt, c->pool + c->poolCap, lineSize); /* lines go right after the exports */
  for (i = 1; i < vm->constCap; i++) /* strings: pool offsets become addresses (starting data's too) */
    if (rio_bitGet(c->constIsString, i)) R[i].u = base + (R[i].u & 0x7FFFFFFFu);
  for (k = 0; k < vm->procCount; k++) rio_fillRuntimeProc(vm, (rio_Proc *)(void *)(c->pool + procsAt) + k, k);
  for (k = 2, p = fileNamesAt; k < c->moduleCount; k++) {
    rio_ModuleCode *m = (rio_ModuleCode *)(void *)(c->pool + modulesAt) + (k - 2) * (c->packing ? 2 : 1);
    m->start = c->modules[k].codeStart;
    m->end = c->modules[k].codeEnd;
    m->fileAt = base + p;
    if (c->packing) {
      m[1].start = c->modules[k].procFrom;
      m[1].end = c->modules[k].procTo;
      m[1].fileAt = base + p;
    }
    p += (uint32_t)strlen(c->names + c->modules[k].file) + 1;
  }
  vm->modulesAt = base + modulesAt;
  vm->moduleCount = moduleCount;
  vm->exportsAt = base + exportsAt;
  vm->exportCount = n;
  vm->top = base;
  vm->linesAt = base + linesAt;
  vm->linesSize = lineSize;
  vm->lineCachePos = vm->lineCachePc = vm->lineCacheLine = 0;
  vm->procs = (rio_Proc *)(void *)(vm->mem + base + procsAt);
  if (vm->usage) { /* where the memory goes, running */
    rio_Usage *u = vm->usage;
    u->consts = vm->constCount * 4; /* (starting data, after them, counts as data) */
    u->code = codeSize;
    u->tables = size;
    u->free = (codeAt ? codeAt : base) - c->slotHigh * 4;
    u->data = vm->memSize - u->consts - u->code - u->tables - u->free;
  }
  /* Nothing in c is read after this: the moves and the zeroing may overwrite it (so what's needed of it is
     read first). Both regions move within mem when scratch is overlaid on it, maybe onto c or each
     other's source: the one that wouldn't write over the other's source goes first. */
  if (codeAt) {
    uint8_t *from = (uint8_t *)c->scratchCode, *to = vm->mem + codeAt, *pool = c->pool, *block = vm->mem + base;
    int codeOverPool = to < pool + size && pool < to + codeSize, blockOverCode = block < from + codeSize && from < block + size;
    if (codeOverPool && blockOverCode) rio_FAIL(, "out of memory"); /* (neither can go first) */
    if (codeOverPool) {
      memmove(block, pool, size);
      memmove(to, from, codeSize);
    } else {
      memmove(to, from, codeSize);
      memmove(block, pool, size);
    }
    vm->code = (rio_Instr *)(void *)to;
    vm->codeCap = vm->codeLen;
    vm->top = codeAt;
  } else memmove(vm->mem + base, c->pool, size);
  memset(vm->mem + firstFree, 0, (codeAt ? codeAt : base) - firstFree);
  if (codeAt) memset(vm->mem + codeAt + codeSize, 0, base - codeAt - codeSize);
  memset(vm->mem + base + size, 0, vm->memSize - base - size);
}

/* ------------------------------------------------------------------ compiling */

static int rio_compileText(rio_Vm *vm, const char *src, uint32_t len, rio_SourceFn read, void *readData, void *scratch, uint32_t size,
                           const rio_Limits *lim);
static void rio_findUncalled(rio_Vm *vm);
/* what a try had (cap) and used: the next try's sizes come from them */
static void rio_noteUse(rio_Vm *vm, const rio_Compiler *c, rio_Limits *cap, rio_Limits *used) {
  *cap = c->limits;
  *used = c->high;
  used->types = (uint32_t)c->typeCount;
  used->fields = (uint32_t)c->fieldCount;
  used->procs = (uint32_t)vm->procCount;
  used->params = (uint32_t)c->paramCount;
  used->consts = vm->constCount;
  used->slots = c->slotHigh;
  used->modules = (uint32_t)c->moduleCount;
  used->code = (c->codeHigh ? c->codeHigh : vm->codeLen) + c->packedInstrs; /* (its instructions: the slots' map packs them too) */
}
/* A survey's records, when the host gave it none (pass one's own): at the top of the pool, as the window
   is, a record for each proc the table holds and four callees each. They last till the next compile starts */
static void rio_carveRecords(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  rio_Survey *s = vm->survey;
  uint32_t n = c->limits.procs, bytes = (n * (uint32_t)sizeof(rio_SurveyProc) + n * 4 * 2 + 7) & ~7u;
  if (bytes + 4096 > c->poolCap) return; /* (no room: not made, the room full) */
  c->poolCap = c->lineTableTop = c->poolCap - bytes;
  s->procs = (rio_SurveyProc *)(void *)(c->pool + c->poolCap);
  s->procCap = n;
  s->calls = (uint16_t *)(void *)(s->procs + n);
  s->callCap = n * 4;
}

/* The program read to its end with the compiler started (on scratch, or mem below `below`), with the
   counting sink (a survey's) or the real one: 0, or -1 if the compiler couldn't start */
static int rio_readProgram(rio_Vm *vm, const char *src, uint32_t len, rio_SourceFn read, void *readData, void *scratch, uint32_t size,
                           const rio_Limits *lim, uint32_t below, int counting) {
  rio_Compiler *c;
  if (rio_startCompiler(vm, scratch, size, lim, 0, below)) return -1;
  c = vm->compiler;
  c->counting = (uint8_t)counting;
  c->surveyed = (uint8_t)(!counting && !vm->checking && vm->survey && vm->survey->made); /* (the survey just made: checked) */
  c->packing = (uint8_t)(!counting && vm->packProcs && !scratch && !vm->checking && !vm->inRepl && vm->code == c->scratchCode); /* (plans/packed-procs.md) */
  c->storeBytes = c->packedInstrs = 0;
  if (read || vm->sourceWindow) rio_carveWindow(vm); /* (a text read a part at a time: this one, or a loader's) */
  if (counting && !vm->survey->procs) rio_carveRecords(vm);
  rio_setupCompiler(vm, 1);
  c->text.src = src;
  c->text.len = len;
  c->text.read = read;
  c->text.readData = readData;
  rio_readFrom(vm, 0, 0, 1);
  if (!rio_failed(vm)) {
    if (c->autoSourceCount) rio_openAutoImports(vm); /* (each compiled before the main source starts) */
    else {
      rio_lex(vm, &c->peek);
      rio_next(vm);
    }
    if (!rio_failed(vm)) rio_compileAll(vm);
  }
  if (!rio_failed(vm)) rio_emit(vm, rio_Op_halt, 0, 0, 0);
  return 0;
}

/* The survey (vm->survey), before a compile: the program read with the counting sink, as the compile
   will read it. Nothing of it is reported or kept but the survey: the compile starts afresh */
/* (into s: vm->survey's, or pass one's own, its records carved in the compiler's room when it has no arrays;
   returns the table that filled, if one did: rio_Table_) */
static int rio_surveyProgram(rio_Vm *vm, rio_Survey *s, const char *src, uint32_t len, rio_SourceFn read, void *readData, void *scratch,
                             uint32_t size, const rio_Limits *lim, uint32_t below) {
  rio_Survey *was = vm->survey;
  rio_ErrorFn fn = vm->errorFn;
  int quiet = vm->retryQuiet, full = 0;
  vm->survey = s;
  s->made = 0;
  s->callCount = s->checked = 0;
  s->differs[0] = 0;
  s->differsProc = -1;
  vm->errorFn = 0;
  if (!rio_readProgram(vm, src, len, read, readData, scratch, size, lim, below, 1)) {
    rio_surveyUse(vm, s);
    if (!rio_failed(vm)) rio_surveyFinish(vm);
    full = vm->compiler->full;
  } else full = 0xff; /* (no room for the tables) */
  vm->survey = was;
  vm->errorFn = fn;
  vm->retryQuiet = quiet;
  vm->errorKind = rio_ErrorKind_none;
  vm->errorText[0] = 0;
  vm->compiler = 0;
  return s->made ? 0 : full;
}

/* where the compiler's room in mem ends: below a source in mem itself, up in what stays zero until the
   program runs (the program's layout takes that memory back once compiling is done); 0: mem's end */
static uint32_t rio_roomBelow(rio_Vm *vm, const char *src, void *scratch) {
  uint32_t below;
  if (scratch || src < (const char *)vm->mem || src >= (const char *)vm->mem + vm->memSize) return 0;
  below = (uint32_t)(src - (const char *)vm->mem) & ~15u;
  return below ? below : 16; /* (no room at all: an error, starting) */
}

/* ------------------------------------------------------------------ the layout (plans/two-pass-compiler.md, step 4) */

static void rio_grownLimits(rio_Limits *next, const rio_Limits *cap, const rio_Limits *used, int full);
static uint32_t *rio_tableOf(rio_Limits *l, int t);

/* the length of a text read a part at a time: where a read of a byte first gets none (a few reads) */
static uint32_t rio_textLength(rio_SourceFn read, void *readData) {
  uint32_t lo = 0, hi = 4096; /* (a byte at lo; none at hi, once found) */
  char b;
  while (hi < 0x40000000u && read(readData, &b, hi, 1) > 0) lo = hi, hi *= 2;
  while (hi - lo > 1) {
    uint32_t m = lo + (hi - lo) / 2;
    if (read(readData, &b, m, 1) > 0) lo = m;
    else hi = m;
  }
  return hi;
}

/* pass one's tables, at first: three quarters of its room (the rest for strings: it keeps no code or line
   entries but a statement's), shared out as for a check, which takes in a host's modules too (more types,
   fields and params a name, and modules: a file's a few dozen bytes) */
static void rio_surveyLimits(rio_Limits *l, uint32_t room) {
  uint32_t k;
  for (k = room; k > 4096; k -= k / 16) {
    *l = rio_limitsFor(k);
    l->code = 256;
    l->types = l->symbols / 3;
    l->procs = l->symbols / 2;
    l->fields = l->symbols * 3 / 4;
    l->params = l->symbols * 3 / 2;
    l->nameBytes = rio_clamp(l->symbols * 10, 512, 65535);
    l->modules = rio_clamp(l->symbols / 8, 8, 1024);
    if (l->slots < l->consts + 1024) l->slots = l->consts + 1024;
    if (l->consts * 4 + rio_layout(0, l, 1) + l->procs * ((uint32_t)sizeof(rio_SurveyProc) + 8) <= room / 4 * 3) return;
  }
}

/* the string pool's room with tables l, carved as rio_startCompiler carves them (0: they don't fit) */
static uint32_t rio_poolRoom(rio_Vm *vm, uint8_t *scratch, uint32_t size, uint32_t below, const rio_Limits *l) {
  uint32_t pad, used = rio_layout(0, l, 1) + 16;
  if (!scratch) { /* (in mem: above the constants) */
    if (!below || below > vm->memSize) below = vm->memSize;
    if (l->consts * 4 + 1024 > below) return 0;
    scratch = vm->mem + l->consts * 4;
    size = below - l->consts * 4;
  }
  pad = (uint32_t)((16 - ((uintptr_t)scratch & 15)) & 15);
  return size > pad + used + 64 ? (size - pad - used) & ~3u : 0;
}

/* Pass one, then the layout: the compile's tables exactly as the survey filled them, the procs nothing
   reaches left out (their bodies passed over: skipBig), and the code's room known before the compile,
   its procs packed as they end (plans/packed-procs.md) only when they won't fit otherwise. The survey's
   tables are a compile's first sizes, a table filling grown, as tries grow them; its records go in its
   own room. 0, with *exact; 1 if the program won't fit even packed (*needs: how many bytes more, about);
   -1 if there's no survey (an error in the program, which the compile then reports, or no room) */
static int rio_layoutProgram(rio_Vm *vm, const char *src, uint32_t len, rio_SourceFn read, void *readData, void *scratch,
                             uint32_t size, rio_Limits *exact, uint32_t *needs) {
  rio_Survey s;
  rio_Limits grow, last; /* (the next survey's tables, and the last that started's) */
  const rio_Limits *keep = vm->retryLimits;
  uint32_t below = rio_roomBelow(vm, src, scratch), shift, k, n, codeNeed, poolNeed, procInstrs = 0, procMost = 0, records = 0;
  uint32_t window = vm->sourceWindow ? (vm->sourceWindow + 3) & ~3u : 2048, room;
  int full, tries, skip, again = 0;
  uint32_t *table;
  uint32_t total = read ? rio_textLength(read, readData) : len; /* (how far the survey got, against it, sizes its tables again) */
  rio_surveyLimits(&grow, scratch ? size : below ? below : vm->memSize);
  vm->retryLimits = &grow;
  for (tries = 0; tries < 8; tries++) {
    memset(&s, 0, sizeof s);
    full = rio_surveyProgram(vm, &s, src, len, read, readData, (uint8_t *)scratch, size, 0, below);
    if (full != 0xff) last = s.cap;
    if (!s.made && full == 0xff && tries && tries < 7) { /* (no room for the tables grown so: grown half as much) */
      uint32_t t;
      for (t = rio_Table_symbols; t <= rio_Table_modules; t++) {
        uint32_t *g = rio_tableOf(&grow, (int)t), was = *rio_tableOf(&last, (int)t);
        if (*g > was) *g = was + (*g - was) / 2;
      }
      continue;
    }
    if (!s.made && (!full || full == 0xff || tries == 7)) break; /* (an error in the program, or no room) */
    if (!s.made) { /* (the room for strings filled: the tables as used; a table: every table as the part read used them, for
                      all of it, by how far it got through the main source, that one at least twice as big) */
      uint32_t t, *was, got = s.stoppedAt ? s.stoppedAt : 1, all = s.stoppedAt && total > got * 2 ? total : got * 2; /* (stopped in another
                                                                                                         file: twice as much) */
      if (full == rio_Table_room && s.procCount) { /* (read to the end, no room for its records: the tables as it used them) */
        grow = s.used;
        grow.code = s.cap.code;
        if (grow.consts < 16) grow.consts = 16;
        grow.slots = s.used.slots - (s.cap.consts - grow.consts); /* (slots count from the constants' end) */
        if (grow.slots < grow.consts + 1024) grow.slots = grow.consts + 1024;
      } else if (full == rio_Table_room) rio_grownLimits(&grow, &s.cap, &s.used, full);
      else if (!rio_tableOf(&grow, full)) break;
      else
        for (t = rio_Table_symbols; t <= rio_Table_modules; t++) {
          uint64_t want = (uint64_t)*rio_tableOf(&s.used, (int)t) * all / got + 16;
          table = rio_tableOf(&grow, (int)t);
          was = rio_tableOf(&s.cap, (int)t);
          if ((int)t == full && want < *was * 2ull) want = *was * 2ull;
          *table = want > *was ? (want > 65535 ? 65535 : (uint32_t)want) : *was;
        }
      continue;
    }
    /* code names slots counted from the constants' end while it's compiled: fewer constants move them all
       down, alike, which changes nothing but what's past rio_SLOTS_END (reached by address): surveyed
       again with the constants exactly, then */
    if (s.used.slots * 4 >= rio_SLOTS_END && s.cap.consts != s.used.consts && !again++) {
      grow = s.cap;
      grow.consts = s.used.consts < 16 ? 16 : s.used.consts;
      grow.slots = s.cap.slots - (s.cap.consts - grow.consts);
      vm->retryLimits = &grow;
      continue;
    }
    break;
  }
  vm->retryLimits = keep;
  if (!s.made) return -1;
  n = s.procCount;
  /* what's written: the procs reached, and of the rest only the jump around each (skipBig: the first 1024) */
  skip = !vm->inRepl && n <= 1024;
  memset(vm->dropBig, 0, sizeof vm->dropBig);
  codeNeed = s.instrs;
  poolNeed = s.strings + s.lines * 4;
  for (k = 0; k < n; k++) {
    const rio_SurveyProc *p = &s.procs[k];
    if (p->flags & rio_SurveyFlag_reached) {
      procInstrs += p->instrs;
      if (p->instrs > procMost) procMost = p->instrs;
      records += ((p->units * 4u + 7u) & ~7u) + ((p->lines * 4u + 7u) & ~7u) + 8u; /* (rio_packProc's) */
    } else if (skip) {
      vm->dropBig[k / 32] |= 1u << (k % 32);
      codeNeed -= p->instrs;
      poolNeed -= p->strings + p->lines * 4u;
    }
  }
  vm->skipBig = skip && s.reached < n;
  /* the tables, exactly */
  *exact = s.used;
  exact->consts = s.used.consts < 16 ? 16 : s.used.consts;
  shift = s.cap.consts - exact->consts;
  exact->slots = s.used.slots - shift + 2 * (s.depth + 1); /* (and finishing: the return stack, after the frames) */
  if (exact->slots < (codeNeed / 8 + 1) * 3 / 2 + 16) exact->slots = (codeNeed / 8 + 1) * 3 / 2 + 16; /* (finishing: packing the code's pcs) */
  if (exact->slots < (n - s.reached) * 3) exact->slots = (n - s.reached) * 3; /* (and the cuts, dropping what's unreached) */
  if (exact->slots < exact->consts + 64) exact->slots = exact->consts + 64;
  if (exact->slots > 65536) exact->slots = 65536;
  /* the pool: strings, the line table, the window, what a literal run or a proc packed borrows, and what
     finishing builds after the strings (the host's names, file names, the procs' and modules' tables) */
  poolNeed += s.scratchMost + n * (uint32_t)sizeof(rio_Proc) + s.used.modules * 80u + 512u;
  if (read || vm->sourceWindow) poolNeed += (window < 64 ? 64 : window) + 2 * rio_TOKEN_MOST + rio_KEEP_BYTES;
  if (vm->hostCode) { /* (the code in the host's buffer) */
    exact->code = 0;
    room = rio_poolRoom(vm, (uint8_t *)scratch, size, below, exact);
    if (room >= poolNeed) return 0;
    *needs = poolNeed - room;
    return 1;
  }
  exact->code = codeNeed; /* the code's room: all of it as written */
  room = rio_poolRoom(vm, (uint8_t *)scratch, size, below, exact);
  if (room >= poolNeed && codeNeed <= 65535) return 0;
  if (!scratch) { /* or, with procs packed as they end, top-level code and the biggest proc, the rest packed */
    exact->code = codeNeed - procInstrs + procMost;
    room = rio_poolRoom(vm, (uint8_t *)scratch, size, below, exact);
    if (room >= poolNeed + records) {
      vm->packProcs = 1;
      return 0;
    }
    *needs = poolNeed + records - room;
  } else *needs = poolNeed - room;
  vm->skipBig = 0;
  memset(vm->dropBig, 0, sizeof vm->dropBig);
  return 1;
}

static int rio_compileOnce(rio_Vm *vm, const char *src, uint32_t len, rio_SourceFn read, void *readData, void *scratch, uint32_t size,
                           const rio_Limits *lim, uint8_t *full, rio_Limits *cap, rio_Limits *used) {
  int inMem = !scratch;
  rio_Compiler *c;
  /* a source in mem itself: up in what stays zero until the program runs, with the compiler's room ending
     below it (the program's layout takes that memory back once compiling is done) */
  uint32_t below = 0;
  if (inMem && src >= (const char *)vm->mem && src < (const char *)vm->mem + vm->memSize && !(below = (uint32_t)(src - (const char *)vm->mem) & ~15u))
    below = 16; /* (no room at all: an error, below) */
  *full = 0;
#ifdef rio_SURVEY_CHECK /* (a test build: every compile surveyed and checked) */
  {
    static rio_SurveyProc procs[8192];
    static uint16_t calls[65535];
    static rio_Survey survey;
    if (!vm->survey) {
      survey.procs = procs;
      survey.procCap = sizeof procs / sizeof procs[0];
      survey.calls = calls;
      survey.callCap = sizeof calls / sizeof calls[0];
      vm->survey = &survey;
    }
  }
#endif
  if (vm->survey && !vm->checking) rio_surveyProgram(vm, vm->survey, src, len, read, readData, scratch, size, lim, below);
  if (rio_readProgram(vm, src, len, read, readData, scratch, size, lim, below, 0)) {
    *full = 0xff; /* (no room for these tables: nothing compiled, nothing reported) */
    return -1;
  }
  c = vm->compiler;
  rio_surveyTables(vm);
  *full = rio_failed(vm) ? c->full : 0;
  if (vm->checking && vm->calls && !rio_failed(vm)) rio_findUncalled(vm);
  if (*full || vm->checking) rio_noteUse(vm, c, cap, used); /* (what this try had and used: the next is sized from them; a check's, exactly) */
  if (!rio_failed(vm) && !vm->checking) {
    rio_finish(vm);
    if (rio_failed(vm) && !*full) *full = c->full; /* (a hint's procs found called, as finishing finds: again; its tables are there still: it fails before moving them) */
    if (rio_failed(vm) && *full == rio_Table_room && vm->retryAllowed) { /* (finishing out of room, as a big app's can be: tried
                                                                            again as the compile's own room filling is, its use noted,
                                                                            not reported yet) */
      rio_noteUse(vm, c, cap, used);
      vm->retryQuiet = 1;
    }
  }
  if (vm->errorKind != rio_ErrorKind_none) { /* (not c->failed: rio_finish's moves may have written over c, overlaid
                                              on mem; it fails, if it does, before them) */
    rio_noteCompile(vm); /* (how far it got: the compiler's tables are still there) */
    if (inMem) vm->compiler = 0;
    return -1;
  }
  if (inMem) vm->compiler = 0; /* (overwritten by the program's memory) */
  if (vm->checking) return 0;
  vm->ready = 1;
  if (vm->jitHook) vm->jitHook(vm);
  return 0;
}

int rio_check(rio_Vm *vm, const char *src, uint32_t len, rio_SourceFn read, void *readData, void *scratch, uint32_t size) {
  int r;
  if (!scratch) {
    rio_setError(vm, rio_ErrorKind_compile, 0, 0, 0, "a check needs scratch of its own");
    return -1;
  }
  vm->checking = 1;
  r = rio_compileText(vm, src, len, read, readData, scratch, size, 0);
  vm->checking = 0;
  return r;
}

void rio_checkMainDeclsOnly(rio_Vm *vm, int on) { vm->mainDeclsOnly = on; }

void rio_trackUsage(rio_Vm *vm, rio_Usage *usage) { vm->usage = usage; }

/* a line of the usage text: name, used of cap, and the percent */
static int rio_usageLine(char *out, int n, int cap, const char *name, uint32_t used, uint32_t of) {
  char line[96];
  int k = rio_appendText(line, 0, "  ");
  k = rio_appendText(line, k, name);
  while (k < 18) line[k++] = ' ';
  k += rio_formatInt(line + k, (int32_t)used);
  k = rio_appendText(line, k, " of ");
  k += rio_formatInt(line + k, (int32_t)of);
  k = rio_appendText(line, k, ": ");
  k += rio_formatInt(line + k, of ? (int32_t)((uint64_t)used * 100 / of) : 0);
  k = rio_appendText(line, k, "%\n");
  if (n + k >= cap) return n;
  memcpy(out + n, line, (size_t)k);
  return n + k;
}

static int rio_usageBytes(char *out, int n, int cap, const char *name, uint32_t bytes) {
  char line[96];
  int k = rio_appendText(line, 0, "  ");
  k = rio_appendText(line, k, name);
  while (k < 18) line[k++] = ' ';
  k += rio_formatInt(line + k, (int32_t)bytes);
  k = rio_appendText(line, k, " bytes\n");
  if (n + k >= cap) return n;
  memcpy(out + n, line, (size_t)k);
  return n + k;
}

int rio_usageText(const rio_Usage *u, char *out, int cap) {
  int n = 0;
  if (cap < 1) return 0;
  n = rio_usageBytes(out, n, cap, "compiler room", u->room);
  if (u->source) n = rio_usageBytes(out, n, cap, "source in mem", u->source);
  if (u->window) n = rio_usageBytes(out, n, cap, "source window", u->window);
  n = rio_usageLine(out, n, cap, "symbols", u->used.symbols, u->cap.symbols);
  n = rio_usageLine(out, n, cap, "names", u->used.nameBytes, u->cap.nameBytes);
  n = rio_usageLine(out, n, cap, "types", u->used.types, u->cap.types);
  n = rio_usageLine(out, n, cap, "fields", u->used.fields, u->cap.fields);
  n = rio_usageLine(out, n, cap, "procs", u->used.procs, u->cap.procs);
  n = rio_usageLine(out, n, cap, "params", u->used.params, u->cap.params);
  n = rio_usageLine(out, n, cap, "constants", u->used.consts, u->cap.consts);
  n = rio_usageLine(out, n, cap, "slots", u->used.slots, u->cap.slots);
  n = rio_usageLine(out, n, cap, "nesting", u->used.blocks, u->cap.blocks);
  n = rio_usageLine(out, n, cap, "expression", u->used.exprDepth, u->cap.exprDepth);
  n = rio_usageLine(out, n, cap, "modules", u->used.modules, u->cap.modules);
  if (u->cap.code) n = rio_usageLine(out, n, cap, "instructions", u->used.code, u->cap.code);
  n = rio_usageLine(out, n, cap, "string pool", u->strings, u->stringCap);
  if (u->wanted) { /* (what didn't fit) */
    n = rio_usageBytes(out, n, cap, "big value", u->wanted);
    n = rio_usageBytes(out, n, cap, "room for it", u->left);
  }
  if (u->droppedProcs) { /* (procs nothing calls: left out, instructions and all) */
    char line[96];
    int k = rio_appendText(line, 0, "  unused procs");
    while (k < 18) line[k++] = ' ';
    k += rio_formatInt(line + k, (int32_t)u->droppedProcs);
    k = rio_appendText(line, k, " dropped (");
    k += rio_formatInt(line + k, (int32_t)u->droppedCode);
    k = rio_appendText(line, k, " instructions)\n");
    if (n + k < cap) {
      memcpy(out + n, line, (size_t)k);
      n += k;
    }
  }
  if (u->tables) { /* (compiled: where the memory goes, running) */
    n = rio_usageBytes(out, n, cap, "constants", u->consts);
    n = rio_usageBytes(out, n, cap, "data", u->data);
    if (u->code) n = rio_usageBytes(out, n, cap, "code", u->code);
    n = rio_usageBytes(out, n, cap, "strings, tables", u->tables);
    n = rio_usageBytes(out, n, cap, "free", u->free);
  }
  out[n] = 0;
  return n;
}

/* a table's next size: the one that filled, twice as big; the rest, half as big again as they were used, so
   a table hardly used gives its room to the one that filled (and to code and strings), down to half. A
   guess (the try stopped early, so the rest may need more than they'd used): it handles a program a little
   past its room; one far past it can go round in circles, and fails as it would have (Rio's ROADMAP: the
   tables sized from a check's exact counts) */
static uint32_t rio_nextCap(uint32_t cap, uint32_t used, int full) {
  uint32_t n;
  if (full) return cap * 2 > used * 2 ? cap * 2 : used * 2;
  n = used + used / 2 + 16;
  if (n < cap / 2) n = cap / 2;
  return n < cap ? n : cap;
}
/* a table's capacity in l, by its rio_Table_ (0: none, as for the room code and strings share) */
static uint32_t *rio_tableOf(rio_Limits *l, int t) {
  switch (t) {
  case rio_Table_symbols: return &l->symbols;
  case rio_Table_names: return &l->nameBytes;
  case rio_Table_types: return &l->types;
  case rio_Table_fields: return &l->fields;
  case rio_Table_procs: return &l->procs;
  case rio_Table_params: return &l->params;
  case rio_Table_consts: return &l->consts;
  case rio_Table_slots: return &l->slots;
  case rio_Table_blocks: return &l->blocks;
  case rio_Table_expr: return &l->exprDepth;
  case rio_Table_modules: return &l->modules;
  default: return 0;
  }
}
/* a check measuring the program: the procs nothing calls (none a host name or a proc value, none called
   from code that runs), from the calls it noted, into vm->dropBig; with any, skipBig: the compiles after
   drop their code as each ends (rio_endProc), so a library's procs a program doesn't use take no room */
static void rio_findUncalled(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  uint32_t live[32], i, from, to;
  int k, changed;
  if (vm->callCount > vm->callCap || vm->procCount > 1024) return; /* (too many: none dropped) */
  memset(live, 0, sizeof live);
  for (k = 0; k < vm->procCount; k++)
    if (c->procDefs[k].usedAsValue) live[k / 32] |= 1u << (k % 32);
  for (k = 0; k < c->symCount; k++)
    if (c->syms[k].kind == rio_SymKind_proc && rio_isHostName(c, &c->syms[k])) live[c->syms[k].value / 32] |= 1u << (c->syms[k].value % 32);
  do { /* (each call from code that runs) */
    changed = 0;
    for (i = 0; i < vm->callCount; i++) {
      from = vm->calls[2 * i];
      to = vm->calls[2 * i + 1];
      if ((from == 0xFFFF || live[from / 32] >> (from % 32) & 1) && !(live[to / 32] >> (to % 32) & 1)) live[to / 32] |= 1u << (to % 32), changed = 1;
    }
  } while (changed);
  for (k = 0; k < vm->procCount; k++)
    if (!(live[k / 32] >> (k % 32) & 1)) vm->dropBig[k / 32] |= 1u << (k % 32), vm->skipBig = 1;
}
/* a table's size from a check's exact count: an eighth more, and a little */
static uint32_t rio_exactCap(uint32_t used) { return used + used / 8 + 16; }
/* the program checked (a statement at a time, no code kept: the editor's check) in mem's room, which is
   free till it runs, to count what each of its tables needs: 0, with them in exact; -1 if the check
   failed (an error in the program, or no room), its errors not reported (it's compiled as before) */
static uint32_t rio_nextCap(uint32_t cap, uint32_t used, int full);
/* the next try's tables after one filled (full): it grown, the rest as much as each used, and a little */
static void rio_grownLimits(rio_Limits *next, const rio_Limits *cap, const rio_Limits *used, int full) {
  *next = *cap;
  next->symbols = rio_nextCap(cap->symbols, used->symbols, full == rio_Table_symbols);
  next->nameBytes = rio_nextCap(cap->nameBytes, used->nameBytes, full == rio_Table_names);
  next->types = rio_nextCap(cap->types, used->types, full == rio_Table_types);
  next->fields = rio_nextCap(cap->fields, used->fields, full == rio_Table_fields);
  next->procs = rio_nextCap(cap->procs, used->procs, full == rio_Table_procs);
  next->params = rio_nextCap(cap->params, used->params, full == rio_Table_params);
  next->consts = rio_nextCap(cap->consts, used->consts, full == rio_Table_consts);
  next->slots = full == rio_Table_slots ? cap->slots * 2 : cap->slots;
  next->blocks = full == rio_Table_blocks ? cap->blocks * 2 : cap->blocks;
  next->exprDepth = full == rio_Table_expr ? cap->exprDepth * 2 : cap->exprDepth;
  next->modules = full == rio_Table_modules ? cap->modules * 2 : cap->modules;
  next->code = 0;
  if (next->slots < next->consts + 1024) next->slots = next->consts + 1024;
  if (next->slots > 65536) next->slots = 65536;
  if (next->consts > 16384) next->consts = 16384;
}
static int rio_measure(rio_Vm *vm, const char *src, uint32_t len, rio_SourceFn read, void *readData, const rio_Limits *cap,
                       rio_Limits *exact) {
  rio_Limits checkCap, used;
  rio_ErrorFn fn = vm->errorFn;
  uint32_t memSize = vm->memSize, end = memSize, low = (cap->consts * 8 + 256 + 15) & ~15u; /* (room for twice the
    constants the compile had: no more, as a check's slots are counted after them) */
  uint8_t full = 0;
  uint32_t callBytes;
  const rio_Limits *keep = vm->retryLimits;
  rio_Limits grow;
  int r, tries;
  if (src >= (const char *)vm->mem && src < (const char *)vm->mem + memSize) end = (uint32_t)(src - (const char *)vm->mem) & ~15u;
  if (end < low + 32768) return -1; /* (too little room to measure in) */
  callBytes = (end - low) / 8 < 16384 ? ((end - low) / 8) & ~3u : 16384; /* (the calls it notes, at the top) */
  vm->errorFn = 0;
  vm->memSize = low; /* (the check's constants, below its scratch) */
  vm->checking = 1;
  vm->retryLimits = 0;
  for (tries = 0;; tries++) { /* (a table filling: again, it grown, as a compile's would be, a few times) */
    vm->calls = (uint16_t *)(void *)(vm->mem + end - callBytes);
    vm->callCap = callBytes / 4;
    vm->callCount = 0;
    r = rio_compileOnce(vm, src, len, read, readData, vm->mem + low, end - low - callBytes, 0, &full, &checkCap, &used);
    if (!r || !full || full == 0xff || tries == 5) break;
    rio_grownLimits(&grow, &checkCap, &used, full);
    vm->retryLimits = &grow;
  }
  if (r && !full) { /* (an error in the program itself, which compiling again won't mend: reported, once, as a
                        compile reports one, the check run again with the tables that reached it) */
    vm->errorFn = fn;
    vm->retryAllowed = 0;
    vm->calls = 0;
    r = rio_compileOnce(vm, src, len, read, readData, vm->mem + low, end - low - callBytes, 0, &full, &checkCap, &used);
    vm->retryAllowed = 1;
    r = -2;
  }
  vm->calls = 0;
  vm->checking = 0;
  vm->memSize = memSize;
  vm->errorFn = fn;
  vm->retryLimits = keep;
  if (r) return r == -2 ? -2 : -1;
  *exact = *cap;
  exact->symbols = rio_exactCap(used.symbols);
  exact->nameBytes = rio_exactCap(used.nameBytes);
  exact->types = rio_exactCap(used.types);
  exact->fields = rio_exactCap(used.fields);
  exact->procs = rio_exactCap(used.procs);
  exact->params = rio_exactCap(used.params);
  /* (constants as they were, or more if they filled: a check makes fewer than the compile does) */
  if (exact->blocks < used.blocks + 4) exact->blocks = used.blocks + 4;
  if (exact->exprDepth < used.exprDepth + 8) exact->exprDepth = used.exprDepth + 8;
  if (exact->modules < used.modules + 2) exact->modules = used.modules + 2;
  exact->slots = rio_exactCap(used.slots); /* (the slots' map: theirs, and packing the code's, 3 bytes each 8 instructions) */
  if (exact->slots < exact->consts + 1024) exact->slots = exact->consts + 1024;
  if (exact->slots > 65536) exact->slots = 65536;
  if (exact->consts > 16384) exact->consts = 16384;
  exact->code = 0;
  return 0;
}
/* compiled with the tables' room chosen for it (no rio_Limits): when one fills first, compiled again with
   more room for it, from those that used less (the room code and strings share, filling: from them all),
   a few times; failing still, compiled once more as at first, so its errors are reported as they'd be */
static int rio_compileTry(rio_Vm *vm, const char *src, uint32_t len, rio_SourceFn read, void *readData, void *scratch, uint32_t size,
                          const rio_Limits *lim);
/* compiled; then, if procs nothing calls were dropped with big locals (an imported library's procs this
   program doesn't use, say), compiled again with no room for those: the program has all of it. Not for
   a source in mem itself, which compiling's done writes over; and if that fails, as at first */
static int rio_compileText(rio_Vm *vm, const char *src, uint32_t len, rio_SourceFn read, void *readData, void *scratch, uint32_t size,
                           const rio_Limits *lim) {
  int r, inMem = src && src >= (const char *)vm->mem && src < (const char *)vm->mem + vm->memSize;
  vm->skipBig = 0;
  vm->droppedBig = 0;
#ifdef rio_PACK_PROCS_ALWAYS
  vm->packProcs = 1; /* (testing: from the first try) */
#else
  vm->packProcs = 0; /* (as the code needs: rio_compileTry) */
#endif
  memset(vm->dropBig, 0, sizeof vm->dropBig);
  r = rio_compileTry(vm, src, len, read, readData, scratch, size, lim);
  if (r || vm->checking || vm->droppedBig < 64 || inMem || vm->skipBig) { /* (skipBig: the measuring check's, already) */
    vm->skipBig = 0;
    return r;
  }
  vm->skipBig = 1;
  r = rio_compileTry(vm, src, len, read, readData, scratch, size, lim);
  vm->skipBig = 0;
  if (r) r = rio_compileTry(vm, src, len, read, readData, scratch, size, lim);
  return r;
}
static int rio_compileTry(rio_Vm *vm, const char *src, uint32_t len, rio_SourceFn read, void *readData, void *scratch, uint32_t size,
                          const rio_Limits *lim) {
  rio_Limits cap, used, next;
  uint8_t full = 0, grown = 0;
  int r, tries;
  int measure = 1, shrunk = 0, laid = -1; /* (measure: the next table filling measured, by a check; shrunk: tried once with the tables as used, the room having filled) */
  uint32_t needs = 0;
  if (lim) return rio_compileOnce(vm, src, len, read, readData, scratch, size, lim, &full, &cap, &used);
  if (!vm->checking && (laid = rio_layoutProgram(vm, src, len, read, readData, scratch, size, &next, &needs)) == 0) {
    uint8_t pack = vm->packProcs;
    vm->retryAllowed = 1; /* (the compile, sized exactly: a table filling would be the layout's mistake) */
    vm->retryQuiet = 0;
    r = rio_compileOnce(vm, src, len, read, readData, scratch, size, &next, &full, &cap, &used);
    if (!r || (!vm->retryQuiet && !full)) { /* (compiled, or an error the program has, reported) */
      vm->retryAllowed = vm->retryQuiet = 0;
      return r;
    }
#ifdef rio_SURVEY_CHECK /* (a test build: the layout's sizes are never wrong) */
    vm->retryAllowed = vm->retryQuiet = 0;
    rio_setError(vm, rio_ErrorKind_compile, 0, 0, 0, "layout: the compile it sized ran out of a table or room");
    return -1;
#endif
    vm->skipBig = 0; /* (else as before: tried again and again, below) */
    memset(vm->dropBig, 0, sizeof vm->dropBig);
    vm->packProcs = pack;
  }
  vm->retryAllowed = 1;
  vm->retryLimits = 0;
  for (tries = 0; tries < 16; tries++) {
    vm->retryQuiet = 0;
    r = rio_compileOnce(vm, src, len, read, readData, scratch, size, 0, &full, &cap, &used);
    if (!r) break;
    if (full == 0xff) { /* (no room for the table grown so much: grown half as much, till it's hardly growing) */
      uint32_t *f = rio_tableOf(&next, grown), was = grown ? *rio_tableOf(&cap, grown) : 0;
      if (!f || *f - was < 16) break;
      *f = was + (*f - was) / 2;
      continue;
    }
    if (!full || !vm->retryQuiet) break;
    if (full == rio_Table_private) { /* (a private proc skipped, then used: again, keeping them, as big as before) */
      vm->keepPrivate = 1;
      continue;
    }
    if (full == rio_Table_room && !vm->packProcs && !scratch && !vm->checking && !vm->inRepl) { /* (the room ran out: first again
                                                                                                with the tables as this try used them (below),
                                                                                                their spare room the code's and the strings';
                                                                                                filling again, its procs packed as they end too,
                                                                                                plans/packed-procs.md, which needs more slots) */
      if (shrunk) vm->packProcs = 1;
      shrunk = 1;
    }
    if (full == rio_Table_dropped) { /* (a proc the measuring check found nothing calls, called: again, keeping them) */
      vm->skipBig = 0;
      memset(vm->dropBig, 0, sizeof vm->dropBig);
      continue;
    }
    if (measure && !vm->checking) { /* (first: the tables as the program needs them) */
      measure = 0;
      int m = rio_measure(vm, src, len, read, readData, &cap, &next);
      if (!m) {
        grown = 0;
        vm->retryLimits = &next;
        continue;
      }
      if (m == -2) { /* (an error in the program, found by the check and reported: its file and line, not
                         compiled again and again for tables that won't help, the one that filled said instead) */
        vm->retryQuiet = 0;
        r = -1;
        break;
      }
    }
#define rio_NEXT(f, t) next.f = rio_nextCap(cap.f, used.f, full == rio_Table_##t)
    rio_NEXT(symbols, symbols);
    rio_NEXT(nameBytes, names);
    rio_NEXT(types, types);
    rio_NEXT(fields, fields);
    rio_NEXT(procs, procs);
    rio_NEXT(params, params);
    rio_NEXT(consts, consts);
#undef rio_NEXT
    /* (the slots' map as the try used it too, as the other tables: what it doesn't use is the code's and the
       strings' room; packing the code uses it as well, 3 bytes each 8 instructions, so never less than that) */
    next.slots = rio_nextCap(cap.slots, used.slots, full == rio_Table_slots);
    if (next.slots < (used.code / 8 + 1) * 3 / 2 + 16) next.slots = (used.code / 8 + 1) * 3 / 2 + 16;
    next.blocks = full == rio_Table_blocks ? cap.blocks * 2 : cap.blocks;
    next.exprDepth = full == rio_Table_expr ? cap.exprDepth * 2 : cap.exprDepth;
    next.modules = full == rio_Table_modules ? cap.modules * 2 : cap.modules;
    next.code = 0;
    if (next.slots < next.consts + 1024) next.slots = next.consts + 1024;
    if (next.slots > 65536) next.slots = 65536;
    if (next.consts > 16384) next.consts = 16384;
    grown = full;
    vm->retryLimits = &next;
  }
  vm->retryLimits = 0;
  vm->retryAllowed = 0;
  if (r && tries > 0 && (vm->retryQuiet || full == 0xff)) { /* (tried again, still failing, unreported: reported, as the last
                                                              try had it when its room ran out, the tables it grew filling
                                                              it, not as at first: that one's table, full then, isn't why) */
    rio_Limits last = cap;
    r = rio_compileOnce(vm, src, len, read, readData, scratch, size, full == rio_Table_room ? &last : 0, &full, &cap, &used);
  }
  vm->retryQuiet = 0;
  vm->keepPrivate = 0;
  return r;
}

int rio_compileWith(rio_Vm *vm, const char *src, uint32_t len, void *scratch, uint32_t size, const rio_Limits *lim) {
  return rio_compileText(vm, src, len, 0, 0, scratch, size, lim);
}

int rio_compile(rio_Vm *vm, const char *src, uint32_t len) { return rio_compileWith(vm, src, len, 0, 0, 0); }

int rio_compileStream(rio_Vm *vm, rio_SourceFn read, void *userData) {
  if (!read) {
    rio_setError(vm, rio_ErrorKind_compile, 0, 0, 0, "no source to read");
    vm->ready = 0;
    return -1;
  }
  return rio_compileText(vm, 0, 0, read, userData, 0, 0, 0);
}

void rio_setSourceWindow(rio_Vm *vm, uint32_t bytes) { vm->sourceWindow = bytes; }

void rio_carveWindow(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  uint32_t w = vm->sourceWindow ? (vm->sourceWindow + 3) & ~3u : 2048, all;
  if (w < 64) w = 64;
  all = w + 2 * rio_TOKEN_MOST + rio_KEEP_BYTES;
  if (c->window || c->poolCap <= all * 2) return; /* (no room: reading one says so) */
  c->poolCap = c->lineTableTop = c->poolCap - all;
  c->tokenCopy[0] = (char *)c->pool + c->poolCap; /* (below the window: a pointer to its end is still in it) */
  c->tokenCopy[1] = c->tokenCopy[0] + rio_TOKEN_MOST;
  c->keep = c->tokenCopy[1] + rio_TOKEN_MOST;
  c->window = c->keep + rio_KEEP_BYTES;
  c->windowSize = w;
  c->carved = all;
}

int rio_compileScratch(rio_Vm *vm, const char *src, uint32_t len, void *scratch, uint32_t size) {
  if (!scratch) {
    rio_setError(vm, rio_ErrorKind_compile, 0, 0, 0, "scratch too small for these limits");
    vm->ready = 0;
    return -1;
  }
  return rio_compileWith(vm, src, len, scratch, size, 0);
}

#endif
