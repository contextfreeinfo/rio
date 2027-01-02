// tables.c - the compiler's tables of names, symbols, types and fields.
#include "compiler.h"
#ifndef rio_NO_COMPILER

static void rio_refLooked(rio_Vm *vm, const char *s, int n, int sym, int field);

// ------------------------------------------------------------------ names and symbols

// Copies a name into the names table; returns where.
int rio_addName(rio_Vm *vm, const char *s, int n) {
  rio_Compiler *c = vm->compiler;
  if (c->nameBytes + n > (int)c->limits.nameBytes) {
    rio_FAIL_FULL(0, rio_Table_names, "out of name space");
  }
  memcpy(c->names + c->nameBytes, s, (size_t)n);
  c->nameBytes += n;
  if ((uint32_t)c->nameBytes > c->high.nameBytes) c->high.nameBytes = (uint32_t)c->nameBytes;
  return c->nameBytes - n;
}

// name s declared again where it can't be (at col; 0: the statement's): why, and which name.
static void rio_failDeclared(rio_Vm *vm, const char *s, int n, int col, const char *why) {
  rio_Compiler *c = vm->compiler;
  int k = 0, j;
  rio_failAt(vm, c->stmtLine, col ? col : c->stmtCol, 0, why);
  while (vm->errorText[k]) k++;
  k = rio_appendText(vm->errorText, k, ": '");
  for (j = 0; j < n && j < 24 && k < rio_ERROR_BUF_SIZE - 2; j++) vm->errorText[k++] = s[j];
  vm->errorText[k++] = '\'';
  vm->errorText[k] = 0;
}

// A name hashed to a byte: symbols keep theirs (symHashes), so a lookup compares names only when
// they match.
static uint8_t rio_nameHash(const char *s, int n) {
  uint32_t h = (uint32_t)n;
  while (n-- > 0) h = h * 31 + (uint8_t)*s++;
  return (uint8_t)(h ^ h >> 8);
}

// The newest symbol before `before` whose name's hash is hash, or -1: the hashes read four at a
// time, a word with none of them passed over whole (a byte of word ^ hash's is 0 only where they
// match).
static int rio_hashBefore(const rio_Compiler *c, int before, uint8_t hash) {
  const uint8_t *h = c->symHashes;
  uint32_t all = hash * 0x01010101u, w;
  int i = before - 1;
  for (; i >= 0 && (i & 3) != 3; i--) {
    if (h[i] == hash) return i;
  }
  for (; i >= 3; i -= 4) {
    memcpy(&w, h + i - 3, 4);
    w ^= all;
    if (!((w - 0x01010101u) & ~w & 0x80808080u)) continue; // no byte 0
    if (h[i] == hash) return i;
    if (h[i - 1] == hash) return i - 1;
    if (h[i - 2] == hash) return i - 2;
    return i - 3;
  }
  for (; i >= 0; i--) {
    if (h[i] == hash) return i;
  }
  return -1;
}

void rio_addSymbol(rio_Vm *vm, const char *s, int n, int kind, int type, int32_t value) {
  rio_Compiler *c = vm->compiler;
  rio_Symbol *y;
  uint8_t hash = rio_nameHash(s, n);
  if (n == 1 && s[0] == '_') rio_FAIL(, rio_msgUnderscore);
  if (n && kind != rio_SymKind_method && kind != rio_SymKind_narrowed) {
    // Each name declared once at a module's top level (a REPL's pieces may declare one again); and
    // a local can't hide another still in scope (in a proc, or a top-level block), though it may
    // hide a global or a builtin. (A narrowed name is the same one, known better for a while; an
    // unnamed proc has no name to clash).
    int i, local = c->blockCount > 0, from = local ? c->blocks[0].symCount : c->coreSymCount;
    int hosted = kind == rio_SymKind_ffi || kind == rio_SymKind_builtin ||
      kind == rio_SymKind_module;
    if (!local && (c->curProc >= 0 || vm->inRepl)) from = c->symCount;
    for (i = rio_hashBefore(c, c->symCount, hash); i >= from; i = rio_hashBefore(c, i, hash)) {
      rio_Symbol *was = &c->syms[i];
      if (
        hosted && (was->kind == rio_SymKind_ffi || was->kind == rio_SymKind_builtin ||
          was->kind == rio_SymKind_module)
      ) {
        continue; // a host proc's other types, or the builtin it is; a module imported again
      }
      if (
        was->module == c->curModule && was->kind != rio_SymKind_method &&
        was->kind != rio_SymKind_narrowed && rio_nameIs(vm, was->name, was->nameLen, s, n)
      ) {
        if (local) {
          rio_failDeclared(
            vm, s, n, 0, "declared already, as a local still in scope (a local can't hide another)"
          );
        } else {
          rio_failDeclared(
            vm, s, n, 1,
            "declared already, at this module's top level (a name is declared once there)"
          );
        }
        return;
      }
    }
  }
  if (c->symCount >= (int)c->limits.symbols) rio_FAIL_FULL(, rio_Table_symbols, "too many symbols");
  c->symHashes[c->symCount] = hash;
  y = &c->syms[c->symCount++];
  if ((uint32_t)c->symCount > c->high.symbols) c->high.symbols = (uint32_t)c->symCount;
  y->name = (uint16_t)rio_addName(vm, s, n);
  y->nameLen = (uint16_t)n;
  y->kind = (uint8_t)kind;
  y->type = (uint16_t)type;
  y->value = value;
  y->module = (uint16_t)c->curModule;
  y->exported = 0;
  y->file = (uint8_t)(c->curFile < 255 ? c->curFile : 255);
  y->line = (uint16_t)(c->stmtLine < 65535 ? c->stmtLine : 0);
  if (c->exporting && !c->blockCount && c->curProc < 0) { // name* :: ...
    y->exported = 1;
    c->exporting = 0;
  }
  if (vm->refs && kind != rio_SymKind_narrowed) rio_refDeclared(vm, c->symCount - 1, -1);
}

// A name in scope: the newest of the current module's or the built-in ones, methods aside.
int rio_lookup(rio_Vm *vm, const char *s, int n) {
  rio_Compiler *c = vm->compiler;
  uint8_t hash = rio_nameHash(s, n);
  int i;
  for (i = rio_hashBefore(c, c->symCount, hash); i >= 0; i = rio_hashBefore(c, i, hash)) {
    rio_Symbol *y = &c->syms[i];
    if (
      y->kind != rio_SymKind_method && (y->module == c->curModule || !y->module) &&
      rio_nameIs(vm, y->name, y->nameLen, s, n)
    ) {
      if (vm->refs) rio_refLooked(vm, s, n, i, -1);
      return i;
    }
  }
  return -1;
}

// An exported name of module m.
int rio_lookupExport(rio_Vm *vm, int module, const char *s, int n) {
  rio_Compiler *c = vm->compiler;
  uint8_t hash = rio_nameHash(s, n);
  int i;
  if (!module) { // core.name: a builtin, even one a program's own name hides
    for (i = rio_hashBefore(c, c->coreSymCount, hash); i >= 0; i = rio_hashBefore(c, i, hash)) {
      if (
        c->syms[i].kind != rio_SymKind_method &&
        rio_nameIs(vm, c->syms[i].name, c->syms[i].nameLen, s, n)
      ) {
        return i;
      }
    }
    return -1;
  }
  for (i = rio_hashBefore(c, c->symCount, hash); i >= 0; i = rio_hashBefore(c, i, hash)) {
    rio_Symbol *y = &c->syms[i];
    if (
      y->module == module && y->exported && y->kind != rio_SymKind_method &&
      rio_nameIs(vm, y->name, y->nameLen, s, n)
    ) {
      if (vm->refs) rio_refLooked(vm, s, n, i, -1);
      return i;
    }
  }
  return -1;
}

// A method of type t: this module's own, or an exported one (exported methods travel with their
// type).
int rio_lookupMethod(rio_Vm *vm, int type, const char *s, int n) {
  rio_Compiler *c = vm->compiler;
  uint8_t hash = rio_nameHash(s, n);
  int i;
  for (i = rio_hashBefore(c, c->symCount, hash); i >= 0; i = rio_hashBefore(c, i, hash)) {
    rio_Symbol *y = &c->syms[i];
    if (
      y->kind == rio_SymKind_method && y->type == type &&
      (y->module == c->curModule || y->exported) && rio_nameIs(vm, y->name, y->nameLen, s, n)
    ) {
      if (vm->refs) rio_refLooked(vm, s, n, i, -1);
      return i;
    }
  }
  // A generic struct filled in: its template's.
  if (rio_type(vm, type)->kind == rio_TypeKind_struct && rio_type(vm, type)->elem) {
    return rio_lookupMethod(vm, rio_genericOf(vm, rio_type(vm, type)->elem), s, n);
  }
  return -1;
}

// The generic type whose template is tmpl.
int rio_genericOf(rio_Vm *vm, int tmpl) {
  int i;
  for (i = rio_TypeId_builtinCount; i < vm->compiler->typeCount; i++) {
    if (rio_type(vm, i)->kind == rio_TypeKind_generic && rio_type(vm, i)->elem == tmpl) return i;
  }
  return 0;
}

// ------------------------------------------------------------------ types

// A new field, at the end of the table, all zero but its line; -1 if it's full. (A table's memory
// is as the last compile or program left it: pass one's tables, the survey's records, a host's last
// program. So each entry is made whole, never trusted to be zero: a built-in struct's field once
// kept a stale bitfield's bits, and read part of its word).
int rio_newField(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  if (c->fieldCount >= (int)c->limits.fields) {
    rio_FAIL_FULL(-1, rio_Table_fields, "too many fields");
  }
  memset(&c->fields[c->fieldCount], 0, sizeof c->fields[c->fieldCount]);
  // The last token read: its name, or its type, on its line.
  c->fields[c->fieldCount].line = (uint16_t)(c->prevLine < 65535 ? c->prevLine : 0);
  // A field the REPL took back may have left its bits.
  rio_bitClear(c->staticFields, (uint32_t)c->fieldCount);
  rio_bitClear(c->exportedFields, (uint32_t)c->fieldCount);
  return c->fieldCount++;
}

int rio_newType(rio_Vm *vm, int kind, int elem, uint32_t count, uint32_t size) {
  rio_Compiler *c = vm->compiler;
  rio_Type *y;
  if (c->typeCount >= (int)c->limits.types) rio_FAIL_FULL(0, rio_Table_types, "too many types");
  y = &c->types[c->typeCount];
  y->kind = (uint8_t)kind;
  y->elem = (uint16_t)elem;
  y->count = count;
  y->size = size;
  y->firstField = y->fieldCount = 0;
  y->hasRefs = (uint8_t)(
    kind == rio_TypeKind_slice || kind == rio_TypeKind_builderView || kind == rio_TypeKind_ref ||
    ((kind == rio_TypeKind_array || kind == rio_TypeKind_builder) && c->types[elem].hasRefs)
  );
  return c->typeCount++;
}

// Types are made once: each of these finds the type if it exists. The built-in ones come first, and
// none of them is made this way.
#define rio_FOR_MADE_TYPES(i) for (i = rio_TypeId_builtinCount; i < vm->compiler->typeCount; i++)

int rio_sliceOf(rio_Vm *vm, int elem) {
  int i;
  if (elem == rio_TypeId_byte) return rio_TypeId_blob;
  rio_FOR_MADE_TYPES(i) {
    rio_Type *y = rio_type(vm, i);
    if (y->kind == rio_TypeKind_slice && y->elem == elem) return i;
  }
  return rio_newType(vm, rio_TypeKind_slice, elem, 0, 8);
}

// A slice of a struct holding a slice of its own kind (a node's []Node): what walks a type's parts
// stops there, or it would go round for ever.
int rio_ownSlice(rio_Vm *vm, int type) {
  rio_Type *y = rio_type(vm, type), *e = rio_type(vm, y->elem);
  int i;
  if (y->kind != rio_TypeKind_slice || e->kind != rio_TypeKind_struct) return 0;
  for (i = 0; i < e->fieldCount; i++) {
    if (rio_field(vm, e->firstField + i)->type == type) return 1;
  }
  return 0;
}

// ?&T: one word, whatever T is.
int rio_refOf(rio_Vm *vm, int elem) {
  int i;
  rio_FOR_MADE_TYPES(i) {
    rio_Type *y = rio_type(vm, i);
    if (y->kind == rio_TypeKind_ref && y->elem == elem) return i;
  }
  return rio_newType(vm, rio_TypeKind_ref, elem, 0, 4);
}

int rio_arrayOf(rio_Vm *vm, int elem, uint32_t count) {
  uint32_t elemSize = rio_type(vm, elem)->size;
  int i;
  rio_FOR_MADE_TYPES(i) {
    rio_Type *y = rio_type(vm, i);
    if (y->kind == rio_TypeKind_array && y->elem == elem && y->count == count && !y->firstField) {
      return i;
    }
  }
  if (elemSize && count > 0x7FFFFFF0u / elemSize) rio_FAIL(0, "array too large");
  return rio_newType(vm, rio_TypeKind_array, elem, count, rio_align4(elemSize * count));
}

// [Enum]T: one element per value of the enum, indexed by it (firstField: the enum). An enum's
// values are 0, 1, 2...: d.toInt() is d's element.
int rio_enumArrayOf(rio_Vm *vm, int elem, int enumType) {
  rio_Type *e = rio_type(vm, enumType);
  uint32_t elemSize = rio_type(vm, elem)->size;
  int i;
  rio_FOR_MADE_TYPES(i) {
    rio_Type *y = rio_type(vm, i);
    if (y->kind == rio_TypeKind_array && y->elem == elem && y->firstField == enumType) return i;
  }
  if (elemSize && e->fieldCount > 0x7FFFFFF0u / elemSize) rio_FAIL(0, "array too large");
  i = rio_newType(
    vm, rio_TypeKind_array, elem, e->fieldCount, rio_align4(elemSize * e->fieldCount)
  );
  rio_type(vm, i)->firstField = (uint16_t)enumType;
  return i;
}

// Proc types: proc(T, U) -> R. Each parameter type is a field; elem is the result (void: none);
// count, how many of the last parameters are optional. A proc value is the proc's index + 1, so a
// value never set (0) is caught when called.
int rio_procTypeOf(rio_Vm *vm, const int *params, int n, int result, int optional, int refs) {
  rio_Compiler *c = vm->compiler;
  int i, j;
  rio_FOR_MADE_TYPES(i) {
    rio_Type *y = rio_type(vm, i);
    if (
      y->kind != rio_TypeKind_proc || y->fieldCount != n || y->elem != result ||
      y->count != (uint32_t)optional
    ) {
      continue;
    }
    for (
      j = 0;
      j < n && rio_field(vm, y->firstField + j)->type == params[j] &&
        rio_field(vm, y->firstField + j)->offset == (refs >> j & 1);
      j++
    ) {}
    if (j == n) return i;
  }
  i = rio_newType(vm, rio_TypeKind_proc, result, (uint32_t)optional, 4);
  rio_type(vm, i)->firstField = (uint16_t)c->fieldCount;
  for (j = 0; j < n; j++) {
    int f = rio_newField(vm);
    rio_Field *field;
    if (f < 0) return 0;
    field = rio_field(vm, f);
    field->name = 0;
    field->nameLen = 0;
    field->type = (uint16_t)params[j];
    field->offset = (uint16_t)(refs >> j & 1); // a &T parameter
  }
  rio_type(vm, i)->fieldCount = (uint16_t)n;
  return i;
}

// [..N]T: a length word followed by N elements.
int rio_builderOf(rio_Vm *vm, int elem, uint32_t count) {
  uint32_t elemSize = rio_type(vm, elem)->size;
  int i;
  rio_FOR_MADE_TYPES(i) {
    rio_Type *y = rio_type(vm, i);
    if (y->kind == rio_TypeKind_builder && y->elem == elem && y->count == count) return i;
  }
  if (elemSize && count > 0x7FFFFFF0u / elemSize) rio_FAIL(0, "builder too large");
  return rio_newType(vm, rio_TypeKind_builder, elem, count, rio_align4(4 + elemSize * count));
}

// [..]T: a builder view, a view of a length word and the memory it counts: (address of the length
// word, address of the data, capacity).
int rio_builderViewOf(rio_Vm *vm, int elem) {
  int i;
  rio_FOR_MADE_TYPES(i) {
    rio_Type *y = rio_type(vm, i);
    if (y->kind == rio_TypeKind_builderView && y->elem == elem) return i;
  }
  return rio_newType(vm, rio_TypeKind_builderView, elem, 0, 12);
}

#undef rio_FOR_MADE_TYPES

// A struct's field by name: its index among the struct's fields, or -1.
int rio_findField(rio_Vm *vm, const rio_Type *type, const char *s, int n) {
  int i;
  for (i = 0; type->kind == rio_TypeKind_struct && i < type->fieldCount; i++) {
    rio_Field *f = rio_field(vm, type->firstField + i);
    if (rio_nameIs(vm, f->name, f->nameLen, s, n)) {
      if (vm->refs) rio_refLooked(vm, s, n, -1, type->firstField + i);
      return i;
    }
  }
  return -1;
}

const char rio_msgHiddenField[] = "a field of another module's class, not exported (marked *)";

// Is field i of type out of reach here: a field of another module's class, not exported (marked *).
int rio_fieldHidden(rio_Vm *vm, const rio_Type *type, int i) {
  rio_Compiler *c = vm->compiler;
  return type->kind == rio_TypeKind_struct && type->count && (int)type->count - 1 != c->curModule &&
         !rio_bitGet(c->exportedFields, (uint32_t)(type->firstField + i));
}

// An enum's value by name, into *value; 0 if there's none.
int rio_findEnumValue(rio_Vm *vm, int type, const char *s, int n, int32_t *value) {
  rio_Type *e = rio_type(vm, type);
  int i;
  for (i = 0; i < e->fieldCount; i++) {
    rio_Field *f = rio_field(vm, e->firstField + i);
    if (rio_nameIs(vm, f->name, f->nameLen, s, n)) {
      if (vm->refs) rio_refLooked(vm, s, n, -1, e->firstField + i);
      *value = rio_enumValue(f);
      return 1;
    }
  }
  return 0;
}

// Where a value is in its enum's list, or -1.
int rio_enumIndex(rio_Vm *vm, int type, int32_t value) {
  rio_Type *e = rio_type(vm, type);
  int i;
  for (i = 0; i < e->fieldCount; i++) {
    if (rio_enumValue(rio_field(vm, e->firstField + i)) == value) return i;
  }
  return -1;
}

// Arrays, structs, builders and unions: values stored as a block of memory.
int rio_isViewKind(int kind) {
  return kind == rio_TypeKind_slice || kind == rio_TypeKind_builderView ||
    kind == rio_TypeKind_ref;
}

int rio_isAggregate(int kind) {
  return kind == rio_TypeKind_array || kind == rio_TypeKind_struct ||
    kind == rio_TypeKind_builder || kind == rio_TypeKind_union;
}

// An aggregate too big to copy without being asked.
int rio_isBig(const rio_Type *type) {
  return rio_isAggregate(type->kind) && type->size > rio_SMALL_WORDS * 4;
}

// An aggregate passed and returned by address.
int rio_byAddress(const rio_Type *type) {
  return (type->kind == rio_TypeKind_array || type->kind == rio_TypeKind_struct ||
    type->kind == rio_TypeKind_union) &&
         type->size > rio_BY_ADDRESS_WORDS * 4;
}

// ------------------------------------------------------------------ references (rio_setReferences)
//
// A check finds where one declaration is named, as it resolves each name (no table of them: each
// place goes to the host's rio_Refs fn as it's found). The declaration is its file and line (as its
// symbol's, or field's, file and line are) and name: a name resolved to a symbol or field declared
// there is one of its places. Its own name, at the declaration, is the token named so on its line
// that nothing resolved (tokens named so, on that line, wait in refPending till a declaration takes
// the first). The last place found is held back, till the next or the check's end: a value standing
// for its field ({x}) changes what renaming does there.

int rio_refNamed(rio_Vm *vm, const char *s, int n) {
  const rio_Refs *r = vm->refs;
  return r && vm->checking && n == r->nameLen && !memcmp(s, r->name, (size_t)n);
}

static int rio_refFile(const rio_Refs *r) { return r->file < 255 ? r->file : 255; }

// Is symbol sym the declaration (a narrowed name: the one it narrows).
static int rio_refIsSym(rio_Vm *vm, int sym) {
  rio_Compiler *c = vm->compiler;
  const rio_Symbol *y = &c->syms[sym];
  while (y->kind == rio_SymKind_narrowed && sym > 0) { // the name it hides: the variable narrowed
    const rio_Symbol *z = &c->syms[--sym];
    if (
      z->kind != rio_SymKind_method && (z->module == c->curModule || !z->module) &&
      z->nameLen == y->nameLen && !memcmp(c->names + z->name, c->names + y->name, y->nameLen)
    ) {
      y = z;
    }
  }
  return y->kind != rio_SymKind_narrowed && y->line && y->line == vm->refs->line &&
    y->file == rio_refFile(vm->refs);
}

// Is field f the declaration: its line, and its type's file (a generic struct's, filled in: its
// template's).
static int rio_refIsField(rio_Vm *vm, int f) {
  rio_Compiler *c = vm->compiler;
  int t, i;
  if (!c->fields[f].line || c->fields[f].line != vm->refs->line) return 0;
  for (t = rio_TypeId_builtinCount; t < c->typeCount; t++) {
    const rio_Type *ty = rio_type(vm, t);
    int owner = ty->kind == rio_TypeKind_struct && ty->elem ? ty->elem : t;
    if (
      (ty->kind != rio_TypeKind_struct && ty->kind != rio_TypeKind_enum) || f < ty->firstField ||
      f >= ty->firstField + ty->fieldCount
    ) {
      continue;
    }
    // The first symbol naming it: its declaration, before any other name for it.
    for (i = 0; i < c->symCount; i++) {
      const rio_Symbol *y = &c->syms[i];
      if (
        y->kind == rio_SymKind_type && (y->type == owner || (rio_type(vm, y->type)->kind ==
          rio_TypeKind_generic && rio_type(vm, y->type)->elem == owner))
      ) {
        return y->file == rio_refFile(vm->refs);
      }
    }
    return 0;
  }
  return 0;
}

// The place held told.
static void rio_refFlush(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  const rio_Refs *r = vm->refs;
  int file = vm->refs->heldFile;
  if (!vm->refs->heldOn) return;
  vm->refs->heldOn = 0;
  // Told already: a statement read again, its tables grown.
  if ((uint32_t)vm->refs->count < vm->refsSaid) {
    vm->refs->count++;
    return;
  }
  r->fn(
    r->userData, vm->refs->count++,
    file >= 2 && file < c->moduleCount ? c->names + c->modules[file].file : 0, vm->refs->held.at,
    vm->refs->held.line, vm->refs->held.col, vm->refs->heldLen, vm->refs->heldHow
  );
}

// A place found, in the file being read: held (the one held told first); what's put in after a
// name: at its end.
static void rio_refTell(rio_Vm *vm, const rio_RefPos *p, int how) {
  rio_Compiler *c = vm->compiler;
  int len = vm->refs->nameLen;
  // A name looked up again.
  if (
    vm->refs->heldOn && vm->refs->heldFile == c->curFile && vm->refs->held.at == p->at &&
    vm->refs->heldHow == how
  ) {
    return;
  }
  rio_refFlush(vm);
  vm->refs->held = *p;
  if (how == rio_Ref_isNew || how == rio_Ref_asNew) {
    vm->refs->held.at += (uint32_t)len;
    vm->refs->held.col += len;
  }
  vm->refs->heldLen = how <= rio_Ref_path ? len : 0;
  vm->refs->heldHow = (uint8_t)how;
  vm->refs->heldFile = c->curFile;
  vm->refs->heldOn = 1;
}

// A token named as the declaration is: waiting, if it's on the declaration's line (or in its
// statement).
void rio_refToken(rio_Vm *vm, const rio_Token *t) {
  rio_Compiler *c = vm->compiler;
  int i;
  if (
    c->curFile != vm->refs->file || (t->line != vm->refs->line && c->stmtLine != vm->refs->line)
  ) {
    return;
  }
  for (i = 0; i < vm->refs->pendingCount; i++) {
    // Read again: a statement after an import, a look ahead.
    if (vm->refs->pending[i].at == t->at) return;
  }
  if (vm->refs->pendingCount == 4) { // full: the oldest goes
    memmove(vm->refs->pending, vm->refs->pending + 1, 3 * sizeof vm->refs->pending[0]);
    vm->refs->pendingCount--;
  }
  vm->refs->pending[vm->refs->pendingCount++] = rio_tokPos(t);
}

void rio_refPlace(rio_Vm *vm, const rio_RefPos *p, int sym, int field, int how) {
  rio_Compiler *c = vm->compiler;
  int i;
  for (i = 0; how == rio_Ref_name && i < vm->refs->pendingCount; i++) {
    // Resolved: not the declaration's own name; but {x} := p's x may be, as well as the field.
    if (vm->refs->pending[i].at == p->at && c->curFile == vm->refs->file) {
      memmove(
        vm->refs->pending + i, vm->refs->pending + i + 1,
        (size_t)(vm->refs->pendingCount - i - 1) * sizeof vm->refs->pending[0]
      );
      vm->refs->pendingCount--;
      break;
    }
  }
  if (sym >= 0 ? rio_refIsSym(vm, sym) : field >= 0 && rio_refIsField(vm, field)) {
    rio_refTell(vm, p, how);
  }
}

// A name looked up (s, n: the current token's, or the next's), found as symbol sym or field.
static void rio_refLooked(rio_Vm *vm, const char *s, int n, int sym, int field) {
  rio_Compiler *c = vm->compiler;
  rio_RefPos p;
  if (!rio_refNamed(vm, s, n)) return;
  if (s == c->tok.text) {
    p = rio_tokPos(&c->tok);
  } else if (s == c->peek.text) {
    p = rio_tokPos(&c->peek);
  } else {
    return; // a name kept, not read here
  }
  rio_refPlace(vm, &p, sym, field, rio_Ref_name);
}

void rio_refDeclared(rio_Vm *vm, int sym, int field) {
  rio_Compiler *c = vm->compiler;
  const rio_Refs *r = vm->refs;
  rio_RefPos p;
  int how = vm->refs->declHow ? vm->refs->declHow : rio_Ref_declaration;
  if (sym >= 0) {
    const rio_Symbol *y = &c->syms[sym];
    if (
      !rio_refNamed(vm, c->names + y->name, y->nameLen) || y->line != r->line ||
      y->file != rio_refFile(r)
    ) {
      return;
    }
  } else {
    const rio_Field *f = &c->fields[field];
    if (
      !rio_refNamed(vm, c->names + f->name, f->nameLen) || f->line != r->line ||
      c->curFile != r->file
    ) {
      return;
    }
  }
  if (!vm->refs->pendingCount) return;
  p = vm->refs->pending[0];
  memmove(
    vm->refs->pending, vm->refs->pending + 1,
    (size_t)(--vm->refs->pendingCount) * sizeof vm->refs->pending[0]
  );
  rio_refTell(vm, &p, how);
}

void rio_refPun(rio_Vm *vm, int field) {
  rio_Compiler *c = vm->compiler;
  const rio_Refs *r = vm->refs;
  int held;
  if (c->lastNameLen <= 0 || !rio_refNamed(vm, c->lastName, c->lastNameLen)) return;
  held = vm->refs->heldOn && vm->refs->heldFile == c->curFile &&
    vm->refs->held.at == vm->refs->lastName.at && vm->refs->heldHow == rio_Ref_name;
  if (rio_refIsField(vm, field)) {
    // {x}, {a.x}: the field's new name, = the value.
    if (!held) rio_refTell(vm, &vm->refs->punStart, rio_Ref_newIs);
  } else if (held && vm->refs->punStart.at == vm->refs->lastName.at) { // {x}, x renamed: x = new
    vm->refs->heldHow = rio_Ref_isNew;
    vm->refs->held.at += (uint32_t)r->nameLen;
    vm->refs->held.col += r->nameLen;
    vm->refs->heldLen = 0;
  } else if (held) { // {a.x}, a's x renamed: x = a.new (told before the place held)
    const char *file = c->curFile >= 2 &&
      c->curFile < c->moduleCount ? c->names + c->modules[c->curFile].file : 0;
    r->fn(
      r->userData, vm->refs->count++, file, vm->refs->punStart.at, vm->refs->punStart.line,
      vm->refs->punStart.col, 0, rio_Ref_oldIs
    );
  }
}

void rio_refsEnd(rio_Vm *vm) {
  rio_refFlush(vm);
  vm->refs->found = vm->refs->count;
}

#endif
