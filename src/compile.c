// compile.c - compiling a whole program: sizing and carving the compiler's tables, the built-in
// names, and finishing: sharing proc frames, packing the line table, and laying out the final
// memory.
#include "compiler.h"
#ifndef rio_NO_COMPILER

int rio_define(rio_Vm *vm, const char *name, const char *value) {
  if (vm->defineCount >= rio_MAX_DEFINES || !name) return -1;
  vm->defines[vm->defineCount].name = name;
  vm->defines[vm->defineCount++].value = value;
  return 0;
}

// ------------------------------------------------------------------ limits

// The header's place: in the room, as big as it is; or with rio_COMPILER_ROOM, that much of the
// room, the header in it on a 32-bit port and in the vm on a 64-bit one.
#if !rio_COMPILER_ROOM
#define rio_HEADER_ROOM ((uint32_t)sizeof(rio_Compiler))
#define rio_headerAt(vm, room) ((rio_Compiler *)(void *)(room))
#elif UINTPTR_MAX > 0xFFFFFFFFu
typedef char rio_headerFits[sizeof(rio_Compiler) <= sizeof(((rio_Vm *)0)->compilerHeader) ? 1 : -1];
#define rio_HEADER_ROOM ((uint32_t)rio_COMPILER_ROOM)
#define rio_headerAt(vm, room) ((rio_Compiler *)(void *)(vm)->compilerHeader)
#else
// When the compiler's header has grown past the host's room for it: raise the host's.
typedef char rio_headerFits[sizeof(rio_Compiler) <= rio_COMPILER_ROOM ? 1 : -1];
#define rio_HEADER_ROOM ((uint32_t)rio_COMPILER_ROOM)
#define rio_headerAt(vm, room) ((rio_Compiler *)(void *)(room))
#endif

static uint32_t rio_clamp(uint32_t v, uint32_t lo, uint32_t hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

rio_Limits rio_limitsFor(uint32_t bytes) {
  rio_Limits l;
  uint32_t fixed, perSymbol, budget = bytes / 5 * 3;
  l.exprDepth = rio_clamp(bytes / 1024, 32, 256);
  l.blocks = rio_clamp(bytes / 2048, 16, 64);
  l.slots = rio_clamp(bytes / 8, 2048, 65536);
  fixed = rio_HEADER_ROOM + l.exprDepth * (uint32_t)(sizeof(rio_Expr) + sizeof(rio_PendingOp)) +
          l.blocks * (uint32_t)sizeof(rio_Block) + l.slots / 8 + 64;
  // Per symbol: its entry, ~12 bytes of name, a share of fields, types, procs and params, and two
  // constant words (programs use about two constants per symbol).
  perSymbol = (uint32_t)(
    sizeof(rio_Symbol) + 12 + sizeof(rio_Field) / 2 + sizeof(rio_Type) / 4 +
      sizeof(rio_ProcDef) / 4 + sizeof(rio_Param) + 8
  );
  l.symbols = rio_clamp(budget > fixed ? (budget - fixed) / perSymbol : 0, 64, 65535);
  l.consts = rio_clamp(l.symbols * 2, 128, 16384);
  if (l.slots < l.consts + 1024) l.slots = rio_clamp(l.consts + 1024, 2048, 65536);
  l.nameBytes = rio_clamp(l.symbols * 12, 512, 65535);
  l.fields = rio_clamp(l.symbols / 2, 16, 65535);
  // A host module of enums and structs, as Rinc's pc, takes a good share in a small session.
  l.types = rio_clamp(l.symbols / 4, 16, 65535);
  // A third, from a quarter's share: the rest from the string pool.
  l.procs = rio_clamp(l.symbols / 3, 8, 65535);
  // Host procs take many: Rinc's pc has more params than symbols.
  l.params = rio_clamp(l.symbols, 16, 65535);
  l.modules = rio_clamp(l.symbols / 32, 8, 1024);
  l.code = rio_clamp(bytes / 32, 256, 65535); // a quarter of the bytes, when the code lives in mem
  l.native = 0; // a compile's, as its survey counts it
  return l;
}

// n items of size bytes from *at, aligned; returns where they start.
static uint32_t rio_carve(uint32_t *at, uint32_t n, uint32_t size, uint32_t align) {
  uint32_t start = (*at + align - 1) & ~(align - 1);
  *at = start + n * size;
  return start;
}

// The tables' regions, in the order they're carved out of the room.
enum {
  rio_Region_syms, rio_Region_symHashes, rio_Region_types, rio_Region_fields, rio_Region_procDefs,
    rio_Region_params,
  rio_Region_blocks, rio_Region_values, rio_Region_ops, rio_Region_modules, rio_Region_names,
    rio_Region_exposed,
  rio_Region_constIsString, rio_Region_constIsAddr, rio_Region_localViews, rio_Region_paramViews,
    rio_Region_staticParams,
  rio_Region_staticFields, rio_Region_staticResults, rio_Region_staticSelves,
    rio_Region_exportedFields, rio_Region_slotMap,
  rio_Region_nativeBodies, rio_Region_code, rio_Region_count,
};
typedef struct {
  uint32_t at[rio_Region_count], bytes[rio_Region_count];
} rio_Regions;

// Where each table goes with limits l, after the header's share of the room (its offset, its
// bytes). Returns the end offset, where the string pool starts. finishing: the program will be
// finished (rio_finish), which needs the slot map, 2 bytes a slot; a REPL and a check never finish,
// so theirs goes to the string pool.
static uint32_t rio_regions(const rio_Limits *l, int finishing, rio_Regions *r) {
  uint32_t at = rio_HEADER_ROOM, k = 0;
#define rio_REGION(n, size, align)                                                               \
  (r->at[k] = rio_carve(&at, (n), (uint32_t)(size), (align)),                                    \
    r->bytes[k++] = (n) * (uint32_t)(size))
  rio_REGION(l->symbols, sizeof(rio_Symbol), 4);
  // The names hashed, a byte each: read a word at a time, rio_hashBefore.
  rio_REGION(l->symbols, 1, 4);
  rio_REGION(l->types, sizeof(rio_Type), 4);
  rio_REGION(l->fields, sizeof(rio_Field), 2);
  rio_REGION(l->procs, sizeof(rio_ProcDef), 4);
  rio_REGION(l->params, sizeof(rio_Param), 4);
  rio_REGION(l->blocks, sizeof(rio_Block), 2);
  rio_REGION(l->exprDepth, sizeof(rio_Expr), 4);
  rio_REGION(l->exprDepth, sizeof(rio_PendingOp), 8);
  rio_REGION(l->modules, sizeof(rio_Module), 2);
  rio_REGION(l->nameBytes, 1, 1);
  // The bit sets, from exposed to exportedFields: zeroed together.
  rio_REGION((l->slots + 7) / 8, 1, 1);
  rio_REGION((l->consts + 7) / 8, 1, 1);
  rio_REGION((l->consts + 7) / 8, 1, 1);
  rio_REGION((l->slots + 7) / 8, 1, 1);
  rio_REGION((l->slots + 7) / 8, 1, 1);
  rio_REGION((l->params + 7) / 8, 1, 1);
  rio_REGION((l->fields + 7) / 8, 1, 1);
  rio_REGION((l->procs + 7) / 8, 1, 1);
  rio_REGION((l->procs + 7) / 8, 1, 1);
  rio_REGION((l->fields + 7) / 8, 1, 1);
  rio_REGION(finishing ? l->slots : 0, 2, 2);
  rio_REGION(l->native, 1, 8);
  // Last: the code grows into the string pool's room, after it.
  rio_REGION(l->code, sizeof(rio_Instr), 8);
#undef rio_REGION
  return (at + 15) & ~15u;
}

// The compiler's tables in the room at base, where r has them.
static void rio_pointTables(rio_Compiler *c, uint8_t *base, const rio_Regions *r) {
  const uint32_t *at = r->at;
  c->syms = (rio_Symbol *)(void *)(base + at[rio_Region_syms]);
  c->symHashes = base + at[rio_Region_symHashes];
  c->types = (rio_Type *)(void *)(base + at[rio_Region_types]);
  c->fields = (rio_Field *)(void *)(base + at[rio_Region_fields]);
  c->procDefs = (rio_ProcDef *)(void *)(base + at[rio_Region_procDefs]);
  c->params = (rio_Param *)(void *)(base + at[rio_Region_params]);
  c->blocks = (rio_Block *)(void *)(base + at[rio_Region_blocks]);
  c->values = (rio_Expr *)(void *)(base + at[rio_Region_values]);
  c->ops = (rio_PendingOp *)(void *)(base + at[rio_Region_ops]);
  c->modules = (rio_Module *)(void *)(base + at[rio_Region_modules]);
  c->names = (char *)base + at[rio_Region_names];
  c->exposed = base + at[rio_Region_exposed];
  c->constIsString = base + at[rio_Region_constIsString];
  c->constIsAddr = base + at[rio_Region_constIsAddr];
  c->localViews = base + at[rio_Region_localViews];
  c->paramViews = base + at[rio_Region_paramViews];
  c->staticParams = base + at[rio_Region_staticParams];
  c->staticFields = base + at[rio_Region_staticFields];
  c->staticResults = base + at[rio_Region_staticResults];
  c->staticSelves = base + at[rio_Region_staticSelves];
  c->exportedFields = base + at[rio_Region_exportedFields];
  c->slotMap = (uint16_t *)(void *)(base + at[rio_Region_slotMap]);
  c->nativeBodies = base + at[rio_Region_nativeBodies];
  c->scratchCode = (rio_Instr *)(void *)(base + at[rio_Region_code]);
}

// Lays the tables out in the room at base (c NULL: just measures). Returns the end offset, where
// the string pool starts (finishing: as rio_regions).
static uint32_t rio_layout(rio_Compiler *c, uint8_t *base, const rio_Limits *l, int finishing) {
  rio_Regions r;
  uint32_t end = rio_regions(l, finishing, &r);
  if (c) {
    rio_pointTables(c, base, &r);
    memset(
      c->exposed, 0, r.at[rio_Region_exportedFields] + r.bytes[rio_Region_exportedFields] -
        r.at[rio_Region_exposed]
    );
  }
  return end;
}

uint32_t rio_limitsSize(const rio_Limits *l) { return rio_layout(0, 0, l, 1) + 16; }

// ------------------------------------------------------------------ starting

// Sets up the compiler's state in scratch, or overlaid on mem when scratch is NULL. how: rio_Start_
// (a REPL's: the code goes elsewhere; a survey's: it never finishes, so it needs no slot map).
// below: with the compiler in mem, where its room ends (0: the end of mem), as when the source is
// up there.
int rio_startCompiler(
  rio_Vm *vm, void *scratch, uint32_t size, const rio_Limits *lim, int how, uint32_t below
) {
  int inMem = !scratch, repl = how == rio_Start_repl, codeInScratch = !vm->hostCode && !repl;
  int finishing = how == rio_Start_compile && !vm->checking;
  uintptr_t pad;
  rio_Compiler *c;
  rio_Limits l;
  uint32_t used;
  vm->ready = 0;
  vm->compiler = 0;
  vm->compilerRoom = 0;
  vm->inRepl = 0;
  vm->errorKind = rio_ErrorKind_none;
  vm->errorText[0] = 0;
  vm->linesSize = 0;
  vm->procs = 0;
  vm->jitAt = vm->jitEnd = 0;
  vm->freeAt = 0;
  if (!below || below > vm->memSize) below = vm->memSize;
  // The procs to write, a bit each, at the top of the room: it ends below them.
  if (vm->written && inMem && vm->written >= vm->mem && vm->written < vm->mem + below) {
    below = (uint32_t)(vm->written - vm->mem);
  }
  if (
    vm->written && !inMem && vm->written >= (uint8_t *)scratch &&
    vm->written < (uint8_t *)scratch + size
  ) {
    size = (uint32_t)(vm->written - (uint8_t *)scratch);
  }
  if (lim) {
    l = *lim;
  } else { // a REPL's, with none given: a share of its room
    l = rio_limitsFor(inMem ? below : size);
  }
  if (!codeInScratch) l.code = 0;
  // A check: its constants are all mem holds.
  if (vm->checking && l.consts * 4 + 256 > vm->memSize) {
    l.consts = vm->memSize > 512 ? (vm->memSize - 256) / 4 : 16;
  }
  if (l.code > 65535) l.code = 65535;
  if (l.consts < 16) l.consts = 16;
  if (l.slots > 65536) l.slots = 65536;
  if (inMem) { // overlay: everything above the constants is free until the program runs
    if (l.consts * 4 + 1024 > below) {
      rio_setError(vm, rio_ErrorKind_compile, 0, 0, 0, "not enough memory for the compiler");
      return -1;
    }
    scratch = vm->mem + l.consts * 4;
    size = below - l.consts * 4;
  }
  pad = (16 - ((uintptr_t)scratch & 15)) & 15;
  used = rio_layout(0, 0, &l, finishing) + 16;
  if (l.slots < l.consts + 64 || l.consts * 4 + 256 > vm->memSize || size < pad + used + 64) {
    rio_setError(
      vm, rio_ErrorKind_compile, 0, 0, 0,
      inMem ? "not enough memory for the compiler" : "scratch too small for these limits"
    );
    return -1;
  }
  scratch = (uint8_t *)scratch + pad;
  c = vm->compiler = rio_headerAt(vm, scratch);
  vm->compilerRoom = (uint8_t *)scratch;
  memset(c, 0, sizeof *c);
  c->limits = l;
  c->room = size - (uint32_t)pad;
  c->source = inMem ? vm->memSize - below : 0;
  used = rio_layout(c, (uint8_t *)scratch, &l, finishing);
  c->pool = (uint8_t *)scratch + used;
  c->poolCap = c->lineTableTop = (size - (uint32_t)pad - used) & ~3u;
  vm->constCap = l.consts;
  // A check's program has no memory: just addresses, 256 MB of them.
  vm->top = vm->checking ? 0x10000000u : vm->memSize;
  vm->constCount = 1; // word 0 stays 0
  vm->codeLen = vm->framedAt = 0; // none of it in the run form yet: rio_codeFrames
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

// Format, b.format's settings, as if declared (docs/spec/builtins.md#format):
// Format :: struct
//   width, digits, places, base, textWidth: Int
// end
// a built-in struct of Int fields (Format, Range: rio_TypeId_format, rio_TypeId_range, made in that
// order)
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
  static const char *const format[] = {"width", "digits", "places", "base", "textWidth"},
    *const range[] = {"first", "last"},
                           *const random[] = {"s0", "s1", "s2", "s3"};
  rio_builtinStruct(vm, "Format", format, 5);
  rio_builtinStruct(vm, "Range", range, 2);
  rio_builtinStruct(vm, "Random", random, 4); // xoshiro128**'s state: random.h
}

// The built-in types and names, the host's ffi functions, and the -D defines. sources: auto-imports
// may come from the loader's sources (rio_openAutoImports), else they're made from the host procs.
void rio_setupCompiler(rio_Vm *vm, int sources) {
  static const uint8_t kinds[] = {
    rio_TypeKind_void, rio_TypeKind_int, rio_TypeKind_float, rio_TypeKind_byte,
    rio_TypeKind_slice, rio_TypeKind_slice, rio_TypeKind_bool,
  };
  static const uint8_t sizes[] = {0, 4, 4, 1, 8, 8, 4};
  static const char *const typeNames[] = {"Int", "Float", "String", "Blob", "Bool"};
  static const uint8_t typeIds[] = {
    rio_TypeId_int, rio_TypeId_float, rio_TypeId_string, rio_TypeId_blob, rio_TypeId_bool,
  };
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
    c->types[i].elem = rio_TypeId_byte; // String and Blob: of bytes
    c->types[i].hasRefs = i == rio_TypeId_string || i == rio_TypeId_blob;
  }
  c->typeCount = rio_TypeId_builtinCount;
  for (i = 0; i < 5; i++) {
    rio_addSymbol(vm, typeNames[i], (int)strlen(typeNames[i]), rio_SymKind_type, typeIds[i], 0);
  }
  rio_formatType(vm);
  rio_addSymbol(vm, "true", 4, rio_SymKind_const, rio_TypeId_bool, 1);
  rio_addSymbol(vm, "false", 5, rio_SymKind_const, rio_TypeId_bool, 0);
  { // the Floats with names: their bits, as a Float constant's value holds them
    static const char *const names[] = {"pi", "tau", "inf", "nan"};
    static const uint32_t bits[] = {0x40490FDBu, 0x40C90FDBu, 0x7F800000u, 0x7FC00000u};
    for (i = 0; i < 4; i++) {
      rio_addSymbol(
        vm, names[i], (int)strlen(names[i]), rio_SymKind_const, rio_TypeId_float, (int32_t)bits[i]
      );
    }
  }
  for (i = 0; i < rio_Builtin_count; i++) {
    // The rest are methods.
    if (
      i < rio_Builtin_push || i == rio_Builtin_cap ||
      (i >= rio_Builtin_hexBlob && i <= rio_Builtin_bitOffsetOf)
    ) {
      rio_addSymbol(
        vm, rio_builtinNames[i], (int)strlen(rio_builtinNames[i]), rio_SymKind_builtin, 0, i
      );
    }
  }
  c->coreSymCount = c->symCount; // the builtins, so far: module core, reached as core.name too
  rio_addSymbol(vm, "core", 4, rio_SymKind_module, 0, 0);
  // The ffi functions' sigs: param types, then > and the result's.
  for (i = 0; i < vm->ffiCount; i++) {
    rio_Ffi *f = &vm->ffi[i];
    rio_FfiDef *def = &c->ffi[i];
    const char *g;
    def->firstParam = (uint16_t)c->paramCount;
    def->paramCount = def->optional = def->resultLayout = 0;
    def->resultType = rio_TypeId_void;
    f->argWords = f->resultWords = f->declared = f->pad = 0;
    for (g = f->sig; *g; g++) {
      int isResult = *g == '>', ch = isResult ? g[1] : *g, ref = *g == '&';
      // A struct or union result: written where the call says, first.
      if (isResult && (g[1] == '{' || g[1] == 'U')) {
        def->resultLayout = (uint16_t)(g + 1 - f->sig + 1);
        def->resultType = rio_TypeId_void; // until it's declared
        f->argWords = (uint8_t)(f->argWords + 2);
        f->resultWords = 0;
        break;
      }
      // &i, &f, &{...}, &(ii): a place, by its address and size (rio_putStruct writes it).
      if (ref) {
        int t, n = 1;
        if (g[1] == '{') {
          g++; // as a struct, below
        } else {
          if (g[1] == '(') { // &(ii): a [2]Int, its letters, all i or all f
            for (n = 0; g[2 + n] == g[2]; n++) {}
            if (g[2 + n] != ')' || n < 1 || n > 8) {
              rio_FAIL(, "bad ffi signature: &( takes 1 to 8 of i or of f, then )");
            }
            g++;
          }
          t = g[1] == 'i' ? rio_TypeId_int : g[1] == 'f' ? rio_TypeId_float : -1;
          if (t < 0) rio_FAIL(, "bad ffi signature: & takes i, f, {...} or (ii)");
          // Up to the ')': the g++ below passes it.
          if (*g == '(') {
            t = rio_arrayOf(vm, t, (uint32_t)n);
            g += n;
          }
          if (c->paramCount >= (int)c->limits.params) {
            rio_FAIL_FULL(
              , rio_Table_params,
              "too many params: the host procs' don't fit the compiler's tables (give it more room)"
            );
          }
          c->params[c->paramCount].refType = (uint16_t)t;
          c->params[c->paramCount].addr = 0;
          c->params[c->paramCount++].type = rio_TypeId_int; // the address word
          def->paramCount++;
          f->argWords = (uint8_t)(f->argWords + 2);
          g++;
          continue;
        }
      }
      // A struct, by address, or an enum, a word: its layout, checked against the declaration's
      // (rio_declareHostProc).
      if (*g == '{' || (*g == 'E' && !isResult)) {
        int depth = 0, isEnum = *g == 'E';
        const char *at = g;
        if (c->paramCount >= (int)c->limits.params) {
          rio_FAIL_FULL(
            , rio_Table_params,
            "too many params: the host procs' don't fit the compiler's tables (give it more room)"
          );
        }
        if (isEnum && ref) rio_FAIL(, "bad ffi signature: & takes i, f or {...}");
        c->params[c->paramCount].refType = ref ? rio_REF_LAYOUT : 0;
        c->params[c->paramCount].addr = (uint32_t)(at - f->sig);
        c->params[c->paramCount++].type = rio_TypeId_void; // until it's declared
        def->paramCount++;
        f->argWords = (uint8_t)(f->argWords + (isEnum ? 1 : 2));
        while (*g && *g != '{') g++; // Enum{: to its brace
        for (; *g; g++) {
          depth += *g == '{';
          depth -= *g == '}';
          if (!depth) break;
        }
        if (!*g) rio_FAIL(, "bad ffi signature");
        continue;
      }
      int t = ch == 'i' ? rio_TypeId_int : ch == 'f' ? rio_TypeId_float : ch == 's' ?
        rio_TypeId_string : ch == 'b' ? rio_TypeId_blob : -1;
      // A Blob[..], 3 words: where its length is, where its bytes start, its capacity.
      if (ch == 'B' && !isResult) t = rio_builderViewOf(vm, rio_TypeId_byte);
      // [x]: a slice of x (i, f, s or b), 2 words: where its elements start, how many; [ii] (2 to 8
      // of i or f): of [2]Int, points.
      if (ch == '[' && !isResult) {
        int e = g[1] == 'i' ? rio_TypeId_int : g[1] == 'f' ? rio_TypeId_float : g[1] == 's' ?
          rio_TypeId_string : g[1] == 'b' ? rio_TypeId_blob : -1, n = 1;
        while (e >= 0 && (g[1] == 'i' || g[1] == 'f') && g[1 + n] == g[1] && n < 9) n++;
        if (e < 0 || g[1 + n] != ']' || n > 8) {
          rio_FAIL(, "bad ffi signature: [ takes i, f, s or b (or 2 to 8 of i or f), then ]");
        }
        t = rio_sliceOf(vm, n > 1 ? rio_arrayOf(vm, e, (uint32_t)n) : e);
        g += 1 + n;
      }
      if (t < 0) rio_FAIL(, "bad ffi signature");
      if (isResult) {
        int n = 1;
        // >ii: a point or size, [2]Int.
        while ((t == rio_TypeId_int || t == rio_TypeId_float) && g[1 + n] == g[1]) n++;
        if (n > 1 && (g[1 + n] || n > 8)) rio_FAIL(, "bad ffi signature");
        def->resultType = (uint16_t)(n > 1 ? rio_arrayOf(vm, t, (uint32_t)n) : t);
        f->resultWords = (uint8_t)rio_typeWords(vm, def->resultType);
        break;
      }
      if (c->paramCount >= (int)c->limits.params) {
        rio_FAIL_FULL(
          , rio_Table_params,
          "too many params: the host procs' don't fit the compiler's tables (give it more room)"
        );
      }
      c->params[c->paramCount].refType = 0;
      c->params[c->paramCount].addr = 0;
      c->params[c->paramCount++].type = (uint16_t)t;
      def->paramCount++;
      f->argWords = (uint8_t)(f->argWords + rio_typeWords(vm, t));
    }
    // pc.cls: in module pc.
    if (!strchr(f->name, '.')) {
      rio_addSymbol(vm, f->name, (int)strlen(f->name), rio_SymKind_ffi, 0, i);
    }
  }
  c->autoSourceCount = 0;
  if (sources) vm->sourcesUsed = 0; // the registered sources this program takes: for its image
  for (i = 0; i < vm->autoImportCount; i++) { // host modules visible everywhere, as if imported
    const char *name = vm->autoImports[i];
    int n = (int)strlen(name), m;
    rio_Source s;
    memset(&s, 0, sizeof s);
    // Compiled first, from its source.
    if (sources && !rio_load(vm, name, rio_LoadKind_package, &s)) {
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
    for (j = 0; j < n; j++) {
      if (!(rio_isAlpha(name[j]) || (j && rio_isDigit(name[j])))) break;
    }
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
  c->curModule = c->curFile = 1; // the main source
  c->modules[1].state = rio_ModuleState_compiling;
  c->modules[1].declsOnly = (uint8_t)(vm->checking && vm->mainDeclsOnly);
}

// ------------------------------------------------------------------ a check's tables, grown as
// they fill

static uint32_t *rio_tableOf(rio_Limits *l, int t);

// A check reads the program once. Its tables start as a share of its room; when one fills (or the
// room code and strings share), the top-level statement it filled in is read again, the tables laid
// out anew in the same room: the full one grown into what the others don't hold, each with room to
// spare as it holds (rio_regrow). There, at a top-level statement's start, nothing holds a place in
// a table but by its index, and the code and strings so far are let go. Where the statement
// started, then, and what the compiler held:
typedef struct {
  rio_Text text;
  rio_Limits high; // what the statement read again takes, it takes again
  uint32_t at, lineAt, constCount, top, liveSlots, freeSlot, slotHigh, bigBytes, hostStatics;
  int line, newline, procCount, prevLine, prevCol, prevWidth, pathBreaks, lastNameLen, symCount,
    typeCount, fieldCount;
  int paramCount, nameBytes, moduleCount, curModule, curFile, resumeCount, thunkCount, thunksMade,
    descCount, roomCount;
  int exporting, afterOneLine, namingType, hostType, hostStatic, hostTypeParams, storingArgs,
    rangeStops, byAddrRefCount;
  char lastName[48];
  rio_Refs refs;
} rio_Mark;
#define rio_MARKED(X)                                                                            \
  X(text) X(liveSlots) X(freeSlot) X(slotHigh) X(bigBytes) X(hostStatics) X(symCount)            \
  X(typeCount) X(fieldCount) X(paramCount) X(nameBytes) X(moduleCount) X(curModule) X(curFile)   \
  X(resumeCount) X(thunkCount) X(thunksMade) X(descCount) X(roomCount) X(exporting)              \
  X(afterOneLine) X(namingType) X(hostType) X(hostStatic) X(hostTypeParams) X(storingArgs)       \
  X(rangeStops) X(byAddrRefCount) X(high)
// The lexer's fields, and lastName too (rio_next's), which is copied whole.
#define rio_MARKED_LEX(X) X(prevLine) X(prevCol) X(prevWidth) X(pathBreaks) X(lastNameLen)
#define rio_KEEP(f) m->f = c->f;
#define rio_BACK(f) c->f = m->f;

static void rio_markStatement(rio_Vm *vm, rio_Mark *m) {
  rio_Compiler *c = vm->compiler;
  rio_MARKED(rio_KEEP)
  rio_MARKED_LEX(rio_KEEP)
  memcpy(m->lastName, c->lastName, sizeof m->lastName);
  m->at = c->tok.at;
  m->lineAt = c->tok.at - (uint32_t)(c->tok.col - 1);
  m->line = c->tok.line;
  m->newline = c->tok.newline;
  m->constCount = vm->constCount;
  m->procCount = vm->procCount;
  m->top = vm->top;
  if (vm->refs) m->refs = *vm->refs;
}

// What each table holds now, at least (the shrinking ones: the most they held), as a check grows
// them; the constants as they are (all mem holds: rio_checkLimits).
static void rio_tablesHeld(rio_Vm *vm, rio_Limits *n) {
  rio_Compiler *c = vm->compiler;
  *n = c->limits;
  n->symbols = c->high.symbols < 64 ? 64 : c->high.symbols;
  n->nameBytes = c->high.nameBytes < 512 ? 512 : c->high.nameBytes;
  n->types = c->typeCount < 16 ? 16 : (uint32_t)c->typeCount;
  n->fields = c->fieldCount < 16 ? 16 : (uint32_t)c->fieldCount;
  n->procs = vm->procCount < 8 ? 8 : (uint32_t)vm->procCount;
  n->params = c->paramCount < 16 ? 16 : (uint32_t)c->paramCount;
  n->slots = c->slotHigh > c->slotsMost ? c->slotHigh : c->slotsMost;
  if (n->slots < n->consts + 64) n->slots = n->consts + 64;
  n->blocks = c->high.blocks > c->limits.blocks ? c->high.blocks : c->limits.blocks;
  n->exprDepth = c->high.exprDepth > c->limits.exprDepth ? c->high.exprDepth : c->limits.exprDepth;
  n->modules = c->moduleCount < 8 ? 8 : (uint32_t)c->moduleCount;
}

// Tables from need, each with room to spare, s/16 of what it needs (the full one's twice that;
// nesting's and the expression stacks' none: they don't grow with the program; the slots' past the
// constants), up to their most; constants and code as they are.
static void rio_spareTables(rio_Limits *l, const rio_Limits *need, int full, uint32_t s) {
  int t;
  *l = *need;
  for (t = rio_Table_symbols; t <= rio_Table_modules; t++) {
    uint32_t *to = rio_tableOf(l, t),
      most = t == rio_Table_slots ? 65536 : t == rio_Table_modules ? 1024 : 65535;
    uint64_t n = *to - (t == rio_Table_slots ? need->consts : 0), want;
    want = *to +
      (t == full ? 2 * n * s : t == rio_Table_blocks || t == rio_Table_expr ? 0 : n * s) / 16;
    if (t != rio_Table_consts) *to = (uint32_t)(want < most ? want : most);
  }
}

// A check's tables from need, the full one's grown (rio_Table_ or 0), and pool bytes for the string
// pool, each with as much to spare as there is room for below top, alike: 0 if need alone doesn't
// fit.
static int rio_fitTables(
  rio_Limits *l, const rio_Limits *need, int full, uint32_t pool, uint32_t top
) {
  uint32_t lo = 0, hi = 256, s;
  rio_spareTables(l, need, full, 0);
  if (rio_layout(0, 0, l, 0) + pool > top) return 0;
  while (lo < hi) { // the most to spare that fits: up to 16 times as much again
    s = (lo + hi + 1) / 2;
    rio_spareTables(l, need, full, s);
    if (rio_layout(0, 0, l, 0) + pool + pool * s / 16 <= top) {
      lo = s;
    } else {
      hi = s - 1;
    }
  }
  rio_spareTables(l, need, full, lo);
  return 1;
}

// The tables grown, a table having filled (full; rio_Table_room: the room code and strings share):
// the full one at least 16 more than it had, the string pool at least pool bytes (if it filled,
// half again what it had), all below top. 0 if they don't fit.
static int rio_grownTables(rio_Vm *vm, int full, uint32_t pool, uint32_t top, rio_Limits *l) {
  rio_Compiler *c = vm->compiler;
  rio_Limits need;
  uint32_t *t, had, poolHad = top - rio_layout(0, 0, &c->limits, 0);
  rio_tablesHeld(vm, &need);
  if ((t = rio_tableOf(&need, full)) != 0) {
    had = *rio_tableOf(&c->limits, full);
    if (*t < had + 16) *t = had + 16;
    // As big as it goes.
    if (*t > (full == rio_Table_slots ? 65536u : full == rio_Table_modules ? 1024u : 65535u)) {
      return 0;
    }
  } else if (full == rio_Table_room && pool < poolHad + poolHad / 2) {
    pool = poolHad + poolHad / 2;
  }
  return rio_fitTables(l, &need, full, pool + 256, top);
}

// A check's tables laid out anew with limits l in the same room, at a top-level statement's start:
// each table's entries moved where its room is now, the regions moving down first, from the bottom,
// then those moving up, from the top, so none is written over before it moves; the string pool
// after them, the window at the top as it was.
static void rio_relayout(rio_Vm *vm, const rio_Limits *l) {
  rio_Compiler *c = vm->compiler;
  uint8_t *base = vm->compilerRoom;
  uint32_t top = (uint32_t)(c->pool - base) + c->lineTableTop, end;
  rio_Regions was, now;
  int k;
  (void)rio_regions(&c->limits, 0, &was);
  end = rio_regions(l, 0, &now);
  for (k = 0; k < rio_Region_count; k++) {
    if (now.at[k] < was.at[k]) {
      memmove(
        base + now.at[k], base + was.at[k],
        was.bytes[k] < now.bytes[k] ? was.bytes[k] : now.bytes[k]
      );
    }
  }
  for (k = rio_Region_count - 1; k >= 0; k--) {
    if (now.at[k] > was.at[k]) {
      memmove(
        base + now.at[k], base + was.at[k],
        was.bytes[k] < now.bytes[k] ? was.bytes[k] : now.bytes[k]
      );
    }
  }
  // A bit set grown: its new bits clear.
  for (k = rio_Region_exposed; k <= rio_Region_exportedFields; k++) {
    if (now.bytes[k] > was.bytes[k]) {
      memset(base + now.at[k] + was.bytes[k], 0, now.bytes[k] - was.bytes[k]);
    }
  }
  c->limits = *l;
  rio_pointTables(c, base, &now);
  c->pool = base + end;
  c->poolCap = c->lineTableTop = top - end;
  c->poolUsed = 0;
  vm->code = c->scratchCode;
  vm->codeCap = l->code;
}

// A check's table filled (c->full), or the room code and strings share, in the top-level statement
// that started at m (poolMost: the most a statement's strings took so far): the tables grown
// (rio_grownTables) and laid out anew, and the statement read again from its start, as it was then,
// its places already told not told again. 1 if so; 0 if it's not that (a check's error, or
// stopped); -1 if they don't fit, said: out of compiler memory (the constants, all mem holds: too
// many constants, as said).
static int rio_regrow(rio_Vm *vm, rio_Mark *m, uint32_t poolMost) {
  rio_Compiler *c = vm->compiler;
  rio_Limits l;
  uint32_t top = (uint32_t)(c->pool - vm->compilerRoom) + c->lineTableTop, held = c->poolUsed + (
    c->lineTableTop - c->poolCap
  );
  int full = c->full;
  if (!vm->checking || !full || full == rio_Table_private || vm->stopped) return 0;
  if (
    full == rio_Table_consts ||
    !rio_grownTables(vm, full, held > poolMost ? held : poolMost, top, &l)
  ) {
    if (full != rio_Table_consts) {
      rio_setError(vm, rio_ErrorKind_compile, 0, 0, 0, "out of compiler memory");
    }
    return -1;
  }
  if (vm->refs && (uint32_t)vm->refs->count > vm->refsSaid) {
    vm->refsSaid = (uint32_t)vm->refs->count;
  }
  rio_MARKED(rio_BACK)
  vm->constCount = m->constCount;
  vm->procCount = m->procCount;
  vm->top = m->top;
  vm->codeLen = vm->framedAt = 0;
  vm->framedProcs = 0;
  vm->errorKind = rio_ErrorKind_none;
  vm->errorText[0] = 0;
  vm->errorFile = 0;
  c->failed = 0;
  c->full = 0;
  c->failMessage = 0;
  c->blockCount = c->valueCount = c->opCount = c->switchCount = c->valueBlockCount =
    c->literalCount = 0;
  c->isTestCount = c->unreachable = 0;
  c->exposedCount = c->keepUsed = c->lineOverride = c->lastLabel = 0;
  c->lineCount = c->lastLine = c->lastLinePc = 0;
  c->curProc = c->targetType = -1;
  rio_relayout(vm, &l);
  c->tok.kind = c->peek.kind = rio_Tok_eof; // read again from where it started
  c->tok.text = c->peek.text = "";
  c->tok.len = c->peek.len = 0;
  rio_readFrom(vm, m->at, m->lineAt, m->line);
  rio_lex(vm, &c->peek);
  rio_next(vm);
  c->tok.newline = (uint8_t)m->newline;
  rio_MARKED_LEX(rio_BACK)
  memcpy(c->lastName, m->lastName, sizeof c->lastName);
  if (vm->refs) *vm->refs = m->refs;
  vm->again++;
  // Its first tokens didn't fit: a string, say.
  return rio_failed(vm) ? rio_regrow(vm, m, poolMost) : 1;
}

// The error just made, to rio_setErrorFn's fn (unless it's an undefined name whose declaration
// failed), and kept if it's the first.
static void rio_keepError(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  rio_Error e = rio_errorInfo(vm);
  int i;
  for (i = 0; i < c->failedNameCount; i++) { // undefined name near 'name'
    size_t n = strlen(c->failedNames[i]);
    if (
      !strncmp(e.msg, "undefined name near '", 21) && !strncmp(e.msg + 21, c->failedNames[i], n) &&
      !strcmp(e.msg + 21 + n, "'")
    ) {
      return;
    }
  }
  if (!c->errorsKept++) {
    memcpy(c->firstError, vm->errorText, sizeof c->firstError);
    c->firstErrorAt[0] = vm->errorKind;
    c->firstErrorAt[1] = vm->errorLine;
    c->firstErrorAt[2] = vm->errorCol;
    c->firstErrorAt[3] = vm->errorLen;
    c->firstErrorAt[4] = vm->errorMsgAt;
  }
  vm->errorFn(vm->errorData, e);
}

// A table full (c->full), first: the program to be read again with room for it, quietly (a check,
// its tables grown as they fill, only when it passed over a private proc a module then used: again,
// keeping them).
static int rio_readAgain(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  return c->full && !c->errorsKept && (vm->retryAllowed || c->full == rio_Table_private);
}

// After an error in a top-level statement that started on line: back at the top level, from the
// next line that starts at column 1 with something other than end, else or case (a failed proc's
// end is its own). 0 if it can't go on.
static int rio_recover(rio_Vm *vm, int line, const char *name, int nameLen) {
  rio_Compiler *c = vm->compiler;
  int tries = 0;
  if (rio_readAgain(vm)) { // a table full, first: the survey read again with room for it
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
  if (vm->refs && name && rio_refNamed(vm, name, nameLen)) vm->refs->missed = 1;
  for (;;) {
    c->failed = 0;
    vm->errorKind = rio_ErrorKind_none;
    c->failMessage = 0;
    if (c->tok.kind == rio_Tok_eof) break;
    if (
      c->tok.newline && c->tok.col == 1 && c->tok.line > line && c->tok.kind != rio_Tok_end &&
      c->tok.kind != rio_Tok_else && c->tok.kind != rio_Tok_case
    ) {
      break;
    }
    if (vm->refs && c->tok.kind == rio_Tok_id && rio_refNamed(vm, c->tok.text, c->tok.len)) {
      vm->refs->missed = 1; // skipped: a place it may be
    }
    rio_next(vm);
    if (rio_failed(vm)) { // a token that doesn't lex: past it, if it can be
      if (++tries > 64) return 0;
      c->tok = c->failTok;
      c->peek = c->failPeek;
      if (c->tok.line <= line) line = c->tok.line; // the next line still starts over
      rio_lex(vm, &c->peek);
      rio_next(vm);
      if (rio_failed(vm)) return 0;
    }
  }
  c->blockCount = c->valueCount = c->opCount = c->switchCount = c->valueBlockCount =
    c->unreachable = 0;
  c->afterOneLine = 0;
  c->curProc = -1;
  c->targetType = -1;
  c->lineOverride = 0;
  c->exporting = 0;
  c->literalCount = 0;
  c->keepUsed = 0;
  return 1;
}

// Statements until the source ends, going back to each file that imported or included one.
void rio_compileAll(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  // As the top-level statement now going began, for rio_recover; for a check, the most a
  // statement's strings took.
  uint32_t live = c->liveSlots, symCount = c->symCount, poolMost = 0;
  int line = 0, nameLen = 0, marked = 0, grown;
  char name[32];
  rio_Mark mark; // a check's: where the top-level statement now going started, rio_regrow's
  while (!rio_failed(vm)) {
    if (c->tok.kind != rio_Tok_eof) {
      // A top-level statement: what it'd go back to, its name if it declares one.
      if (!c->blockCount && c->curProc < 0) {
        live = c->liveSlots;
        symCount = c->symCount;
        line = c->tok.line;
        nameLen = c->tok.kind == rio_Tok_id && c->peek.kind == rio_Tok_colonColon &&
          c->tok.len < 32 ? c->tok.len : 0;
        if (nameLen) memcpy(name, c->tok.text, (size_t)nameLen);
      }
      c->keepUsed = 0; // names kept through the statement before: done with
      // A check: the code so far, its lines and strings, aren't needed.
      if (vm->checking && !c->blockCount && c->curProc < 0) {
        if (c->poolUsed + c->lineTableTop - c->poolCap > poolMost) {
          poolMost = c->poolUsed + c->lineTableTop - c->poolCap;
        }
        vm->codeLen = vm->framedAt = 0;
        vm->framedProcs = 0;
        c->lastLabel = 0;
        c->poolCap = c->lineTableTop;
        c->poolUsed = 0; // its strings too: nothing reads them, but by where they were
        c->lineCount = c->lastLine = c->lastLinePc = 0;
        rio_markStatement(vm, &mark);
        marked = 1;
      }
      if (!c->blockCount && c->curProc < 0) rio_sinkStatement(vm);
      rio_statement(vm);
      // A table full: grown, the statement again.
      if (marked && rio_failed(vm) && (grown = rio_regrow(vm, &mark, poolMost)) != 0) {
        if (grown > 0) continue;
        break;
      }
      if (
        rio_failed(vm) && vm->errorFn && !vm->stopped && !c->resumeCount && c->curFile == 1 &&
        !(c->full && (vm->retryAllowed || c->full == rio_Table_private)) &&
        rio_recover(
          vm, c->failTok.newline && c->failTok.col == 1 ? c->failTok.line - 1 : c->failTok.line,
          nameLen ? name : 0, nameLen
        )
      ) {
        // What the top-level statement had going: gone, its names too.
        c->liveSlots = c->freeSlot = live;
        c->symCount = symCount;
      }
      continue;
    }
    if (c->blockCount) rio_fail(vm, rio_msgMissingEnd);
    if (rio_failed(vm)) break;
    // A file's end: what it does, as a statement.
    if (vm->checking) rio_markStatement(vm, &mark), marked = 1;
    if (!c->resumeCount) {
      // Host procs used as proc values: each one's proc, now nothing else is open.
      rio_makeThunks(vm);
      if (marked && rio_failed(vm) && rio_regrow(vm, &mark, poolMost) > 0) continue;
      break;
    }
    // The file being edited, cut: the check's end.
    if (vm->checking && c->modules[c->curFile].endsCheck) break;
    rio_endFile(vm);
    if (marked && rio_failed(vm)) (void)rio_regrow(vm, &mark, poolMost);
  }
  if (vm->stopped) {} // stopped: nothing to report, nor to read again
  else if (rio_failed(vm) && rio_readAgain(vm)) {
    vm->retryQuiet = 1; // read again: not reported
  } else if (rio_failed(vm) && vm->errorFn) { // the last error, then the first, as rio_error's
    rio_keepError(vm);
    if (c->errorsKept) {
      memcpy(vm->errorText, c->firstError, sizeof c->firstError);
      vm->errorKind = c->firstErrorAt[0];
      vm->errorLine = c->firstErrorAt[1];
      vm->errorCol = c->firstErrorAt[2];
      vm->errorLen = c->firstErrorAt[3];
      vm->errorMsgAt = c->firstErrorAt[4];
      vm->errorFile = 0;
    }
  } else if (c->errorsKept) { // errors before, none since: it fails, with the first
    memcpy(vm->errorText, c->firstError, sizeof c->firstError);
    vm->errorKind = c->firstErrorAt[0];
    vm->errorLine = c->firstErrorAt[1];
    vm->errorCol = c->firstErrorAt[2];
    vm->errorLen = c->firstErrorAt[3];
    vm->errorMsgAt = c->firstErrorAt[4];
    vm->errorFile = 0;
    c->failed = 1;
    // References: all known, unless a recovery skipped some.
    if (vm->refs && !vm->refs->missed) rio_refsEnd(vm);
  }
}

// ------------------------------------------------------------------ finishing

// A proc's runtime entry, from what the compiler knows.
void rio_fillRuntimeProc(rio_Vm *vm, rio_Proc *out, int proc) {
  rio_Compiler *c = vm->compiler;
  rio_ProcDef *p = &c->procDefs[proc];
  uint32_t paramWords = 0;
  int j;
  for (j = 0; j < p->paramCount; j++) {
    paramWords += (uint32_t)rio_paramWords(vm, &c->params[p->firstParam + j]);
  }
  out->entry = p->entry;
  out->end = p->end;
  out->native = (uint8_t)p->wantsNative;
  out->frameStart = p->frameStart;
  out->frameEnd = p->frameEnd;
  // Where it goes: a parameter, after them.
  if (p->resultType && rio_byAddress(rio_type(vm, p->resultType))) paramWords++;
  out->paramsEnd = (uint16_t)(p->frameStart + paramWords);
  out->result = (uint16_t)(p->resultAt / 4);
  out->resultWords = (uint8_t)(
    p->resultType &&
    !rio_byAddress(rio_type(vm, p->resultType)) ? rio_typeWords(vm, p->resultType) : 0
  );
}


// Procs packed as they end: plans/packed-procs.md, below.
static uint32_t rio_packedLen(rio_Compiler *c, int k);
static uint32_t *rio_recordUnits(rio_Compiler *c, int k);
static uint32_t rio_packedAt1(const uint32_t *units, uint32_t at, uint32_t len, rio_Instr *out);
static void rio_relocatePacked(rio_Vm *vm, const uint16_t *map, uint32_t lo, uint32_t hi);
static void rio_tightenPacked(rio_Vm *vm, int k);

// Native proc k's body, held out of the code (rio_holdNative), or 0.
static const rio_NativeBody *rio_heldBody(rio_Compiler *c, int k) {
  uint32_t at = 0;
  while (at < c->nativeUsed) {
    rio_NativeBody h;
    memcpy(&h, c->nativeBodies + at, sizeof h);
    if (h.proc == k) return (const rio_NativeBody *)(void *)(c->nativeBodies + at);
    at += ((uint32_t)sizeof h + h.instrs * (uint32_t)sizeof(rio_Instr) + h.lines * 4u + 3u) & ~3u;
  }
  return 0;
}
static rio_Instr *rio_heldCode(const rio_NativeBody *h) {
  return (rio_Instr *)(void *)((uint8_t *)(void *)(uintptr_t)h + sizeof *h);
}

// Where each proc's shared frame goes, and the depth of calls: see rio_shareFrames. Returns the top
// of the shared area (in slots from its start) into *top, and the longest chain of calls.
static uint32_t rio_placeFrames(rio_Vm *vm, uint32_t *top) {
  rio_Compiler *c = vm->compiler;
  uint32_t i, s, depth = 0, n = (uint32_t)vm->procCount;
  *top = 0;
  // Two passes: procs that never call through a proc value first (every proc used as a value is
  // one), then the rest, which may call any proc used as a value.
  for (i = 0; i < 2 * n; i++) {
    int k = (int)(i % n), j, pc;
    rio_ProcDef *p = &c->procDefs[k];
    uint32_t start = 0, callDepth = 0;
    if ((i < n) == (p->callsValues != 0)) continue;
    if (p->defined == 2) { // dropped: no code: its frame, shared, at the bottom, taking no room
      p->shared = !vm->inRepl && p->frameEnd > p->frameStart;
      p->sharedStart = p->sharedEnd = 0;
      p->depth = 0;
      continue;
    }
    // A native proc's: its body's calls.
    const rio_NativeBody *held = p->heldNative ? rio_heldBody(c, k) : 0;
    // Above everything it can call.
    for (
      pc = p->packed || held ? 0 : p->entry;
      pc < (held ? (int)held->instrs : p->packed ? (int)rio_packedLen(c, k) : p->end);
    ) {
      rio_Instr got;
      const rio_Instr *in = &got;
      if (held) {
        in = &rio_heldCode(held)[pc++];
      } else if (p->packed) {
        pc += (int)rio_packedAt1(rio_recordUnits(c, k), (uint32_t)pc, rio_packedLen(c, k), &got);
      } else {
        in = &vm->code[pc++];
      }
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
      j = in->c; // a call names its proc's number
      if (c->procDefs[j].sharedEnd > start) start = c->procDefs[j].sharedEnd;
      if (c->procDefs[j].depth > callDepth) callDepth = c->procDefs[j].depth;
    }
    p->shared = !vm->inRepl && p->frameEnd > p->frameStart;
    for (s = p->frameStart; p->shared && s < p->frameEnd; s++) {
      if (rio_bitGet(c->exposed, s)) p->shared = 0; // an address is taken: it keeps its memory
    }
    p->sharedStart = (uint16_t)start;
    p->sharedEnd = (uint16_t)(start + (p->shared ? p->frameEnd - p->frameStart : 0));
    p->depth = (uint16_t)(callDepth + 1);
    if (p->sharedEnd > *top) *top = p->sharedEnd;
    if (p->depth > depth) depth = p->depth;
  }
  return depth;
}

// The slots code's operands name, renumbered by map (slots [lo, hi): rio_shareFrames).
static uint16_t rio_mapSlot(uint32_t s, const uint16_t *map, uint32_t lo, uint32_t hi) {
  return (uint16_t)(s >= lo && s < hi ? map[s] : s);
}
static void rio_mapOperands(
  rio_Instr *code, uint32_t n, const uint16_t *map, uint32_t lo, uint32_t hi
) {
  uint32_t pc;
  for (pc = 0; pc < n; pc++) {
    rio_Instr *in = &code[pc];
    int which;
    if (in->op == rio_Op_data) { // slice's has a slot, and a builder op's may (a T's size)
      int prev = pc ? code[pc - 1].op : 0;
      if (
        prev == rio_Op_slice ||
        ((prev == rio_Op_lidx || prev == rio_Op_pusha || prev == rio_Op_pushs ||
          prev == rio_Op_popa || prev == rio_Op_lrem || prev == rio_Op_lswap) && in->a)
      ) {
        in->a = (uint16_t)rio_mapSlot(in->a, map, lo, hi);
      }
      continue;
    }
    which = rio_slotOperands(in->op);
    if (which & 1) in->a = (uint16_t)rio_mapSlot(in->a, map, lo, hi);
    if (which & 2) in->b = (uint16_t)rio_mapSlot(in->b, map, lo, hi);
    if (which & 4) in->c = (uint16_t)rio_mapSlot(in->c, map, lo, hi);
  }
}

// Procs that are never running at the same time share memory. No recursion means the call graph is
// known and has no cycles, and callees are compiled first. A proc's frame moves into the shared
// area, just above the shared frames of everything it can call, unless a slot of it ever has its
// address taken: those must keep their memory for good (a view of them may live on). The slots that
// stay are packed together, starting right after the constants actually used (the room reserved for
// constants is only needed while compiling), the starting data of top-level variables first
// (rio_literalData: at the top of that room, moved down with its words); every operand, address
// constant and table that names a slot is renumbered. Returns the longest chain of calls, which
// sizes the return stack.
static uint32_t rio_shareFrames(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  rio_Val *memWords = (rio_Val *)vm->mem;
  uint16_t *map = c->slotMap;
  uint32_t lo = vm->constCap, hi = c->slotHigh, s, keep, top, i;
  uint32_t start = vm->inRepl ? lo : vm->constCount; // where the slots that stay start
  // Starting data: kept with the constants.
  uint32_t data = vm->inRepl ? 0 : c->limits.consts - lo;
  uint32_t depth = rio_placeFrames(vm, &top);
  int k;
  if (!top && start == lo) { // nothing moves
    vm->constCap = lo + data;
    if (c->packing) rio_relocatePacked(vm, 0, lo, hi);
    return depth;
  }
  // The map: slots that stay, packed from start; then the shared frames, after them.
  for (s = lo; s < hi; s++) map[s] = 0;
  for (k = 0; k < vm->procCount; k++) {
    for (s = c->procDefs[k].frameStart; c->procDefs[k].shared && s < c->procDefs[k].frameEnd; s++) {
      map[s] = 1;
    }
  }
  for (s = lo, keep = start; s < hi; s++) {
    if (!map[s]) map[s] = (uint16_t)keep++;
  }
  for (k = 0; k < vm->procCount; k++) {
    rio_ProcDef *p = &c->procDefs[k];
    for (s = p->frameStart; p->shared && s < p->frameEnd; s++) {
      map[s] = (uint16_t)(keep + p->sharedStart + (s - p->frameStart));
    }
  }
#define rio_MAP_SLOT(x) ((uint32_t)(x) >= lo && (uint32_t)(x) < hi ? map[x] : (x))
#define rio_MAP_ADDR(a)                                                                          \
  ((uint32_t)(a) / 4 >= lo && (uint32_t)(a) / 4 < hi ? (uint32_t)map[(a) / 4] * 4 + ((a) & 3) :  \
    (uint32_t)(a))
  rio_mapOperands(vm->code, vm->codeLen, map, lo, hi);
  for (k = 0; k < vm->procCount; k++) { // the native procs' bodies, held out of the code
    const rio_NativeBody *held = c->procDefs[k].heldNative ? rio_heldBody(c, k) : 0;
    if (held) rio_mapOperands(rio_heldCode(held), held->instrs, map, lo, hi);
  }
  for (i = 1; i < vm->constCount; i++) { // address constants
    if (rio_bitGet(c->constIsAddr, i)) memWords[i].u = rio_MAP_ADDR(memWords[i].u);
  }
  for (s = lo; s < lo + data; s++) { // starting data, down to its place (and its Strings' marks)
    int isString = rio_bitGet(c->constIsString, s);
    memWords[map[s]] = memWords[s];
    rio_bitClear(c->constIsString, s);
    if (isString) rio_bitSet(c->constIsString, map[s]);
  }
  for (s = start; s < lo; s++) rio_bitClear(c->exposed, s); // unused constant room
  for (s = lo; s < hi; s++) { // address-taken marks follow their slots, which only move down
    int wasExposed = rio_bitGet(c->exposed, s);
    rio_bitClear(c->exposed, s);
    if (wasExposed && map[s] < keep) rio_bitSet(c->exposed, map[s]);
  }
  for (k = 0; k < c->symCount; k++) { // variables
    if (c->syms[k].kind == rio_SymKind_var) {
      c->syms[k].value = (int32_t)rio_MAP_ADDR(c->syms[k].value);
    }
  }
  for (k = 0; k < vm->procCount; k++) { // frames and results
    rio_ProcDef *p = &c->procDefs[k];
    if (p->frameEnd > p->frameStart) {
      uint32_t n = p->frameEnd - p->frameStart;
      p->frameStart = map[p->frameStart];
      // A dropped one's: empty.
      p->frameEnd = (uint16_t)(p->frameStart + (p->defined == 2 ? 0 : n));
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

// Packs the pc -> line table in place, from the 4-byte (pc, line) entries written while compiling.
// It's read only for runtime errors (and by the C backend), so it trades lookup speed for size: one
// byte for a step of 0-14 instructions and -4..+11 lines, which is nearly every entry, else four
// bytes: 0xF0 | step >> 8, step & 255, then the line (low byte first). rio_markLine keeps steps
// under 4096, and no entry grows, so packing in place never overtakes what's still to be read.
// Returns the size.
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
    if (step <= 14 && lineStep >= -4 && lineStep <= 11) {
      table[size++] = (uint8_t)(step << 4 | (uint32_t)(lineStep + 4));
    } else {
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

// The names the host can look up (rio_findProc, rio_findGlobal): main and the main file's names
// marked name*, or when built with rio_EXPORTS_ALL every top-level proc and global of the main
// file. Not a generic proc: the host couldn't say what its T is (Rio modules can still use it).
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

// ------------------------------------------------------------------ the survey
// (plans/two-pass-compiler.md)

// A survey reads the program through with the counting sink (codegen.c's emitter), the same front
// as a compile: a record for each proc as it ends, and its callees as it calls them; when the
// source ends, the roots, what they reach, and the frames laid out as rio_placeFrames lays them
// out. The compile after it (the real sink) checks what it writes against it: each proc as it ends
// (rio_surveyEnd), the tables (rio_surveyTables), what it drops (rio_surveyReach) and its shared
// frames (rio_surveyFrames).

void rio_setSurvey(rio_Vm *vm, rio_Survey *survey) { vm->survey = survey; }

// The record of proc k, while surveying (0: no room for it: the survey isn't made).
static rio_SurveyProc *rio_surveyRecord(rio_Vm *vm, int k) {
  rio_Survey *s = vm->survey;
  return s && vm->compiler->counting && k >= 0 && (uint32_t)k < s->procCap ? &s->procs[k] : 0;
}

// The compile's number against the survey's (of proc k, or the program's when k is -1): a
// difference is the compile's error, a compiler bug.
static void rio_surveySame(
  rio_Vm *vm, const char *what, int k, uint32_t counted, uint32_t written
) {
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

// The same, but what's written may be fewer (the survey's count a bound).
static void rio_surveyAtMost(
  rio_Vm *vm, const char *what, int k, uint32_t counted, uint32_t written
) {
  rio_surveySame(vm, what, k, counted, written <= counted ? counted : written);
}

void rio_surveyBegin(rio_Vm *vm, int k) {
  rio_Compiler *c = vm->compiler;
  rio_SurveyProc *r = rio_surveyRecord(vm, k);
  c->procConsts = vm->constCount;
  c->procStrings = c->poolUsed;
  c->procLines = c->lineCount;
  c->procCallsValue = c->procPassable = 0;
  if (!r) return;
  memset(r, 0, sizeof *r);
  c->procUses = vm->survey->useCount;
  // None: a host's proc, its body compiled whatever's reached; else rio_surveyHead.
  r->head = 0xFFFF;
  r->at = c->stmtAt;
  r->file = (uint8_t)c->curFile;
  r->calls = (uint16_t)vm->survey->callCount;
}

// Its frame ends at slotHigh, its code at codeLen.
void rio_surveyEnd(rio_Vm *vm, int k) {
  rio_Compiler *c = vm->compiler;
  rio_ProcDef *p = &c->procDefs[k];
  rio_SurveyProc got, *r;
  if (!vm->survey || (!c->counting && !c->surveyed)) return;
  if (!c->counting && (uint32_t)k >= vm->survey->procCount) { // a proc it didn't have
    rio_surveySame(vm, "procs", -1, vm->survey->procCount, (uint32_t)k + 1);
    return;
  }
  got.instrs = (uint16_t)(p->end - p->entry);
  got.frame = (uint16_t)(p->frameEnd - p->frameStart);
  got.consts = (uint16_t)(vm->constCount - c->procConsts);
  got.strings = c->poolUsed - c->procStrings;
  got.lines = (uint16_t)(c->lineCount - c->procLines);
  // Whether it has its own frame isn't known yet: see rio_surveyFinish.
  got.flags = (uint8_t)(
    (p->wantsNative ? rio_SurveyFlag_native : 0) |
      (c->procCallsValue ? rio_SurveyFlag_callsValue : 0) |
      (p->callsValues ? rio_SurveyFlag_callsValues : 0)
  );
  if (c->counting) { // recorded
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
  r = &vm->survey->procs[k]; // checked
  rio_surveySame(vm, "instructions", k, r->instrs, got.instrs);
  rio_surveySame(vm, "frame", k, r->frame, got.frame);
  rio_surveySame(vm, "constants", k, r->consts, got.consts);
  rio_surveySame(vm, "string bytes", k, r->strings, got.strings);
  rio_surveySame(vm, "line entries", k, r->lines, got.lines);
  rio_surveySame(vm, "flags", k, r->flags & 0x31u, got.flags); // native, callsValue, callsValues
}

static int rio_shortForm(rio_Instr *in, int32_t base, int proc, uint32_t lo, uint32_t hi);
// Proc k ended, its code checked (the counting sink's): its units packed as it ends, at most: each
// instruction in the short form its operands allow, but a jump wide (packing makes one wide only if
// it's too far: no need to work out where they go), and a constant's slot too (the compile after
// may number it past 255); and what packing borrows of the pool for it.
void rio_surveyUnits(rio_Vm *vm, int k) {
  rio_Compiler *c = vm->compiler;
  rio_SurveyProc *r = rio_surveyRecord(vm, k);
  rio_ProcDef *p = &c->procDefs[k];
  uint32_t i, units = 0, borrows = ((p->end - p->entry) >> 3) * 3 + 5;
  for (i = p->entry; r && i < p->end; i++) {
    rio_Instr *in = &vm->code[i];
    int sole = in->op != rio_Op_data && !in->x && rio_shortOf[in->op] && !rio_isJump(in->op) && !(
      i + 1 < p->end && in[1].op == rio_Op_data
    );
    units += sole && rio_shortForm(in, (int32_t)p->frameStart, k, p->frameStart, p->frameEnd) &&
      !strchr(rio_shortKinds[in->x - 128], 'K') ? 1 : 2;
  }
  if (r) r->units = (uint16_t)(units < 0xFFFF ? units : 0xFFFF);
  // And rio_packRange's: its pcs, a group of 8 instructions in 3 bytes.
  if (borrows > c->scratchMost) c->scratchMost = borrows;
}

// The counting sink's: curProc calls k.
void rio_surveyCall(rio_Vm *vm, int k) {
  rio_Compiler *c = vm->compiler;
  rio_Survey *s = vm->survey;
  rio_SurveyProc *from = rio_surveyRecord(vm, c->curProc), *to = rio_surveyRecord(vm, k);
  uint32_t i;
  if (c->curProc < 0) { // top-level code's: a root
    if (to) to->flags |= rio_SurveyFlag_top;
    return;
  }
  if (!from) return;
  for (i = from->calls; i < s->callCount && i < s->callCap; i++) { // its calls so far: once each
    if (s->calls[i] == k) return;
  }
  if (s->callCount < s->callCap) s->calls[s->callCount] = (uint16_t)k;
  s->callCount++;
}

// The counting sink's: proc k's head is declared, its body next.
void rio_surveyHead(rio_Vm *vm, int k) {
  rio_SurveyProc *r = rio_surveyRecord(vm, k);
  vm->compiler->procPassable = 1;
  if (r) r->head = (uint16_t)(vm->compiler->slotHigh - vm->compiler->procDefs[k].frameStart);
}

// A use or a run of constants (run: its words, else 0) by proc `by` (0xFFFF: top-level code's),
// once a proc: whether there was room to note it.
static int rio_surveyNote(rio_Vm *vm, uint32_t by, uint32_t first, uint32_t run) {
  rio_Survey *s = vm->survey;
  uint32_t use = by << 16 | (run ? 0x8000u : 0) | first, j;
  for (
    j = by == 0xFFFF ? 0 : vm->compiler->procUses;
    j < s->useCount;
    j += 1 + (s->uses[j] >> 15 & 1)
  ) {
    if (s->uses[j] == use && (!run || s->uses[j + 1] == run)) return 1;
  }
  if (s->useCount + (run ? 2 : 1) > s->useCap) return 0;
  s->uses[s->useCount++] = use;
  if (run) s->uses[s->useCount++] = run;
  return 1;
}

// Constants n from first, made (found 0) or found already made by the code being compiled (the
// counting sink's), so the layout knows which a compile of what's reached makes (rio_surveyFinish):
// each one's maker, and whether it was made with the one before; each use of one another proc made
// (top-level code's, and a host's proc's, whose body's compiled whatever's reached: kept); and a
// run found that it, or what's written, may not find made so, the compile after making it again.
// What there's no room to note is kept, or its words counted.
void rio_surveyConsts(rio_Vm *vm, uint32_t first, uint32_t n, int found) {
  rio_Compiler *c = vm->compiler;
  rio_Survey *s = vm->survey;
  uint32_t i, by = c->procPassable ? (uint32_t)(c->curProc + 1) : 0;
  if (!s || !s->makers || first + n > s->makerCap || (by && !rio_surveyRecord(vm, c->curProc))) {
    return;
  }
  if (!found) {
    for (i = first; i < first + n; i++) {
      s->makers[i] = (uint16_t)by;
      s->constMarks[i] = (uint8_t)(i > first ? rio_SurveyConst_withLast : 0);
    }
    return;
  }
  // Found in words whose values are where things are: made again, maybe.
  for (i = first; i < first + n; i++) {
    if (s->constMarks[i] & rio_SurveyConst_layout) {
      s->runWords += n;
      break;
    }
  }
  for (i = first + 1; i < first + n && (s->constMarks[i] & rio_SurveyConst_withLast); i++) {}
  if (
    n > 1 && (i < first + n || (s->makers[first] && s->makers[first] != by)) &&
    !rio_surveyNote(vm, by ? by - 1 : 0xFFFF, first, n)
  ) {
    s->runWords += n; // not made all with its first, or by another proc
  }
  for (i = first; i < first + n; i++) {
    if (!by || (s->makers[i] && s->makers[i] != by && !rio_surveyNote(vm, by - 1, i, 0))) {
      s->constMarks[i] |= rio_SurveyConst_kept;
    }
  }
}

// Constants n from first whose values depend on where things are laid out (a print descriptor's:
// where its names and its fields' descriptors are). Pass two lays them out otherwise, so a number
// pass one found among them may not be there to find: such a find is counted as made again
// (2026-12-12: a plain 32 found in a descriptor's index of constant 32, which pass two had at 31).
void rio_surveyLayoutWords(rio_Vm *vm, uint32_t first, uint32_t n) {
  rio_Survey *s = vm->survey;
  uint32_t i;
  if (!vm->compiler->counting || !s || !s->makers || first + n > s->makerCap) return;
  for (i = first; i < first + n; i++) s->constMarks[i] |= rio_SurveyConst_layout;
}

// A literal of the code being compiled undone, folded: what it took of the constants and slots for
// a while.
void rio_surveyUndo(rio_Vm *vm, uint32_t consts, uint32_t slots) {
  rio_Survey *s = vm->survey;
  rio_SurveyProc *r = rio_surveyRecord(vm, vm->compiler->curProc);
  if (!s) return;
  if (vm->compiler->curProc < 0) {
    if (consts > s->topConstsOver) s->topConstsOver = consts;
    if (slots > s->topSlotsOver) s->topSlotsOver = slots;
  } else if (r) {
    if (consts > r->constsOver) r->constsOver = (uint16_t)(consts < 0xFFFF ? consts : 0xFFFF);
    if (slots > r->slotsOver) r->slotsOver = (uint16_t)(slots < 0xFFFF ? slots : 0xFFFF);
  }
}

static int rio_isHostName(rio_Compiler *c, rio_Symbol *y);

// Where proc k's frame ends in the shared area, as laid out so far (none: where it starts).
static uint32_t rio_sharedEnd(const rio_SurveyProc *r) {
  int shared = (r->flags & rio_SurveyFlag_reached) && r->frame && !(
    r->flags & rio_SurveyFlag_ownFrame
  );
  return r->sharedAt + (shared ? r->frame : 0u);
}

// The frames laid out as rio_placeFrames lays out what's written: each reached proc's above the
// frames of everything it can call (a call through a value: any callback), in two rounds, the procs
// that never call through a value first; a proc not reached at the bottom, taking no room.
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

// The survey, the source read to its end: the program's totals; the roots (what's a callback, the
// host's names, what top-level code calls), what they reach through the calls, and what that is;
// the layout
// the tables as the program filled them, so far (all of it, when the source has ended).
static void rio_surveyUse(rio_Vm *vm, rio_Survey *s) {
  rio_Compiler *c = vm->compiler;
  uint32_t data = c->limits.consts - vm->constCap;
  s->cap = c->limits;
  s->used = c->high; // symbols, names, blocks, expressions; the rest here
  s->used.types = (uint32_t)c->typeCount;
  s->used.fields = (uint32_t)c->fieldCount;
  s->used.procs = (uint32_t)vm->procCount;
  s->used.params = (uint32_t)c->paramCount;
  s->used.consts = vm->constCount + data > c->constsMost ? vm->constCount + data : c->constsMost;
  s->used.slots = c->slotHigh > c->slotsMost ? c->slotHigh : c->slotsMost;
  s->used.modules = (uint32_t)c->moduleCount;
  s->used.code = rio_codeAt(vm);
  s->used.native = c->nativeUsed ? c->nativeUsed + c->nativeScratch : 0;
  s->scratchMost = c->scratchMost;
  s->stoppedAt = c->curFile == 1 ? c->tok.at : 0;
}

static void rio_surveyFinish(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  rio_Survey *s = vm->survey;
  uint32_t n = (uint32_t)vm->procCount, k, j, changed;
  uint32_t consts = 1, slots = c->slotHigh, constsOver = s->topConstsOver,
    slotsOver = s->topSlotsOver, runs = s->runWords;
  s->procCount = n; // read to the end: s->used is all of it
  // No room for them all: not made.
  if (n > s->procCap || s->callCount > s->callCap || s->callCount > 0xFFFF) {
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
  // A frame is its own when any slot of it has its address taken: by the proc, or by a caller
  // passing it something by address, after it ended.
  for (k = 0; k < n; k++) {
    rio_ProcDef *p = &c->procDefs[k];
    if (p->usedAsValue) s->procs[k].flags |= rio_SurveyFlag_value;
    for (j = p->frameStart; j < p->frameEnd; j++) {
      if (rio_bitGet(c->exposed, j)) s->procs[k].flags |= rio_SurveyFlag_ownFrame;
    }
  }
  for (k = 0; k < (uint32_t)c->symCount; k++) {
    if (c->syms[k].kind == rio_SymKind_proc && rio_isHostName(c, &c->syms[k])) {
      s->procs[c->syms[k].value].flags |= rio_SurveyFlag_host;
    }
  }
  for (k = 0; k < n; k++) {
    if (s->procs[k].flags & (rio_SurveyFlag_value | rio_SurveyFlag_host | rio_SurveyFlag_top)) {
      s->procs[k].flags |= rio_SurveyFlag_reached;
    }
  }
  do { // callees come before their callers: from the last, most is reached in one round
    changed = 0;
    for (k = n; k-- > 0;) {
      const rio_SurveyProc *p = &s->procs[k];
      if (!(p->flags & rio_SurveyFlag_reached)) continue;
      for (j = p->calls; j < (uint32_t)p->calls + p->callees; j++) {
        if (!(s->procs[s->calls[j]].flags & rio_SurveyFlag_reached)) {
          s->procs[s->calls[j]].flags |= rio_SurveyFlag_reached, changed = 1;
        }
      }
    }
  } while (changed);
  s->reached = 0;
  s->reachedInstrs = s->instrs;
  s->reachedStrings = s->strings;
  s->slots = c->slotHigh;
  for (k = 0; k < n; k++) {
    const rio_SurveyProc *p = &s->procs[k];
    if (p->flags & rio_SurveyFlag_reached) {
      s->reached++;
      if (p->constsOver > constsOver) constsOver = p->constsOver;
      if (p->slotsOver > slotsOver) slotsOver = p->slotsOver;
      if (s->reachedBits) s->reachedBits[k / 8] |= (uint8_t)(1u << (k % 8));
    } else {
      // Not written: its code and the jump around it; its body passed over, its strings and slots.
      s->reachedInstrs -= p->instrs + 1u;
      if (p->head == 0xFFFF) continue;
      s->reachedStrings -= p->strings;
      slots -= p->frame - p->head;
    }
  }
  // What's written needs: the constants top-level code and the reached procs make or use (one an
  // unreached proc made, a reached one uses, is made by that one); a run they found, again, unless
  // what made it with its first made it all and is written (it makes it, or finds it, the same);
  // the slots, all but the unreached procs' bodies'; and the most a literal took for a while on top
  // of each.
// by: a maker, proc + 1 (0: none).
#define rio_WRITES(by) (!(by) || (s->procs[(by) - 1].flags & rio_SurveyFlag_reached))
  for (k = 0; s->makers && k < s->useCount; k++) {
    uint32_t by = s->uses[k] >> 16, at = s->uses[k] & 0x7FFF,
      words = s->uses[k] & 0x8000 ? s->uses[++k] : 0, i;
    if (by != 0xFFFF && !rio_WRITES(by + 1)) continue;
    if (!words) {
      s->constMarks[at] |= rio_SurveyConst_kept;
    } else {
      for (i = at + 1; i < at + words && (s->constMarks[i] & rio_SurveyConst_withLast); i++) {}
      if (i < at + words || !rio_WRITES(s->makers[at])) runs += words;
    }
  }
  for (k = 1; k < s->consts; k++) {
    consts += !s->makers || (s->constMarks[k] & rio_SurveyConst_kept) || rio_WRITES(s->makers[k]);
  }
#undef rio_WRITES
  s->reachedConsts = consts + runs + constsOver + s->data;
  s->reachedSlots = slots + slotsOver;
  rio_surveyLayout(s);
  s->made = 1;
}

// The compile's tables, the source read to its end, against the survey's (all the instructions, and
// the line entries, only when procs weren't packed as they ended: that moves code and adds entries)
static void rio_surveyTables(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  rio_Survey *s = vm->survey;
#ifdef rio_SURVEY_CHECK // a test build: every compile that works is checked
  if (!c->surveyed && !vm->checking && !rio_failed(vm)) {
    rio_FAIL(, "survey: not made (an error only the survey had, or no room for its records)");
  }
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

// What the compile keeps (rio_dropUnused: defined 2, dropped), against what the survey reached.
static void rio_surveyReach(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  int k;
  if (!c->surveyed || rio_failed(vm)) return;
  for (k = 0; k < vm->procCount; k++) {
    rio_surveySame(
      vm, "reached", k, (vm->survey->procs[k].flags & rio_SurveyFlag_reached) != 0,
      c->procDefs[k].defined != 2
    );
  }
}

// The compile's shared frames (rio_placeFrames), against the survey's layout, when the compile
// dropped what the survey didn't reach (it may keep them all, with no room to cut them out).
static void rio_surveyFrames(rio_Vm *vm, uint32_t depth) {
  rio_Compiler *c = vm->compiler;
  rio_Survey *s = vm->survey;
  uint32_t top = 0;
  int k;
  if (!c->surveyed || rio_failed(vm)) return;
  for (k = 0; k < vm->procCount; k++) {
    if (((s->procs[k].flags & rio_SurveyFlag_reached) != 0) != (c->procDefs[k].defined != 2)) {
      return;
    }
    if (c->procDefs[k].sharedEnd > top) top = c->procDefs[k].sharedEnd;
  }
  for (k = 0; k < vm->procCount; k++) {
    rio_surveySame(vm, "shared frame's start", k, s->procs[k].sharedAt, c->procDefs[k].sharedStart);
    rio_surveySame(
      vm, "shared frame's end", k, rio_sharedEnd(&s->procs[k]), c->procDefs[k].sharedEnd
    );
    rio_surveySame(vm, "depth of calls", k, s->procs[k].depth, c->procDefs[k].depth);
  }
  rio_surveySame(vm, "shared frames' top", -1, s->sharedTop, top);
  rio_surveySame(vm, "depth of calls", -1, s->depth, depth);
}

// How full compiling got (rio_Usage), while the compiler's tables are still there.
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
  u->used.code = vm->code == c->scratchCode ?
    (c->codeHigh ? c->codeHigh : vm->codeLen) + c->packedInstrs : 0;
  for (k = 0; k < vm->procCount; k++) u->droppedProcs += c->procDefs[k].defined == 2;
  u->droppedCode = vm->written ? vm->unwritten : 0; // as the survey counted them
  // The most it could have had: what it has, and the pool's free middle, which it shares.
  if (u->used.code) {
    // And the procs packed as they ended.
    uint32_t most = vm->codeCap + (c->poolCap - c->poolUsed) / (uint32_t)sizeof(rio_Instr) +
      c->packedInstrs;
    u->cap.code = most > 65535 ? 65535 : most;
  }
  u->room = c->room;
  u->source = c->source;
  u->window = c->carved;
  // The strings, and the line table growing down from the top.
  u->strings = c->poolUsed + (c->lineTableTop - c->poolCap);
  u->stringCap = c->lineTableTop;
  u->mem = vm->memSize;
  u->wanted = c->bigWanted;
  u->left = c->bigLeft;
}

// Packs the finished code into the run form (internal.h: rio_codeFrames): each instruction short, 4
// bytes, when its op has a short form and its operands fit (rio_SHORT_OPS), else wide, 8 (two
// units), then its data word (two more); pcs count units, a proc's slots are named from its frame,
// a call names its proc by number. A short jump whose target turns out too far is made wide, and
// the pcs worked out again, until none is (a wide one never goes back, so it ends). In place, front
// to back: an instruction goes no later than it was. The new pcs, kept sparsely (each 8th
// instruction's, and a bit an instruction, set for a short one: rio_packedAt), go in the slot map
// (done with, once frames are shared), or the pool's free middle; without room for them, the
// compile's out of room (its size never depends on room). Which are short: x 1, while it works (no
// op with a short form uses x).
// instruction i's new pc, from the pcs of each 8th (at) and the bits of the short ones (shortBits).
static uint32_t rio_packedAt(const uint16_t *at, const uint8_t *shortBits, uint32_t i) {
  uint32_t b = shortBits[i >> 3] & ((1u << (i & 7)) - 1), pc = at[i >> 3] + (i & 7) * 2;
  for (; b; b &= b - 1) pc--;
  return pc;
}
// The frame instruction i is in starts at (0: top-level code), the procs searched from *p on (in
// order).
static int32_t rio_baseAt(rio_Compiler *c, int procCount, int *p, uint32_t i) {
  while (*p < procCount && c->procDefs[*p].end <= i) (*p)++;
  return *p < procCount && c->procDefs[*p].entry <= i ? c->procDefs[*p].frameStart : 0;
}
// The short form instruction in can take, into its x (0: none), its frame starting at base; for a
// proc packed as it ends (proc), a slot outside its frame [lo, hi) only in a wide form. A jump's
// target is taken as near (rio_packRange then makes one too far wide). Whether it's short.
static int rio_shortForm(rio_Instr *in, int32_t base, int proc, uint32_t lo, uint32_t hi) {
  int s, tries, k;
  // Then, an op whose operands commute, them swapped.
  for (tries = 0; tries < 2 && !in->x; tries++) {
    if (tries) {
      uint16_t t = in->b;
      if (!rio_commutes(in->op)) break;
      in->b = in->c, in->c = t;
    }
    // Each form.
    for (
      s = rio_shortOf[in->op];
      s < rio_Op_s_end && !in->x;
      s = s < rio_Op_s_more ? rio_Op_s_more : s + 1
    ) {
      const char *kinds = rio_shortKinds[s - 128];
      int ok = rio_wideOf[s - 128] == in->op;
      for (k = 0; k < 3 && ok; k++) {
        int32_t v = k == 0 ? in->a : k == 1 ? in->b : in->c;
        if (kinds[k] == 'S') {
          ok = v - base >= -rio_SHORT_BIAS && v - base < rio_SHORT_BIAS && (
            proc < 0 || ((uint32_t)v >= lo && (uint32_t)v < hi)
          );
        } else if (kinds[k] == 'I' || kinds[k] == 'K') {
          ok = v < 256;
        } else if (kinds[k] == 'P') {
          ok = v < 256;
        }
      }
      if (ok) in->x = (uint8_t)s;
    }
    if (tries && !in->x) {
      uint16_t t = in->b;
      in->b = in->c, in->c = t;
    }
  }
  return in->x != 0;
}
// Packs code[from, to) in place (from units + from * 2): the whole program's code at the end (proc
// -1), or with procs packed as they end (plans/packed-procs.md) the top-level code there, and each
// proc (proc) as it ends: its own frame's slots in short forms named from its frame (as at the end:
// frames move whole), any other slot only in a wide form, and every wide form's slots from mem's
// start, made its frame's at the end (rio_relocatePacked); its jumps from its start. Returns its
// units.
static uint32_t rio_packRange(rio_Vm *vm, uint32_t from, uint32_t to, int proc) {
  rio_Compiler *c = vm->compiler;
  uint32_t n = to - from, i, k, pc = 0, tmp = (c->poolUsed + 1) & ~1u, changed,
    groups = (n >> 3) + 1;
  uint32_t *units = (uint32_t *)(void *)vm->code + from * 2;
  rio_Instr *code = vm->code + from;
  // Its frame.
  uint32_t lo = proc >= 0 ? c->procDefs[proc].frameStart : 0,
    hi = proc >= 0 ? c->procDefs[proc].frameEnd : 0;
  uint16_t *at = proc < 0 && groups * 3 <= c->limits.slots * 2 ? c->slotMap :
    tmp + groups * 3 <= c->poolCap ? (uint16_t *)(void *)(c->pool + tmp) : 0;
  if (proc >= 0 && groups * 3 + 2 > c->scratchMost) c->scratchMost = groups * 3 + 2;
  uint8_t *shortBits = (uint8_t *)(at + groups);
  int p;
#define rio_AT_OF(i) rio_packedAt(at, shortBits, (uint32_t)(i))
// Is instruction i short for now? Its x holds its short op.
#define rio_SHORT_NOW(i) (code[i].op != rio_Op_data && rio_shortOf[code[i].op] && code[i].x)
#define rio_BASE_AT(i)                                                                           \
  (proc >= 0 ? (int32_t)lo : c->packing ? 0 : rio_baseAt(c, vm->procCount, &p, from + (i)))
  // No room for its pcs: it's tried again with more. It never goes all wide, so its size doesn't
  // depend on the room.
  if (!at) rio_FAIL_FULL(0, rio_Table_room, "out of compiler memory");
  // The form its operands allow (a jump's target taken as near, for now).
  for (i = 0, p = 0; i < n; i++) {
    rio_Instr *in = &code[i];
    if (
      in->op == rio_Op_data || in->x || !rio_shortOf[in->op] ||
      (i + 1 < n && in[1].op == rio_Op_data)
    ) {
      continue;
    }
    rio_shortForm(in, rio_BASE_AT(i), proc, lo, hi);
  }
  do { // the pcs; a short jump too far made wide
    memset(shortBits, 0, groups);
    for (i = 0, pc = 0; i < n; i++) {
      if (!(i & 7)) at[i >> 3] = (uint16_t)pc;
      if (rio_SHORT_NOW(i)) shortBits[i >> 3] |= (uint8_t)(1u << (i & 7));
      pc += rio_SHORT_NOW(i) ? 1 : 2;
      if (pc > 65535) rio_FAIL(0, "the program's code is too long"); // pcs are 16 bits
    }
    if (!(n & 7)) at[n >> 3] = (uint16_t)pc;
    changed = 0;
    for (i = 0; i < n; i++) {
      if (rio_SHORT_NOW(i) && rio_isJump(code[i].op)) {
        int32_t d = (int32_t)rio_AT_OF(code[i].c - from) - (int32_t)rio_AT_OF(i);
        if (d < -128 || d > 127) code[i].x = 0, changed = 1;
      }
    }
  } while (changed);
  for (i = 0, p = 0; i < n; i++) { // written, front to back
    rio_Instr in = code[i];
    uint32_t base = (uint32_t)rio_BASE_AT(i);
    if (in.op == rio_Op_data) { // its slot, if it names one, stays counted from mem's start
      memcpy(units + rio_AT_OF(i), &in, sizeof in);
      continue;
    }
    if (rio_shortOf[in.op] && in.x) {
      const char *kinds = rio_shortKinds[in.x - 128];
      uint32_t v[3];
      uint8_t out[4] = {0, 0, 0, 0};
      v[0] = in.a;
      v[1] = in.b;
      v[2] = in.c;
      out[0] = in.x;
      for (k = 0; k < 3; k++) {
        int f = rio_shortField(kinds, (int)k) + 1;
        // From mem's start.
        if (kinds[k] == 'G') {
          out[2] = (uint8_t)v[k], out[3] = (uint8_t)(v[k] >> 8);
        } else if (kinds[k] != '-') {
          out[f] = (uint8_t)(
            kinds[k] == 'S' ? v[k] - base + rio_SHORT_BIAS : kinds[k] == 'J' ?
              rio_AT_OF(v[k] - from) - rio_AT_OF(i) : v[k]
          ); // I, K, P: as they are; a call names its proc's number
        }
      }
      memcpy(units + rio_AT_OF(i), out, 4);
      continue;
    }
    {
      int which = rio_slotOperands(in.op);
      // A proc packed as it ends: from mem's start, for now.
      uint16_t shift = (uint16_t)(proc >= 0 ? 0 : rio_FRAME_BIAS - base);
      if (which & 1) in.a = (uint16_t)(in.a + shift);
      if (which & 2) in.b = (uint16_t)(in.b + shift);
      if (which & 4) in.c = (uint16_t)(in.c + shift);
      if (rio_isJump(in.op)) in.c = (uint16_t)rio_AT_OF(in.c - from);
      memcpy(units + rio_AT_OF(i), &in, sizeof in);
    }
  }
  // Procs packed as they ended are laid out after, by rio_placePacked.
  for (p = 0; proc < 0 && !c->packing && p < vm->procCount; p++) {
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

// ------------------------------------------------------------------ procs packed as they end
// (plans/packed-procs.md)

// A record in the store, from its top: [its units][its lines (pc from its start, line)][its header:
// its instructions, units, lines, proc]; each part a multiple of 8 bytes.
static uint8_t *rio_recordTop(rio_Compiler *c, int k) {
  return c->pool - (uint32_t)c->procDefs[k].entry * 8u;
}
static void rio_recordHead(rio_Compiler *c, int k, uint16_t h[4]) {
  memcpy(h, rio_recordTop(c, k) - 8, 8);
}
static uint32_t rio_recordBytes(const uint16_t h[4]) {
  return ((h[1] * 4u + 7u) & ~7u) + ((h[2] * 4u + 7u) & ~7u) + 8u;
}
static uint32_t rio_packedLen(rio_Compiler *c, int k) {
  uint16_t h[4];
  memcpy(h, c->pool - (uint32_t)c->procDefs[k].entry * 8u - 8, 8);
  return h[1];
}
static uint32_t *rio_recordUnits(rio_Compiler *c, int k) {
  uint16_t h[4];
  rio_recordHead(c, k, h);
  return (uint32_t *)(void *)(rio_recordTop(c, k) - rio_recordBytes(h));
}

// Proc k, ended (its code [entry, end) in the array): packed into the store, its lines with it,
// and the array rewound to its start, the jump around it (skip) gone too when it's just before.
void rio_packProc(rio_Vm *vm, int k, int skip) {
  rio_Compiler *c = vm->compiler;
  rio_ProcDef *p = &c->procDefs[k];
  uint32_t from = p->entry, n = p->end - p->entry, units, lines = 0, codeBytes, lineBytes, bytes, j,
    cap;
  uint8_t *dst;
  uint16_t e[2], h[4];
  units = rio_packRange(vm, from, p->end, k);
  if (rio_failed(vm)) return;
  if (c->surveyed && (uint32_t)k < vm->survey->procCount) {
    rio_surveyAtMost(vm, "packed units", k, vm->survey->procs[k].units, units);
  }
  while (lines < c->lineCount) { // its lines: the newest, at the table's bottom
    memcpy(e, c->pool + c->poolCap + lines * 4, 4);
    if (e[0] < from) break;
    lines++;
  }
  if (
    (!lines || (memcpy(e, c->pool + c->poolCap + (lines - 1) * 4, 4), e[0] != from)) &&
    lines < c->lineCount
  ) {
    // No line of its own at its start, as a one-line proc's is on the line before's: that line,
    // made its own.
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
  // Room under the store, above what code stays.
  while ((uint32_t)(c->pool - (uint8_t *)vm->code) < c->storeBytes + bytes + from * 8) {
    if (!rio_moreCode(vm)) rio_FAIL_FULL(, rio_Table_room, "code too large");
  }
  dst = c->pool - c->storeBytes - bytes;
  memmove(dst, (uint8_t *)vm->code + from * 8, units * 4);
  for (j = 0; j < lines; j++) { // oldest first, from its start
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
  while (c->lineCount) { // the lines of what's gone with it: the jump around it
    memcpy(e, c->pool + c->poolCap, 4);
    if (e[0] < vm->codeLen) break;
    c->poolCap += 4;
    c->lineCount--;
  }
  c->lastLine = 0xFFFFFFFFu; // the next code's line noted afresh
  cap = (uint32_t)(c->pool - c->storeBytes - (uint8_t *)vm->code) / (uint32_t)sizeof(rio_Instr);
  vm->codeCap = cap > 65535 ? 65535 : cap;
}

// A packed proc's instruction at units[at] (of len), in the wide form as far as finding calls goes
// (its op, and a call's proc in c): how many units it takes.
static uint32_t rio_packedAt1(const uint32_t *units, uint32_t at, uint32_t len, rio_Instr *out) {
  uint32_t n = rio_unitsAt(units, at, len);
  memset(out, 0, sizeof *out);
  if (n > 1) {
    memcpy(out, units + at, sizeof *out);
  } else {
    uint8_t sh[4];
    const char *kinds;
    int k;
    memcpy(sh, units + at, 4);
    kinds = rio_shortKinds[sh[0] - 128];
    out->op = rio_wideOf[sh[0] - 128];
    for (k = 0; k < 3; k++) {
      if (kinds[k] == 'P') { // a call's proc, by number
        uint16_t v = sh[rio_shortField(kinds, k) + 1];
        if (k == 0) {
          out->a = v;
        } else if (k == 1) {
          out->b = v;
        } else {
          out->c = v;
        }
      }
    }
  }
  return n;
}

// The slots each packed proc names, made its frame's and the program's as frames are shared: its
// wide forms' from mem's start, made its frame's; G fields and data words' renumbered (map: none,
// if none moved).
static void rio_relocatePacked(rio_Vm *vm, const uint16_t *map, uint32_t lo, uint32_t hi) {
  rio_Compiler *c = vm->compiler;
  int k;
#define rio_MAP(x)                                                                               \
  (map && (uint32_t)(x) >= lo && (uint32_t)(x) < hi ? (uint32_t)map[x] : (uint32_t)(x))
  for (k = 0; k < vm->procCount; k++) {
    rio_ProcDef *p = &c->procDefs[k];
    uint16_t h[4];
    uint32_t *u, at = 0, n, j;
    if (!p->packed || p->defined == 2) continue;
    rio_recordHead(c, k, h);
    u = rio_recordUnits(c, k);
    while (at < h[1]) {
      n = rio_unitsAt(u, at, h[1]);
      // A short form: a G or K field, from mem's start (a K under 256 may be a global's, when the
      // constants are few; slots only move down).
      if (n == 1) {
        uint8_t sh[4];
        const char *kinds;
        memcpy(sh, u + at, 4);
        kinds = rio_shortKinds[sh[0] - 128];
        for (j = 0; j < 3; j++) {
          if (kinds[j] == 'G') {
            uint32_t v = rio_MAP((uint32_t)sh[2] | (uint32_t)sh[3] << 8);
            sh[2] = (uint8_t)v, sh[3] = (uint8_t)(v >> 8);
          } else if (kinds[j] == 'K') {
            int f = rio_shortField(kinds, (int)j) + 1;
            sh[f] = (uint8_t)rio_MAP(sh[f]);
          }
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
        // Its data word: a slice's slot, and a builder op's (a T's size), from mem's start.
        if (n == 4) {
          rio_Instr d;
          memcpy(&d, u + at + 2, sizeof d);
          if (
            in.op == rio_Op_slice ||
            ((in.op == rio_Op_lidx || in.op == rio_Op_pusha || in.op == rio_Op_pushs ||
              in.op == rio_Op_popa || in.op == rio_Op_lrem || in.op == rio_Op_lswap) && d.a)
          ) {
            d.a = (uint16_t)rio_MAP(d.a);
          }
          memcpy(u + at + 2, &d, sizeof d);
        }
      }
      at += n;
    }
    rio_tightenPacked(vm, k);
  }
#undef rio_MAP
}

// Where unit at of a packed proc is once those marked in shrunk (a bit each, by unit) are made
// short.
static uint32_t rio_tightAt(const uint8_t *shrunk, uint32_t at) {
  uint32_t i, saved = 0;
  for (i = 0; i < at; i++) saved += shrunk[i >> 3] >> (i & 7) & 1;
  return at - saved;
}
// Packed proc k, its slots final (rio_relocatePacked): each wide form that has a short one now, as
// the program's laid out (a global, or another frame's slot, near its frame), made short, as
// packing at the end makes it; its jumps moved with the code (a short one's still in reach: they
// only come nearer). So a proc packed as it ends is as tight as one packed at the end, and the code
// is the same whatever the room. Which are made short: a bit each, in the pool's room past its
// strings (what rio_packRange borrows, the survey counted: scratchMost).
static void rio_tightenPacked(rio_Vm *vm, int k) {
  rio_Compiler *c = vm->compiler;
  rio_ProcDef *p = &c->procDefs[k];
  uint16_t h[4];
  uint32_t *u, len, at, n, out, count = 0, j, bytes;
  uint8_t *top, *shrunk;
  rio_recordHead(c, k, h);
  u = rio_recordUnits(c, k);
  len = h[1];
  bytes = (len >> 3) + 1;
  if (c->poolCap - c->poolUsed < bytes) rio_FAIL_FULL(, rio_Table_room, "out of compiler memory");
  shrunk = c->pool + c->poolUsed;
  memset(shrunk, 0, bytes);
  // Which: each, in its short form from now on (its operands as it takes them).
  for (at = 0; at < len; at += n) {
    rio_Instr in, abs;
    int which;
    n = rio_unitsAt(u, at, len);
    if (n != 2) continue;
    memcpy(&in, u + at, sizeof in);
    if (in.x || !rio_shortOf[in.op] || rio_isJump(in.op)) continue;
    abs = in; // its slots from mem's start, as rio_shortForm takes them
    which = rio_slotOperands(in.op);
    if (which & 1) abs.a = (uint16_t)(in.a + p->frameStart - rio_FRAME_BIAS);
    if (which & 2) abs.b = (uint16_t)(in.b + p->frameStart - rio_FRAME_BIAS);
    if (which & 4) abs.c = (uint16_t)(in.c + p->frameStart - rio_FRAME_BIAS);
    if (!rio_shortForm(&abs, (int32_t)p->frameStart, -1, 0, 0)) continue;
    memcpy(u + at, &abs, sizeof abs);
    shrunk[at >> 3] |= (uint8_t)(1u << (at & 7));
    count++;
  }
  if (!count) return;
  for (at = 0; at < len; at += n) { // jumps: where they go, as the code will be
    n = rio_unitsAt(u, at, len);
    if (n == 1) {
      uint8_t sh[4];
      const char *kinds;
      memcpy(sh, u + at, 4);
      kinds = rio_shortKinds[sh[0] - 128];
      for (j = 0; j < 3; j++) {
        if (kinds[j] == 'J') {
          int f = rio_shortField(kinds, (int)j) + 1;
          uint32_t to = (uint32_t)((int32_t)at + (int8_t)sh[f]);
          sh[f] = (uint8_t)(int8_t)(
            (int32_t)rio_tightAt(shrunk, to) - (int32_t)rio_tightAt(shrunk, at)
          );
        }
      }
      memcpy(u + at, sh, 4);
    } else if (!(shrunk[at >> 3] >> (at & 7) & 1)) {
      rio_Instr in;
      memcpy(&in, u + at, sizeof in);
      if (rio_isJump(in.op)) {
        in.c = (uint16_t)rio_tightAt(shrunk, in.c);
        memcpy(u + at, &in, sizeof in);
      }
    }
  }
  for (at = out = 0; at < len; at += n) { // made short, the code moved down onto them
    n = rio_unitsAt(u, at, len);
    if (shrunk[at >> 3] >> (at & 7) & 1) {
      rio_Instr in;
      const char *kinds;
      uint32_t v[3];
      uint8_t sh[4] = {0, 0, 0, 0};
      memcpy(&in, u + at, sizeof in);
      kinds = rio_shortKinds[in.x - 128];
      v[0] = in.a;
      v[1] = in.b;
      v[2] = in.c;
      sh[0] = in.x;
      for (j = 0; j < 3; j++) {
        int f = rio_shortField(kinds, (int)j) + 1;
        if (kinds[j] == 'G') {
          sh[2] = (uint8_t)v[j], sh[3] = (uint8_t)(v[j] >> 8);
        } else if (kinds[j] != '-') {
          sh[f] = (uint8_t)(kinds[j] == 'S' ? v[j] - p->frameStart + rio_SHORT_BIAS : v[j]);
        }
      }
      memcpy(u + out, sh, 4);
      out++;
    } else {
      memmove(u + out, u + at, n * 4u);
      out += n;
    }
  }
  top = rio_recordTop(c, k);
  h[1] = (uint16_t)out;
  memcpy(top - 8, h, 8); // its units fewer: where they start, from its top, nearer
  memmove(rio_recordUnits(c, k), u, out * 4u);
}

// The room between the code (units, from the array's start) and the store under the pool: the store
// moved down onto the code, and the gap given to the pool (its strings moved down, the line table
// where it is), for the lines and the tables the end makes.
static void rio_givePool(rio_Vm *vm, uint32_t units) {
  rio_Compiler *c = vm->compiler;
  uint8_t *code = (uint8_t *)vm->code + ((units * 4u + 15u) & ~15u),
    *store = c->pool - c->storeBytes;
  uint32_t d = store > code ? (uint32_t)(store - code) & ~15u : 0, i;
  if (!d) return;
  memmove(store - d, store, c->storeBytes);
  memmove(c->pool - d, c->pool, c->poolUsed);
  c->pool -= d;
  c->poolCap += d;
  c->lineTableTop += d;
  for (
    i = 0;
    i < (uint32_t)c->literalCount && i < sizeof c->literals / sizeof c->literals[0];
    i++
  ) {
    c->literals[i].poolCap += d;
  }
  rio_repointToken(c, &c->tok);
  rio_repointToken(c, &c->peek);
  rio_repointToken(c, &c->failTok);
  rio_repointToken(c, &c->failPeek);
}

// The packed procs laid out after the top-level code (packed at the end, its units codeLen,
// topInstrs instructions), in their order: their lines onto the table after the top-level code's,
// and modules' procs as ranges of instructions; their units together at the store's top (the newest
// lowest), moved down after the top-level code, and put in their order (all of them turned round,
// then each one back); entries and ends; their wide jumps from the program's start. A proc dropped
// at the end: empty, where it'd be.
static void rio_placePacked(rio_Vm *vm, uint32_t topInstrs) {
  rio_Compiler *c = vm->compiler;
  uint32_t *units = (uint32_t *)(void *)vm->code, top = vm->codeLen, instr = topInstrs, block = 0,
    i, j, pos;
  uint8_t *w;
  uint16_t h[4], e[2];
  int k, m;
  rio_givePool(vm, top); // the room the procs left, under the store, for their lines
  w = c->pool;
  // Each module's procs, as instructions: from the ones before them.
  for (m = 2; m < c->moduleCount; m++) {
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
  for (k = 0; k < vm->procCount; k++) { // lines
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
  for (k = 0; k < vm->procCount; k++) { // their units, together at the top (oldest highest)
    uint32_t *u;
    if (!c->procDefs[k].packed || c->procDefs[k].defined == 2) continue;
    rio_recordHead(c, k, h);
    u = rio_recordUnits(c, k);
    w -= h[1] * 4u;
    memmove(w, u, h[1] * 4u);
    c->procDefs[k].end = h[1]; // its units, for now
    block += h[1];
  }
  if (top + block > 65535) rio_FAIL(, "the program's code is too long"); // pcs are 16 bits
  memmove(units + top, w, block * 4u);
  for (i = top, j = top + block; i + 1 < j; i++, j--) {
    uint32_t t = units[i];
    units[i] = units[j - 1];
    units[j - 1] = t;
  }
  for (k = 0, pos = top; k < vm->procCount; k++) {
    rio_ProcDef *p = &c->procDefs[k];
    uint32_t n = p->packed && p->defined != 2 ? p->end : 0, at;
    for (i = pos, j = pos + n; i + 1 < j; i++, j--) {
      uint32_t t = units[i];
      units[i] = units[j - 1];
      units[j - 1] = t;
    }
    p->entry = (uint16_t)pos;
    p->end = (uint16_t)(pos + n);
    for (at = pos; at < pos + n;) { // its wide jumps: from the program's start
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

// Procs nothing can call are left out (docs/spec/host.md#unused-procs): a library's whole surface
// compiles, and an app keeps the code of what it uses. What runs is top-level code, the procs the
// host can look up (rio_isHostName), and procs used as values (or declared callbacks); then
// whatever they call, and so on: the survey found them (rio_surveyFinish), and the compile wrote
// only them (vm->written). The rest keep their numbers (proc values and the host hold numbers),
// their code empty, their frames no room (rio_placeFrames). Not in a REPL (what's typed next may
// call anything), nor without a survey (a host's tables, with no room for its records): all kept.
static void rio_dropUnused(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  int k;
  c->codeHigh = vm->codeLen;
  if (vm->inRepl) return;
  for (k = 0; k < vm->procCount; k++) c->procDefs[k].defined = rio_uncalled(vm, k) ? 2 : 1;
  rio_surveyReach(vm);
}

// Out of memory, running: "out of memory: the program needs N bytes more", and how much its native
// procs' machine code takes, when that's some of it.
static void rio_outOfMemory(rio_Vm *vm, uint32_t more, uint32_t native) {
  char text[rio_ERROR_BUF_SIZE];
  int n = rio_appendText(text, 0, "out of memory: the program needs ");
  n += rio_formatInt(text + n, (int32_t)more);
  n = rio_appendText(text, n, " bytes more");
  if (native) {
    n = rio_appendText(text, n, " (its native procs' machine code takes ");
    n += rio_formatInt(text + n, (int32_t)native);
    n = rio_appendText(text, n, ")");
  }
  text[n] = 0;
  rio_fail(vm, text);
}

// Native proc k's number (rio_Op_jit's a), or -1 if it has no machine code.
static int rio_nativeOf(void *ctx, uint32_t k) {
  rio_Compiler *c = (rio_Compiler *)ctx;
  const rio_NativeBody *h = c->procDefs[k].heldNative ? rio_heldBody(c, (int)k) : 0;
  return h ? h->native : -1;
}
// The line of pc in a held body: its last entry at or before it, else the line before its first.
static uint32_t rio_heldLine(const rio_NativeBody *h, uint32_t pc) {
  const uint8_t *lines = (const uint8_t *)(rio_heldCode(h) + h->instrs);
  uint16_t e[2];
  uint32_t i;
  for (i = 0; i < h->lines; i++) { // the last first
    memcpy(e, lines + i * 4, 4);
    if (e[0] <= pc) return e[1];
  }
  return h->firstLine;
}
// The native procs' machine code, made from their bodies (held out of the code as they ended:
// rio_holdNative) into the pool at at, the end of the block that's being built (rio_finish): a word
// for each one's entry, from at, then their code, callees first (a proc may call one that ended
// after it). Its slots and calls are final, its entry in the code too (each returns to its entry's
// ret); the code moves with the block (it's the same wherever it is). The block's size, or 0 if
// there's no room for it, or a body can't be made machine code (said, at its line).
static uint32_t rio_nativeCode(rio_Vm *vm, uint32_t at) {
  rio_Compiler *c = vm->compiler;
  uint32_t n = c->nativeCount, table = n * 4u, made = 0, k,
    room = c->lineTableTop > at ? c->lineTableTop - at : 0;
  rio_JitTarget t;
  if (room < table + 64) rio_FAIL_FULL(0, rio_Table_room, "out of compiler memory");
  t.vm = vm;
  t.entries = (uint32_t *)(void *)(c->pool + at);
  t.out = (uint16_t *)(void *)(c->pool + at + table);
  // Halfwords: the JIT's labels are 16-bit.
  t.cap = (room - table) / 2 < 65535 ? (room - table) / 2 : 65535;
  t.len = 0;
  t.nativeOf = rio_nativeOf;
  t.ctx = c;
  t.constIsString = c->constIsString;
  t.scratch = (uint8_t *)(
    (uintptr_t)(c->nativeBodies + c->limits.native - c->nativeScratch) & ~(uintptr_t)7
  );
  t.scratchSize = c->nativeScratch;
  for (k = 0; k < n; k++) t.entries[k] = 0xFFFFFFFFu;
  while (made < n) {
    uint32_t was = made, from = 0;
    while (from < c->nativeUsed) {
      const rio_NativeBody *h = (const rio_NativeBody *)(void *)(c->nativeBodies + from);
      const rio_Instr *code = rio_heldCode(h);
      const rio_ProcDef *p = &c->procDefs[h->proc];
      const char *why = 0;
      uint32_t pc, whyAt = 0, ready = t.entries[h->native] == 0xFFFFFFFFu;
      from += ((uint32_t)sizeof *h + h->instrs * (uint32_t)sizeof(rio_Instr) + h->lines * 4u + 3u) &
        ~3u;
      for (pc = 0; ready && pc < h->instrs; pc++) { // its callees' made first
        if (code[pc].op == rio_Op_call && t.entries[rio_nativeOf(c, code[pc].c)] == 0xFFFFFFFFu) {
          ready = 0;
        }
      }
      if (!ready) continue;
      if (
        rio_jitProc(
          &t, h->native, code, h->instrs, p->frameStart,
          (const uint16_t (*)[2])(const void *)(code + h->instrs), h->lines, h->firstLine,
          p->entry + rio_unitsAt((const uint32_t *)(void *)vm->code, p->entry, p->end), &why,
          &whyAt
        )
      ) {
        rio_failAt(vm, (int)rio_heldLine(h, whyAt), 1, 0, why);
        return 0;
      }
      if (t.len > t.cap) { // out of room: made on, only measured, to say how much more
        rio_failAt(
          vm, h->firstLine, 1, 0, "out of compiler memory: no room for a native proc's machine code"
        );
        return 0;
      }
      made++;
    }
    // A compiler's mistake.
    if (made == was) rio_FAIL(0, "native procs: one calls another that has no machine code");
  }
  // Halfwords from the code, to bytes from the table.
  for (k = 0; k < n; k++) t.entries[k] = table + t.entries[k] * 2;
  return at + table + ((t.len * 2 + 3) & ~3u);
}

// Lays out the final memory: the block of strings, exports, the line table, procs and modules goes
// just below the big arrays, and the code, when it lives in mem, just below that. String constants
// get their real addresses, and everything the compiler used is zeroed.
//   compiling:  [consts][ compiler state + string pool ........................................]
//   running:    [consts][ frames/globals | return stack ][ ... ][code][strings+tables][arrays ]
static void rio_finish(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  rio_Val *memWords = (rio_Val *)vm->mem;
  rio_Export *x;
  uint32_t depth, firstFree;
  uint32_t i, n = 0, p, exportsAt, linesAt, procsAt, modulesAt, size, base, lineSize, codeSize = 0,
    codeAt = 0, jitAt = 0;
  // With packed procs, a module has two ranges: its top-level code, then its procs.
  uint32_t moduleCount = (uint32_t)(c->moduleCount - 2) * (c->packing ? 2u : 1u), fileNamesAt;
  int k;
  rio_dropUnused(vm);
  if (rio_failed(vm)) return;
  depth = rio_shareFrames(vm);
  rio_surveyFrames(vm, depth);
  if (rio_failed(vm)) return;
  firstFree = vm->constCap * 4; // after sharing, slots start right after the constants
  rio_noteCompile(vm);
  rio_pack(vm); // into the run form: rio_codeFrames
  c->freeSlot = c->slotHigh;
  // The return stack: the longest chain of calls (each: where it returns, its caller's frame).
  vm->callStackAt = (uint32_t)rio_allocSlots(vm, 2 * (depth + 1)) * 4;
  vm->freeAt = c->slotHigh * 4;
  // The block, built in the pool after the strings: exported names, then module file names.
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
  { // the line table was written top-down: reverse it in place so it ascends by pc
    uint8_t *a = c->pool + c->poolCap, *z = c->pool + c->lineTableTop - 4, t[4];
    for (; a < z; a += 4, z -= 4) {
      memcpy(t, a, 4);
      memcpy(a, z, 4);
      memcpy(z, t, 4);
    }
  }
  lineSize = rio_packLines(c);
  // The block's layout: strings and names | exports | pc->line table | per-proc table | modules.
  exportsAt = rio_align4(p);
  linesAt = exportsAt + n * (uint32_t)sizeof(rio_Export);
  procsAt = rio_align4(linesAt + lineSize);
  modulesAt = rio_align4(procsAt + (uint32_t)vm->procCount * (uint32_t)sizeof(rio_Proc));
  size = modulesAt + moduleCount * (uint32_t)sizeof(rio_ModuleCode);
  if (linesAt > c->poolCap || size > c->lineTableTop) {
    rio_FAIL_FULL(, rio_Table_room, "out of compiler memory");
  }
  // The lines go right after the exports, which are written below.
  memmove(c->pool + linesAt, c->pool + c->poolCap, lineSize);
  if (c->nativeCount) { // the native procs' machine code, at the block's end
    jitAt = (size + 7) & ~7u;
    if (!(size = rio_nativeCode(vm, jitAt))) return;
  }
  // The code lives in mem: just below the block (units).
  if (vm->code == c->scratchCode) codeSize = vm->codeLen * 4u;
  // Where the block goes, and the code below it: above the frames and globals, or else how far
  // short it falls, in the error.
  {
    int64_t at = ((int64_t)vm->top - size) & ~(int64_t)3,
      low = codeSize ? (at - codeSize) & ~(int64_t)7 : at;
    if (low < (int64_t)c->slotHigh * 4) {
      rio_outOfMemory(vm, (uint32_t)((int64_t)c->slotHigh * 4 - low), jitAt ? size - jitAt : 0);
      return;
    }
    base = (uint32_t)at;
    if (codeSize) codeAt = (uint32_t)low;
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
  // Strings: pool offsets become addresses, starting data's too.
  for (i = 1; i < vm->constCap; i++) {
    if (rio_bitGet(c->constIsString, i)) memWords[i].u = base + (memWords[i].u & 0x7FFFFFFFu);
  }
  for (k = 0; k < vm->procCount; k++) {
    rio_fillRuntimeProc(vm, (rio_Proc *)(void *)(c->pool + procsAt) + k, k);
  }
  for (k = 2, p = fileNamesAt; k < c->moduleCount; k++) {
    rio_ModuleCode *m = (rio_ModuleCode *)(void *)(c->pool + modulesAt) + (k - 2) * (
      c->packing ? 2 : 1
    );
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
  if (jitAt) vm->jitAt = base + jitAt, vm->jitEnd = base + size;
  if (vm->usage) { // where the memory goes, running
    rio_Usage *u = vm->usage;
    u->consts = vm->constCount * 4; // starting data, after them, counts as data
    u->code = codeSize;
    u->tables = size;
    u->native = jitAt ? size - jitAt : 0;
    u->free = (codeAt ? codeAt : base) - c->slotHigh * 4;
    u->data = vm->memSize - u->consts - u->code - u->tables - u->free;
  }
  // Nothing in c is read after this: the moves and the zeroing may overwrite it (so what's needed
  // of it is read first). Both regions move within mem when scratch is overlaid on it, maybe onto c
  // or each other's source: the one that wouldn't write over the other's source goes first.
  if (codeAt) {
    uint8_t *from = (uint8_t *)c->scratchCode, *to = vm->mem + codeAt, *pool = c->pool,
      *block = vm->mem + base;
    int codeOverPool = to < pool + size && pool < to + codeSize,
      blockOverCode = block < from + codeSize && from < block + size;
    if (codeOverPool && blockOverCode) rio_FAIL(, "out of memory"); // neither can go first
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
  } else {
    memmove(vm->mem + base, c->pool, size);
  }
  memset(vm->mem + firstFree, 0, (codeAt ? codeAt : base) - firstFree);
  if (codeAt) memset(vm->mem + codeAt + codeSize, 0, base - codeAt - codeSize);
  memset(vm->mem + base + size, 0, vm->memSize - base - size);
}

// ------------------------------------------------------------------ compiling

// A survey's records, when the host gave it none (pass one's own): at the top of the pool, a record
// for each proc the table holds, four callees and six uses of constants each, each constant's maker
// and how it was made, and at the very top what's reached, a bit a proc (which the compile after
// keeps: its room ends below them). They last till the next compile starts.
static void rio_carveRecords(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  rio_Survey *s = vm->survey;
  uint32_t n = c->limits.procs, bits = ((n + 7) / 8 + 15) & ~15u, bytes;
  bytes =
    (n * (uint32_t)sizeof(rio_SurveyProc) + n * 4 * 2 + n * 6 * 4 + c->limits.consts * 3 + 15) &
    ~15u;
  if (bits + bytes + 4096 > c->poolCap) return; // no room: not made, the room full
  c->poolCap = c->lineTableTop = c->poolCap - bits;
  s->reachedBits = c->pool + c->poolCap;
  memset(s->reachedBits, 0, bits);
  c->poolCap = c->lineTableTop = c->poolCap - bytes;
  s->uses = (uint32_t *)(void *)(c->pool + c->poolCap);
  s->useCap = n * 6;
  s->procs = (rio_SurveyProc *)(void *)(s->uses + s->useCap);
  s->procCap = n;
  s->calls = (uint16_t *)(void *)(s->procs + n);
  s->callCap = n * 4;
  s->makers = s->calls + s->callCap;
  s->constMarks = (uint8_t *)(s->makers + c->limits.consts);
  s->makerCap = c->limits.consts;
}

// The program read to its end with the compiler started (on scratch, or mem below `below`), with
// the counting sink (a survey's) or the real one: 0, or -1 if the compiler couldn't start.
static int rio_readProgram(
  rio_Vm *vm, const char *src, uint32_t len, rio_SourceFn read, void *readData, void *scratch,
  uint32_t size, const rio_Limits *lim, uint32_t below, int counting
) {
  rio_Compiler *c;
  rio_Limits grown;
again:
  if (
    rio_startCompiler(
      vm, scratch, size, lim, counting ? rio_Start_survey : rio_Start_compile, below
    )
  ) {
    return -1;
  }
  c = vm->compiler;
  vm->refsSaid = 0;
  if (vm->refs) { // references: found again, from the first
    vm->refs->pendingCount = vm->refs->heldOn = vm->refs->declHow = vm->refs->count = 0;
  }
  c->counting = (uint8_t)counting;
  // The survey just made: checked.
  c->surveyed = (uint8_t)(!counting && !vm->checking && vm->survey && vm->survey->made);
  // Procs packed as they end: plans/packed-procs.md.
  c->packing = (uint8_t)(
    !counting && vm->packProcs && !scratch && !vm->checking && !vm->inRepl &&
    vm->code == c->scratchCode
  );
  c->storeBytes = c->packedInstrs = 0;
  // Pass one's own records, but a check's: at the top of its room.
  if (counting && !vm->survey->procs && !vm->checking) rio_carveRecords(vm);
  // A text read a part at a time: this one, or a loader's.
  if (read || vm->sourceWindow) rio_carveWindow(vm);
  rio_setupCompiler(vm, 1);
  c->text.src = src;
  c->text.len = len;
  c->text.read = read;
  c->text.readData = readData;
  rio_readFrom(vm, 0, 0, 1);
  if (!rio_failed(vm)) {
    // Each compiled before the main source starts.
    if (c->autoSourceCount) {
      rio_openAutoImports(vm);
    } else {
      rio_lex(vm, &c->peek);
      rio_next(vm);
    }
    if (!rio_failed(vm)) {
      rio_compileAll(vm);
    } else if (
      vm->checking && c->full && c->full != rio_Table_private && !vm->stopped &&
      rio_grownTables(
        vm, c->full, 0, (uint32_t)(c->pool - vm->compilerRoom) + c->lineTableTop, &grown
      )
    ) {
      lim = &grown; // a check's table full before its first statement: started again, grown
      goto again;
    }
  } else if (
    vm->checking && c->full && !vm->stopped &&
    rio_grownTables(
      vm, c->full, 0, (uint32_t)(c->pool - vm->compilerRoom) + c->lineTableTop, &grown
    )
  ) {
    lim = &grown; // the host's names
    goto again;
  }
  if (!rio_failed(vm)) rio_emit(vm, rio_Op_halt, 0, 0, 0);
  return 0;
}

// Pass one, the survey (into s: vm->survey's, or pass one's own, its records carved in the
// compiler's room): the program read with the counting sink, as the compile will read it, its
// errors reported as they are found (it's the editor's check: a check's has no records). 0 if it's
// made (a check: no error); -1 if the program has an error, reported (or the compiler couldn't
// start: no room for the tables, 0xff, the error said too); else the table that filled
// (rio_Table_), quietly, to be read again with more.
static int rio_surveyProgram(
  rio_Vm *vm, rio_Survey *s, const char *src, uint32_t len, rio_SourceFn read, void *readData,
  void *scratch, uint32_t size, const rio_Limits *lim, uint32_t below
) {
  rio_Survey *was = vm->survey;
  int full;
  vm->reads++;
  vm->survey = s;
  s->made = 0;
  s->callCount = s->useCount = s->runWords = s->topConstsOver = s->topSlotsOver = s->checked = 0;
  s->differs[0] = 0;
  s->differsProc = -1;
  vm->retryQuiet = 0;
  if (rio_readProgram(vm, src, len, read, readData, scratch, size, lim, below, 1)) {
    full = 0xff;
  } else {
    rio_Compiler *c = vm->compiler;
    int quiet;
    rio_surveyUse(vm, s);
    // No room for its records: the room filled.
    if (!rio_failed(vm) && !vm->checking) rio_surveyFinish(vm);
    quiet = !vm->stopped && (vm->retryQuiet || rio_readAgain(vm)); // a table filled, nothing said
    full = !rio_failed(vm) ? (vm->checking || s->made ? 0 : c->full) : quiet ? c->full : -1;
  }
  vm->survey = was;
  // An error: how far it got, the tables still there.
  if (full < 0 && vm->compiler && !vm->checking) rio_noteCompile(vm);
  if (full > 0 && full != 0xff) { // to be read again: nothing said
    vm->errorKind = rio_ErrorKind_none;
    vm->errorText[0] = 0;
  }
  // Overlaid on mem: the compile writes over it; in scratch it stays, as a check's state.
  if (!scratch) vm->compiler = 0, vm->compilerRoom = 0;
  return full;
}

// Where the compiler's room in mem ends: below a source in mem itself, up in what stays zero until
// the program runs (the program's layout takes that memory back once compiling is done); 0: mem's
// end.
static uint32_t rio_roomBelow(rio_Vm *vm, const char *src, void *scratch) {
  uint32_t below;
  if (scratch || src < (const char *)vm->mem || src >= (const char *)vm->mem + vm->memSize) {
    return 0;
  }
  below = (uint32_t)(src - (const char *)vm->mem) & ~15u;
  return below ? below : 16; // no room at all: an error, starting
}

// ------------------------------------------------------------------ the layout
// (plans/two-pass-compiler.md, step 4)

static void rio_grownLimits(
  rio_Limits *next, const rio_Limits *cap, const rio_Limits *used, int full
);
static uint32_t *rio_tableOf(rio_Limits *l, int t);

// The length of a text read a part at a time: where a read of a byte first gets none (a few reads).
static uint32_t rio_textLength(rio_SourceFn read, void *readData) {
  uint32_t lo = 0, hi = 4096; // a byte at lo; none at hi, once found
  char b;
  while (hi < 0x40000000u && read(readData, &b, hi, 1) > 0) lo = hi, hi *= 2;
  while (hi - lo > 1) {
    uint32_t m = lo + (hi - lo) / 2;
    if (read(readData, &b, m, 1) > 0) {
      lo = m;
    } else {
      hi = m;
    }
  }
  return hi;
}

// Pass one's tables, at first: three quarters of its room (the rest for strings: it keeps no code
// or line entries but a statement's), shared out as for a check, which takes in a host's modules
// too (more types, fields and params a name, and modules: a file's a few dozen bytes).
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
    if (
      l->consts * 7 + rio_layout(0, 0, l, 0) + l->procs *
        ((uint32_t)sizeof(rio_SurveyProc) + 8 + 24) <= room / 4 * 3
    ) {
      return;
    }
  }
}

// A check's tables at first: shared out as a check of a big app uses them (Studio's Maps, with its
// library's and its host's names: for every name, a sixth of a type, a third of a field, two fifths
// of a proc, nearly a param and 9 bytes of its name, and 3 slots), with 4 KB of string pool for as
// much, all scaled to fill its room alike (what they grow into as they fill: rio_regrow); the
// constants all mem holds, up to a 16th of the room's count (they're in mem, but their marks are
// here).
static void rio_checkLimits(rio_Vm *vm, rio_Limits *l, uint32_t size) {
  rio_Limits shape = rio_limitsFor(4096);
  // Their marks and the slots' past them take room: a byte for 8 bits each.
  shape.consts = rio_clamp(
    vm->memSize > 512 ? (vm->memSize - 256) / 4 : 16, 16, rio_clamp(size / 16, 128, 16384)
  );
  shape.symbols = 60;
  shape.nameBytes = 540;
  shape.types = 10;
  shape.fields = 20;
  shape.procs = 25;
  shape.params = 52;
  shape.slots = shape.consts + 180;
  shape.modules = 8;
  shape.code = rio_clamp(size / 128, 256, 65535);
  // Too small even so: the error says so.
  if (!rio_fitTables(l, &shape, 0, 4096, size)) *l = shape;
}

// The string pool's room with tables l, carved as rio_startCompiler carves them (0: they don't fit)
static uint32_t rio_poolRoom(
  rio_Vm *vm, uint8_t *scratch, uint32_t size, uint32_t below, const rio_Limits *l
) {
  uint32_t pad, used = rio_layout(0, 0, l, 1) + 16;
  if (!scratch) { // in mem: above the constants
    if (!below || below > vm->memSize) below = vm->memSize;
    if (l->consts * 4 + 1024 > below) return 0;
    scratch = vm->mem + l->consts * 4;
    size = below - l->consts * 4;
  }
  pad = (uint32_t)((16 - ((uintptr_t)scratch & 15)) & 15);
  return size > pad + used + 64 ? (size - pad - used) & ~3u : 0;
}

// Pass one, then the layout: the compile's tables exactly as the survey filled them, the procs
// nothing reaches left out (their bodies passed over: vm->written), and the code's room known
// before the compile, its procs packed as they end (plans/packed-procs.md), in mem always, so the
// code is the same whatever the room (and made short again where it can be: rio_tightenPacked). The
// survey's first tables are a share of the room, a table filling grown and the program read again
// (quietly, never past an error). With the host's tables (lim), the survey has them, and so does
// the compile. (A check is the survey alone, its own way: rio_checkProgram.) 0, with *exact; 1 if
// the program won't fit even packed (*needs: how many bytes more, about); -1 if it has an error
// (reported), or no room at all; 2 if there's no survey for want of room for its records, with the
// host's tables (the compile has them, and writes all its procs).
static int rio_layoutProgram(
  rio_Vm *vm, const char *src, uint32_t len, rio_SourceFn read, void *readData, void *scratch,
  uint32_t size, const rio_Limits *lim, rio_Limits *exact, uint32_t *needs
) {
  rio_Survey s;
  rio_Limits grow, last; // the next survey's tables, and the last that started's
  uint32_t below = rio_roomBelow(vm, src, scratch), k, n, codeNeed, poolNeed, procInstrs = 0,
    procMost = 0, records = 0, procLines = 0, linesMost = 0;
  uint32_t window = vm->sourceWindow ? (vm->sourceWindow + 3) & ~3u : 2048, room;
  int full, tries, again = 0;
  uint32_t *table;
  // How far the survey got, against it, sizes its tables again: the length of a text read a part
  // at a time is found when it's wanted.
  uint32_t total = read ? 0 : len;
  if (lim) {
    grow = *lim;
  } else {
    rio_surveyLimits(&grow, scratch ? size : below ? below : vm->memSize);
  }
  // A table filling: read again, quietly, with more; the host's tables, its error.
  vm->retryAllowed = !lim;
  for (tries = 0; tries < 16; tries++) {
    memset(&s, 0, sizeof s);
    full = rio_surveyProgram(
      vm, &s, src, len, read, readData, (uint8_t *)scratch, size, &grow, below
    );
    if (full != 0xff) last = s.cap;
    // An error in the program, reported; or no room for the compiler.
    if (full < 0 || (full == 0xff && (!tries || lim))) {
      vm->retryAllowed = vm->retryQuiet = 0;
      return -1;
    }
    // No room for its records, with the host's tables: the compile writes all its procs.
    if (full == rio_Table_room && lim) {
      vm->retryAllowed = vm->retryQuiet = 0;
      *exact = *lim;
      return 2;
    }
    if (full == 0xff && tries < 15) { // no room for the tables grown so: grown half as much
      uint32_t t;
      for (t = rio_Table_symbols; t <= rio_Table_modules; t++) {
        uint32_t *g = rio_tableOf(&grow, (int)t), was = *rio_tableOf(&last, (int)t);
        if (*g > was) *g = was + (*g - was) / 2;
      }
      continue;
    }
    if (full && tries == 15) break; // no tables it fits in
    // The room for strings filled: the tables as used. A table filled: every table as the part
    // read used them, for all of it, by how far it got through the main source, that one at least
    // twice as big.
    if (full) {
      uint32_t t, *was, got = s.stoppedAt ? s.stoppedAt : 1, all;
      if (!total && read && !lim) total = rio_textLength(read, readData);
      // Stopped in another file: twice as much.
      all = s.stoppedAt && total > got * 2 ? total : got * 2;
      // Read to the end, no room for its records: the tables as it used them.
      if (full == rio_Table_room && s.procCount) {
        grow = s.used;
        grow.code = s.cap.code;
        if (grow.consts < 16) grow.consts = 16;
        // Slots count from the constants' end.
        grow.slots = s.used.slots - (s.cap.consts - grow.consts);
        if (grow.slots < grow.consts + 1024) grow.slots = grow.consts + 1024;
      } else if (full == rio_Table_room) {
        rio_grownLimits(&grow, &s.cap, &s.used, full);
      } else if (!rio_tableOf(&grow, full)) {
        break;
      } else {
        for (t = rio_Table_symbols; t <= rio_Table_modules; t++) {
          uint64_t want = (uint64_t)*rio_tableOf(&s.used, (int)t) * all / got + 16;
          table = rio_tableOf(&grow, (int)t);
          was = rio_tableOf(&s.cap, (int)t);
          if ((int)t == full && want < *was * 2ull) want = *was * 2ull;
          *table = want > *was ? (want > 65535 ? 65535 : (uint32_t)want) : *was;
        }
      }
      continue;
    }
    // Code names slots counted from the constants' end while it's compiled: fewer constants move
    // them all down, alike, which changes nothing but what's past rio_SLOTS_END (reached by
    // address): surveyed again with the constants exactly, then.
    if (!lim && s.used.slots * 4 >= rio_SLOTS_END && s.cap.consts != s.used.consts && !again++) {
      grow = s.cap;
      grow.consts = s.used.consts < 16 ? 16 : s.used.consts;
      grow.slots = s.cap.slots - (s.cap.consts - grow.consts);
      continue;
    }
    break;
  }
  vm->retryAllowed = vm->retryQuiet = 0;
  if (!s.made) { // the tables never held it, or no room for its records
    rio_setError(vm, rio_ErrorKind_compile, 0, 0, 0, "out of compiler memory");
    return -1;
  }
  n = s.procCount;
  // What's written: the procs reached (vm->written: the rest have no code, nor a jump around them).
  codeNeed = s.reachedInstrs;
  poolNeed = s.reachedStrings + s.lines * 4;
  for (k = 0; k < n; k++) {
    const rio_SurveyProc *p = &s.procs[k];
    if (p->flags & rio_SurveyFlag_reached) {
      procInstrs += p->instrs;
      procLines += p->lines;
      if (p->instrs > procMost) procMost = p->instrs;
      if (p->lines > linesMost) linesMost = p->lines;
      // A record as rio_packProc writes it.
      records += ((p->units * 4u + 7u) & ~7u) + ((p->lines * 4u + 7u) & ~7u) + 8u;
    } else {
      poolNeed -= p->lines * 4u; // its lines dropped with its code
    }
  }
  // The room: below what's reached, which the survey left at its top.
  if (scratch) {
    size = (uint32_t)(s.reachedBits - (uint8_t *)scratch);
  } else {
    below = (uint32_t)(s.reachedBits - vm->mem);
  }
  vm->written = s.reachedBits;
  vm->unwritten = s.instrs - s.reachedInstrs;
  if (lim) { // the host's tables: as they are
    *exact = *lim;
    return 0;
  }
  // The tables, exactly: constants and slots as what's written needs them (slots numbered from the
  // constants' end, the return stack after the frames, and room in their map for packing the code's
  // pcs).
  *exact = s.used;
  exact->consts = s.reachedConsts < 16 ? 16 : s.reachedConsts;
  exact->slots = exact->consts + (s.reachedSlots - s.cap.consts) + 2 * (s.depth + 1);
  if (exact->slots < (codeNeed / 8 + 1) * 3 / 2 + 16) {
    exact->slots = (codeNeed / 8 + 1) * 3 / 2 + 16;
  }
  if (exact->slots < exact->consts + 64) exact->slots = exact->consts + 64;
  if (exact->slots > 65536) exact->slots = 65536;
  // The pool: strings, the line table, the window, what a literal run or a proc packed borrows, and
  // what finishing builds after the strings (the host's names, file names, the procs' and modules'
  // tables).
  poolNeed += s.scratchMost + n * (uint32_t)sizeof(rio_Proc) + s.used.modules * 80u + 512u;
  if (read || vm->sourceWindow) {
    poolNeed += (window < 64 ? 64 : window) + 2 * rio_TOKEN_MOST + rio_KEEP_BYTES;
  }
  if (vm->hostCode) { // the code in the host's buffer
    exact->code = 0;
    room = rio_poolRoom(vm, (uint8_t *)scratch, size, below, exact);
    if (room >= poolNeed) return 0;
    *needs = poolNeed - room;
    vm->written = 0;
    return 1;
  }
  // In mem: its procs packed as they end, whatever the room, so its code is the same wherever it's
  // compiled (whether a program fits never depends on how much room its compiler had: how its
  // source came, the names of its files): top-level code and the biggest proc, the rest packed.
  if (!scratch) {
    // The procs' lines, counted twice: on the table, in poolNeed, and in their records. They're in
    // both only at the end, as the records' lines go back onto the table, when the code's room, the
    // biggest proc's at 8 bytes an instruction, is the pool's: up to that much.
    uint32_t twice = procLines > linesMost ? (procLines - linesMost) * 4u : 0;
    exact->code = codeNeed - procInstrs + procMost;
    room = rio_poolRoom(vm, (uint8_t *)scratch, size, below, exact) + (
      twice < procMost * 8u ? twice : procMost * 8u
    );
    if (room >= poolNeed + records) {
      vm->packProcs = 1;
      return 0;
    }
    *needs = poolNeed + records - room;
  } else {
    exact->code = codeNeed; // the code's room: all of it as written
    room = rio_poolRoom(vm, (uint8_t *)scratch, size, below, exact);
    if (room >= poolNeed && codeNeed <= 65535) return 0;
    *needs = poolNeed - room;
  }
  vm->written = 0;
  return 1;
}

// Pass two: the program written, with tables lim (the layout's), the procs the survey reached
// (vm->written), then finished. Its tables never fill (the survey counted them): if one does, or it
// finds an error the survey didn't, that's the compiler's mistake, said as one.
static int rio_compileOnce(
  rio_Vm *vm, const char *src, uint32_t len, rio_SourceFn read, void *readData, void *scratch,
  uint32_t size, const rio_Limits *lim
) {
  int inMem = !scratch;
  rio_Compiler *c;
  uint32_t below = rio_roomBelow(vm, src, scratch);
// A test build: every compile surveyed again, as written, and checked against it.
#ifdef rio_SURVEY_CHECK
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
  if (
    vm->survey &&
    rio_surveyProgram(vm, vm->survey, src, len, read, readData, scratch, size, lim, below)
  ) {
    return -1;
  }
  vm->retryAllowed = 1; // a table filling: stopped, quietly, and said here
  if (rio_readProgram(vm, src, len, read, readData, scratch, size, lim, below, 0)) {
    vm->retryAllowed = 0;
    return -1;
  }
  c = vm->compiler;
  vm->retryAllowed = 0;
  if (vm->retryQuiet) {
    vm->retryQuiet = 0;
    rio_setError(
      vm, rio_ErrorKind_compile, 0, 0, 0, "layout: the compile it sized ran out of a table or room"
    );
  }
  rio_surveyTables(vm);
  if (!rio_failed(vm)) rio_finish(vm);
  // Not c->failed: rio_finish's moves may have written over c, overlaid on mem. It fails, if it
  // does, before them.
  if (vm->errorKind != rio_ErrorKind_none) {
    rio_noteCompile(vm); // how far it got: the compiler's tables are still there
    if (inMem) vm->compiler = 0, vm->compilerRoom = 0;
    return -1;
  }
  if (inMem) vm->compiler = 0, vm->compilerRoom = 0; // overwritten by the program's memory
  rio_jitReady(vm); // its native procs' machine code, moved into place: ready to run
  vm->ready = !(vm->measuring && vm->jitAt); // machine code only measured: not to run, nor saved
  return 0;
}

// A check: pass one alone, read once, its tables grown in its room as they fill (rio_regrow); twice
// if it passed over a private proc of a module's (its declarations only) that the module then used:
// again, keeping them. 0, or -1 (its error, said).
static int rio_checkProgram(
  rio_Vm *vm, const char *src, uint32_t len, rio_SourceFn read, void *readData, void *scratch,
  uint32_t size
) {
  rio_Survey s;
  rio_Limits l;
  int full;
  rio_checkLimits(vm, &l, size);
  vm->retryAllowed = 0;
  vm->keepPrivate = 0;
  do {
    memset(&s, 0, sizeof s);
    full = rio_surveyProgram(vm, &s, src, len, read, readData, (uint8_t *)scratch, size, &l, 0);
  } while (full == rio_Table_private && !vm->keepPrivate++);
  vm->retryQuiet = vm->keepPrivate = 0;
  if (vm->usage && vm->compiler) rio_noteCompile(vm); // its tables: how full they got
  return full ? -1 : 0;
}

// Compiles: pass one, the survey (rio_layoutProgram), which finds every error in the program,
// reached or not; then pass two, writing what's reached (rio_compileOnce). A check is pass one
// alone (rio_checkProgram).
static int rio_compileText(
  rio_Vm *vm, const char *src, uint32_t len, rio_SourceFn read, void *readData, void *scratch,
  uint32_t size, const rio_Limits *lim
) {
  rio_Limits exact;
  uint32_t needs = 0;
  int r;
  vm->written = 0;
  vm->reads = vm->again = 0;
#ifdef rio_PACK_PROCS_ALWAYS
  vm->packProcs = 1; // testing: procs packed as they end, whatever the room
#else
  vm->packProcs = 0; // as the code needs: rio_layoutProgram
#endif
  if (vm->checking) {
    r = rio_checkProgram(vm, src, len, read, readData, scratch, size);
    if (vm->usage) vm->usage->reads = vm->reads, vm->usage->again = vm->again;
    return r;
  }
  r = rio_layoutProgram(vm, src, len, read, readData, scratch, size, lim, &exact, &needs);
  if (r == 1) { // too big: what it needs, said now, not partway through writing it
    char text[rio_ERROR_BUF_SIZE];
    int n = rio_appendText(text, 0, "out of compiler memory: the program needs ");
    n += rio_formatInt(text + n, (int32_t)needs);
    n = rio_appendText(text, n, " bytes more");
    text[n] = 0;
    rio_setError(vm, rio_ErrorKind_compile, 0, 0, 0, text);
  }
  if (r == 0) {
    r = rio_compileOnce(vm, src, len, read, readData, scratch, size, &exact);
  } else if (r == 2) {
    r = rio_compileOnce(vm, src, len, read, readData, scratch, size, lim);
  }
  vm->written = 0;
  if (vm->usage) vm->usage->reads = vm->reads, vm->usage->again = vm->again;
  return r ? -1 : 0;
}

int rio_check(
  rio_Vm *vm, const char *src, uint32_t len, rio_SourceFn read, void *readData, void *scratch,
  uint32_t size
) {
  int r;
  if (!scratch) {
    rio_setError(vm, rio_ErrorKind_compile, 0, 0, 0, "a check needs scratch of its own");
    return -1;
  }
  vm->checking = 1;
  vm->stopped = 0;
  if (vm->refs) vm->refs->found = -1, vm->refs->missed = 0;
  r = rio_compileText(vm, src, len, read, readData, scratch, size, 0);
  // References: the last place, held, told.
  if (vm->refs && !r && !vm->stopped && vm->compiler) rio_refsEnd(vm);
  vm->checking = 0;
  if (vm->stopped) { // nothing of it kept: no error, no tables
    vm->stopped = 0;
    vm->errorKind = rio_ErrorKind_none;
    vm->errorText[0] = 0;
    vm->errorFile = 0;
    vm->compiler = 0;
    vm->compilerRoom = 0;
    return rio_CHECK_STOPPED;
  }
  return r;
}

void rio_setCheckStop(rio_Vm *vm, int (*stop)(rio_Vm *vm)) { vm->checkStop = stop; }

void rio_setReferences(rio_Vm *vm, rio_Refs *refs) { vm->refs = refs; }

void rio_checkMainDeclsOnly(rio_Vm *vm, int on) { vm->mainDeclsOnly = (uint8_t)(on != 0); }

void rio_trackUsage(rio_Vm *vm, rio_Usage *usage) { vm->usage = usage; }

// A line of the usage text: name, used of cap, and the percent.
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
  if (u->wanted) { // what didn't fit
    n = rio_usageBytes(out, n, cap, "big value", u->wanted);
    n = rio_usageBytes(out, n, cap, "room for it", u->left);
  }
  if (u->droppedProcs) { // procs nothing calls: left out, instructions and all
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
  if (u->tables) { // compiled: where the memory goes, running
    n = rio_usageBytes(out, n, cap, "constants", u->consts);
    n = rio_usageBytes(out, n, cap, "data", u->data);
    if (u->code) n = rio_usageBytes(out, n, cap, "code", u->code);
    n = rio_usageBytes(out, n, cap, "strings, tables", u->tables);
    if (u->native) n = rio_usageBytes(out, n, cap, "  native code", u->native);
    n = rio_usageBytes(out, n, cap, "free", u->free);
  }
  out[n] = 0;
  return n;
}

// A table's next size, when the survey's room filled (full 0) or this table did (full): the one
// that filled, twice as big; the rest, half as big again as they were used, so a table hardly used
// gives its room to the one that filled (and to code and strings), down to half.
static uint32_t rio_nextCap(uint32_t cap, uint32_t used, int full) {
  uint32_t n;
  if (full) return cap * 2 > used * 2 ? cap * 2 : used * 2;
  n = used + used / 2 + 16;
  if (n < cap / 2) n = cap / 2;
  return n < cap ? n : cap;
}
// A table's capacity in l, by its rio_Table_ (0: none, as for the room code and strings share).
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

// The survey's next tables after its room filled: each as much as it used, and a little.
static void rio_grownLimits(
  rio_Limits *next, const rio_Limits *cap, const rio_Limits *used, int full
) {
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
int rio_compileWith(
  rio_Vm *vm, const char *src, uint32_t len, void *scratch, uint32_t size, const rio_Limits *lim
) {
  return rio_compileText(vm, src, len, 0, 0, scratch, size, lim);
}

int rio_compile(rio_Vm *vm, const char *src, uint32_t len) {
  return rio_compileWith(vm, src, len, 0, 0, 0);
}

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
  if (c->window || c->poolCap <= all * 2) return; // no room: reading one says so
  c->poolCap = c->lineTableTop = c->poolCap - all;
  // Below the window: a pointer to its end is still in it.
  c->tokenCopy[0] = (char *)c->pool + c->poolCap;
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
