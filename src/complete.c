// complete.c - rio_complete: the names that fit where the cursor is, for a REPL's Tab and an
// editor's or language server's completions. What's compiled (the session's tables) gives names
// their kinds and types; the text before the cursor gives the rest: whether it's after x., Type. or
// module., where a statement or an expression or a type goes, and names it declares that aren't
// compiled yet (an unfinished input's, a proc's parameters and locals).
#include "compiler.h"
#ifndef rio_NO_COMPILER

#define rio_CPL_DETAIL 96 // a detail's room: a type, a proc's signature
#define rio_CPL_SEEN 64 // names offered from the text, kept so each comes once

typedef struct {
  rio_Vm *vm;
  rio_Compiler *c; // 0: nothing compiled, just the text
  const char *text, *word;
  int wordLen;
  rio_CompleteFn fn;
  rio_LookupFn define; // rio_lookupAt's: the word exactly, and where it's declared
  void *userData;
  int file, line, textAt; // where the name being offered is declared (rio_cplAt)
  char detail[rio_CPL_DETAIL];
  int detailLen;
  int seenAt[rio_CPL_SEEN], seenLen[rio_CPL_SEEN], seenCount;
  int nest; // how deep in working out types from the text: x := y, y := ...; a few at most
} rio_Cpl;

static int rio_cplWordChar(int ch) { return rio_isAlpha(ch) || rio_isDigit(ch); }

// Where the next name offered is declared: its file (a rio_Module's index; 1 the main one, 0 none),
// line (0: not known), or where in the text (-1: not there).
static void rio_cplAt(rio_Cpl *cpl, int file, int line, int textAt) {
  cpl->file = file;
  cpl->line = line;
  cpl->textAt = textAt;
}

static void rio_cplOffer(rio_Cpl *cpl, const char *name, int n, int kind) {
  const char *file = 0;
  if (n < cpl->wordLen || memcmp(name, cpl->word, (size_t)cpl->wordLen)) return;
  if (!cpl->define) {
    cpl->fn(cpl->userData, name, n, kind, cpl->detail, cpl->detailLen);
    return;
  }
  if (n != cpl->wordLen) return; // rio_lookupAt: the word, exactly
  if (cpl->c && cpl->file >= 2 && cpl->file < cpl->c->moduleCount) {
    file = cpl->c->names + cpl->c->modules[cpl->file].file;
  }
  cpl->define(
    cpl->userData, name, n, kind, cpl->detail, cpl->detailLen, file,
    cpl->file == 1 || file ? cpl->line : 0, cpl->textAt
  );
}

// ------------------------------------------------------------------ details: types as written

static void rio_cplPut(rio_Cpl *cpl, const char *s, int n) {
  if (n < 0) n = (int)strlen(s);
  // Cut short: ...
  if (cpl->detailLen + n > rio_CPL_DETAIL - 4) n = rio_CPL_DETAIL - 4 - cpl->detailLen;
  if (n <= 0) {
    if (
      cpl->detailLen <= rio_CPL_DETAIL - 4 && cpl->detailLen &&
      cpl->detail[cpl->detailLen - 1] != '.'
    ) {
      memcpy(cpl->detail + cpl->detailLen, "...", 3);
      cpl->detailLen += 3;
    }
    return;
  }
  memcpy(cpl->detail + cpl->detailLen, s, (size_t)n);
  cpl->detailLen += n;
}

// A type's name (a symbol for it), or 0.
static int rio_cplTypeSym(rio_Cpl *cpl, int type) {
  int i;
  for (i = cpl->c->symCount - 1; i >= 0; i--) {
    if (
      cpl->c->syms[i].kind == rio_SymKind_type && cpl->c->syms[i].type == type &&
      cpl->c->syms[i].nameLen
    ) {
      return i + 1;
    }
  }
  return 0;
}

// The file a type is declared in (a generic struct's, filled in: its generic's), or 0.
static int rio_cplFileOf(rio_Cpl *cpl, int type) {
  int sym = rio_cplTypeSym(cpl, type);
  const rio_Type *ty = rio_type(cpl->vm, type);
  if (!sym && ty->kind == rio_TypeKind_struct && ty->elem) {
    sym = rio_cplTypeSym(cpl, rio_genericOf(cpl->vm, ty->elem));
  }
  return sym ? cpl->c->syms[sym - 1].file : 0;
}

// A type, as written, but a proc type in it just "proc(...)".
static void rio_cplTypeFlat(rio_Cpl *cpl, int type) {
  int guard, sym;
  char n[16];
  for (guard = 0; guard < 16; guard++) { // its [], [N], [..N], [..] and ?, outermost first
    rio_Type *ty = rio_type(cpl->vm, type);
    if (type == rio_TypeId_string || type == rio_TypeId_blob) break;
    if (
      ty->elem == rio_TypeId_byte &&
      (ty->kind == rio_TypeKind_array || ty->kind == rio_TypeKind_builder ||
        ty->kind == rio_TypeKind_builderView)
    ) {
      // Blob[N], Blob[..N], Blob[..].
      rio_cplPut(cpl, ty->kind == rio_TypeKind_array ? "Blob[" : "Blob[..", -1);
      if (ty->kind != rio_TypeKind_builderView) {
        rio_cplPut(cpl, n, rio_formatInt(n, (int32_t)ty->count));
      }
      rio_cplPut(cpl, "]", 1);
      return;
    }
    if (ty->kind == rio_TypeKind_slice) {
      rio_cplPut(cpl, "[]", 2);
    } else if (ty->kind == rio_TypeKind_builderView) {
      rio_cplPut(cpl, "[..]", 4);
    } else if (ty->kind == rio_TypeKind_array || ty->kind == rio_TypeKind_builder) {
      rio_cplPut(cpl, ty->kind == rio_TypeKind_builder ? "[.." : "[", -1);
      // [Enum]T.
      if (
        ty->kind == rio_TypeKind_array && ty->firstField &&
        (sym = rio_cplTypeSym(cpl, ty->firstField)) > 0
      ) {
        rio_cplPut(cpl, cpl->c->names + cpl->c->syms[sym - 1].name, cpl->c->syms[sym - 1].nameLen);
      } else {
        rio_cplPut(cpl, n, rio_formatInt(n, (int32_t)ty->count));
      }
      rio_cplPut(cpl, "]", 1);
    } else if (ty->kind == rio_TypeKind_union && ty->elem && !rio_cplTypeSym(cpl, type)) {
      rio_cplPut(cpl, "?", 1);
    } else if (ty->kind == rio_TypeKind_ref) {
      rio_cplPut(cpl, "?&", 2);
    } else {
      break;
    }
    type = ty->elem;
  }
  switch (type) {
  case rio_TypeId_void: {
    rio_cplPut(cpl, "nothing", -1);
    return;
  }
  case rio_TypeId_int: {
    rio_cplPut(cpl, "Int", -1);
    return;
  }
  case rio_TypeId_float: {
    rio_cplPut(cpl, "Float", -1);
    return;
  }
  case rio_TypeId_byte: {
    rio_cplPut(cpl, "Byte", -1);
    return;
  }
  case rio_TypeId_string: {
    rio_cplPut(cpl, "String", -1);
    return;
  }
  case rio_TypeId_blob: {
    rio_cplPut(cpl, "Blob", -1);
    return;
  }
  case rio_TypeId_bool: {
    rio_cplPut(cpl, "Bool", -1);
    return;
  }
  }
  if ((sym = rio_cplTypeSym(cpl, type)) > 0) {
    rio_cplPut(cpl, cpl->c->names + cpl->c->syms[sym - 1].name, cpl->c->syms[sym - 1].nameLen);
  } else if (rio_type(cpl->vm, type)->kind == rio_TypeKind_proc) {
    rio_cplPut(cpl, "proc(...)", -1);
  } else {
    rio_cplPut(cpl, "?", 1);
  }
}

// A proc's signature: proc(types) -> result, a parameter at a time from either a proc type or a
// ProcDef.
static void rio_cplSigEnd(rio_Cpl *cpl, int result) {
  rio_cplPut(cpl, ")", 1);
  if (result != rio_TypeId_void) {
    rio_cplPut(cpl, " -> ", 4);
    rio_cplTypeFlat(cpl, result);
  }
}
static void rio_cplParam(rio_Cpl *cpl, int j, int type, int ref, int optional) {
  if (j) rio_cplPut(cpl, ", ", 2);
  if (optional) rio_cplPut(cpl, "?", 1); // as Rio's name?: T has it, with no name
  if (ref) rio_cplPut(cpl, "&", 1);
  rio_cplTypeFlat(cpl, type);
}

// A type as written, a proc type with its parameters.
static void rio_cplType(rio_Cpl *cpl, int type) {
  rio_Type *ty = rio_type(cpl->vm, type);
  int j;
  cpl->detailLen = 0;
  if (ty->kind != rio_TypeKind_proc || rio_cplTypeSym(cpl, type)) {
    rio_cplTypeFlat(cpl, type);
    return;
  }
  rio_cplPut(cpl, "proc(", 5);
  for (j = 0; j < ty->fieldCount; j++) {
    rio_Field *f = rio_field(cpl->vm, ty->firstField + j);
    rio_cplParam(cpl, j, f->type, f->offset == 1, j >= ty->fieldCount - (int)ty->count);
  }
  rio_cplSigEnd(cpl, ty->elem);
}

static void rio_cplProc(rio_Cpl *cpl, int proc, int skipSelf) {
  rio_ProcDef *p = &cpl->c->procDefs[proc];
  int j, from = skipSelf ? 1 : 0;
  cpl->detailLen = 0;
  rio_cplPut(cpl, "proc(", 5);
  for (j = from; j < p->paramCount; j++) {
    rio_Param *q = &cpl->c->params[p->firstParam + j];
    rio_cplParam(
      cpl, j - from, q->refType ? q->refType : q->type, q->refType != 0,
      j >= p->paramCount - p->optional
    );
  }
  rio_cplSigEnd(cpl, p->resultType);
}

// A host proc's: as declared (its type), else as the host has it.
static void rio_cplFfi(rio_Cpl *cpl, const rio_Symbol *y) {
  rio_FfiDef *def;
  int j;
  if (y->type || y->value < 0) {
    rio_cplType(cpl, y->type);
    return;
  }
  def = &cpl->c->ffi[y->value];
  cpl->detailLen = 0;
  rio_cplPut(cpl, "proc(", 5);
  for (j = 0; j < def->paramCount; j++) {
    rio_Param *q = &cpl->c->params[def->firstParam + j];
    rio_cplParam(
      cpl, j, q->refType && q->refType != rio_REF_LAYOUT ? q->refType : q->type, q->refType != 0,
      j >= def->paramCount - def->optional
    );
  }
  rio_cplSigEnd(cpl, def->resultType);
}

// ------------------------------------------------------------------ symbols

// A symbol's kind as an item's, and its detail.
static int rio_cplSymbol(rio_Cpl *cpl, const rio_Symbol *y) {
  cpl->detailLen = 0;
  switch (y->kind) {
  case rio_SymKind_const: {
    rio_cplType(cpl, y->type);
    return rio_Item_const;
  }
  case rio_SymKind_type: {
    rio_cplPut(
      cpl,
      rio_type(cpl->vm, y->type)->kind == rio_TypeKind_enum ? "enum" :
        rio_type(cpl->vm, y->type)->kind == rio_TypeKind_union ? "union" :
        rio_type(cpl->vm, y->type)->kind == rio_TypeKind_struct ?
        (rio_type(cpl->vm, y->type)->count ? "class" : "struct") : "type",
      -1
    );
    return rio_Item_type;
  }
  case rio_SymKind_proc: {
    rio_cplProc(cpl, y->value, 0);
    return rio_Item_proc;
  }
  case rio_SymKind_method: {
    rio_cplProc(cpl, y->value, !cpl->c->procDefs[y->value].isStatic);
    return rio_Item_method;
  }
  case rio_SymKind_ffi: {
    rio_cplFfi(cpl, y);
    return rio_Item_proc;
  }
  case rio_SymKind_builtin: {
    rio_cplPut(cpl, "built in", -1);
    return rio_Item_proc;
  }
  case rio_SymKind_module: {
    rio_cplPut(cpl, "module", -1);
    return rio_Item_module;
  }
  default: {
    rio_cplType(cpl, y->type);
    return rio_Item_var;
  }
  }
}

// Which symbols an offer takes: in scope (a module's own and the built-in ones), a module's
// exported ones, or a type's methods (static or not).
enum {
  rio_CplSyms_scope, rio_CplSyms_exports, rio_CplSyms_methods, rio_CplSyms_statics,
  rio_CplSyms_types,
};

static int rio_cplTakes(rio_Cpl *cpl, const rio_Symbol *y, int which, int arg) {
  rio_Compiler *c = cpl->c;
  int dot;
  if (!y->nameLen) return 0; // hidden for now
  for (dot = 0; dot < y->nameLen && c->names[y->name + dot] != '.'; dot++) {}
  if (dot < y->nameLen) return 0; // a static host proc's Type.name: reached by Type.
  switch (which) {
  case rio_CplSyms_scope:
    return y->kind != rio_SymKind_method && (y->module == c->curModule || !y->module);
  case rio_CplSyms_types:
    return (y->kind == rio_SymKind_type || y->kind == rio_SymKind_module) &&
      (y->module == c->curModule || !y->module);
  case rio_CplSyms_exports:
    return y->kind != rio_SymKind_method &&
      (arg ? y->module == arg && y->exported : y < c->syms + c->coreSymCount);
  default:
    return y->kind == rio_SymKind_method && y->type == arg &&
      (y->module == c->curModule || y->exported) &&
      (int)c->procDefs[y->value].isStatic == (which == rio_CplSyms_statics);
  }
}

// Each symbol an offer takes, the newest of each name.
static void rio_cplSymbols(rio_Cpl *cpl, int which, int arg) {
  rio_Compiler *c = cpl->c;
  int i, j;
  if (!c) return;
  for (i = c->symCount - 1; i >= 0; i--) {
    rio_Symbol *y = &c->syms[i];
    if (
      y->nameLen < cpl->wordLen || memcmp(c->names + y->name, cpl->word, (size_t)cpl->wordLen) ||
      !rio_cplTakes(cpl, y, which, arg)
    ) {
      continue;
    }
    for (j = i + 1; j < c->symCount; j++) { // a newer one of the name hides it
      if (
        rio_nameIs(cpl->vm, c->syms[j].name, c->syms[j].nameLen, c->names + y->name, y->nameLen) &&
        rio_cplTakes(cpl, &c->syms[j], which, arg)
      ) {
        break;
      }
    }
    if (j < c->symCount) continue;
    rio_cplAt(cpl, y->file, y->line, -1);
    rio_cplOffer(cpl, c->names + y->name, y->nameLen, rio_cplSymbol(cpl, y));
  }
}

// ------------------------------------------------------------------ after a dot

// What the text before a dot is: a value of a type, a type, a module, a proc to call, or a slice of
// elements of a type (one the tables don't have yet).
enum { rio_Is_nothing, rio_Is_value, rio_Is_type, rio_Is_module, rio_Is_call, rio_Is_slice };
typedef struct {
  int is, type;
  // A call: its symbol's index + 1, and whether it's on a value, its self not an argument.
  int sym, self;
} rio_CplIs;

static rio_CplIs rio_cplIs(int is, int type) {
  rio_CplIs r;
  r.is = is;
  r.type = type;
  r.sym = r.self = 0;
  return r;
}

// The slice type of elem, if the tables have it (else 0).
static int rio_cplSliceOf(rio_Cpl *cpl, int elem) {
  int i;
  if (elem == rio_TypeId_byte) return rio_TypeId_blob;
  for (i = rio_TypeId_builtinCount; i < cpl->c->typeCount; i++) {
    if (rio_type(cpl->vm, i)->kind == rio_TypeKind_slice && rio_type(cpl->vm, i)->elem == elem) {
      return i;
    }
  }
  return 0;
}

static rio_CplIs rio_cplCall(int type, int i) {
  rio_CplIs r = rio_cplIs(rio_Is_call, type);
  r.sym = i + 1;
  return r;
}

static rio_CplIs rio_cplOfSymbol(rio_Cpl *cpl, int i) {
  rio_Symbol *y = &cpl->c->syms[i];
  switch (y->kind) {
  case rio_SymKind_type: return rio_cplIs(rio_Is_type, y->type);
  case rio_SymKind_module: return rio_cplIs(rio_Is_module, y->value);
  case rio_SymKind_proc:
  case rio_SymKind_method: return rio_cplCall(cpl->c->procDefs[y->value].resultType, i);
  case rio_SymKind_ffi:
    return rio_cplCall(
      y->type ? rio_type(cpl->vm, y->type)->elem : y->value >= 0 ?
      cpl->c->ffi[y->value].resultType : 0, i
    );
  case rio_SymKind_builtin: return rio_cplIs(rio_Is_nothing, 0);
  default: return rio_cplIs(rio_Is_value, y->type);
  }
}

static rio_CplIs rio_cplChain(rio_Cpl *cpl, const char *from, const char *dot);

// How many spaces and tabs there are at from, before end.
static int rio_cplSkipSpace(const char *from, const char *end) {
  const char *cursor = from;
  while (cursor < end && (*cursor == ' ' || *cursor == '\t')) cursor++;
  return (int)(cursor - from);
}

// A type the tables have: of kind (slice, array, builder, builderView), with elements of elem, and
// count of them (arrays, builders); else one with the same members (another count; a builder for a
// view), or 0.
static int rio_cplFind(rio_Cpl *cpl, int kind, int elem, uint32_t count) {
  int i, near = 0;
  if (kind == rio_TypeKind_slice && elem == rio_TypeId_byte) return rio_TypeId_blob;
  for (i = rio_TypeId_builtinCount; i < cpl->c->typeCount; i++) {
    rio_Type *t = rio_type(cpl->vm, i);
    int same = t->elem == elem && !(t->kind == rio_TypeKind_array && t->firstField);
    if (
      same && t->kind == kind &&
      (kind == rio_TypeKind_slice || kind == rio_TypeKind_builderView || t->count == count)
    ) {
      return i;
    }
    if (
      same && !near &&
      (t->kind == kind || (kind == rio_TypeKind_builderView && t->kind == rio_TypeKind_builder))
    ) {
      near = i;
    }
  }
  return near;
}

// The brackets at p, [], [..], [..8] or [4]: their kind and count, and where they end.
static const char *rio_cplBrackets(const char *p, const char *end, int *kind, uint32_t *count) {
  int range = 0;
  *count = 0;
  p++;
  if (p + 1 < end && p[0] == '.' && p[1] == '.') {
    range = 1;
    p += 2;
  }
  while (p < end && rio_isDigit(*p)) *count = *count * 10 + (uint32_t)(*p++ - '0');
  *kind = range ? (*count ? rio_TypeKind_builder : rio_TypeKind_builderView) :
    *count ? rio_TypeKind_array : rio_TypeKind_slice;
  return p < end && *p == ']' ? p + 1 : end;
}

// The type of name, where the text declares it last before end: name := ..., name: ... or name ::
// ..., when the text says the type (name: T, name: &T, name := T{...}, name := T.make(...)). 0 when
// it doesn't, and minus T for a []T the tables don't have. For self: the receiver of the last
// T.name :: proc.
static int rio_cplTextType(rio_Cpl *cpl, const char *name, int n, const char *end) {
  const char *p = cpl->text, *best = 0;
  int self = n == 4 && !memcmp(name, "self", 4), isSelf = 0, assign = 0, i, kinds[4], depth, type;
  uint32_t counts[4];
  for (; p + n <= end; p++) {
    const char *q;
    if ((p > cpl->text && (rio_cplWordChar(p[-1]) || p[-1] == '.')) || !rio_isAlpha(*p)) continue;
    if (self) { // Name.name ::
      for (q = p; q < end && rio_cplWordChar(*q); q++) {}
      if (q < end && *q == '.' && q + 1 < end && rio_isAlpha(q[1])) {
        const char *w = q + 1;
        while (w < end && rio_cplWordChar(*w)) w++;
        w += rio_cplSkipSpace(w, end);
        if (w + 1 < end && w[0] == ':' && w[1] == ':') {
          best = p;
          isSelf = 1;
        }
      }
      continue;
    }
    if (memcmp(p, name, (size_t)n) || (p + n < end && rio_cplWordChar(p[n]))) continue;
    q = p + n + rio_cplSkipSpace(p + n, end);
    if (q < end && *q == ':' && (q + 1 >= end || q[1] != ':')) {
      assign = q + 1 < end && q[1] == '=';
      best = q + 1 + assign;
    }
  }
  if (!best) return 0;
  // name := an expression: a type's literal or T.make() (below), else a value's chain.
  if (assign && !isSelf) {
    const char *start = best + rio_cplSkipSpace(best, end), *w = start;
    while (w < end && rio_cplWordChar(*w)) w++;
    if (
      w == start || !(*start >= 'A' && *start <= 'Z') ||
      (i = rio_lookup(cpl->vm, start, (int)(w - start))) < 0 ||
      cpl->c->syms[i].kind != rio_SymKind_type
    ) {
      rio_CplIs r = rio_cplIs(rio_Is_nothing, 0);
      for (w = start; w < end && *w != '\n' && *w != '\r' && *w != '#' && *w != ';'; w++) {}
      while (w > start && (w[-1] == ' ' || w[-1] == '\t')) w--;
      if (w > start && cpl->nest < 4) {
        cpl->nest++;
        r = rio_cplChain(cpl, start, w);
        cpl->nest--;
      }
      return r.is == rio_Is_value ? r.type : r.is == rio_Is_slice ? -r.type : 0;
    }
  }
  if (!isSelf) {
    best += rio_cplSkipSpace(best, end);
    if (best < end && *best == '&') best++;
  }
  // []T, [4]T, [..8]T.
  for (depth = 0; depth < 4 && best < end && *best == '['; depth++) {
    best = rio_cplBrackets(best, end, &kinds[depth], &counts[depth]);
  }
  for (p = best; p < end && rio_cplWordChar(*p); p++) {}
  if (p == best || !(*best >= 'A' && *best <= 'Z')) return 0;
  i = rio_lookup(cpl->vm, best, (int)(p - best));
  if (i < 0 || cpl->c->syms[i].kind != rio_SymKind_type) return 0;
  type = cpl->c->syms[i].type;
  if (type == rio_TypeId_blob && p < end && *p == '[') { // Blob[4], Blob[..8], Blob[..]: of bytes
    int kind;
    uint32_t count;
    p = rio_cplBrackets(p, end, &kind, &count);
    type = kind == rio_TypeKind_slice ? 0 : rio_cplFind(cpl, kind, rio_TypeId_byte, count);
  }
  if (
    !isSelf && p < end && *p != '{' && *p != '.' && *p != ')' && *p != ',' && *p != ' ' &&
    *p != '\n' && *p != '\r' && *p != '='
  ) {
    return 0;
  }
  while (depth-- > 0 && type) {
    int t = rio_cplFind(cpl, kinds[depth], type, counts[depth]);
    // A []T the tables don't have: T's, negated.
    if (!t && !depth && kinds[0] == rio_TypeKind_slice) return -type;
    type = t;
  }
  return type;
}

// The bracket closing the one at p (before end), or end.
static const char *rio_cplClose(const char *p, const char *end) {
  int depth = 0, str = 0;
  for (; p < end; p++) {
    if (str) {
      if (*p == '\\') {
        p++;
      } else if (*p == str) {
        str = 0;
      }
    } else if (*p == '"' || *p == '\'') {
      str = *p;
    } else if (*p == '(' || *p == '[' || *p == '{') {
      depth++;
    } else if ((*p == ')' || *p == ']' || *p == '}') && !--depth) {
      return p;
    }
  }
  return end;
}

// What [from, dot) is: a name, then .name, (...) and [...] after it.
static rio_CplIs rio_cplChain(rio_Cpl *cpl, const char *from, const char *dot) {
  const char *p = from, *q;
  rio_CplIs r = rio_cplIs(rio_Is_nothing, 0);
  int i, steps;
  for (q = p; q < dot && rio_cplWordChar(*q); q++) {}
  if ((i = rio_lookup(cpl->vm, p, (int)(q - p))) >= 0) {
    r = rio_cplOfSymbol(cpl, i);
  } else if ((i = rio_cplTextType(cpl, p, (int)(q - p), from)) != 0) { // not compiled yet
    r = rio_cplIs(i > 0 ? rio_Is_value : rio_Is_slice, i > 0 ? i : -i);
  }
  for (p = q, steps = 0; p < dot && r.is && steps < 32; steps++) {
    rio_Type *ty = rio_type(cpl->vm, r.type);
    if (*p == '(') { // a call: its result
      p = rio_cplClose(p, dot) + 1;
      if (r.is == rio_Is_value && ty->kind == rio_TypeKind_proc) {
        r = rio_cplIs(rio_Is_value, ty->elem);
      } else if (r.is == rio_Is_call) {
        r.is = r.type == rio_TypeId_void ? rio_Is_nothing : rio_Is_value;
      } else {
        r.is = rio_Is_nothing;
      }
    } else if (*p == '[') { // an element, or a slice
      const char *close = rio_cplClose(p, dot), *s;
      int slice = close == p + 1;
      for (s = p + 1; s + 1 < close; s++) slice |= s[0] == '.' && s[1] == '.';
      p = close + 1;
      if (r.is == rio_Is_slice) {
        r = slice ? r : rio_cplIs(rio_Is_value, rio_valueType(r.type));
      } else if (
        r.is != rio_Is_value ||
        (ty->kind != rio_TypeKind_array && ty->kind != rio_TypeKind_slice &&
          ty->kind != rio_TypeKind_builder && ty->kind != rio_TypeKind_builderView)
      ) {
        r.is = rio_Is_nothing;
      } else if (!slice) {
        r = rio_cplIs(rio_Is_value, rio_valueType(ty->elem));
      } else if (ty->kind != rio_TypeKind_slice) {
        r = rio_cplSliceOf(cpl, ty->elem) ? rio_cplIs(rio_Is_value, rio_cplSliceOf(cpl, ty->elem)) :
          rio_cplIs(rio_Is_slice, ty->elem);
      }
    } else if (*p == '.' && p + 1 < dot && rio_isAlpha(p[1])) { // .name
      const char *s = p + 1;
      int n, f;
      int32_t v;
      for (q = s; q < dot && rio_cplWordChar(*q); q++) {}
      n = (int)(q - s);
      p = q;
      if (r.is == rio_Is_module) {
        r = (i = rio_lookupExport(cpl->vm, r.type, s, n)) >= 0 ? rio_cplOfSymbol(cpl, i) :
          rio_cplIs(rio_Is_nothing, 0);
      } else if (
        r.is == rio_Is_type && ty->kind == rio_TypeKind_enum &&
        rio_findEnumValue(cpl->vm, r.type, s, n, &v)
      ) {
        r.is = rio_Is_value;
      } else if (r.is == rio_Is_type) {
        r = (i = rio_lookupMethod(cpl->vm, r.type, s, n)) >= 0 ? rio_cplOfSymbol(cpl, i) :
          rio_cplIs(rio_Is_nothing, 0);
      } else if (r.is != rio_Is_value) {
        r.is = rio_Is_nothing;
      } else if ((f = rio_findField(cpl->vm, ty, s, n)) >= 0) {
        r.type = rio_field(cpl->vm, ty->firstField + f)->type;
      } else if ((i = rio_lookupMethod(cpl->vm, rio_valueType(r.type), s, n)) >= 0) {
        r = rio_cplOfSymbol(cpl, i);
        r.self = 1;
      } else if (
        (n == 3 && (!memcmp(s, "len", 3) || !memcmp(s, "cap", 3))) ||
        (n == 5 && !memcmp(s, "toInt", 5)) || (n == 6 && !memcmp(s, "getInt", 6))
      ) {
        r = rio_cplIs(rio_Is_call, rio_TypeId_int);
      } else if (n == 7 && !memcmp(s, "toFloat", 7)) {
        r = rio_cplIs(rio_Is_call, rio_TypeId_float);
      } else if (n == 6 && !memcmp(s, "toBool", 6)) {
        r = rio_cplIs(rio_Is_call, rio_TypeId_bool);
      } else if (n == 8 && !memcmp(s, "asString", 8)) {
        r = rio_cplIs(rio_Is_call, rio_TypeId_string);
      } else if (n == 3 && !memcmp(s, "pop", 3)) {
        r = rio_cplIs(rio_Is_call, rio_valueType(ty->elem));
      } else {
        r.is = rio_Is_nothing;
      }
    } else {
      r.is = rio_Is_nothing;
    }
  }
  return p == dot ? r : rio_cplIs(rio_Is_nothing, 0);
}

// Where the chain before the dot at dot starts (a name, then .name, (...) and [...]), or 0.
static const char *rio_cplChainStart(const char *text, const char *dot) {
  const char *p = dot;
  int steps;
  for (steps = 0; steps < 32 && p > text; steps++) {
    if (p[-1] == ')' || p[-1] == ']') { // back to its opening bracket
      int depth = 0;
      while (p > text) {
        p--;
        depth += *p == ')' || *p == ']' || *p == '}';
        depth -= *p == '(' || *p == '[' || *p == '{';
        if (!depth) break;
      }
      if (depth) return 0;
      continue;
    }
    if (!rio_cplWordChar(p[-1])) return 0;
    while (p > text && rio_cplWordChar(p[-1])) p--;
    if (rio_isDigit(*p)) return 0;
    if (p - text >= 1 && p[-1] == '.' && (p - text < 2 || p[-2] != '.')) {
      p--;
      continue;
    }
    return p;
  }
  return 0;
}

// The bracket open at p (the innermost not closed before it), or 0.
static const char *rio_cplOpen(const char *text, const char *p) {
  int depth = 0;
  while (p > text) {
    p--;
    if (*p == ')' || *p == ']' || *p == '}') {
      depth++;
    } else if ((*p == '(' || *p == '[' || *p == '{') && !depth--) {
      return p;
    }
  }
  return 0;
}

// A call's argument arg: the type it takes (0: not known).
static int rio_cplArgType(rio_Cpl *cpl, rio_CplIs r, int arg) {
  rio_Symbol *y;
  // A proc held in a value.
  if (r.is == rio_Is_value && rio_type(cpl->vm, r.type)->kind == rio_TypeKind_proc) {
    rio_Type *ty = rio_type(cpl->vm, r.type);
    return arg < ty->fieldCount ? rio_field(cpl->vm, ty->firstField + arg)->type : 0;
  }
  if (r.is != rio_Is_call || !r.sym) return 0;
  y = &cpl->c->syms[r.sym - 1];
  if (y->kind == rio_SymKind_proc || y->kind == rio_SymKind_method) {
    rio_ProcDef *d = &cpl->c->procDefs[y->value];
    // A method's self: first, not an argument.
    int j = arg + (y->kind == rio_SymKind_method && !d->isStatic);
    rio_Param *q = &cpl->c->params[d->firstParam + j];
    return j < d->paramCount ? (q->refType ? q->refType : q->type) : 0;
  }
  if (y->kind != rio_SymKind_ffi) return 0;
  if (y->type) {
    rio_Type *ty = rio_type(cpl->vm, y->type);
    return arg < ty->fieldCount ? rio_field(cpl->vm, ty->firstField + arg)->type : 0;
  }
  if (y->value >= 0 && arg < cpl->c->ffi[y->value].paramCount) {
    rio_Param *q = &cpl->c->params[cpl->c->ffi[y->value].firstParam + arg];
    return q->refType && q->refType != rio_REF_LAYOUT ? q->refType : q->type;
  }
  return 0;
}

static int rio_cplWant(rio_Cpl *cpl, const char *p);

// The type of the literal whose { is at open: T{, else what's expected there (0: not known).
static int rio_cplBraceType(rio_Cpl *cpl, const char *open) {
  if (open > cpl->text && rio_cplWordChar(open[-1])) {
    const char *from = rio_cplChainStart(cpl->text, open);
    rio_CplIs r = from ? rio_cplChain(cpl, from, open) : rio_cplIs(rio_Is_nothing, 0);
    return r.is == rio_Is_type ? r.type : 0;
  }
  return rio_cplWant(cpl, open);
}

// The type an expression at p is to be, when what's before it says (0: not known): x = (x's), name:
// T =, a call's argument (its parameter's), a struct literal's name = (that field's), an array
// literal's element.
static int rio_cplWant(rio_Cpl *cpl, const char *p) {
  const char *before = p, *open, *arrayStart;
  int type = 0;
  if (cpl->nest >= 4) return 0;
  cpl->nest++;
  while (
    before > cpl->text &&
    (before[-1] == ' ' || before[-1] == '\t' || before[-1] == '\n' || before[-1] == '\r')
  ) {
    before--;
  }
  if (before - cpl->text >= 2 && before[-1] == '=' && !strchr("=!<>:+-*/%", before[-2])) {
    const char *nameEnd = before - 1, *nameStart, *t, *from;
    while (nameEnd > cpl->text && (nameEnd[-1] == ' ' || nameEnd[-1] == '\t')) nameEnd--;
    for (
      nameStart = nameEnd; nameStart > cpl->text && rio_cplWordChar(nameStart[-1]); nameStart--
    ) {}
    for (
      t = nameStart; t > cpl->text &&
      (t[-1] == ' ' || t[-1] == '\t' || t[-1] == '\n' || t[-1] == '\r'); t--
    ) {}
    open = t > cpl->text && t[-1] == '{' ? t - 1 :
      t > cpl->text && t[-1] == ',' ? rio_cplOpen(cpl->text, t - 1) : 0;
    if (nameStart < nameEnd && open && *open == '{') { // name = in a struct's literal: that field's
      int st = rio_cplBraceType(cpl, open), f;
      rio_Type *ty = st ? rio_type(cpl->vm, st) : 0;
      if (
        ty && ty->kind == rio_TypeKind_struct &&
        (f = rio_findField(cpl->vm, ty, nameStart, (int)(nameEnd - nameStart))) >= 0
      ) {
        type = rio_field(cpl->vm, ty->firstField + f)->type;
      }
    } else if ((from = rio_cplChainStart(cpl->text, nameEnd)) != 0) {
      // x = takes a value's type, name: T = the type's.
      rio_CplIs r = rio_cplChain(cpl, from, nameEnd);
      if (r.is == rio_Is_value || r.is == rio_Is_type) type = r.type;
    }
  } else if (before > cpl->text && (before[-1] == '(' || before[-1] == ',' || before[-1] == '{')) {
    open = before[-1] == ',' ? rio_cplOpen(cpl->text, before - 1) : before - 1;
    // A call's argument: its parameter's.
    if (open && *open == '(' && open > cpl->text && rio_cplWordChar(open[-1])) {
      const char *from = rio_cplChainStart(cpl->text, open), *q;
      int arg = 0, depth = 0;
      for (q = open + 1; q < before; q++) {
        depth += *q == '(' || *q == '[' || *q == '{';
        depth -= *q == ')' || *q == ']' || *q == '}';
        arg += !depth && *q == ',';
      }
      if (from) type = rio_cplArgType(cpl, rio_cplChain(cpl, from, open), arg);
    } else if (
      // [4]T{, [..8]T{, []T{: an array's literal, written out: T's.
      open && *open == '{' && open > cpl->text && rio_cplWordChar(open[-1]) &&
      (arrayStart = rio_cplChainStart(cpl->text, open)) != 0 && arrayStart > cpl->text &&
      arrayStart[-1] == ']'
    ) {
      rio_CplIs r = rio_cplChain(cpl, arrayStart, open);
      if (r.is == rio_Is_type) type = r.type;
    } else if (open && *open == '{') { // an array's (or builder's) literal: its element's
      int lt = rio_cplBraceType(cpl, open);
      rio_Type *ty = lt ? rio_type(cpl->vm, lt) : 0;
      if (
        ty && ty->kind != rio_TypeKind_struct && ty->kind != rio_TypeKind_enum &&
        ty->kind != rio_TypeKind_union && ty->kind != rio_TypeKind_proc && ty->elem
      ) {
        type = rio_valueType(ty->elem);
      }
    }
  }
  cpl->nest--;
  return type;
}

// Is name = already in the struct literal from open, its {, to end, at the literal's own level.
static int rio_cplNamed(const char *open, const char *end, const char *name, int n) {
  const char *p;
  int depth = 0;
  for (p = open + 1; p < end; p++) {
    const char *t = p;
    if (*p == '(' || *p == '[' || *p == '{') {
      depth++;
    } else if (*p == ')' || *p == ']' || *p == '}') {
      depth--;
    }
    if (depth || !rio_cplWordChar(*p) || rio_cplWordChar(p[-1])) continue;
    while (t > open + 1 && (t[-1] == ' ' || t[-1] == '\t' || t[-1] == '\n' || t[-1] == '\r')) t--;
    if (t[-1] != '{' && t[-1] != ',') continue;
    if (end - p > n && !memcmp(p, name, (size_t)n) && !rio_cplWordChar(p[n])) {
      const char *q = p + n + rio_cplSkipSpace(p + n, end);
      if (q < end && *q == '=' && (q + 1 >= end || q[1] != '=')) return 1;
    }
  }
  return 0;
}

// A struct's fields, in its literal from open, its {, to end: the ones not named yet.
static void rio_cplFields(rio_Cpl *cpl, int type, const char *open, const char *end) {
  rio_Type *ty = rio_type(cpl->vm, type);
  int j;
  for (j = 0; j < ty->fieldCount; j++) {
    rio_Field *f = rio_field(cpl->vm, ty->firstField + j);
    if (
      rio_cplNamed(open, end, cpl->c->names + f->name, f->nameLen) ||
      rio_fieldHidden(cpl->vm, ty, j)
    ) {
      continue;
    }
    rio_cplType(cpl, f->type);
    rio_cplAt(cpl, rio_cplFileOf(cpl, type), f->line, -1);
    rio_cplOffer(cpl, cpl->c->names + f->name, f->nameLen, rio_Item_field);
  }
}

// An enum's values (.value, where one's expected).
static void rio_cplEnumValues(rio_Cpl *cpl, int type) {
  rio_Type *ty = rio_type(cpl->vm, type);
  int j, sym = rio_cplTypeSym(cpl, type);
  for (j = 0; j < ty->fieldCount; j++) {
    rio_Field *f = rio_field(cpl->vm, ty->firstField + j);
    cpl->detailLen = 0;
    rio_cplTypeFlat(cpl, type);
    rio_cplAt(cpl, sym ? cpl->c->syms[sym - 1].file : 0, f->line, -1);
    rio_cplOffer(cpl, cpl->c->names + f->name, f->nameLen, rio_Item_value);
  }
}

static void rio_cplNames(rio_Cpl *cpl, const char *const *names, int kind, const char *detail) {
  for (; *names; names++) {
    cpl->detailLen = 0;
    rio_cplPut(cpl, detail, -1);
    rio_cplAt(cpl, 0, 0, -1);
    rio_cplOffer(cpl, *names, (int)strlen(*names), kind);
  }
}

// x.: its fields and methods, and the built-in ones its kind has.
static void rio_cplMembers(rio_Cpl *cpl, rio_CplIs r) {
  static const char *const lists[] = {
    "len", "cap", 0, "swap", 0, "push", "pop", "clear", "remove", "swapRemove", "pushAll", 0,
    "format", "print", 0, "pack", "unpack", "getInt", "setInt", 0, "toInt", 0, "toFloat", 0,
    "toBool", 0, "asString", 0,
  };
  enum {
    len = 0, swap = 3, builder = 5, text = 12, bytes = 15, toInt = 20, toFloat = 22, toBool = 24,
    asString = 26,
  };
  static const char *const sorts[] = {"sort", "argSort", 0};
  rio_Type *ty;
  int kind, elem, j, isBuilder, isSeq, list[4] = {-1, -1, -1, -1};
  if (r.is == rio_Is_slice) { // a []T the tables don't have
    rio_cplNames(cpl, lists + len, rio_Item_method, "built in");
    rio_cplNames(cpl, lists + swap, rio_Item_method, "built in");
    rio_cplNames(cpl, sorts, rio_Item_method, "built in");
    if (r.type == rio_TypeId_byte) rio_cplNames(cpl, lists + bytes, rio_Item_method, "built in");
    return;
  }
  ty = rio_type(cpl->vm, r.type);
  kind = ty->kind;
  elem = ty->elem;
  isBuilder = kind == rio_TypeKind_builder || kind == rio_TypeKind_builderView;
  isSeq = isBuilder || kind == rio_TypeKind_array || kind == rio_TypeKind_slice;
  for (j = 0; kind == rio_TypeKind_struct && j < ty->fieldCount; j++) {
    rio_Field *f = rio_field(cpl->vm, ty->firstField + j);
    if (rio_fieldHidden(cpl->vm, ty, j)) continue; // another module's class's, not exported
    rio_cplType(cpl, f->type);
    rio_cplAt(cpl, rio_cplFileOf(cpl, r.type), f->line, -1); // its struct's file
    rio_cplOffer(cpl, cpl->c->names + f->name, f->nameLen, rio_Item_field);
  }
  rio_cplSymbols(cpl, rio_CplSyms_methods, rio_valueType(r.type));
  // A generic's.
  if (kind == rio_TypeKind_struct && ty->elem) {
    rio_cplSymbols(cpl, rio_CplSyms_methods, rio_genericOf(cpl->vm, ty->elem));
  }
  if (r.type == rio_TypeId_range) {
    static const char *const range[] = {"len", "has", 0};
    rio_cplNames(cpl, range, rio_Item_method, "built in");
    return;
  }
  if (r.type == rio_TypeId_random) {
    static const char *const random[] = {
      "next", "within", "float", "chance", "normal", "weighted", "shuffle", "mix", 0,
    };
    rio_cplNames(cpl, random, rio_Item_method, "built in");
    return;
  }
  if (isSeq) {
    rio_cplNames(cpl, lists + len, rio_Item_method, "built in");
    rio_cplNames(cpl, lists + swap, rio_Item_method, "built in");
  }
  if ((kind == rio_TypeKind_array || kind == rio_TypeKind_slice) && r.type != rio_TypeId_string) {
    rio_cplNames(cpl, sorts, rio_Item_method, "built in");
  }
  if (isBuilder) rio_cplNames(cpl, lists + builder, rio_Item_method, "built in");
  if (isSeq && elem == rio_TypeId_byte) { // bytes: Blob, String, Blob[N], Blob[..N]
    if (isBuilder) rio_cplNames(cpl, lists + text, rio_Item_method, "built in");
    rio_cplNames(cpl, lists + bytes, rio_Item_method, "built in");
    if (kind != rio_TypeKind_array) { // its text as a number
      list[0] = toInt;
      list[1] = toFloat;
    }
    list[2] = asString;
  } else if (kind == rio_TypeKind_array && (elem == rio_TypeId_int || elem == rio_TypeId_float)) {
    list[0] = toInt;
    list[1] = toFloat;
  } else if (kind == rio_TypeKind_int) {
    list[0] = toInt;
    list[1] = toFloat;
    list[2] = toBool;
  } else if (kind == rio_TypeKind_float) {
    list[0] = toInt;
    list[1] = toFloat;
  } else if (kind == rio_TypeKind_bool) {
    list[0] = toInt;
    list[1] = toBool;
  } else if (kind == rio_TypeKind_enum) {
    list[0] = toInt;
  }
  // The conversions.
  for (j = 0; j < 4; j++) {
    if (list[j] >= 0) rio_cplNames(cpl, lists + list[j], rio_Item_method, "built in");
  }
}

// Type.: an enum's values, static procs (and static host procs, Type.name).
static void rio_cplStatics(rio_Cpl *cpl, int type) {
  rio_Compiler *c = cpl->c;
  rio_Type *ty = rio_type(cpl->vm, type);
  int i, j, sym = rio_cplTypeSym(cpl, type);
  if (ty->kind == rio_TypeKind_enum) {
    static const char *const more[] = {"fromInt", "has", 0};
    for (j = 0; j < ty->fieldCount; j++) {
      rio_Field *f = rio_field(cpl->vm, ty->firstField + j);
      cpl->detailLen = 0;
      rio_cplTypeFlat(cpl, type);
      rio_cplAt(cpl, sym ? c->syms[sym - 1].file : 0, f->line, -1);
      rio_cplOffer(cpl, c->names + f->name, f->nameLen, rio_Item_value);
    }
    rio_cplNames(cpl, more, rio_Item_method, "built in");
  }
  rio_cplSymbols(cpl, rio_CplSyms_statics, type);
  // Type.name, a host proc declared in Type's module.
  for (i = c->symCount - 1; sym && i >= 0; i--) {
    rio_Symbol *y = &c->syms[i], *t = &c->syms[sym - 1];
    if (
      y->kind != rio_SymKind_ffi || y->value < 0 || (y->module != c->curModule && !y->exported) ||
      y->module != t->module
    ) {
      continue;
    }
    if (
      y->nameLen <= t->nameLen + 1 || memcmp(c->names + y->name, c->names + t->name, t->nameLen) ||
      c->names[y->name + t->nameLen] != '.'
    ) {
      continue;
    }
    rio_cplFfi(cpl, y);
    rio_cplAt(cpl, y->file, y->line, -1);
    rio_cplOffer(
      cpl, c->names + y->name + t->nameLen + 1, y->nameLen - t->nameLen - 1, rio_Item_proc
    );
  }
}

// ------------------------------------------------------ keywords and the text's own names

// Is [p, p + n) one of words?
static int rio_cplIn(const char *p, int n, const char *const *words) {
  for (; *words; words++) {
    if ((int)strlen(*words) == n && !memcmp(*words, p, (size_t)n)) return 1;
  }
  return 0;
}

// The names [text, end) declares that the tables don't have: name := ..., name: ..., name :: ...,
// for name, name in ..., and a proc's parameters (name: T).
static void rio_cplTextNames(rio_Cpl *cpl, const char *end) {
  static const char *const words[] = {
    "proc", "struct", "if", "else", "for", "in", "end", "return", "break", "continue", "import",
    "include", "enum", "union", "switch", "case", "is", "nil", "and", "or", "not", "do", "by", 0,
  };
  const char *p = cpl->text, *line = end;
  int str = 0, afterFor = 0;
  // A name being declared on the cursor's line isn't one yet: x := x.
  while (line > cpl->text && line[-1] != '\n') line--;
  while (p < end) {
    const char *q, *w;
    int n, kind = -1, i;
    if (str) {
      if (*p == '\\') {
        p++;
      } else if (*p == str || *p == '\n') {
        str = 0;
      }
      p++;
      continue;
    }
    if (*p == '"' || *p == '\'') {
      str = *p++;
      continue;
    }
    if (*p == '#') {
      while (p < end && *p != '\n') p++;
      continue;
    }
    if (*p == '\n') afterFor = 0;
    if (!rio_isAlpha(*p) || (p > cpl->text && (rio_cplWordChar(p[-1]) || p[-1] == '.'))) {
      p++;
      continue;
    }
    for (q = p; q < end && rio_cplWordChar(*q); q++) {}
    n = (int)(q - p);
    w = q + rio_cplSkipSpace(q, end);
    if (n == 3 && !memcmp(p, "for", 3)) {
      afterFor = 1;
    } else if (n == 2 && !memcmp(p, "in", 2)) {
      afterFor = 0;
    } else if (q >= end) {
    } else if (rio_cplIn(p, n, words)) {
    } else if (afterFor) {
      kind = rio_Item_var;
    } else if (w + 1 < end && w[0] == ':' && w[1] == ':') {
      const char *v = w + 2 + rio_cplSkipSpace(w + 2, end);
      kind = (v + 4 <= end && !memcmp(v, "proc", 4)) ? rio_Item_proc :
        (v + 6 <= end && (!memcmp(v, "struct", 6) || !memcmp(v, "union(", 6))) ||
          (v + 4 <= end && !memcmp(v, "enum", 4)) ||
          (v + 5 <= end && !memcmp(v, "class", 5) && (v + 5 == end || !rio_cplWordChar(v[5]))) ?
        rio_Item_type :
        rio_Item_const;
    } else if (w < end && *w == ':') {
      kind = rio_Item_var;
    } else if (w < end && *w == ',') { // a group, a, b: T (each name, then a :)
      const char *g = w;
      while (g < end && *g == ',') {
        g++;
        g += rio_cplSkipSpace(g, end);
        while (g < end && rio_cplWordChar(*g)) g++;
        g += rio_cplSkipSpace(g, end);
      }
      if (g < end && *g == ':' && (g + 1 >= end || (g[1] != ':' && g[1] != '='))) {
        kind = rio_Item_var;
      }
    } else if (w + 1 < end && w[0] == '?' && w[1] == ':') { // an optional parameter, name?: T
      kind = rio_Item_var;
    }
    if (kind >= 0 && !afterFor && p >= line) kind = -1;
    // Compiled: offered as a symbol.
    if (kind >= 0 && cpl->c && rio_lookup(cpl->vm, p, n) >= 0) kind = -1;
    for (i = 0; kind >= 0 && i < cpl->seenCount; i++) {
      if (cpl->seenLen[i] == n && !memcmp(cpl->text + cpl->seenAt[i], p, (size_t)n)) kind = -1;
    }
    if (kind >= 0 && cpl->seenCount < rio_CPL_SEEN && !(p <= cpl->word && cpl->word < q)) {
      cpl->seenAt[cpl->seenCount] = (int)(p - cpl->text);
      cpl->seenLen[cpl->seenCount++] = n;
      cpl->detailLen = 0;
      rio_cplAt(cpl, 0, 0, (int)(p - cpl->text));
      rio_cplOffer(cpl, p, n, kind);
    }
    p = q;
  }
}

// The text's state at end: in a string or comment (on end's line).
static int rio_cplInText(const char *text, const char *end) {
  const char *p = end;
  int str = 0;
  while (p > text && p[-1] != '\n') p--;
  for (; p < end; p++) {
    if (str) {
      if (*p == '\\') {
        p++;
      } else if (*p == str) {
        str = 0;
      }
    } else if (*p == '"' || *p == '\'') {
      str = *p;
    } else if (*p == '#') {
      return 1;
    }
  }
  return str != 0;
}

// Is the innermost bracket open at end a [? (xs[end]).
static int rio_cplInIndex(const char *text, const char *end) {
  const char *p = end;
  int depth = 0;
  while (p > text) {
    p--;
    if (*p == ')' || *p == ']' || *p == '}') {
      depth++;
    } else if (*p == '(' || *p == '[' || *p == '{') {
      if (!depth) return *p == '[';
      depth--;
    }
  }
  return 0;
}

// Is [p, p + n) the word w?
static int rio_cplIs1(const char *p, int n, const char *w) {
  return (int)strlen(w) == n && !memcmp(p, w, (size_t)n);
}

static int rio_cplRun(
  rio_Vm *vm, const char *text, uint32_t at, rio_CompleteFn fn, rio_LookupFn define, void *userData
) {
  static const char *const statement[] = {"if", "for", "switch", "do", "return", 0};
  static const char *const inBlock[] = {"end", "else", "case", "break", "continue", 0};
  static const char *const topLevel[] = {"import", "include", 0};
  static const char *const value[] = {"nil", "not", "if", "switch", 0};
  static const char *const declaring[] = {
    "proc", "struct", "class", "enum", "union", "static", "callback", "native", "host", 0,
  };
  static const char *const operand[] = {"and", "or", "is", 0};
  static const char *const headers[] = {"if", "switch", "case", "else", 0};
  static const char *const loop[] = {"in", "by", "do", 0};
  static const char *const notOperands[] = {
    "if", "else", "for", "in", "return", "import", "include", "switch", "case", "is", "and", "or",
    "not", "do", "by", "proc", "struct", "enum", "union", "static", "callback", "native", "host", 0,
  };
  rio_Cpl cpl;
  const char *end = text + at, *word = end, *prevEnd, *line, *prev, *first;
  int prevLen = 0, firstLen;
  memset(&cpl, 0, sizeof cpl);
  cpl.vm = vm;
  cpl.c = vm ? vm->compiler : 0;
  cpl.text = text;
  cpl.fn = fn;
  cpl.define = define;
  cpl.userData = userData;
  while (word > text && rio_cplWordChar(word[-1])) word--;
  cpl.word = word;
  cpl.wordLen = (int)(end - word);
  if ((cpl.wordLen && rio_isDigit(*word)) || rio_cplInText(text, word)) return (int)(word - text);
  // x., Type., module.: what x is has.
  if (word > text && word[-1] == '.' && (word - text < 2 || word[-2] != '.')) {
    const char *from = cpl.c ? rio_cplChainStart(text, word - 1) : 0;
    rio_CplIs r = from ? rio_cplChain(&cpl, from, word - 1) : rio_cplIs(rio_Is_nothing, 0);
    // .value: an enum's, where one's expected.
    if (!from && cpl.c && (word - 1 == text || !rio_cplWordChar(word[-2]))) {
      int t = rio_cplWant(&cpl, word - 1);
      if (t && rio_type(vm, t)->kind == rio_TypeKind_enum) rio_cplEnumValues(&cpl, t);
      return (int)(word - text);
    }
    if (r.is == rio_Is_module) {
      rio_cplSymbols(&cpl, rio_CplSyms_exports, r.type);
    } else if (r.is == rio_Is_type) {
      rio_cplStatics(&cpl, r.type);
    } else if (r.is == rio_Is_value || r.is == rio_Is_slice) {
      rio_cplMembers(&cpl, r);
    }
    return (int)(word - text);
  }
  if (cpl.c) { // a struct's literal, where a field's name goes: T{| or {x = 1, |
    const char *t = word, *open;
    while (t > text && (t[-1] == ' ' || t[-1] == '\t' || t[-1] == '\n' || t[-1] == '\r')) t--;
    open = t > text && t[-1] == '{' ? t - 1 : t > text &&
      t[-1] == ',' ? rio_cplOpen(text, t - 1) : 0;
    if (open && *open == '{') {
      int type = rio_cplBraceType(&cpl, open);
      if (type && rio_type(vm, type)->kind == rio_TypeKind_struct) {
        rio_cplFields(&cpl, type, open, word);
        return (int)(word - text);
      }
    }
  }
  // The token before the word (a word: prev).
  for (
    prevEnd = word;
    prevEnd > text && (prevEnd[-1] == ' ' || prevEnd[-1] == '\t');
    prevEnd--
  ) {}
  for (line = prevEnd; line > text && line[-1] != '\n'; line--) {}
  line += rio_cplSkipSpace(line, prevEnd);
  while (prevEnd - prevLen > text && rio_cplWordChar(prevEnd[-prevLen - 1])) prevLen++;
  prev = prevEnd - prevLen;
  // The line's first word.
  for (first = line; first < prevEnd && rio_cplWordChar(*first); first++) {}
  firstLen = (int)(first - line);
  first = line;
  // A statement starts here.
  if (prevEnd == line || rio_cplIs1(prev, prevLen, "do") || rio_cplIs1(prev, prevLen, "else")) {
    rio_cplNames(&cpl, statement, rio_Item_keyword, "");
    if (prevEnd == line) { // the blocks open: the text's, and a check's, cut there
      rio_cplNames(
        &cpl,
        rio_replIndent(text, (uint32_t)(line - text)) || (cpl.c && cpl.c->blockCount) ?
          inBlock : topLevel,
        rio_Item_keyword, ""
      );
    } else {
      rio_cplNames(&cpl, inBlock + 3, rio_Item_keyword, ""); // if x do break
    }
    rio_cplSymbols(&cpl, rio_CplSyms_scope, 0);
    rio_cplTextNames(&cpl, word);
    return (int)(word - text);
  }
  // name :: proc, struct ..., or a constant.
  if (prevEnd - text >= 2 && prevEnd[-1] == ':' && prevEnd[-2] == ':') {
    rio_cplNames(&cpl, declaring, rio_Item_keyword, "");
    rio_cplSymbols(&cpl, rio_CplSyms_scope, 0);
    return (int)(word - text);
  }
  // static proc, callback proc, host proc and host struct.
  if (rio_cplIn(prev, prevLen, declaring + 5)) {
    static const char *const procs[] = {"proc", 0}, *const hosted[] = {"proc", "struct", 0},
      *const statics[] = {"proc", "host", "callback", "native", 0};
    rio_cplNames(
      &cpl,
      rio_cplIs1(prev, prevLen, "host") ? hosted :
        rio_cplIs1(prev, prevLen, "static") ? statics : procs,
      rio_Item_keyword, ""
    );
    return (int)(word - text);
  }
  { // a type goes here: x: T, x: &T, x?: T, -> T, and after []T, [4]T, [..]T there
    const char *t = prevEnd;
    while (t > text && t[-1] == ']') { // back over [] [4] [..] [..8], with no value before them
      const char *open = t - 1;
      while (open > text && open[-1] != '[' && open[-1] != ']' && open[-1] != '\n') open--;
      if (
        open <= text || open[-1] != '[' ||
        (open - 1 > text && (rio_cplWordChar(open[-2]) || open[-2] == ')' || open[-2] == ']'))
      ) {
        break;
      }
      t = open - 1;
    }
    if (t > text && t[-1] == '&') t--;
    while (t > text && (t[-1] == ' ' || t[-1] == '\t')) t--;
    if (
      (t > text && t[-1] == ':' && (t - text < 2 || t[-2] != ':')) ||
      (t - text >= 2 && t[-1] == '>' && t[-2] == '-')
    ) {
      rio_cplSymbols(&cpl, rio_CplSyms_types, 0);
      return (int)(word - text);
    }
  }
  // After a value: an operator's word.
  if (
    (prevLen && !rio_cplIn(prev, prevLen, notOperands)) || (prevEnd > text && (prevEnd[-1] ==
    ')' || prevEnd[-1] == ']' || prevEnd[-1] == '}' || prevEnd[-1] == '"' || prevEnd[-1] ==
    '\''))
  ) {
    rio_cplNames(&cpl, operand, rio_Item_keyword, "");
    if (rio_cplIs1(first, firstLen, "for")) {
      rio_cplNames(&cpl, loop, rio_Item_keyword, "");
    } else if (rio_cplIn(first, firstLen, headers)) {
      rio_cplNames(&cpl, loop + 2, rio_Item_keyword, "");
    }
    return (int)(word - text);
  }
  rio_cplNames(&cpl, value, rio_Item_keyword, ""); // an expression goes here
  if (rio_cplInIndex(text, word)) {
    static const char *const last[] = {"end", 0};
    rio_cplNames(&cpl, last, rio_Item_keyword, "");
  }
  rio_cplSymbols(&cpl, rio_CplSyms_scope, 0);
  rio_cplTextNames(&cpl, word);
  return (int)(word - text);
}

int rio_complete(rio_Vm *vm, const char *text, uint32_t at, rio_CompleteFn fn, void *userData) {
  return rio_cplRun(vm, text, at, fn, 0, userData);
}

int rio_lookupAt(rio_Vm *vm, const char *text, uint32_t at, rio_LookupFn fn, void *userData) {
  return rio_cplRun(vm, text, at, 0, fn, userData);
}

// References: the declaration, as rio_lookupAt finds it (the first: the one in scope).
typedef struct {
  const char *file;
  int line, textAt, kind, found;
} rio_RefFound;
static void rio_refFound(
  void *userData, const char *name, int nameLen, int kind, const char *detail, int detailLen,
  const char *file, int line, int textAt
) {
  rio_RefFound *f = (rio_RefFound *)userData;
  (void)name, (void)nameLen, (void)detail, (void)detailLen;
  if (f->found++) return;
  f->file = file;
  f->line = line;
  f->textAt = textAt;
  f->kind = kind;
}

int rio_refsTarget(rio_Vm *vm, const char *text, uint32_t at, int textLine, rio_Refs *refs) {
  rio_Compiler *c = vm ? vm->compiler : 0;
  rio_RefFound f;
  uint32_t from = at;
  int k;
  memset(&f, 0, sizeof f);
  while (from > 0 && rio_cplWordChar(text[from - 1])) from--;
  // A word in a comment or a string: not a name.
  if (
    !c || from == at || at - from >= sizeof refs->name || rio_isDigit(text[from]) ||
    rio_cplInText(text, text + from)
  ) {
    return 0;
  }
  rio_lookupAt(vm, text, at, rio_refFound, &f);
  // Not found: whatever's declared on its line under that name, if anything is, such as a P ::
  // struct's fields before the struct is compiled. But a member after a dot that isn't found is
  // nothing.
  if (!f.found) {
    if (from > 0 && text[from - 1] == '.') return 0;
    f.textAt = (int)from;
    f.kind = -1;
  }
  // Declared in the text itself: in the file the check was cut in, at that line.
  if (f.textAt >= 0) {
    f.line = textLine;
    for (k = 0; k < f.textAt; k++) f.line += text[k] == '\n';
    for (k = c->moduleCount - 1; k >= 2 && !c->modules[k].endsCheck; k--) {}
    refs->file = k >= 2 ? k : 1;
  } else if (f.line <= 0) {
    return 0; // a builtin, or not known
  } else if (!f.file) {
    refs->file = 1;
  } else {
    for (k = 2; k < c->moduleCount && c->names + c->modules[k].file != f.file; k++) {}
    if (k == c->moduleCount) return 0;
    refs->file = k;
  }
  refs->line = f.line;
  refs->kind = f.kind;
  refs->nameLen = (int)(at - from);
  memcpy(refs->name, text + from, at - from);
  refs->name[at - from] = 0;
  return f.found ? 1 : 2;
}

const char *rio_refsFile(rio_Vm *vm, const rio_Refs *refs) {
  const rio_Compiler *c = vm ? vm->compiler : 0;
  return c && refs->file >= 2 && refs->file < c->moduleCount ?
    c->names + c->modules[refs->file].file : 0;
}

#endif
