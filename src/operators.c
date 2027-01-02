// operators.c - unary and binary operators: constant folding, typed instructions,
// element-by-element arithmetic on arrays of numbers, and unions' `is` with the narrowing it allows
// (see docs/spec/expressions.md).
#include "compiler.h"
#ifndef rio_NO_COMPILER

static int rio_isCompare(int op) {
  return op == rio_Tok_eqEq || op == rio_Tok_notEq || op == '<' || op == '>' ||
    op == rio_Tok_lessEq || op == rio_Tok_greaterEq;
}

// l = l op r, both constants (Floats when isFloat), as the vm would compute it.
static void rio_fold(rio_Vm *vm, int op, rio_Expr *l, rio_Expr *r, int isFloat) {
  rio_Val a, b, result;
  int32_t x, y;
  a.i = l->value;
  b.i = r->value;
  x = a.i;
  y = b.i;
  if (isFloat) {
    switch (op) {
    case '+': {
      result.f = a.f + b.f;
      break;
    }
    case '-': {
      result.f = a.f - b.f;
      break;
    }
    case '*': {
      result.f = a.f * b.f;
      break;
    }
    case '/': {
      result.f = a.f / b.f;
      break;
    }
    case rio_Tok_eqEq: {
      result.i = a.f == b.f;
      break;
    }
    case rio_Tok_notEq: {
      result.i = a.f != b.f;
      break;
    }
    case '<': {
      result.i = a.f < b.f;
      break;
    }
    case '>': {
      result.i = a.f > b.f;
      break;
    }
    case rio_Tok_lessEq: {
      result.i = a.f <= b.f;
      break;
    }
    case rio_Tok_greaterEq: {
      result.i = a.f >= b.f;
      break;
    }
    default: rio_FAIL(, "integer operator on floats");
    }
  } else {
    switch (op) {
    case '+': {
      result.u = a.u + b.u;
      break;
    }
    case '-': {
      result.u = a.u - b.u;
      break;
    }
    case '*': {
      result.u = a.u * b.u;
      break;
    }
    case '/':
    case '%': {
      if (!y) rio_FAIL(, "division by zero");
      if (y == -1) {
        result.i = op == '/' ? (int32_t)(0u - a.u) : 0; // INT_MIN / -1 wraps
      } else {
        result.i = op == '/' ? x / y : x % y;
      }
      break;
    }
    case '&': {
      result.u = a.u & b.u;
      break;
    }
    case '|': {
      result.u = a.u | b.u;
      break;
    }
    case '^': {
      result.u = a.u ^ b.u;
      break;
    }
    case rio_Tok_shiftLeft: {
      result.u = a.u << (b.u & 31);
      break;
    }
    case rio_Tok_shiftRight: {
      result.i = x >> (b.u & 31);
      break;
    }
    case rio_Tok_shiftRightU: {
      result.u = a.u >> (b.u & 31);
      break;
    }
    case rio_Tok_eqEq: {
      result.i = x == y;
      break;
    }
    case rio_Tok_notEq: {
      result.i = x != y;
      break;
    }
    case '<': {
      result.i = x < y;
      break;
    }
    case '>': {
      result.i = x > y;
      break;
    }
    case rio_Tok_lessEq: {
      result.i = x <= y;
      break;
    }
    default: {
      result.i = x >= y;
      break;
    }
    }
  }
  l->value = result.i;
}

// ------------------------------------------------------------------ unions and is

// Unions: a tag word (the index of the type held, in the order listed) and room for the biggest
// type. Which of the union's types e is (nil: a constant of the union type), or -1.
int rio_unionMember(rio_Vm *vm, int unionType, const rio_Expr *e) {
  rio_Type *u = rio_type(vm, unionType);
  int i;
  if (e->kind == rio_ExprKind_const && e->type == unionType) return e->value;
  for (i = 0; i < u->fieldCount; i++) {
    int t = rio_field(vm, u->firstField + i)->type;
    if (t != rio_TypeId_void && t == rio_valueType(e->type)) return i;
  }
  // ?Float = 1: as Float = 1.
  if (u->elem == rio_TypeId_float && e->kind == rio_ExprKind_const && e->type == rio_TypeId_int) {
    return 1;
  }
  return -1;
}

// Stores a value of one of dst's types (or nil) into union dst: the value, then the tag. 0 if it
// isn't one (it may be the union itself).
int rio_storeIntoUnion(rio_Vm *vm, rio_Expr *dst, rio_Expr *src) {
  int member = rio_unionMember(vm, dst->type, src);
  rio_Expr tag = *dst, tagValue;
  rio_Field *f;
  if (member < 0 || (src->type == dst->type && src->kind != rio_ExprKind_const)) return 0;
  // Two stores through dst's address: the first mustn't fuse with the instruction that computed it
  // (xs[i]'s idx), or the second finds no address.
  if (dst->kind == rio_ExprKind_indirect) rio_label(vm);
  f = rio_field(vm, rio_type(vm, dst->type)->firstField + member);
  if (f->type != rio_TypeId_void) {
    rio_Expr payload = *dst;
    payload.type = f->type;
    rio_offsetPlace(&payload, 4);
    rio_store(vm, &payload, src);
  }
  tagValue = rio_exprOf(rio_ExprKind_const, rio_TypeId_int, member);
  tag.type = rio_TypeId_int;
  tag.access = 0;
  rio_store(vm, &tag, &tagValue);
  return 1;
}

// Narrowing in an if: an `x is T` holds inside the block if it's one of the and-ed parts of the
// condition, and its opposite (x is the union's other type, for one of two) in the branches after,
// if it's one of the or-ed parts. Each one's result is followed: and carries it on to its own
// result (carry: what's known when it's true), anything else using it drops it (carry -1).
void rio_isTestUsed(rio_Vm *vm, const rio_Expr *e, int carry) {
  rio_isTestCarry(vm, e, carry, rio_Tok_and);
}

// How: and, or (to their result, what's known when it's true, or when it's false) or '!' (both,
// swapped).
void rio_isTestCarry(rio_Vm *vm, const rio_Expr *e, int to, int how) {
  rio_Compiler *c = vm->compiler;
  int i, t;
  if (e->kind != rio_ExprKind_static) return;
  for (i = 0; i < c->isTestCount; i++) {
    if (c->isTests[i].resultAt == e->value) {
      if (how == rio_Tok_and) {
        c->isTests[i].onFalse = -1;
      } else if (how == rio_Tok_or) {
        c->isTests[i].onTrue = -1;
      } else {
        t = c->isTests[i].onTrue;
        c->isTests[i].onTrue = c->isTests[i].onFalse;
        c->isTests[i].onFalse = (int16_t)t;
      }
      c->isTests[i].resultAt = c->isTests[i].onTrue < 0 && c->isTests[i].onFalse < 0 ? -1 : to;
    }
  }
}

// x is T where x is narrowed already (if x is A and x is B): known while compiling, from the union
// it was narrowed from.
static int rio_isNarrowedOp(rio_Vm *vm, rio_Expr *l, const rio_Expr *r) {
  rio_Compiler *c = vm->compiler;
  rio_Symbol *y;
  int k = rio_narrowedSymbol(vm, l), u, member, tempStart = l->tempStart;
  if (k < 0) return 0;
  for (u = k - 1; u >= 0; u--) {
    y = &c->syms[u];
    if (
      y->kind != rio_SymKind_narrowed && y->nameLen == c->syms[k].nameLen &&
      !memcmp(c->names + y->name, c->names + c->syms[k].name, y->nameLen) &&
      rio_type(vm, y->type)->kind == rio_TypeKind_union
    ) {
      break;
    }
  }
  if (u < 0) return 0;
  u = c->syms[u].type;
  if (r->kind == rio_ExprKind_type || (r->kind == rio_ExprKind_const && r->type == u)) {
    member = rio_unionMember(vm, u, r);
  } else {
    rio_FAIL(1, "is needs a type (or nil)");
  }
  if (member < 0) rio_FAIL(1, "not one of this union's types");
  *l = rio_exprOf(
    rio_ExprKind_const, rio_TypeId_bool,
    rio_field(vm, rio_type(vm, u)->firstField + member)->type == l->type
  );
  l->tempStart = (uint16_t)tempStart;
  return 1;
}

// u is T, and u == nil (r nil): compare the tag.
static void rio_isTest(rio_Vm *vm, rio_Expr *l, rio_Expr *r) {
  rio_Compiler *c = vm->compiler;
  int member, two;
  int32_t varAt;
  rio_Expr tag, tagValue;
  rio_needValue(vm, l);
  if (rio_isNarrowedOp(vm, l, r)) return;
  if (rio_type(vm, l->type)->kind != rio_TypeKind_union) {
    rio_FAIL(, "is tests which type a union holds");
  }
  two = rio_type(vm, l->type)->fieldCount == 2; // x isn't one: it's the other
  if (r->kind == rio_ExprKind_type || (r->kind == rio_ExprKind_const && r->type == l->type)) {
    member = rio_unionMember(vm, l->type, r);
  } else {
    rio_FAIL(, "is needs a type (or nil)");
  }
  if (member < 0) rio_FAIL(, "not one of this union's types");
  varAt = rio_narrowableAt(vm, l);
  tag = *l;
  tag.type = rio_TypeId_int;
  tag.access = 0;
  tagValue = rio_exprOf(rio_ExprKind_const, rio_TypeId_int, member);
  tagValue.tempStart = r->tempStart;
  rio_binaryOp(vm, rio_Tok_eqEq, &tag, &tagValue);
  *l = tag;
  // A variable: it can be narrowed.
  if (varAt >= 0 && l->kind == rio_ExprKind_static && c->isTestCount < 8) {
    c->isTests[c->isTestCount].resultAt = l->value;
    c->isTests[c->isTestCount].varAt = varAt;
    c->isTests[c->isTestCount].onTrue = (int16_t)member;
    c->isTests[c->isTestCount].onFalse = (int16_t)(two ? 1 - member : -1);
    c->isTestCount++;
  }
}

// u is T: nil isn't a type, so u == nil tests for it.
static void rio_isOp(rio_Vm *vm, rio_Expr *l, rio_Expr *r) {
  if (
    r->kind == rio_ExprKind_const && r->type == l->type &&
    rio_type(vm, l->type)->kind == rio_TypeKind_union
  ) {
    rio_FAIL(, "nil isn't a type: x == nil, or x != nil");
  }
  rio_isTest(vm, l, r);
}

// ------------------------------------------------------------------ == on whole values

// Can values of type t be compared with == as wholes: every part a number, Bool, enum, String or
// Blob, or an array, struct or union of those (never another view, a builder or a proc: == goes no
// further than a String's bytes). *plain stays 1 if equal bytes are equal values too: no Floats,
// Strings, unions, bitfields or bytes that don't fill a word.
static int rio_comparable(rio_Vm *vm, int t, int *plain) {
  rio_Type *y = rio_type(vm, t);
  uint32_t i;
  switch (y->kind) {
  case rio_TypeKind_int:
  case rio_TypeKind_bool:
  case rio_TypeKind_enum: return 1;
  case rio_TypeKind_byte: {
    *plain = 0;
    return 1;
  }
  case rio_TypeKind_float: {
    *plain = 0;
    return 1;
  }
  case rio_TypeKind_slice: {
    *plain = 0;
    return t == rio_TypeId_string || t == rio_TypeId_blob;
  }
  case rio_TypeKind_array: {
    if (rio_type(vm, y->elem)->size % 4) *plain = 0;
    return rio_comparable(vm, y->elem, plain);
  }
  case rio_TypeKind_struct: {
    for (i = 0; i < y->fieldCount; i++) {
      rio_Field *f = rio_field(vm, y->firstField + i);
      if (f->bits) *plain = 0;
      if (!rio_comparable(vm, f->type, plain)) return 0;
    }
    return 1;
  }
  case rio_TypeKind_union: {
    *plain = 0;
    for (i = 0; i < y->fieldCount; i++) {
      int m = rio_field(vm, y->firstField + i)->type;
      if (m != rio_TypeId_void && !rio_comparable(vm, m, plain)) return 0;
    }
    return 1;
  }
  default: return 0;
  }
}

// e as a place to read parts of: a computed value, kept in temporaries first.
static void rio_eqPlace(rio_Vm *vm, rio_Expr *e) {
  rio_Expr held;
  if (e->kind == rio_ExprKind_static || e->kind == rio_ExprKind_indirect) return;
  held = rio_exprOf(
    rio_ExprKind_static, rio_valueType(e->type), rio_allocSlots(vm, rio_typeWords(vm, e->type)) * 4
  );
  rio_store(vm, &held, e);
  held.tempStart = e->tempStart;
  *e = held;
}

// The slot of a Bool: whether places l and r, of comparable type t, hold equal values. A union's
// value is read only as the type its tag says (any other could read a String's address from an
// Int).
static int rio_eqPlaces(rio_Vm *vm, rio_Expr l, rio_Expr r, int t) {
  rio_Compiler *c = vm->compiler;
  rio_Type *y = rio_type(vm, t);
  int plain = 1, d, s, u, i, n;
  l.type = r.type = (uint16_t)t;
  l.access = r.access = 0;
  if (y->kind == rio_TypeKind_struct || y->kind == rio_TypeKind_array) {
    rio_comparable(vm, t, &plain);
    if (plain && y->size > 4) { // the same bytes: as Strings are compared
      s = rio_allocSlots(vm, 4);
      rio_emit(vm, rio_Op_mov, s, rio_toAddrSlot(vm, &l), 0);
      rio_emit(vm, rio_Op_mov, s + 1, rio_constSlot(vm, y->size), 0);
      rio_emit(vm, rio_Op_mov, s + 2, rio_toAddrSlot(vm, &r), 0);
      rio_emit(vm, rio_Op_mov, s + 3, rio_constSlot(vm, y->size), 0);
      d = rio_allocSlots(vm, 1);
      rio_emit(vm, rio_Op_seq, d, s, s + 2);
      return d;
    }
    d = rio_allocSlots(vm, 1);
    rio_emit(vm, rio_Op_mov, d, rio_constSlot(vm, 1), 0);
    n = y->kind == rio_TypeKind_array ? (int)y->count : (int)y->fieldCount;
    if (n > 64) rio_FAIL(0, "too many parts to compare one by one: compare them in a loop");
    for (i = 0; i < n; i++) { // each part: and its being equal in
      rio_Expr a = l, b = r;
      int pt;
      if (y->kind == rio_TypeKind_array) {
        pt = y->elem;
        rio_offsetPlace(&a, i * (int32_t)rio_type(vm, pt)->size);
        rio_offsetPlace(&b, i * (int32_t)rio_type(vm, pt)->size);
      } else {
        rio_Field *f = rio_field(vm, y->firstField + i);
        pt = f->type;
        rio_offsetPlace(&a, f->offset);
        rio_offsetPlace(&b, f->offset);
        if (f->bits) {
          a.bitAt = b.bitAt = f->bitAt;
          a.bits = b.bits = (uint16_t)(f->bits < 0 ? -f->bits : f->bits);
          a.bitSigned = b.bitSigned = f->bits < 0;
        }
      }
      s = rio_eqPlaces(vm, a, b, pt);
      if (rio_failed(vm)) return 0;
      rio_emit(vm, rio_Op_and, d, d, s);
    }
    return d;
  }
  if (y->kind == rio_TypeKind_union) { // the same tag, then the value, as that type
    rio_Expr lt = l, rt = r;
    int done, skip;
    lt.type = rt.type = rio_TypeId_int;
    d = rio_allocSlots(vm, 1);
    rio_emit(vm, rio_Op_eq, d, rio_toSlot(vm, &lt, 1), rio_toSlot(vm, &rt, 1));
    done = rio_emit(vm, rio_Op_jz, d, 0, rio_NONE);
    for (u = 0; u < (int)y->fieldCount; u++) {
      int m = rio_field(vm, y->firstField + u)->type, tag;
      rio_Expr a = l, b = r;
      if (m == rio_TypeId_void) continue; // nil: the same tag is all
      lt = l;
      lt.type = rio_TypeId_int;
      tag = rio_allocSlots(vm, 1);
      rio_emit(vm, rio_Op_eq, tag, rio_toSlot(vm, &lt, 1), rio_constSlot(vm, (uint32_t)u));
      skip = rio_emit(vm, rio_Op_jz, tag, 0, rio_NONE);
      rio_offsetPlace(&a, 4);
      rio_offsetPlace(&b, 4);
      s = rio_eqPlaces(vm, a, b, m);
      if (rio_failed(vm)) return 0;
      rio_emit(vm, rio_Op_mov, d, s, 0);
      done = rio_emit(vm, rio_Op_jmp, 0, 0, done); // chained: all patched to the end
      rio_patchJumps(vm, skip, rio_label(vm));
    }
    rio_patchJumps(vm, done, rio_label(vm));
    return d;
  }
  { // a number, Bool, enum, String or Blob: as == is for it
    rio_Expr a = l, b = r;
    a.tempStart = b.tempStart = (uint16_t)c->freeSlot; // what's made so far stays
    rio_binaryOp(vm, rio_Tok_eqEq, &a, &b);
    if (rio_failed(vm)) return 0;
    return rio_toSlot(vm, &a, 1);
  }
}

// l == r, l != r for arrays, structs and unions of the same type: whole values (rio_comparable's).
static void rio_wholeCompare(rio_Vm *vm, int op, rio_Expr *l, rio_Expr *r) {
  int t = rio_valueType(l->type), plain = 1, d,
    tempStart = l->tempStart < r->tempStart ? l->tempStart : r->tempStart;
  rio_coerce(vm, r, t);
  if (rio_failed(vm)) return;
  if (rio_valueType(r->type) != t) rio_FAIL(, "type mismatch");
  if (!rio_comparable(vm, t, &plain)) {
    rio_FAIL(
      , "these don't compare with ==: something in them is a view (other than a String or Blob), a "
        "builder or a proc"
    );
  }
  rio_eqPlace(vm, l);
  rio_eqPlace(vm, r);
  d = rio_eqPlaces(vm, *l, *r, t);
  if (rio_failed(vm)) return;
  if (op == rio_Tok_notEq) rio_emit(vm, rio_Op_not, d, d, 0);
  *l = rio_exprOf(rio_ExprKind_static, rio_TypeId_bool, d * 4);
  l->tempStart = (uint16_t)tempStart;
}

// A maybe compared: in slots, so its tag and value are read where they are (a computed one, or one
// through an address: copied to temporaries first).
static void rio_maybeHeld(rio_Vm *vm, rio_Expr *e) {
  rio_Expr held;
  if (e->kind == rio_ExprKind_static && (uint32_t)e->value < vm->top) return;
  held = rio_exprOf(
    rio_ExprKind_static, rio_valueType(e->type), rio_allocSlots(vm, rio_typeWords(vm, e->type)) * 4
  );
  rio_store(vm, &held, e);
  held.tempStart = e->tempStart;
  *e = held;
}

// u == nil, u != nil: its tag, narrowing as is does (x != nil: x is its value after, for a maybe).
// A maybe == a value: it's there, and equal. Two maybes: both nil, or both there and equal.
static void rio_unionCompare(rio_Vm *vm, int op, rio_Expr *l, rio_Expr *r) {
  rio_Compiler *c = vm->compiler;
  int u = rio_valueType(l->type), elem, there, both, d, n,
    tempStart = l->tempStart < r->tempStart ? l->tempStart : r->tempStart;
  rio_Expr lv, rv, typeOf;
  if (r->kind == rio_ExprKind_const && r->type == l->type) { // nil: the union's, as a constant
    int before = c->isTestCount;
    rio_isTest(vm, l, r);
    if (rio_failed(vm) || op == rio_Tok_eqEq) return;
    if (l->kind == rio_ExprKind_const) {
      l->value = !l->value;
    } else {
      rio_emit(vm, rio_Op_not, l->value / 4, l->value / 4, 0);
      if (c->isTestCount > before) { // what it says when true and when false: swapped
        int16_t on = c->isTests[before].onTrue;
        c->isTests[before].onTrue = c->isTests[before].onFalse;
        c->isTests[before].onFalse = on;
      }
    }
    return;
  }
  // Two of a union: the same type held, and equal (a maybe's nil value is zeros: read as below).
  if (!rio_isMaybe(vm, u)) {
    rio_wholeCompare(vm, op, l, r);
    return;
  }
  elem = rio_type(vm, u)->elem;
  typeOf = rio_exprOf(rio_ExprKind_type, elem, 0);
  there = rio_unionMember(vm, u, &typeOf);
  both = rio_valueType(r->type) == u;
  rio_maybeHeld(vm, l);
  if (both) rio_maybeHeld(vm, r);
  lv = *l; // its value: after its tag
  lv.type = (uint16_t)elem;
  lv.access = 0;
  rio_offsetPlace(&lv, 4);
  lv.tempStart = (uint16_t)c->freeSlot; // its tag stays where it is
  if (both) {
    rv = *r;
    rv.type = (uint16_t)elem;
    rv.access = 0;
    rio_offsetPlace(&rv, 4);
    rv.tempStart = (uint16_t)c->freeSlot;
  } else {
    rv = *r;
    // An enum's an Int where one goes, but not compared with one.
    if (
      rio_type(vm, rio_valueType(rv.type))->kind == rio_TypeKind_enum &&
      rio_valueType(rv.type) != elem
    ) {
      rio_FAIL(, "type mismatch");
    }
    rio_coerce(vm, &rv, elem);
    if (rio_failed(vm)) return;
    if (rio_valueType(rv.type) != elem) rio_FAIL(, "type mismatch");
  }
  rio_binaryOp(vm, rio_Tok_eqEq, &lv, &rv); // the values, there or not: a nil's are zeros
  if (rio_failed(vm)) return;
  d = rio_allocSlots(vm, 1);
  if (both) { // the same tag, and nil or equal
    rio_emit(vm, rio_Op_eq, d, l->value / 4, r->value / 4);
    n = rio_allocSlots(vm, 1);
    rio_emit(vm, rio_Op_eq, n, l->value / 4, rio_constSlot(vm, (uint32_t)(1 - there)));
    rio_emit(vm, rio_Op_or, lv.value / 4, lv.value / 4, n);
  } else {
    rio_emit(vm, rio_Op_eq, d, l->value / 4, rio_constSlot(vm, (uint32_t)there));
  }
  rio_emit(vm, rio_Op_and, d, d, lv.value / 4);
  if (op == rio_Tok_notEq) rio_emit(vm, rio_Op_not, d, d, 0);
  *l = rio_exprOf(rio_ExprKind_static, rio_TypeId_bool, d * 4);
  l->tempStart = (uint16_t)tempStart;
}

// ------------------------------------------------------------------ maybes as conditions

// Is type a maybe (?T: a union of nil and T)?
int rio_isMaybe(rio_Vm *vm, int type) {
  rio_Type *ty = rio_type(vm, type);
  return ty->kind == rio_TypeKind_union && ty->elem != 0;
}

// A maybe used as a condition (if x, not x, x and ...): true when it holds a value. narrow: as x is
// T, so an if's body or an and's right side sees x's value, if x is a variable; else just its tag.
void rio_maybeTest(rio_Vm *vm, rio_Expr *e, int narrow) {
  rio_Expr t;
  int ref;
  rio_needValue(vm, e);
  // A ?&T field: whether it views one (if name := x.field names it: see rio_condition).
  ref = rio_type(vm, e->type)->kind == rio_TypeKind_ref;
  if (!ref && !rio_isMaybe(vm, e->type)) return;
  // Whether it's there, or whether it's true? neither, unsaid.
  if (!ref && rio_type(vm, e->type)->elem == rio_TypeId_bool) {
    rio_FAIL(
      , "a ?Bool isn't a condition: x or false is whether it's true, x is Bool whether it's there"
    );
  }
  if (narrow && !ref) {
    t = rio_exprOf(rio_ExprKind_type, rio_type(vm, e->type)->elem, 0);
    t.tempStart = e->tempStart;
    rio_isOp(vm, e, &t);
    return;
  }
  rio_isTestUsed(vm, e, -1);
  t = rio_exprOf(rio_ExprKind_const, rio_TypeId_int, 0);
  t.tempStart = e->tempStart;
  e->type = rio_TypeId_int;
  e->access = 0;
  rio_binaryOp(vm, rio_Tok_notEq, e, &t);
}

// After the condition of an if: narrows each x is T its result still carries, and keeps in b what
// its being false says (for the branches after).
void rio_narrowIsTests(rio_Vm *vm, const rio_Expr *cond, rio_Block *b) {
  rio_Compiler *c = vm->compiler;
  int i;
  for (i = 0; i < c->isTestCount; i++) {
    if (cond->kind == rio_ExprKind_static && c->isTests[i].resultAt == cond->value) {
      if (c->isTests[i].onTrue >= 0) rio_narrow(vm, c->isTests[i].varAt, c->isTests[i].onTrue, 0);
      if (c->isTests[i].onFalse >= 0 && b->knownCount < 3) {
        b->knownAt[b->knownCount] = c->isTests[i].varAt;
        b->knownMember[b->knownCount++] = (uint8_t)c->isTests[i].onFalse;
      }
    }
  }
  c->isTestCount = 0;
}

// The right side of an and (or an or), which runs only when the left side (its result at resultAt)
// is true (false, whenFalse): each x is T the left side carries narrows x there, from a temporary
// copy (the and's end drops the names).
void rio_narrowRight(rio_Vm *vm, int resultAt, int whenFalse) {
  rio_Compiler *c = vm->compiler;
  int i, m;
  for (i = 0; i < c->isTestCount; i++) {
    m = whenFalse ? c->isTests[i].onFalse : c->isTests[i].onTrue;
    if (c->isTests[i].resultAt == resultAt && m >= 0) rio_narrow(vm, c->isTests[i].varAt, m, 1);
  }
}

// A union e that `is` or a switch can narrow, as rio_narrow knows it: a variable's address, or a
// reference's slot (a loop's element, a & parameter) with rio_REF_AT; or -1.
int32_t rio_narrowableAt(rio_Vm *vm, const rio_Expr *e) {
  rio_Compiler *c = vm->compiler;
  int k;
  if (rio_type(vm, e->type)->kind != rio_TypeKind_union) return -1;
  if (e->kind == rio_ExprKind_static && !e->access && e->value < rio_SLOTS_END) return e->value;
  if (e->kind == rio_ExprKind_indirect && !e->offset && !(e->access & ~rio_Access_readOnly)) {
    for (k = c->symCount - 1; k >= 0; k--) {
      if (
        (c->syms[k].kind == rio_SymKind_ref || c->syms[k].kind == rio_SymKind_readOnlyRef) &&
        c->syms[k].value == e->value && c->syms[k].type == e->type
      ) {
        return rio_REF_AT | e->value;
      }
    }
  }
  return -1;
}

// Inside a block that knows the union variable at varAt (or through the reference, with rio_REF_AT)
// holds its type `member`: the name now reads as that type, from a copy taken here (so it stays the
// right type whatever happens to the union). temp: in an expression, the copy in a temporary slot.
void rio_narrow(rio_Vm *vm, int32_t varAt, int member, int temp) {
  rio_Compiler *c = vm->compiler;
  rio_Symbol *y = 0;
  rio_Field *f;
  rio_Expr src, dst;
  uint32_t at;
  int k, ref = (varAt & rio_REF_AT) != 0;
  for (k = c->symCount - 1; k >= 0; k--) {
    y = &c->syms[k];
    if (
      ref ? (y->kind == rio_SymKind_ref || y->kind == rio_SymKind_readOnlyRef) &&
      y->value == (varAt & ~rio_REF_AT) : y->kind == rio_SymKind_var && y->value == varAt
    ) {
      if (rio_type(vm, y->type)->kind == rio_TypeKind_union) break;
    }
  }
  if (k < 0) return;
  f = rio_field(vm, rio_type(vm, y->type)->firstField + member);
  if (f->type == rio_TypeId_void) return;
  if (rio_isBig(rio_type(vm, f->type))) {
    at = rio_allocHigh(vm, rio_type(vm, f->type)->size);
  } else if (temp) {
    at = (uint32_t)rio_allocSlots(vm, rio_typeWords(vm, f->type)) * 4;
  } else {
    c->freeSlot = c->liveSlots;
    at = (uint32_t)rio_allocSlots(vm, rio_typeWords(vm, f->type)) * 4;
    c->liveSlots = c->freeSlot;
  }
  if (ref) { // with the union's marks: what it holds
    src = rio_symbolExpr(vm, k);
    src.type = (uint16_t)f->type;
    rio_offsetPlace(&src, 4);
  } else {
    src = rio_exprOf(rio_ExprKind_static, y->type, varAt);
    rio_slotMarks(vm, &src);
    src.type = (uint16_t)f->type;
    src.value += 4;
  }
  dst = rio_exprOf(rio_ExprKind_static, f->type, (int32_t)at);
  rio_store(vm, &dst, &src);
  rio_addSymbol(
    vm, c->names + c->syms[k].name, c->syms[k].nameLen, rio_SymKind_narrowed, f->type, (int32_t)at
  );
}

// The narrowed symbol e was read from, if e is exactly the narrowed name (not a field of it); or -1
int rio_narrowedSymbol(rio_Vm *vm, const rio_Expr *e) {
  rio_Compiler *c = vm->compiler;
  int k;
  for (k = c->symCount - 1; k >= 0; k--) {
    rio_Symbol *y = &c->syms[k];
    if (
      y->kind == rio_SymKind_narrowed && y->nameLen && y->value == e->value && y->type == e->type
    ) {
      return k;
    }
  }
  return -1;
}

// ------------------------------------------------------------------ binary and unary

// The instruction for binary op on Ints or Floats; *swap: the operands go the other way round (a >
// b is b < a). -1: not an operator for these.
static int rio_binaryInstr(rio_Vm *vm, int op, int isFloat, int *swap) {
  *swap = 0;
  switch (op) {
  case '+': return isFloat ? rio_Op_fadd : rio_Op_add;
  case '-': return isFloat ? rio_Op_fsub : rio_Op_sub;
  case '*': return isFloat ? rio_Op_fmul : rio_Op_mul;
  case '/': return isFloat ? rio_Op_fdiv : rio_Op_div;
  case rio_Tok_eqEq: return isFloat ? rio_Op_feq : rio_Op_eq;
  case rio_Tok_notEq: return isFloat ? rio_Op_fne : rio_Op_ne;
  case '>': *swap = 1; // fall through
  case '<': return isFloat ? rio_Op_flt : rio_Op_lt;
  case rio_Tok_greaterEq: *swap = 1; // fall through
  case rio_Tok_lessEq: return isFloat ? rio_Op_fle : rio_Op_le;
  case '%': {
    if (!isFloat) return rio_Op_mod;
    break;
  }
  case '&': {
    if (!isFloat) return rio_Op_and;
    break;
  }
  case '|': {
    if (!isFloat) return rio_Op_or;
    break;
  }
  case '^': {
    if (!isFloat) return rio_Op_xor;
    break;
  }
  case rio_Tok_shiftLeft: {
    if (!isFloat) return rio_Op_shl;
    break;
  }
  case rio_Tok_shiftRightU: {
    if (!isFloat) return rio_Op_ushr;
    break;
  }
  default: {
    if (!isFloat) return rio_Op_shr;
    break;
  }
  }
  rio_FAIL(-1, "integer operator on floats");
}

// l = l op r
// l..<r, l..=r: a Range, its first and last (inclusive: l..<r ends at r - 1), in new slots (either
// side's value may be in the first of them).
static void rio_rangeOp(rio_Vm *vm, int op, rio_Expr *l, rio_Expr *r) {
  int ls, rs, d, tempStart = l->tempStart < r->tempStart ? l->tempStart : r->tempStart;
  if (rio_valueType(l->type) != rio_TypeId_int || rio_valueType(r->type) != rio_TypeId_int) {
    rio_FAIL(, "a range is of Ints: a..<b, a..=b");
  }
  ls = rio_toSlot(vm, l, 1);
  rs = rio_toSlot(vm, r, 1);
  d = rio_allocSlots(vm, 2);
  rio_emit(vm, rio_Op_mov, d, ls, 0);
  if (op == rio_Tok_rangeExcl) {
    rio_emit(vm, rio_Op_sub, d + 1, rs, rio_constSlot(vm, 1));
  } else {
    rio_emit(vm, rio_Op_mov, d + 1, rs, 0);
  }
  *l = rio_exprOf(rio_ExprKind_static, rio_TypeId_range, d * 4);
  l->tempStart = (uint16_t)tempStart;
}

void rio_binaryOp(rio_Vm *vm, int op, rio_Expr *l, rio_Expr *r) {
  rio_Compiler *c = vm->compiler;
  int lt, rt, isCompare, instr, ls, rs, d;
  if (op == rio_Tok_is) {
    rio_isOp(vm, l, r);
    return;
  }
  rio_isTestUsed(vm, l, -1);
  rio_isTestUsed(vm, r, -1);
  rio_needValue(vm, l);
  rio_needValue(vm, r);
  if (op == rio_Tok_rangeExcl || op == rio_Tok_rangeIncl) {
    rio_rangeOp(vm, op, l, r);
    return;
  }
  {
    int lk = rio_type(vm, l->type)->kind, rk = rio_type(vm, r->type)->kind;
    if (
      (op == rio_Tok_eqEq || op == rio_Tok_notEq) &&
      (lk == rio_TypeKind_array || lk == rio_TypeKind_struct)
    ) {
      rio_wholeCompare(vm, op, l, r); // whole values: not element by element
      return;
    }
    if (
      lk == rio_TypeKind_array || lk == rio_TypeKind_struct || rk == rio_TypeKind_array ||
      rk == rio_TypeKind_struct
    ) {
      rio_elementwiseOp(vm, op, l, r, 0);
      return;
    }
    if (lk == rio_TypeKind_union && (op == rio_Tok_eqEq || op == rio_Tok_notEq)) {
      // m == Dir.east, m a ?Int: the enum's Int, as with an Int.
      if (rk == rio_TypeKind_enum && rio_unionMember(vm, rio_valueType(l->type), r) < 0) {
        r->type = rio_TypeId_int;
      }
      rio_unionCompare(vm, op, l, r);
      return;
    }
  }
  lt = rio_valueType(l->type);
  rt = rio_valueType(r->type);
  // An enum is its Int wherever a number's wanted: with an Int, or in arithmetic and order with the
  // same enum (not the other way: an Int is never an enum); two different enums never mix.
  {
    int le = rio_type(vm, lt)->kind == rio_TypeKind_enum,
      re = rio_type(vm, rt)->kind == rio_TypeKind_enum;
    if (le && re && lt != rt) rio_FAIL(, "type mismatch");
    if ((le || re) && !(le && re && (op == rio_Tok_eqEq || op == rio_Tok_notEq))) {
      if (le) l->type = (uint16_t)(lt = rio_TypeId_int);
      if (re) r->type = (uint16_t)(rt = rio_TypeId_int);
    }
  }
  // 1 + x: 1.0 + x.
  if (l->kind == rio_ExprKind_const && lt == rio_TypeId_int && rt == rio_TypeId_float) {
    rio_coerce(vm, l, rio_TypeId_float);
    lt = rio_TypeId_float;
  }
  if (r->kind == rio_ExprKind_const && rt == rio_TypeId_int && lt == rio_TypeId_float) {
    rio_coerce(vm, r, rio_TypeId_float);
    rt = rio_TypeId_float;
  }
  if (
    lt != rt && (rio_type(vm, lt)->elem == rt || rio_type(vm, rt)->elem == lt) &&
    (rio_type(vm, lt)->kind == rio_TypeKind_union || rio_type(vm, rt)->kind == rio_TypeKind_union)
  ) {
    rio_FAIL(, "this may be nil: check first (if x != nil, then x is its value there)");
  }
  if (lt != rt) rio_FAIL(, "type mismatch");
  isCompare = rio_isCompare(op);
  if (rio_type(vm, lt)->kind == rio_TypeKind_param) {
    rio_FAIL(
      , rio_isCompare(op) ?
        "a T can't be compared: pass in a proc that compares, eq: proc(a, b: &T) -> Bool" :
        rio_msgOpaque
    );
  }
  if (
    (lt == rio_TypeId_string || lt == rio_TypeId_blob) && op != rio_Tok_eqEq &&
    op != rio_Tok_notEq && isCompare
  ) {
    // Ordered by bytes, then length: UTF-8's is code point order.
    int swap, zero = rio_constSlot(vm, 0),
      tempStart = l->tempStart < r->tempStart ? l->tempStart : r->tempStart;
    ls = rio_toSlot2(vm, l);
    rs = rio_toSlot2(vm, r);
    d = rio_allocSlots(vm, 1);
    rio_emit(vm, rio_Op_scmp, d, ls, rs);
    instr = rio_binaryInstr(vm, op, 0, &swap);
    rio_emit(vm, instr, d, swap ? zero : d, swap ? d : zero);
    *l = rio_exprOf(rio_ExprKind_static, rio_TypeId_bool, d * 4);
    l->tempStart = (uint16_t)tempStart;
    return;
  }
  if (
    (lt == rio_TypeId_string || lt == rio_TypeId_blob) &&
    (op == rio_Tok_eqEq || op == rio_Tok_notEq)
  ) {
    ls = rio_toSlot2(vm, l);
    rs = rio_toSlot2(vm, r);
    instr = op == rio_Tok_eqEq ? rio_Op_seq : rio_Op_sne;
  } else {
    int isFloat = lt == rio_TypeId_float, isEnum = rio_type(vm, lt)->kind == rio_TypeKind_enum,
      swap, isRef = rio_type(vm, lt)->kind == rio_TypeKind_ref;
    int equality = op == rio_Tok_eqEq || op == rio_Tok_notEq;
    // A ?&T is compared only with nil, as a slice with no == tests only its length.
    if (isRef && l->kind != rio_ExprKind_const && r->kind != rio_ExprKind_const) {
      rio_FAIL(, "a ?&T compares only with nil (x == nil), as a []T has no ==");
    }
    if (
      !isFloat && lt != rio_TypeId_int && !((lt == rio_TypeId_bool || isEnum || isRef) && equality)
    ) {
      rio_FAIL(, "bad operand types");
    }
    if (l->kind == rio_ExprKind_const && r->kind == rio_ExprKind_const) {
      rio_fold(vm, op, l, r, isFloat);
      l->type = (uint16_t)(isCompare ? rio_TypeId_bool : lt);
      l->access = 0;
      return;
    }
    instr = rio_binaryInstr(vm, op, isFloat, &swap);
    if (instr < 0) return;
    ls = rio_toSlot(vm, l, 1);
    rs = rio_toSlot(vm, r, 1);
    if (swap) {
      d = ls;
      ls = rs;
      rs = d;
    }
  }
  // The result goes in the first temporary of either side: both are done with.
  c->freeSlot = l->tempStart < r->tempStart ? l->tempStart : r->tempStart;
  d = rio_allocSlots(vm, 1);
  rio_emit(vm, instr, d, ls, rs);
  l->kind = rio_ExprKind_static;
  l->value = d * 4;
  l->type = (uint16_t)(isCompare ? rio_TypeId_bool : lt);
  l->access = 0;
  l->tempStart = (uint16_t)d;
}

// An array of one number type (Int or Float, any array nesting): that type, and how many numbers in
// *count; 0 if type is anything else.
int rio_numberArrayInfo(rio_Vm *vm, int type, int *count) {
  rio_Type *ty = rio_type(vm, type);
  uint32_t n = 1;
  int k;
  if (ty->kind != rio_TypeKind_array) return 0;
  while (ty->kind == rio_TypeKind_array) {
    n *= ty->count;
    ty = rio_type(vm, ty->elem);
  }
  k = ty->kind;
  if (k != rio_TypeKind_int && k != rio_TypeKind_float) return 0;
  *count = (int)n;
  return k == rio_TypeKind_float ? rio_TypeId_float : rio_TypeId_int;
}

// l op r element by element; either side may be a scalar (used for every element). The result goes
// into `into` (a op= b: then into is l), else into a temporary that replaces l.
void rio_elementwiseOp(rio_Vm *vm, int op, rio_Expr *l, rio_Expr *r, rio_Expr *into) {
  rio_Compiler *c = vm->compiler;
  int lCount = 0, rCount = 0, lElem, rElem, elem, n, which, instr, ls, rs, dstAddr, d = 0, type,
    scalars;
  rio_needValue(vm, l);
  rio_needValue(vm, r);
  lElem = rio_numberArrayInfo(vm, l->type, &lCount);
  rElem = rio_numberArrayInfo(vm, r->type, &rCount);
  if (!lElem && !rElem) {
    int arithmetic = op == '+' || op == '-' || op == '*' || op == '/' || op == '%';
    if (
      rio_type(vm, l->type)->kind == rio_TypeKind_struct ||
      rio_type(vm, r->type)->kind == rio_TypeKind_struct
    ) {
      rio_FAIL(
        ,
        arithmetic ?
          "structs don't do arithmetic: use an array of numbers, such as [2]Float "
          "(its .x and .y are its elements)" :
          "structs don't order: == and != compare them as wholes; order them by a field"
      );
    }
    rio_FAIL(, "arithmetic needs numbers, or arrays of them");
  }
  type = lElem ? l->type : r->type;
  elem = lElem ? lElem : rElem;
  n = lElem ? lCount : rCount;
  if (lElem && rElem) {
    if (l->type != r->type) rio_FAIL(, "type mismatch");
  } else {
    rio_Expr *scalar = lElem ? r : l;
    if (
      scalar->kind == rio_ExprKind_const && rio_valueType(scalar->type) == rio_TypeId_int &&
      elem == rio_TypeId_float
    ) {
      rio_coerce(vm, scalar, rio_TypeId_float);
    }
    if (rio_valueType(scalar->type) != elem) rio_FAIL(, "type mismatch");
  }
  which = op == '+' ? 0 : op == '-' ? 1 : op == '*' ? 2 : op == '/' ? 3 : op == '%' ? 4 : -1;
  if (which < 0) rio_FAIL(, "arrays only do + - * / %");
  if (which == 4 && elem == rio_TypeId_float) rio_FAIL(, "integer operator on floats");
  // A point, a color: an instruction an element, as for numbers (so native loops have them too).
  if (n <= 4) {
    rio_Expr lone = *l, rone = *r, dst;
    int i, base = (int)c->freeSlot, scratch;
    uint32_t live = c->liveSlots, above = c->liveSlots;
    // A number: read once.
    if (!lElem) lone = rio_exprOf(rio_ExprKind_static, elem, rio_toSlot(vm, l, 1) * 4);
    if (!rElem) rone = rio_exprOf(rio_ExprKind_static, elem, rio_toSlot(vm, r, 1) * 4);
    // An operand at an address in a temporary (a[i]): every element reads from it, so nothing
    // before the last may write that temporary: not the result, and no element's load (rio_toSlot
    // reuses it, or fuses its idx). Above is what's kept live till then.
    if (lElem && lone.kind == rio_ExprKind_indirect && lone.value + 1 > (int)above) {
      above = (uint32_t)lone.value + 1;
    }
    if (rElem && rone.kind == rio_ExprKind_indirect && rone.value + 1 > (int)above) {
      above = (uint32_t)rone.value + 1;
    }
    // At or below every operand's temporaries (but an address's): safe, since elements are done in
    // order.
    if (!into) {
      c->freeSlot = l->tempStart < r->tempStart ? l->tempStart : r->tempStart;
      if (c->freeSlot < above) c->freeSlot = above;
      d = rio_allocSlots(vm, n);
    }
    scratch = (int)c->freeSlot > base ? (int)c->freeSlot : base;
    c->liveSlots = above;
    // A number in the result's slots: moved above them first (each element reads it).
    for (i = 0; i < 2; i++) {
      rio_Expr *one = i ? &rone : &lone;
      if (
        (i ? rElem : lElem) || into || one->kind != rio_ExprKind_static || one->value / 4 < d ||
        one->value / 4 >= d + n
      ) {
        continue;
      }
      rio_emit(vm, rio_Op_mov, scratch, one->value / 4, 0);
      one->value = scratch++ * 4;
    }
    for (i = 0; i < n; i++) {
      rio_Expr le = lone, re = rone;
      c->freeSlot = (uint32_t)scratch;
      if (lElem) {
        rio_offsetPlace(&le, 4 * i);
        le.type = (uint16_t)elem;
        le.access = 0;
      }
      if (rElem) {
        rio_offsetPlace(&re, 4 * i);
        re.type = (uint16_t)elem;
        re.access = 0;
      }
      le.tempStart = re.tempStart = (uint16_t)scratch;
      rio_binaryOp(vm, op, &le, &re);
      if (into) {
        dst = *into;
        rio_offsetPlace(&dst, 4 * i);
        dst.type = (uint16_t)elem;
      } else {
        dst = rio_exprOf(rio_ExprKind_static, elem, (d + i) * 4);
      }
      rio_store(vm, &dst, &le);
    }
    c->liveSlots = live;
    c->freeSlot = (uint32_t)scratch;
    if (!into) {
      c->freeSlot = (uint32_t)(d + n);
      l->kind = rio_ExprKind_static;
      l->value = d * 4;
      l->offset = 0;
      l->type = (uint16_t)type;
      l->access = 0;
      l->tempStart = (uint16_t)d;
    }
    return;
  }
  instr = (elem == rio_TypeId_float ? rio_Op_fvadd : rio_Op_vadd) + which;
  scalars = (lElem ? 0 : 16) | (rElem ? 0 : 32);
  ls = lElem ? rio_toAddrSlot(vm, l) : rio_toSlot(vm, l, 1);
  rs = rElem ? rio_toAddrSlot(vm, r) : rio_toSlot(vm, r, 1);
  if (into) {
    dstAddr = into == l ? ls : rio_toAddrSlot(vm, into); // a op= b: l is the target
  } else { // at or below every operand's temporaries: safe, since elements are done in order
    if (n > rio_SMALL_WORDS) {
      rio_FAIL(, "too big for a temporary (over 16 words): change it in place with += -= *= /=");
    }
    c->freeSlot = l->tempStart < r->tempStart ? l->tempStart : r->tempStart;
    d = rio_allocSlots(vm, n);
    dstAddr = rio_addrConst(vm, (uint32_t)d * 4, (uint32_t)n * 4);
  }
  rio_emit(vm, instr, dstAddr, ls, rs);
  vm->code[vm->codeLen - 1].x = (uint8_t)scalars;
  rio_emitData(vm, 0, (uint32_t)n);
  if (!into) {
    l->kind = rio_ExprKind_static;
    l->value = d * 4;
    l->offset = 0;
    l->type = (uint16_t)type;
    l->access = 0;
    l->tempStart = (uint16_t)d;
  }
}

// e = op e (op: - ~ & or '!' for not).
void rio_unaryOp(rio_Vm *vm, int op, rio_Expr *e) {
  rio_Compiler *c = vm->compiler;
  int t, s, d;
  rio_Expr was;
  if (op != '!') rio_isTestUsed(vm, e, -1);
  rio_needValue(vm, e);
  if (op == '&') { // a reference to a place, for a & parameter or name := &place
    if (e->bits) rio_FAIL(, "a bitfield has no address of its own: & can't take it");
    if (
      e->kind == rio_ExprKind_const || e->access || (e->kind == rio_ExprKind_static &&
        (e->value < (int32_t)vm->constCap * 4 || rio_isTemp(vm, e)))
    ) {
      rio_FAIL(, "& needs a variable, field or element that can be changed");
    }
    rio_noteChange(vm, e);
    e->access = rio_Access_ref;
    return;
  }
  if (op == '-' && (t = rio_numberArrayInfo(vm, e->type, &s)) != 0) { // -v is 0 - v
    rio_Expr zero = rio_exprOf(rio_ExprKind_const, t, 0);
    zero.tempStart = e->tempStart;
    rio_elementwiseOp(vm, '-', &zero, e, 0);
    *e = zero;
    return;
  }
  // Not x: true when x is nil (as not (x is T)).
  if (op == '!' && (rio_isMaybe(vm, e->type) || rio_type(vm, e->type)->kind == rio_TypeKind_ref)) {
    rio_maybeTest(vm, e, 1);
  }
  was = *e;
  t = rio_valueType(e->type);
  // -e, ~e: its Int's.
  if (op != '!' && rio_type(vm, t)->kind == rio_TypeKind_enum) {
    e->type = (uint16_t)(t = rio_TypeId_int);
  }
  if (
    op == '!' ? t != rio_TypeId_bool : t != rio_TypeId_int && !(t == rio_TypeId_float && op == '-')
  ) {
    rio_FAIL(, "bad operand for unary operator");
  }
  if (e->kind == rio_ExprKind_const) {
    rio_Val v;
    v.i = e->value;
    if (t == rio_TypeId_float) {
      v.f = -v.f;
    } else {
      v.i = op == '-' ? (int32_t)(0u - v.u) : op == '!' ? !v.i : ~v.i;
    }
    e->value = v.i;
    e->access = 0;
    return;
  }
  s = rio_toSlot(vm, e, 1);
  c->freeSlot = e->tempStart;
  d = rio_allocSlots(vm, 1);
  rio_emit(
    vm, op == '-' ? (t == rio_TypeId_float ? rio_Op_fneg : rio_Op_neg) : op == '!' ? rio_Op_not :
      rio_Op_bnot, d, s, 0
  );
  if (op == '!') rio_isTestCarry(vm, &was, d * 4, '!'); // not (x is T): what's known, swapped
  e->kind = rio_ExprKind_static;
  e->value = d * 4;
  e->type = (uint16_t)t;
  e->access = 0;
}

#endif
