// host.c - what the host provides, declared in Rio with host, and checked against it. The rules
// are in docs/spec/host.md.
//
//   name* :: host proc(a: Int, b: Float) -> Int   a host proc (rio_addFfi), or a builtin proc
//   Type.name* :: host proc(x: Int) -> Bool       a builtin method, on a named type
//   ([..]Int).name* :: host proc() -> Int         ... on any type
//   Name* :: host struct                          a builtin type
//
// A host proc's declared types must be exactly its sig's, though an enum or a Bool may stand for
// an Int, and a struct parameter's layout must be its sig's {...} (rio_layout). In a module, `name`
// is the host proc registered as module.name (the module's key, with / as .), else the global one
// of that name. A module with host procs registered under its name must declare every one of them.
//
// The proc is written as a proc type, as for proc values; its parameter names are for reading. A
// builtin's declaration is checked by compiling a call to it, with arguments of the declared types
// (a String argument as a literal, as hexBlob needs), in a proc of its own that's never called, and
// comparing the call's result with the declared result. The name then means the builtin.
//
// Host modules: a package import of a name the loader doesn't have, but that host procs are
// registered under (pc.cls, pc.pset), is made from those registrations: its procs, all exported.
// rio_autoImport makes a module visible everywhere, without an import: from the loader's source if
// it has one (compiled first, by rio_openAutoImports), else from the registrations.
#include "compiler.h"
#ifndef rio_NO_COMPILER

// ------------------------------------------------------------------ host procs and modules

// The host proc registered under prefix.name (prefix NULL: just name), or -1.
static int rio_findFfi(
  rio_Vm *vm, const char *prefix, int prefixLen, const char *name, int nameLen
) {
  int i;
  for (i = 0; i < vm->ffiCount; i++) {
    const char *f = vm->ffi[i].name;
    if (prefix) {
      if (strncmp(f, prefix, (size_t)prefixLen) || f[prefixLen] != '.') continue;
      f += prefixLen + 1;
    }
    if ((int)strlen(f) == nameLen && !memcmp(f, name, (size_t)nameLen)) return i;
  }
  return -1;
}

// Is host proc i registered under prefix (prefix.name, name without a further '.')?
static int rio_ffiUnder(rio_Vm *vm, int i, const char *prefix, int prefixLen) {
  const char *f = vm->ffi[i].name;
  return !strncmp(f, prefix, (size_t)prefixLen) && f[prefixLen] == '.' && !strchr(
    f + prefixLen + 1, '.'
  );
}

// A module's key as a host proc prefix: the path with / as . (into out, which holds 256).
static int rio_modulePrefix(rio_Vm *vm, int module, char *out) {
  rio_Compiler *c = vm->compiler;
  rio_Module *m = &c->modules[module];
  int i, n = m->keyLen < 255 ? m->keyLen : 255;
  if (module < 2 || m->isInclude) return 0;
  for (i = 0; i < n; i++) out[i] = c->names[m->key + i] == '/' ? '.' : c->names[m->key + i];
  return n;
}

// Are any host procs registered under this module name?
int rio_hasHostProcs(rio_Vm *vm, const char *key, int keyLen) {
  int i;
  for (i = 0; i < vm->ffiCount; i++) {
    if (rio_ffiUnder(vm, i, key, keyLen)) return 1;
  }
  return 0;
}

int rio_hostModule(rio_Vm *vm, const char *key, int keyLen) {
  rio_Compiler *c = vm->compiler;
  rio_Module *m;
  int i, index, n;
  char file[300];
  for (i = 2; i < c->moduleCount; i++) { // made already
    m = &c->modules[i];
    if (m->isPackage && !m->isInclude && rio_nameIs(vm, m->key, m->keyLen, key, keyLen)) return i;
  }
  if (!rio_hasHostProcs(vm, key, keyLen)) return -1;
  if (c->moduleCount >= (int)c->limits.modules) {
    rio_FAIL_FULL(-1, rio_Table_modules, "too many modules");
  }
  index = c->moduleCount++;
  m = &c->modules[index];
  memset(m, 0, sizeof *m);
  m->key = (uint16_t)rio_addName(vm, key, keyLen);
  m->keyLen = (uint16_t)keyLen;
  m->isPackage = 1;
  m->state = rio_ModuleState_done;
  m->codeStart = m->codeEnd = (uint16_t)vm->codeLen; // no code
  m->procFrom = m->procTo = (uint16_t)vm->procCount;
  n = keyLen < 200 ? keyLen : 200; // a name for error messages
  memcpy(file, key, (size_t)n);
  n = rio_appendText(file, n, " (host)");
  file[n] = 0;
  m->file = (uint16_t)rio_addName(vm, file, n + 1);
  for (i = 0; i < vm->ffiCount; i++) { // its procs, all exported
    if (!rio_ffiUnder(vm, i, key, keyLen)) continue;
    rio_addSymbol(
      vm, vm->ffi[i].name + keyLen + 1, (int)strlen(vm->ffi[i].name) - keyLen - 1, rio_SymKind_ffi,
      0, i
    );
    c->syms[c->symCount - 1].module = (uint16_t)index;
    c->syms[c->symCount - 1].exported = 1;
    vm->ffi[i].declared = 1;
  }
  return index;
}

// The end of a module's source: it declares every host proc registered under its name.
void rio_checkHostModule(rio_Vm *vm, int module) {
  char prefix[256], text[rio_ERROR_BUF_SIZE];
  int i, n = rio_modulePrefix(vm, module, prefix), len;
  if (!n) return;
  for (i = 0; i < vm->ffiCount; i++) {
    if (!rio_ffiUnder(vm, i, prefix, n) || vm->ffi[i].declared) continue;
    len = rio_appendText(text, 0, "this module doesn't declare the host proc ");
    len = rio_appendText(text, len, vm->ffi[i].name);
    text[len] = 0;
    rio_FAIL(, text);
  }
}

static const char *rio_typeName(int type) {
  switch (type) {
  case rio_TypeId_void: return "nothing";
  case rio_TypeId_int: return "Int";
  case rio_TypeId_float: return "Float";
  case rio_TypeId_string: return "String";
  case rio_TypeId_blob: return "Blob";
  case rio_TypeId_bool: return "Bool";
  default: return "a type of its own";
  }
}

// A declared type for a host proc's sig type: the same, or an enum or Bool where the sig has an Int
// (i), which it is underneath.
static int rio_hostTypeOk(rio_Vm *vm, int declared, int sig) {
  int k = rio_type(vm, declared)->kind;
  return declared == sig || (
    sig == rio_TypeId_int && (k == rio_TypeKind_enum || k == rio_TypeKind_bool)
  );
}

// ------------------------------------------------------------------ structs, as hosts see them

void rio_hostPut(rio_HostText *o, const char *s, int len) {
  if (len < 0) len = (int)strlen(s);
  if (o->want) {
    o->differs |= o->n + (uint32_t)len > o->cap || memcmp(o->want + o->n, s, (size_t)len);
  } else if (o->n + (uint32_t)len < o->cap) {
    memcpy(o->out + o->n, s, (size_t)len);
  }
  o->n += (uint32_t)len;
}
void rio_hostPutInt(rio_HostText *o, int32_t v) {
  char b[16];
  rio_hostPut(o, b, rio_formatInt(b, v));
}

// A type's layout, as a host sees it: what each word is, by name. A struct's is {name:T,...}, with
// T as C reads it: Int (a Bool's too), Enum{a,b,c} for an enum (its values' names, in order:
// Enum[n]{...} for a bitfield), Int[n] for a bitfield (negative n: signed), Float, String, Blob,
// []T, [..]T, [N]T, Blob[N], [..N]T, a struct's own layout, Proc, Ref (a ?&T's address),
// Union{T|...}. A host proc's sig has a struct parameter's in braces: a host reads it by its
// address with this layout, and an image made when it had fewer fields at its end still fits
// (rio_ffiFits).
void rio_layoutOf(rio_Vm *vm, int type, int bits, rio_HostText *o) {
  rio_Compiler *c = vm->compiler;
  rio_Type *ty = rio_type(vm, type);
  int i, byte = ty->elem == rio_TypeId_byte && ty->kind != rio_TypeKind_struct &&
    ty->kind != rio_TypeKind_union;
  if (ty->kind == rio_TypeKind_enum) { // its values' names, so a reorder doesn't fit
    rio_hostPut(o, bits ? "Enum[" : "Enum{", -1);
    if (bits) {
      rio_hostPutInt(o, bits);
      rio_hostPut(o, "]{", 2);
    }
    for (i = 0; i < ty->fieldCount; i++) {
      rio_Field *f = rio_field(vm, ty->firstField + i);
      if (i) rio_hostPut(o, ",", 1);
      rio_hostPut(o, c->names + f->name, f->nameLen);
    }
    rio_hostPut(o, "}", 1);
    return;
  }
  if (bits) {
    rio_hostPut(o, "Int[", 4);
    rio_hostPutInt(o, bits);
    rio_hostPut(o, "]", 1);
    return;
  }
  switch (ty->kind) {
  case rio_TypeKind_float: {
    rio_hostPut(o, "Float", 5);
    return;
  }
  case rio_TypeKind_proc: {
    rio_hostPut(o, "Proc", 4);
    return;
  }
  case rio_TypeKind_ref: { // an address: its T isn't followed, which may be a struct holding it
    rio_hostPut(o, "Ref", 3);
    return;
  }
  case rio_TypeKind_void: {
    rio_hostPut(o, "nil", 3);
    return;
  }
  case rio_TypeKind_slice: {
    if (type == rio_TypeId_string || type == rio_TypeId_blob) {
      rio_hostPut(o, type == rio_TypeId_string ? "String" : "Blob", -1);
    } else if (rio_ownSlice(vm, type)) { // a node's []Node: not followed, or it goes round
      rio_hostPut(o, "[]Self", -1);
      return;
    } else {
      rio_hostPut(o, "[]", 2);
    }
    break;
  }
  case rio_TypeKind_builderView: {
    rio_hostPut(o, byte ? "Blob[..]" : "[..]", -1);
    break;
  }
  case rio_TypeKind_array:
  case rio_TypeKind_builder: {
    rio_hostPut(o, byte ? "Blob[" : "[", -1);
    if (ty->kind == rio_TypeKind_builder) rio_hostPut(o, "..", 2);
    rio_hostPutInt(o, (int32_t)ty->count);
    rio_hostPut(o, "]", 1);
    break;
  }
  case rio_TypeKind_struct:
  case rio_TypeKind_union: {
    rio_hostPut(o, ty->kind == rio_TypeKind_union ? "Union{" : "{", -1);
    for (i = 0; i < ty->fieldCount; i++) {
      rio_Field *f = rio_field(vm, ty->firstField + i);
      if (i) rio_hostPut(o, ty->kind == rio_TypeKind_union ? "|" : ",", 1);
      if (ty->kind == rio_TypeKind_struct) {
        rio_hostPut(o, c->names + f->name, f->nameLen);
        rio_hostPut(o, ":", 1);
      }
      rio_layoutOf(vm, f->type, ty->kind == rio_TypeKind_struct ? f->bits : 0, o);
    }
    rio_hostPut(o, "}", 1);
    return;
  }
  default: { // Int, Bool, an enum, a byte
    rio_hostPut(o, "Int", 3);
    return;
  }
  }
  if (!byte && ty->kind != rio_TypeKind_slice) {
    rio_layoutOf(vm, ty->elem, 0, o);
  } else if (
    ty->kind == rio_TypeKind_slice && type != rio_TypeId_string && type != rio_TypeId_blob
  ) {
    rio_layoutOf(vm, ty->elem, 0, o);
  }
}

// The length of a sig's {...} (or Union{...}) at g.
static int rio_groupLen(const char *g) {
  int depth = 0, n = 0;
  while (g[n] && g[n] != '{') n++;
  do {
    depth += g[n] == '{';
    depth -= g[n] == '}';
    n++;
  } while (g[n] && depth);
  return n;
}

// Is struct type's layout the sig's {...} at g?
static int rio_layoutIs(rio_Vm *vm, int type, const char *g) {
  rio_HostText o;
  memset(&o, 0, sizeof o);
  o.want = g;
  o.cap = (uint32_t)rio_groupLen(g);
  rio_layoutOf(vm, type, 0, &o);
  return !o.differs && o.n == o.cap;
}

// name :: host proc(...) (procType, as written), for host proc i: the types must be its sig's (an
// enum or Bool may stand for an Int, and a struct's layout must be the sig's {...}), and calls then
// take the declared ones
// a declared parameter that the host takes as consecutive words: a [N]Int or [N]Float (a point, a
// size), its elements' type (else 0) and how many in *n.
static int rio_spreadParam(rio_Vm *vm, int type, int *n) {
  rio_Type *y = rio_type(vm, type);
  if (
    y->kind != rio_TypeKind_array || y->firstField || y->count < 1 || y->count > 8 ||
    (y->elem != rio_TypeId_int && y->elem != rio_TypeId_float)
  ) {
    return 0;
  }
  *n = (int)y->count;
  return y->elem;
}

static void rio_declareHostProc(
  rio_Vm *vm, const char *name, int nameLen, int i, int procType, int exporting
) {
  rio_Compiler *c = vm->compiler;
  rio_FfiDef *def = &c->ffi[i];
  rio_Type *ty = rio_type(vm, procType);
  int same = 1, j, h, cnt, rk = rio_type(vm, ty->elem)->kind, spread = 0;
  // The host's parameters, counting a spread one's words.
  for (j = h = 0; j < ty->fieldCount; j++, h++) {
    if (
      !rio_field(vm, ty->firstField + j)->offset &&
      rio_spreadParam(vm, rio_field(vm, ty->firstField + j)->type, &cnt)
    ) {
      h += cnt - 1;
    }
  }
  same = h == def->paramCount;
  if (def->resultLayout) { // a struct or union, as a Rio proc may return, but with no views
    same = same && (rk == rio_TypeKind_struct || rk == rio_TypeKind_union) && rio_layoutIs(
      vm, ty->elem, vm->ffi[i].sig + def->resultLayout - 1
    );
    if (same && rio_type(vm, ty->elem)->hasRefs) {
      rio_FAIL(, "a host proc returns what a proc may, with no views in it");
    }
  } else {
    same = same && rio_hostTypeOk(vm, ty->elem, def->resultType);
  }
  // Each declared parameter, at the host's parameter h.
  for (j = h = 0; same && j < ty->fieldCount; j++, h++) {
    rio_Param *p = &c->params[def->firstParam + h];
    int type = rio_field(vm, ty->firstField + j)->type,
      ref = rio_field(vm, ty->firstField + j)->offset, elem = rio_spreadParam(vm, type, &cnt), k;
    if (h >= def->paramCount) {
      same = 0;
    } else if (elem && !ref) { // [2]Int: as many words as it has (i i), one after another
      for (k = 0; k < cnt && same; k++) {
        same = h + k < def->paramCount && !p[k].refType && p[k].type == elem;
      }
      h += cnt - 1;
      spread = 1;
    } else if (ref != (p->refType != 0)) {
      same = 0; // a &T for a &T only
    }
    // A struct's {...} or an enum's Enum{...}
    else if (p->type == rio_TypeId_void || p->refType == rio_REF_LAYOUT) {
      same = rio_layoutIs(vm, type, vm->ffi[i].sig + p->addr);
    } else {
      same = rio_hostTypeOk(vm, type, ref ? p->refType : p->type);
    }
  }
  if (!same) { // say what the host has
    char text[rio_ERROR_BUF_SIZE];
    int len = rio_appendText(text, 0, "doesn't match the host's ");
    len = rio_appendText(text, len, vm->ffi[i].name);
    len = rio_appendText(text, len, ": proc(");
    for (j = 0; j < def->paramCount; j++) {
      rio_Param *p = &c->params[def->firstParam + j];
      if (j) len = rio_appendText(text, len, ", ");
      if (p->refType) len = rio_appendText(text, len, "&");
      // A struct: its layout, or as much as fits.
      if (p->type == rio_TypeId_void || p->refType == rio_REF_LAYOUT) {
        const char *g = vm->ffi[i].sig + p->addr;
        int n = rio_groupLen(g), room = (int)sizeof text - len - 24;
        if (n > room) n = room > 0 ? room : 0;
        memcpy(text + len, g, (size_t)n);
        len += n;
      } else {
        len = rio_appendText(text, len, rio_typeName(p->refType ? p->refType : p->type));
      }
    }
    len = rio_appendText(text, len, ")");
    if (def->resultLayout) { // its layout, or as much as fits
      const char *g = vm->ffi[i].sig + def->resultLayout - 1;
      int n = rio_groupLen(g), room = (int)sizeof text - len - 8;
      if (n > room) n = room > 0 ? room : 0;
      len = rio_appendText(text, len, " -> ");
      memcpy(text + len, g, (size_t)n);
      len += n;
    } else if (def->resultType) {
      len = rio_appendText(text, len, " -> ");
      len = rio_appendText(text, len, rio_typeName(def->resultType));
    }
    text[len] = 0;
    rio_FAIL(, text);
  }
  // Calls: as declared; a spread one's words become one parameter.
  for (j = h = 0; j < ty->fieldCount; j++, h++) {
    rio_Param p = c->params[def->firstParam + h];
    int type = rio_field(vm, ty->firstField + j)->type;
    if (!p.refType && rio_spreadParam(vm, type, &cnt)) h += cnt - 1;
    if (p.refType) { // and type stays the address word
      p.refType = (uint16_t)type;
    } else {
      p.type = (uint16_t)type;
    }
    c->params[def->firstParam + j] = p;
    // name: static T: the host keeps it, so a call gives a view that lasts.
    if (c->hostStatics >> j & 1) rio_bitSet(c->staticParams, (uint32_t)(def->firstParam + j));
  }
  if (spread) def->paramCount = (uint16_t)ty->fieldCount;
  def->resultType = (uint16_t)ty->elem;
  def->optional = (uint16_t)ty->count; // its last ones, as declared: name?: T
  vm->ffi[i].declared = 1;
  c->exporting = exporting;
  // Its type: as declared, for rio_hostHeader.
  rio_addSymbol(vm, name, nameLen, rio_SymKind_ffi, procType, i);
}

// ------------------------------------------------------------------ host procs as proc values

static rio_Expr rio_parseExprFrom(rio_Vm *vm, const char *text, int len, int line);

// Host proc e, as a proc value of type `type` (or its own, when type < 0): the value of a proc that
// calls it, kept for it now and made at the end of compiling (rio_makeThunks), one for each host
// proc. A host proc can't call back into the program, so the proc never calls through a value and
// may be one.
void rio_ffiProcValue(rio_Vm *vm, rio_Expr *e, int type) {
  rio_Compiler *c = vm->compiler;
  rio_FfiDef *def = &c->ffi[e->value];
  int params[16], i, t, proc = -1;
  if (def->paramCount > 16) rio_FAIL(, "too many parameters for a proc value");
  for (i = 0; i < def->paramCount; i++) {
    rio_Param *p = &c->params[def->firstParam + i];
    if (p->refType) rio_FAIL(, "a proc with & parameters can't be a value");
    if (rio_bitGet(c->staticParams, (uint32_t)(def->firstParam + i))) {
      rio_FAIL(
        ,
        "a proc that keeps what's passed (static) can't be a proc value yet: "
          "a call through it wouldn't check"
      );
    }
    if (p->type == rio_TypeId_void) {
      rio_FAIL(, "this host proc takes a struct: declare it, in its module's source, to say which");
    }
    params[i] = p->type;
  }
  if (def->resultLayout && def->resultType == rio_TypeId_void) {
    rio_FAIL(, "this host proc returns a struct: declare it, in its module's source, to say which");
  }
  t = rio_procTypeOf(vm, params, def->paramCount, def->resultType, def->optional, 0);
  if (rio_failed(vm)) return;
  if (type >= 0 && t != type) rio_FAIL(, "this proc's parameters or result don't match");
  for (i = 0; i < c->thunkCount; i++) {
    if (c->thunks[i].ffi == e->value) proc = c->thunks[i].proc;
  }
  if (proc < 0) { // kept: its code comes at the end
    if (c->thunkCount >= (int)(sizeof c->thunks / sizeof c->thunks[0])) {
      rio_FAIL(, "too many host procs used as proc values (16)");
    }
    if (vm->procCount >= (int)c->limits.procs) rio_FAIL_FULL(, rio_Table_procs, "too many procs");
    proc = vm->procCount++;
    memset(&c->procDefs[proc], 0, sizeof c->procDefs[proc]);
    c->procDefs[proc].defined = 1;
    c->procDefs[proc].usedAsValue = 1;
    c->thunks[c->thunkCount].proc = (uint16_t)proc;
    c->thunks[c->thunkCount++].ffi = (uint16_t)e->value;
  }
  *e = rio_exprOf(rio_ExprKind_const, t, proc + 1);
}

// Each host proc used as a value: its proc, (a0, a1, ...) -> host(a0, a1, ...), the host call as
// any other.
void rio_makeThunks(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  for (; c->thunksMade < c->thunkCount && !rio_failed(vm); c->thunksMade++) {
    int proc = c->thunks[c->thunksMade].proc, ffi = c->thunks[c->thunksMade].ffi, i, n;
    rio_FfiDef *def = &c->ffi[ffi];
    char call[256];
    rio_Expr e;
    c->exporting = 0;
    if (rio_beginProcAt(vm, proc, "", 0, -1, 0) < 0) return;
    for (i = 0; i < def->paramCount && !rio_failed(vm); i++) {
      char param[16];
      int len = rio_appendText(param, 0, "a");
      len += rio_formatInt(param + len, i);
      rio_procParam(vm, proc, param, len, c->params[def->firstParam + i].type, 0);
    }
    if (def->resultType != rio_TypeId_void && !rio_failed(vm)) {
      rio_setProcResult(vm, proc, def->resultType);
    }
    if (rio_failed(vm)) return;
    rio_beginBody(vm, proc);
    rio_addSymbol(vm, "host", 4, rio_SymKind_ffi, 0, ffi); // in its own scope only
    n = rio_appendText(call, 0, "host(");
    for (i = 0; i < def->paramCount; i++) {
      if (i) n = rio_appendText(call, n, ", ");
      call[n++] = 'a';
      n += rio_formatInt(call + n, i);
    }
    call[n++] = ')';
    e = rio_parseExprFrom(vm, call, n, c->line);
    if (rio_failed(vm)) return;
    if (def->resultType != rio_TypeId_void) {
      rio_Expr d = rio_resultPlace(vm, proc);
      rio_store(vm, &d, &e);
    }
    rio_finishProc(vm);
    c->procDefs[proc].usedAsValue = 1;
  }
}

// ------------------------------------------------------------------ builtins

// Parses an expression from text, as if it were at the given line of the current file.
static rio_Expr rio_parseExprFrom(rio_Vm *vm, const char *text, int len, int line) {
  rio_Compiler *c = vm->compiler;
  const char *src = c->src, *cursor = c->cursor, *srcEnd = c->srcEnd;
  uint32_t srcAt = c->srcAt, lineAt = c->lineAt;
  int savedLine = c->line, prevLine = c->prevLine, prevCol = c->prevCol, prevWidth = c->prevWidth;
  rio_Text saved = c->text;
  rio_Token tok = c->tok, peek = c->peek;
  int textDone = c->textDone;
  rio_Expr e;
  c->text.src = text; // in memory, whatever the file's read as
  c->text.len = (uint32_t)len;
  c->text.read = 0;
  rio_readFrom(vm, 0, 0, line);
  rio_lex(vm, &c->peek);
  rio_next(vm);
  e = rio_parseExpr(vm);
  if (!rio_failed(vm) && c->tok.kind != rio_Tok_eof) {
    rio_fail(vm, "internal error: the check didn't read all of its call");
  }
  c->text = saved; // its own text read: what it was reading, as it was
  c->textDone = textDone;
  c->src = src;
  c->cursor = cursor;
  c->srcEnd = srcEnd;
  c->srcAt = srcAt;
  c->lineAt = lineAt;
  c->line = savedLine;
  c->prevLine = prevLine;
  c->prevCol = prevCol;
  c->prevWidth = prevWidth;
  c->tok = tok;
  c->peek = peek;
  rio_repointToken(c, &c->tok); // its code may have moved the strings
  rio_repointToken(c, &c->peek);
  if (rio_failed(vm)) { // the rest of the source reads as its end, as after any error
    c->tok.kind = c->peek.kind = rio_Tok_eof;
    c->tok.len = c->peek.len = 0;
  }
  return e;
}

// name :: host proc(...) (procType), for a builtin (receiver: a method's type, or -1): a call with
// arguments of the declared types, in a proc that's never called, must compile and give the
// declared result. The proc's parameters are a0, a1...; a String argument is a literal instead.
static void rio_declareBuiltin(
  rio_Vm *vm, const char *name, int nameLen, int receiver, int procType, int exporting, int line,
  int col
) {
  rio_Compiler *c = vm->compiler;
  rio_Type *ty = rio_type(vm, procType);
  char call[512], message[rio_ERROR_BUF_SIZE];
  int n = 0, i, proc, got, builtin = -1;
  rio_Expr e;
  if (receiver < 0) { // a builtin proc: the name must mean one
    i = rio_lookup(vm, name, nameLen);
    if (i < 0 || c->syms[i].kind != rio_SymKind_builtin) {
      rio_failAt(
        vm, line, col, nameLen, "the host has no proc by this name, and no builtin has it"
      );
      return;
    }
    builtin = c->syms[i].value;
  }
  if (vm->procCount >= (int)c->limits.procs) rio_FAIL_FULL(, rio_Table_procs, "too many procs");
  // Unnamed: the call inside finds the builtin.
  if ((proc = rio_beginProc(vm, "", 0, receiver)) < 0) return;
  for (i = 0; i < ty->fieldCount && !rio_failed(vm); i++) {
    char param[16];
    int len = rio_appendText(param, 0, "a");
    len += rio_formatInt(param + len, i);
    rio_procParam(vm, proc, param, len, rio_field(vm, ty->firstField + i)->type, 0);
  }
  if (ty->elem != rio_TypeId_void && !rio_failed(vm)) rio_setProcResult(vm, proc, ty->elem);
  if (rio_failed(vm)) return;
  rio_beginBody(vm, proc);
  // The call: self.name(a0, a1), with each String argument a literal.
  if (receiver >= 0) n = rio_appendText(call, n, "self.");
  memcpy(call + n, name, (size_t)(nameLen < 200 ? nameLen : 200));
  n += nameLen < 200 ? nameLen : 200;
  call[n++] = '(';
  for (i = 0; i < ty->fieldCount; i++) {
    if (i) n = rio_appendText(call, n, ", ");
    if (rio_field(vm, ty->firstField + i)->type == rio_TypeId_string) {
      n = rio_appendText(call, n, "\"\"");
    } else {
      call[n++] = 'a';
      n += rio_formatInt(call + n, i);
    }
  }
  call[n++] = ')';
  e = rio_parseExprFrom(vm, call, n, line);
  if (rio_failed(vm)) { // the builtin doesn't take these: say so, at the declaration
    int len = rio_appendText(message, 0, "doesn't match the builtin: ");
    const char *near;
    len = rio_appendText(message, len, vm->errorText + vm->errorMsgAt);
    message[len] = 0;
    // That's in the check's call, not the source.
    if ((near = strstr(message, " near '"))) message[near - message] = 0;
    c->failed = 0;
    rio_failAt(vm, line, col, nameLen, message);
    return;
  }
  got = e.kind == rio_ExprKind_void ? rio_TypeId_void : rio_valueType(e.type);
  if (got != rio_valueType(ty->elem)) {
    int len = rio_appendText(message, 0, "doesn't match the builtin: it gives ");
    len = rio_appendText(message, len, rio_typeName(got));
    message[len] = 0;
    rio_failAt(vm, line, col, nameLen, message);
    return;
  }
  rio_finishProc(vm);
  c->exporting = exporting;
  if (receiver < 0) {
    rio_addSymbol(vm, name, nameLen, rio_SymKind_builtin, 0, builtin);
  } else {
    // The builtin method still wins.
    rio_addSymbol(vm, name, nameLen, rio_SymKind_method, receiver, proc);
  }
}

// ------------------------------------------------------------------ declarations

// At the host of `name :: host ...` (receiver: a method's type, or -1); the name's * was seen if
// c->exporting is set. line and col: the name's
// Color.rgb :: static host proc(...): the host's Color_rgb (in the module, or a global one),
// declared under the name Color.rgb, which no name in source can be: it's called on its type,
// Color.rgb(...).
static void rio_declareStaticHost(
  rio_Vm *vm, const char *name, int nameLen, int receiver, int procType, int exporting, int line,
  int col
) {
  rio_Compiler *c = vm->compiler;
  char key[256], prefix[256];
  int i, n, k, tn = 0;
  const char *t = "";
  for (k = c->symCount - 1; k >= 0; k--) {
    if (c->syms[k].kind == rio_SymKind_type && c->syms[k].type == receiver) {
      t = c->names + c->syms[k].name;
      tn = c->syms[k].nameLen;
      break;
    }
  }
  if (!tn || tn + 1 + nameLen > 255) {
    rio_failAt(vm, line, col, nameLen, "a static host proc goes on a type with a name");
    return;
  }
  memcpy(key, t, (size_t)tn);
  key[tn] = '_';
  memcpy(key + tn + 1, name, (size_t)nameLen);
  n = rio_modulePrefix(vm, c->curModule, prefix);
  i = n ? rio_findFfi(vm, prefix, n, key, tn + 1 + nameLen) : -1;
  if (i < 0) i = rio_findFfi(vm, 0, 0, key, tn + 1 + nameLen);
  key[tn] = '.';
  if (i >= 0) {
    rio_declareHostProc(vm, key, tn + 1 + nameLen, i, procType, exporting);
  } else if (vm->hostHeader) { // rio_hostHeader: recorded, for its header
    c->exporting = exporting;
    rio_addSymbol(vm, key, tn + 1 + nameLen, rio_SymKind_ffi, procType, -1);
  } else {
    rio_failAt(
      vm, line, col, nameLen,
      "the host has no proc for this: a static host proc Type.name is the host's Type_name"
    );
  }
}

void rio_hostDecl(rio_Vm *vm, const char *name, int nameLen, int receiver, int line, int col) {
  rio_Compiler *c = vm->compiler;
  int exporting = c->exporting, i = -1, procType, isStatic = c->hostStatic;
  c->exporting = 0;
  c->hostStatic = 0;
  rio_next(vm);
  if (c->curProc >= 0 || c->blockCount) rio_FAIL(, "host declarations go at the top level");
  if (c->tok.kind == rio_Tok_struct) { // a builtin type (the host can't add types yet)
    int sym = rio_lookup(vm, name, nameLen);
    if (receiver >= 0) rio_FAIL(, "'proc' expected");
    if (sym < 0 || c->syms[sym].kind != rio_SymKind_type || c->syms[sym].module != 0) {
      rio_failAt(vm, line, col, nameLen, "the host has no type by this name");
      return;
    }
    rio_next(vm);
    c->exporting = exporting;
    rio_addSymbol(vm, name, nameLen, rio_SymKind_type, c->syms[sym].type, 0);
    return;
  }
  if (c->tok.kind != rio_Tok_proc) rio_FAIL(, "'proc' or 'struct' expected after host");
  c->hostType = 1;
  c->hostStatics = 0;
  // A proc type, as for proc values: proc(x: Int) -> Int (and &T parameters).
  procType = rio_parseType(vm);
  c->hostType = 0;
  if (rio_failed(vm)) return;
  if (c->hostStatics && (isStatic || receiver >= 0)) {
    rio_FAIL(
      , "static parameters are a module's host procs' (it keeps what's passed), not a method's"
    );
  }
  if (isStatic) {
    if (receiver < 0) rio_FAIL(, "static is for a proc on a type");
    rio_declareStaticHost(vm, name, nameLen, receiver, procType, exporting, line, col);
    return;
  }
  if (receiver < 0) { // this module's host proc, a global one, or a builtin
    char prefix[256];
    int n = rio_modulePrefix(vm, c->curModule, prefix);
    if (n) i = rio_findFfi(vm, prefix, n, name, nameLen);
    if (i < 0) i = rio_findFfi(vm, 0, 0, name, nameLen);
  }
  if (i >= 0) {
    rio_declareHostProc(vm, name, nameLen, i, procType, exporting);
  } else if (
    vm->hostHeader && receiver < 0 &&
    ((i = rio_lookup(vm, name, nameLen)) < 0 || c->syms[i].kind != rio_SymKind_builtin)
  ) {
    c->exporting = exporting; // rio_hostHeader: recorded, for its header; calls can't be made
    rio_addSymbol(vm, name, nameLen, rio_SymKind_ffi, procType, -1);
  } else {
    rio_declareBuiltin(vm, name, nameLen, receiver, procType, exporting, line, col);
  }
}

// Does the current token (a type's name) start `Type.name ::` (or `Type.name* ::`), a method's
// declaration? Else it's an expression, as `Dir.east` alone on a line (the REPL's: its value shown)
int rio_atMethodDef(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  const char *cursor = rio_lookAhead(vm), *srcEnd = c->srcEnd;
  int part;
  for (part = 0; part < 2; part++) {
    if (cursor >= srcEnd || !rio_isAlpha(*cursor)) return 0;
    while (cursor < srcEnd && (rio_isAlpha(*cursor) || rio_isDigit(*cursor))) cursor++;
    for (
      ; cursor < srcEnd && (*cursor == ' ' || *cursor == '\t' || (part && *cursor == '*')); cursor++
    ) {}
    if (!part) {
      if (cursor >= srcEnd || *cursor != '.') return 0;
      for (cursor++; cursor < srcEnd && (*cursor == ' ' || *cursor == '\t'); cursor++) {}
    }
  }
  return cursor + 1 < srcEnd && cursor[0] == ':' && cursor[1] == ':';
}

// Does the current token start `(type).name ::`? (a method on a type without a name: host only).
int rio_atTypeMethod(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  const char *cursor, *srcEnd;
  int depth = 0;
  if (c->tok.kind != '(') return 0;
  cursor = rio_lookAhead(vm);
  srcEnd = c->srcEnd;
  for (; cursor < srcEnd; cursor++) { // types have no strings or comments
    if (*cursor == '(' || *cursor == '[') {
      depth++;
    } else if (*cursor == ')' || *cursor == ']') {
      if (--depth == 0 && *cursor == ')') break;
    } else if (*cursor == '\n') {
      return 0;
    }
  }
  if (cursor >= srcEnd) return 0;
  for (cursor++; cursor < srcEnd && (*cursor == ' ' || *cursor == '\t'); cursor++) {}
  if (cursor >= srcEnd || *cursor != '.') return 0;
  cursor++;
  if (cursor >= srcEnd || !rio_isAlpha(*cursor)) return 0;
  while (cursor < srcEnd && (rio_isAlpha(*cursor) || rio_isDigit(*cursor))) cursor++;
  for (; cursor < srcEnd && (*cursor == ' ' || *cursor == '\t' || *cursor == '*'); cursor++) {}
  // No expression goes on with ::.
  return cursor + 1 < srcEnd && cursor[0] == ':' && cursor[1] == ':';
}

// ([..]T).push* :: host proc[T](...): a builtin's Ts are named after the receiver that has them, so
// they're found on the line first. Each stands for a type of its own while the declaration is read
// and checked (an empty struct: nothing else is it), then its name goes. Where the symbols start,
// or -1.
static int rio_hostTypeParams(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  const char *cursor = rio_lookAhead(vm), *srcEnd = c->srcEnd, *at = 0;
  int symAt = c->symCount;
  for (; cursor + 5 < srcEnd && *cursor != '\n'; cursor++) {
    if (!memcmp(cursor, "proc[", 5)) {
      at = cursor + 5;
      break;
    }
  }
  if (!at) return -1;
  while (at < srcEnd && *at != ']' && *at != '\n') {
    const char *s;
    for (; at < srcEnd && (*at == ' ' || *at == ','); at++) {}
    for (s = at; at < srcEnd && (rio_isAlpha(*at) || rio_isDigit(*at)); at++) {}
    if (at == s) break;
    rio_addSymbol(
      vm, s, (int)(at - s), rio_SymKind_type, rio_newType(vm, rio_TypeKind_struct, 0, 0, 0), 0
    );
  }
  c->hostTypeParams = 1;
  return symAt;
}

// (type).name* :: host proc(...), or ([..]T).name* :: host proc[T](...) for a generic builtin.
void rio_typeMethodDecl(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  const char *name;
  int receiver, nameLen, line, col, symAt, end, k;
  if (c->curProc >= 0 || c->blockCount) rio_FAIL(, "host declarations go at the top level");
  symAt = rio_hostTypeParams(vm);
  end = c->symCount;
  rio_next(vm);
  receiver = rio_parseType(vm);
  rio_expect(vm, ')', "')' expected");
  rio_expect(vm, '.', "'.' expected");
  if (c->tok.kind != rio_Tok_id) rio_FAIL(, "method name expected");
  name = rio_keep(vm, c->tok.text, c->tok.len);
  nameLen = c->tok.len;
  line = c->tok.line;
  col = c->tok.col;
  rio_next(vm);
  if (c->tok.kind == '*') {
    c->exporting = 1;
    rio_next(vm);
  }
  rio_expect(vm, rio_Tok_colonColon, "'::' expected");
  if (!rio_atHost(vm)) {
    rio_FAIL(, "a method on a type without a name is a builtin: write host proc(...)");
  }
  rio_hostDecl(vm, name, nameLen, receiver, line, col);
  c->hostTypeParams = 0;
  for (k = symAt; k >= 0 && k < end; k++) c->syms[k].nameLen = 0; // its Ts: named only in it
}

#endif
