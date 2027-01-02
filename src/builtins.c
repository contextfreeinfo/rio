// builtins.c - calls to the builtins: log, math, assert, and the methods every sequence, builder,
// enum and number has. Each takes the call's arguments from the value stack (from call->valueBase)
// and pushes its result. What they do: docs/spec/builtins.md.
#include "compiler.h"
#ifndef rio_NO_COMPILER

const char *const rio_builtinNames[rio_Builtin_count] = {
  "log", "len", "min", "max", "clamp", "abs", "sqrt", "sin", "cos", "tan", "asin", "acos", "atan",
  "exp", "ln", "floor", "ceil", "round", "atan2", "pow", "fmod", "assert", "dbg", "push", "pop",
  "clear", "cap", "remove", "swapRemove", "pushAll", "swap", "format", "print", "pack", "unpack",
  "getInt", "setInt", "toInt", "toFloat", "toBool", "asString", "fromInt", "has", "hexBlob",
  "sizeOf", "offsetOf", "bitOffsetOf", "len", "has", "next", "within", "float", "chance", "normal",
  "weighted", "shuffle", "mix", "seeded", "sort", "argSort",
};

// The builtin in [first, last] with this name, or -1.
int rio_builtinNamed(const char *s, int n, int first, int last) {
  int k;
  for (k = first; k <= last; k++) {
    if ((int)strlen(rio_builtinNames[k]) == n && !memcmp(rio_builtinNames[k], s, (size_t)n)) {
      return k;
    }
  }
  return -1;
}

// The call's result replaces its arguments.
static void rio_callResult(rio_Vm *vm, const rio_PendingOp *call, rio_Expr result) {
  vm->compiler->valueCount = call->valueBase;
  rio_pushResult(vm, result, call->freeAtStart);
}

// A new temporary for the call's result, in its first free slot.
static int rio_resultSlot(rio_Vm *vm, const rio_PendingOp *call) {
  vm->compiler->valueCount = call->valueBase;
  vm->compiler->freeSlot = call->freeAtStart;
  return rio_allocSlots(vm, 1);
}

static int rio_argCount(rio_Vm *vm, const rio_PendingOp *call) {
  return vm->compiler->valueCount - call->valueBase;
}

// ------------------------------------------------------------------ log and format

// Printing by descriptor (print.h): structs, arrays, slices, builders, builder views and unions.

// A word at the constants' end, for a descriptor.
static void rio_descPush(rio_Vm *vm, uint32_t v) {
  int k = rio_newConsts(vm, 1);
  if (k) ((rio_Val *)vm->mem)[k].u = v, rio_surveyLayoutWords(vm, (uint32_t)k, 1);
}

// A struct's name, from its symbol, as a string constant: its slot.
static int rio_typeNameConst(rio_Vm *vm, int type) {
  rio_Compiler *c = vm->compiler;
  int i;
  for (i = c->symCount - 1; i >= 0; i--) {
    if (c->syms[i].kind == rio_SymKind_type && c->syms[i].type == type) {
      return rio_stringConst(vm, c->names + c->syms[i].name, c->syms[i].nameLen).value / 4;
    }
  }
  return rio_stringConst(vm, "", 0).value / 4;
}

// The descriptor of a view that may be of a struct holding it (a ?&Node, a []Node): v's n words,
// its element's descriptor last. Kept before its element's is made, so the struct's finds it again;
// with no room to keep it, its element's isn't made, and it prints as ....
static int rio_keptDescriptor(rio_Vm *vm, int type, uint32_t *v, int n) {
  rio_Compiler *c = vm->compiler;
  int slot = (int)vm->constCount, i;
  if (c->descCount >= 32) return rio_findConsts(vm, v, n, 0);
  for (i = 0; i < n; i++) rio_descPush(vm, v[i]);
  if (rio_failed(vm)) return 0;
  c->descType[c->descCount] = (uint16_t)type;
  c->descSlot[c->descCount++] = (uint16_t)slot;
  i = rio_descriptor(vm, rio_type(vm, type)->elem);
  if (!rio_failed(vm)) ((rio_Val *)vm->mem)[slot + n - 1].u = (uint32_t)i;
  return slot;
}

// The descriptor of a type, for printing: its first constant (print.h says what's in one). Made the
// first time a type is printed, and kept: what a struct's or union's holds comes first, then, for a
// struct, its name's and its fields' names' strings, one after another, then its own words.
int rio_descriptor(rio_Vm *vm, int type) {
  rio_Compiler *c = vm->compiler;
  rio_Type *ty = rio_type(vm, type);
  int k = ty->kind, i, slot, names = 0, n = ty->fieldCount;
  uint32_t v[4], text;
  if (rio_mentions(vm, type, -1)) rio_FAIL(0, "a T can't be printed yet");
  for (i = 0; i < c->descCount; i++) {
    if (c->descType[i] == type) return c->descSlot[i];
  }
  if (type == rio_TypeId_range) { // first..=last
    v[0] = rio_Print_range;
    return rio_findConsts(vm, v, 1, 0);
  }
  switch (k) {
  case rio_TypeKind_int:
  case rio_TypeKind_byte:
  case rio_TypeKind_float:
  case rio_TypeKind_bool:
  case rio_TypeKind_proc: {
    v[0] = k == rio_TypeKind_int ? rio_Print_int :
      k == rio_TypeKind_byte ? rio_Print_byte :
      k == rio_TypeKind_float ? rio_Print_float :
      k == rio_TypeKind_bool ? rio_Print_bool :
      rio_Print_proc;
    return rio_findConsts(vm, v, 1, 0);
  }
  case rio_TypeKind_enum: {
    v[0] = rio_Print_enum;
    v[1] = ty->elem;
    v[2] = ty->fieldCount;
    return rio_findConsts(vm, v, 3, 0);
  }
  case rio_TypeKind_array:
  case rio_TypeKind_slice:
  case rio_TypeKind_builder:
  case rio_TypeKind_builderView: {
    int e, w = 0;
    if (rio_ownSlice(vm, type)) {
      v[0] = rio_Print_slice;
      v[1] = rio_type(vm, ty->elem)->size;
      v[2] = 0;
      return rio_keptDescriptor(vm, type, v, 3);
    }
    e = rio_descriptor(vm, ty->elem);
    text = ty->elem == rio_TypeId_byte ? rio_Print_text : 0;
    if (k == rio_TypeKind_array) {
      v[w++] = rio_Print_array | text;
      v[w++] = ty->count;
    } else {
      v[w++] = (
        k == rio_TypeKind_slice ? rio_Print_slice :
        k == rio_TypeKind_builder ? rio_Print_builder :
        rio_Print_builderView
      ) | text;
    }
    v[w++] = rio_type(vm, ty->elem)->size;
    v[w++] = (uint32_t)e;
    if (k == rio_TypeKind_builder) v[w++] = ty->count;
    return rio_failed(vm) ? 0 : rio_findConsts(vm, v, w, 0);
  }
  case rio_TypeKind_ref: {
    v[0] = rio_Print_ref;
    v[1] = 0;
    return rio_keptDescriptor(vm, type, v, 2);
  }
  case rio_TypeKind_struct:
  case rio_TypeKind_union:
    break;
  default:
    rio_FAIL(0, "cannot print this type");
  }
  // What it holds, first: a bitfield's, its bits of the word at its offset.
  for (i = 0; i < n; i++) {
    rio_Field *f = rio_field(vm, ty->firstField + i);
    if (f->bits) {
      v[0] = rio_Print_bits;
      v[1] = f->bitAt;
      v[2] = (uint32_t)(int32_t)f->bits;
      v[3] = f->type == rio_TypeId_int ? 0 : (uint32_t)rio_descriptor(vm, f->type);
      int at = rio_findConsts(vm, v, 4, 0);
      if (at) rio_surveyLayoutWords(vm, (uint32_t)at, 4);
    } else if (f->type != rio_TypeId_void) {
      rio_descriptor(vm, f->type);
    }
  }
  if (k == rio_TypeKind_struct) {
    names = rio_typeNameConst(vm, type);
    for (i = 0; i < n; i++) {
      rio_Field *f = rio_field(vm, ty->firstField + i);
      rio_stringConst(vm, c->names + f->name, f->nameLen); // at names + 2 + 2 * i
    }
  }
  if (rio_failed(vm)) return 0;
  slot = (int)vm->constCount;
  rio_descPush(vm, k == rio_TypeKind_struct ? rio_Print_struct : rio_Print_union);
  if (k == rio_TypeKind_struct) rio_descPush(vm, (uint32_t)names);
  rio_descPush(vm, (uint32_t)n);
  for (i = 0; i < n; i++) {
    rio_Field *f = rio_field(vm, ty->firstField + i);
    int d = f->type == rio_TypeId_void ? 0 : rio_descriptor(vm, f->type);
    if (f->bits) { // made above: found again
      v[0] = rio_Print_bits;
      v[1] = f->bitAt;
      v[2] = (uint32_t)(int32_t)f->bits;
      v[3] = f->type == rio_TypeId_int ? 0 : (uint32_t)d;
      d = rio_findConsts(vm, v, 4, 0);
    }
    if (k == rio_TypeKind_struct) {
      rio_descPush(vm, (uint32_t)(names + 2 + 2 * i));
      rio_descPush(vm, f->offset);
    }
    rio_descPush(vm, (uint32_t)d);
  }
  if (rio_failed(vm)) return 0;
  if (c->descCount < 32) {
    c->descType[c->descCount] = (uint16_t)type;
    c->descSlot[c->descCount++] = (uint16_t)slot;
  }
  return slot;
}

// A value printed by descriptor, as logv and pushv take it: a slice's or builder view's slots, else
// a slot holding its address (a proc value's: none, it prints as proc).
int rio_printOperand(rio_Vm *vm, rio_Expr *e) {
  rio_Type *ty;
  int d;
  rio_needValue(vm, e);
  ty = rio_type(vm, e->type);
  if (ty->kind == rio_TypeKind_slice) return rio_toSlot2(vm, e);
  if (ty->kind == rio_TypeKind_builderView) return rio_toSlot3(vm, e);
  if (ty->kind == rio_TypeKind_proc) return rio_constSlot(vm, 0);
  if (e->kind == rio_ExprKind_static) return rio_addrConst(vm, (uint32_t)e->value, ty->size);
  d = rio_allocSlots(vm, 1);
  rio_emit(vm, rio_Op_lea, d, e->value, e->offset);
  return d;
}

// Logs an enum by name.
void rio_logEnumName(rio_Vm *vm, rio_Expr *e, int space) {
  rio_Type *et = rio_type(vm, e->type);
  rio_emit(vm, rio_Op_logn, rio_toSlot(vm, e, 1), 0, et->elem);
  vm->code[vm->codeLen - 1].x = (uint8_t)space;
  rio_emitData(vm, 0, et->fieldCount);
}

// log(...): each argument is logged as soon as it's done (after a space, but the first).
void rio_logArg(rio_Vm *vm, rio_PendingOp *call) {
  rio_Expr e = rio_popValue(vm);
  rio_Type *ty = rio_type(vm, e.type);
  int space = call->argCount > 0;
  if (ty->kind == rio_TypeKind_slice && ty->elem == rio_TypeId_byte) {
    rio_emitX(vm, rio_Op_logs, space, rio_toSlot2(vm, &e));
  } else if (ty->kind == rio_TypeKind_bool) {
    rio_emitX(vm, rio_Op_logb, space, rio_toSlot(vm, &e, 1));
  } else if (ty->kind == rio_TypeKind_enum) {
    rio_logEnumName(vm, &e, space);
  } else if (ty->kind == rio_TypeKind_float) {
    rio_emitX(vm, rio_Op_logf, space, rio_toSlot(vm, &e, 1));
  } else if (ty->kind == rio_TypeKind_int || ty->kind == rio_TypeKind_byte) {
    rio_emitX(vm, rio_Op_logi, space, rio_toSlot(vm, &e, 1));
  } else { // the rest, by descriptor
    int s = rio_printOperand(vm, &e), d = rio_descriptor(vm, e.type);
    if (rio_failed(vm)) return;
    rio_emit(vm, rio_Op_logv, s, d, 0);
    vm->code[vm->codeLen - 1].x = (uint8_t)space;
  }
  vm->compiler->freeSlot = e.tempStart;
}

// b.print(...) and b.format(settings, ...): the first argument is the byte builder, whose length is
// kept so text that doesn't fit can be undone, with an ok flag after it; each other argument is
// appended, and anded into the flag. format's second is its settings (a Format), kept in its slots
// to the end, whose address the rest are appended by (pushf).
void rio_formatArg(rio_Vm *vm, rio_PendingOp *call) {
  rio_Expr e = rio_popValue(vm);
  rio_Type *ty = rio_type(vm, e.type);
  int k = ty->kind, spec = (int)(call->fieldsSet >> 32), isFormat = call->b == rio_Builtin_format;
  if (call->argCount == 0) { // the builder
    int t;
    if (
      (k != rio_TypeKind_builder && k != rio_TypeKind_builderView) || ty->elem != rio_TypeId_byte
    ) {
      rio_FAIL(, isFormat ? "format needs a Blob builder" : "print needs a Blob builder");
    }
    call->c = rio_toSlot3(vm, &e);
    t = rio_allocSlots(vm, 2);
    rio_emit(vm, rio_Op_ldw, t, call->c, 0);
    rio_emit(vm, rio_Op_mov, t + 1, rio_constSlot(vm, 1), 0);
    call->fieldsSet = (uint64_t)t;
  } else if (isFormat && call->argCount == 1) { // its settings: their address, kept
    if (e.type != rio_TypeId_format) {
      rio_FAIL(, "format needs its settings first: b.format({width = 4}, ...), or b.print(...)");
    }
    spec = rio_printOperand(vm, &e);
    call->fieldsSet |= (uint64_t)(uint32_t)spec << 32;
  } else {
    int ok = (int)(uint32_t)call->fieldsSet + 1, s, d;
    int text = (k == rio_TypeKind_slice || k == rio_TypeKind_array) && ty->elem == rio_TypeId_byte;
    if (k == rio_TypeKind_enum) { // its name
      int v = rio_toSlot(vm, &e, 1);
      s = rio_allocSlots(vm, 2);
      rio_emit(vm, rio_Op_enumname, s, v, 0);
      rio_emitData(vm, ty->elem, ty->fieldCount);
      text = 1;
    } else if (text) {
      s = rio_toSlot2(vm, &e);
    } else {
      s = -1;
    }
    if (isFormat) {
      int kind = text ? 3 : k == rio_TypeKind_float ? 1 : k == rio_TypeKind_bool ? 2 : 0;
      // The rest go by descriptor.
      if (
        !text && k != rio_TypeKind_int && k != rio_TypeKind_float && k != rio_TypeKind_bool &&
        k != rio_TypeKind_byte
      ) {
        int desc;
        s = rio_printOperand(vm, &e);
        desc = rio_descriptor(vm, e.type);
        if (rio_failed(vm)) return;
        d = rio_allocSlots(vm, 1);
        rio_emit(vm, rio_Op_pushv, d, call->c, s);
        rio_emitData(vm, spec, (uint32_t)desc);
        rio_emit(vm, rio_Op_and, ok, ok, d);
        vm->compiler->freeSlot = e.tempStart;
        return;
      }
      if (s < 0) s = rio_toSlot(vm, &e, 1);
      d = rio_allocSlots(vm, 1);
      rio_emit(vm, rio_Op_pushf, d, call->c, s);
      vm->code[vm->codeLen - 1].x = (uint8_t)kind;
      rio_emitData(vm, 0, (uint32_t)spec);
    } else if (text) {
      d = rio_allocSlots(vm, 1);
      rio_emit(vm, rio_Op_pushs, d, call->c, s);
      rio_emitData(vm, 0, 1);
    } else if (
      k == rio_TypeKind_int || k == rio_TypeKind_float || k == rio_TypeKind_bool ||
      k == rio_TypeKind_byte
    ) {
      s = rio_toSlot(vm, &e, 1);
      d = rio_allocSlots(vm, 1);
      rio_emit(vm, rio_Op_pusht, d, call->c, s);
      vm->code[vm->codeLen - 1].x = (uint8_t)(
        k == rio_TypeKind_float ? 1 : k == rio_TypeKind_bool ? 2 : 0
      );
    } else { // the rest, by descriptor
      int desc;
      s = rio_printOperand(vm, &e);
      desc = rio_descriptor(vm, e.type);
      if (rio_failed(vm)) return;
      d = rio_allocSlots(vm, 1);
      rio_emit(vm, rio_Op_pushv, d, call->c, s);
      rio_emitData(vm, 0, (uint32_t)desc);
    }
    rio_emit(vm, rio_Op_and, ok, ok, d);
    vm->compiler->freeSlot = e.tempStart;
  }
}

// The end of format: if anything didn't fit, the old length goes back; the ok flag is the result.
static void rio_finishFormat(rio_Vm *vm, rio_PendingOp *call) {
  int t = (int)(uint32_t)call->fieldsSet, j;
  if (call->argCount < 1) {
    rio_FAIL(
      , call->b == rio_Builtin_format ? "format needs a Blob builder" : "print needs a Blob builder"
    );
  }
  if (call->b == rio_Builtin_format && call->argCount < 2) {
    rio_FAIL(, "format needs its settings first: b.format({width = 4}, ...), or b.print(...)");
  }
  j = rio_emit(vm, rio_Op_jnz, t + 1, 0, rio_NONE);
  rio_emit(vm, rio_Op_stw, call->c, t, 0);
  rio_patchJumps(vm, j, rio_label(vm));
  vm->compiler->freeSlot = (uint32_t)t + 2;
  rio_pushResult(
    vm, rio_exprOf(rio_ExprKind_static, rio_TypeId_bool, (t + 1) * 4), call->freeAtStart
  );
}

// ------------------------------------------------------------------ math and len

// An array of Ints or Floats, or arrays of them: its numbers' type, and how many in *count. Else 0.
static int rio_numbersIn(rio_Vm *vm, int type, int *count) {
  rio_Type *ty = rio_type(vm, type);
  uint32_t n = 1;
  if (ty->kind != rio_TypeKind_array) return 0;
  while (ty->kind == rio_TypeKind_array) {
    n *= ty->count;
    ty = rio_type(vm, ty->elem);
  }
  if (ty->kind != rio_TypeKind_int && ty->kind != rio_TypeKind_float) return 0;
  *count = (int)n;
  return ty->kind == rio_TypeKind_float ? rio_TypeId_float : rio_TypeId_int;
}

// The same shape of array as type (arrays of arrays too), of numbers of type elem.
static int rio_reshaped(rio_Vm *vm, int type, int elem) {
  int inner = rio_type(vm, type)->elem;
  uint32_t count = rio_type(vm, type)->count;
  if (rio_type(vm, type)->kind != rio_TypeKind_array) return elem;
  return rio_arrayOf(vm, rio_reshaped(vm, inner, elem), count);
}

// A math builtin, toInt or toFloat on number arrays: element by element, a number argument used for
// every element, into a new temporary array. Each element is one scalar instruction (instr, its x
// which), as for numbers, so native loops have them too (clamp's three arguments: two, min then
// max). to: the result's numbers' type.
static void rio_mathElements(rio_Vm *vm, rio_PendingOp *call, int instr, int which, int to) {
  rio_Compiler *c = vm->compiler;
  rio_Expr *a = &c->values[call->valueBase];
  int n = rio_argCount(vm, call), count = 0, k, i, d, m, type = -1, elem = 0, s[3] = {0, 0, 0};
  for (k = 0; k < n; k++) {
    int e;
    rio_needValue(vm, a + k);
    if ((e = rio_numbersIn(vm, a[k].type, &m)) != 0) {
      if (type >= 0 && a[k].type != type) rio_FAIL(, "type mismatch");
      type = a[k].type;
      elem = e;
      count = m;
    }
  }
  if (count > rio_SMALL_WORDS) rio_FAIL(, "too big for a temporary (over 16 words)");
  if (instr == rio_Op_m1 || instr == rio_Op_m2 || instr == rio_Op_ftoi) {
    if (elem != rio_TypeId_float) {
      rio_FAIL(, "this takes Floats: convert an Int array with .toFloat()");
    }
  }
  for (k = 0; k < n; k++) {
    if (!rio_numbersIn(vm, a[k].type, &m)) { // a number, for every element
      if (
        a[k].kind == rio_ExprKind_const && rio_valueType(a[k].type) == rio_TypeId_int &&
        elem == rio_TypeId_float
      ) {
        rio_coerce(vm, a + k, rio_TypeId_float);
      }
      if (rio_valueType(a[k].type) != elem) rio_FAIL(, "type mismatch");
      s[k] = rio_toSlot(vm, a + k, 1);
    }
  }
  d = rio_allocSlots(vm, count);
  for (i = 0; i < count; i++) {
    uint32_t keep = c->freeSlot;
    for (k = 0; k < n; k++) {
      if (rio_numbersIn(vm, a[k].type, &m)) {
        rio_Expr e = a[k];
        rio_offsetPlace(&e, 4 * i);
        e.type = (uint16_t)elem;
        s[k] = rio_toSlot(vm, &e, 0); // not into its address's slot: the next element needs it
      }
    }
    if (n == 3) { // clamp(x, lo, hi): max(lo, min(x, hi))
      rio_emit(vm, elem == rio_TypeId_int ? rio_Op_imin : rio_Op_fmin, d + i, s[0], s[2]);
      rio_emit(vm, elem == rio_TypeId_int ? rio_Op_imax : rio_Op_fmax, d + i, d + i, s[1]);
    } else {
      rio_emit(vm, instr, d + i, s[0], n > 1 ? s[1] : 0);
      vm->code[vm->codeLen - 1].x = (uint8_t)which;
    }
    c->freeSlot = keep;
  }
  c->valueCount = call->valueBase;
  rio_pushResult(
    vm, rio_exprOf(rio_ExprKind_static, to == elem ? type : rio_reshaped(vm, type, to), d * 4),
    call->freeAtStart
  );
}

// len, abs and the math functions (log ends its line).
static void rio_mathCall(rio_Vm *vm, rio_PendingOp *call) {
  rio_Compiler *c = vm->compiler;
  int id = call->b, n = rio_argCount(vm, call), t, instr = 0, which = 0, s1, s2 = 0, d;
  rio_Expr *a = &c->values[call->valueBase], r;
  if (id == rio_Builtin_log) {
    rio_emit(vm, rio_Op_loge, 0, 0, 0);
    c->freeSlot = call->freeAtStart;
    rio_pushResult(vm, rio_voidExpr(), call->freeAtStart);
    return;
  }
  if (n != (id >= rio_Builtin_atan2 ? 2 : 1)) rio_FAIL_AT_TOKEN(, "wrong number of arguments");
  if (id == rio_Builtin_len) {
    int k = rio_type(vm, a->type)->kind;
    if (k == rio_TypeKind_array) {
      r = rio_exprOf(rio_ExprKind_const, rio_TypeId_int, (int32_t)rio_type(vm, a->type)->count);
    } else if (k == rio_TypeKind_slice) { // its second word
      r = *a;
      rio_offsetPlace(&r, 4);
      r.type = rio_TypeId_int;
      r.access = rio_Access_readOnly;
    } else if (k == rio_TypeKind_builder) { // the length word comes first
      r = *a;
      r.type = rio_TypeId_int;
      r.access = rio_Access_readOnly;
    } else if (k == rio_TypeKind_builderView) {
      r = rio_exprOf(rio_ExprKind_indirect, rio_TypeId_int, rio_toSlot3(vm, a));
      r.access = rio_Access_readOnly;
    } else {
      rio_FAIL(, "len() is for arrays, slices, builders and strings");
    }
    rio_callResult(vm, call, r);
    return;
  }
  { // on number arrays: element by element
    int m, e = rio_numbersIn(vm, a->type, &m);
    if (!e && n == 2) e = rio_numbersIn(vm, a[1].type, &m);
    if (e) {
      if (id == rio_Builtin_abs && e == rio_TypeId_int) {
        rio_mathElements(vm, call, rio_Op_iabs, 0, rio_TypeId_int);
      } else if (id == rio_Builtin_abs || (id >= rio_Builtin_sqrt && id <= rio_Builtin_round)) {
        rio_mathElements(
          vm, call, rio_Op_m1,
          id == rio_Builtin_abs ? rio_Math1_abs : rio_Math1_sqrt + (id - rio_Builtin_sqrt),
          rio_TypeId_float
        );
      } else {
        rio_mathElements(
          vm, call, rio_Op_m2, rio_Math2_atan2 + (id - rio_Builtin_atan2), rio_TypeId_float
        );
      }
      return;
    }
  }
  t = rio_valueType(a->type);
  if (id == rio_Builtin_abs && t == rio_TypeId_int) {
    if (a->kind == rio_ExprKind_const) {
      r = *a;
      r.value = a->value < 0 ? (int32_t)(0u - (uint32_t)a->value) : a->value;
      rio_callResult(vm, call, r);
      return;
    }
    instr = rio_Op_iabs;
  } else if (id == rio_Builtin_abs || (id >= rio_Builtin_sqrt && id <= rio_Builtin_round)) {
    rio_coerce(vm, a, rio_TypeId_float);
    instr = rio_Op_m1;
    which = id == rio_Builtin_abs ? rio_Math1_abs : rio_Math1_sqrt + (id - rio_Builtin_sqrt);
    if (a->kind == rio_ExprKind_const) { // folded
      rio_Val v;
      v.i = a->value;
      v.f = rio_math1[which](v.f);
      rio_callResult(vm, call, rio_exprOf(rio_ExprKind_const, rio_TypeId_float, v.i));
      return;
    }
  } else {
    rio_coerce(vm, a, rio_TypeId_float);
    rio_coerce(vm, a + 1, rio_TypeId_float);
    instr = rio_Op_m2;
    which = rio_Math2_atan2 + (id - rio_Builtin_atan2);
    s2 = rio_toSlot(vm, a + 1, 1);
  }
  s1 = rio_toSlot(vm, a, 1);
  d = rio_resultSlot(vm, call);
  rio_emit(vm, instr, d, s1, s2);
  vm->code[vm->codeLen - 1].x = (uint8_t)which;
  rio_pushResult(
    vm, rio_exprOf(rio_ExprKind_static, instr == rio_Op_iabs ? rio_TypeId_int : rio_TypeId_float,
      d * 4), call->freeAtStart
  );
}

// assert(cond) or assert(cond, why): a runtime error at this line when cond is false.
static void rio_assertCall(rio_Vm *vm, rio_PendingOp *call) {
  rio_Compiler *c = vm->compiler;
  int n = rio_argCount(vm, call), message = 0, ifFalse, ifTrue;
  rio_Expr *a = &c->values[call->valueBase];
  if (n < 1 || n > 2) rio_FAIL(, "assert takes a condition, and optionally a message");
  if (n == 2) {
    if (a[1].type != rio_TypeId_string) rio_FAIL(, "assert's message is a String");
    message = rio_toSlot2(vm, a + 1);
  }
  ifFalse = rio_jumpIfFalse(vm, a); // to the failure
  ifTrue = rio_emit(vm, rio_Op_jmp, 0, 0, rio_NONE); // past it
  rio_patchJumps(vm, ifFalse, rio_label(vm));
  rio_emit(vm, rio_Op_fail, message, 0, 0);
  rio_patchJumps(vm, ifTrue, rio_label(vm));
  c->valueCount = call->valueBase;
  c->freeSlot = call->freeAtStart;
  rio_pushResult(vm, rio_voidExpr(), call->freeAtStart);
}

static void rio_minMaxCall(rio_Vm *vm, rio_PendingOp *call) {
  rio_Compiler *c = vm->compiler;
  rio_Expr *a = &c->values[call->valueBase];
  int t, s1, s2, d, isMax = call->b == rio_Builtin_max;
  if (rio_argCount(vm, call) != 2) rio_FAIL_AT_TOKEN(, "wrong number of arguments");
  rio_needValue(vm, a);
  rio_needValue(vm, a + 1);
  { // on number arrays: element by element
    int m, e = rio_numbersIn(vm, a->type, &m);
    if (!e) e = rio_numbersIn(vm, a[1].type, &m);
    if (e) {
      rio_mathElements(
        vm, call,
        e == rio_TypeId_int ? (isMax ? rio_Op_imax : rio_Op_imin) :
          (isMax ? rio_Op_fmax : rio_Op_fmin),
        0, e
      );
      return;
    }
  }
  if (a[0].kind == rio_ExprKind_const && rio_valueType(a[1].type) == rio_TypeId_float) {
    rio_coerce(vm, a, rio_TypeId_float);
  }
  if (a[1].kind == rio_ExprKind_const && rio_valueType(a[0].type) == rio_TypeId_float) {
    rio_coerce(vm, a + 1, rio_TypeId_float);
  }
  t = rio_valueType(a->type);
  if (t != rio_valueType(a[1].type) || (t != rio_TypeId_int && t != rio_TypeId_float)) {
    rio_FAIL(, "type mismatch");
  }
  s1 = rio_toSlot(vm, a, 1);
  s2 = rio_toSlot(vm, a + 1, 1);
  d = rio_resultSlot(vm, call);
  if (t == rio_TypeId_int) {
    rio_emit(vm, isMax ? rio_Op_imax : rio_Op_imin, d, s1, s2);
  } else {
    rio_emit(vm, isMax ? rio_Op_fmax : rio_Op_fmin, d, s1, s2);
  }
  rio_pushResult(vm, rio_exprOf(rio_ExprKind_static, t, d * 4), call->freeAtStart);
}

// clamp(x, lo, hi): x kept between lo and hi, as max(lo, min(x, hi)) (so lo, when lo > hi): Ints,
// Floats, or number arrays element by element, a number used for every element.
static void rio_clampCall(rio_Vm *vm, rio_PendingOp *call) {
  rio_Compiler *c = vm->compiler;
  rio_Expr *a = &c->values[call->valueBase];
  int k, m, t = rio_TypeId_int, s[3], d;
  if (rio_argCount(vm, call) != 3) rio_FAIL(, "clamp takes x, lo and hi");
  for (k = 0; k < 3; k++) {
    rio_needValue(vm, a + k);
    if (rio_numbersIn(vm, a[k].type, &m)) {
      rio_mathElements(vm, call, 0, 0, rio_numbersIn(vm, a[k].type, &m));
      return;
    }
    if (rio_valueType(a[k].type) == rio_TypeId_float) t = rio_TypeId_float;
  }
  for (k = 0; k < 3; k++) {
    if (a[k].kind == rio_ExprKind_const && t == rio_TypeId_float) {
      rio_coerce(vm, a + k, rio_TypeId_float);
    }
    if (rio_valueType(a[k].type) != t) rio_FAIL(, "type mismatch");
    s[k] = rio_toSlot(vm, a + k, 1);
  }
  d = rio_allocSlots(vm, 1); // a new one: lo may be in a temporary, still to be read
  rio_emit(vm, t == rio_TypeId_int ? rio_Op_imin : rio_Op_fmin, d, s[0], s[2]);
  rio_emit(vm, t == rio_TypeId_int ? rio_Op_imax : rio_Op_fmax, d, d, s[1]);
  c->valueCount = call->valueBase;
  rio_pushResult(vm, rio_exprOf(rio_ExprKind_static, t, d * 4), call->freeAtStart);
}

// ------------------------------------------------------------------ builder methods

// xs.push(x): reserve an element (address 0 when full), and store into it.
static rio_Expr rio_pushCall(
  rio_Vm *vm, rio_PendingOp *call, rio_Expr *x, int builder, int elem, int size
) {
  rio_Expr dst;
  int t = rio_allocSlots(vm, 1), full, d;
  (void)size;
  rio_emit(vm, rio_Op_pusha, t, builder, 0);
  rio_emitElemSize(vm, elem);
  full = rio_emit(vm, rio_Op_jz, t, 0, rio_NONE);
  dst = rio_exprOf(rio_ExprKind_indirect, elem, t);
  rio_store(vm, &dst, x);
  rio_patchJumps(vm, full, rio_label(vm));
  vm->compiler->freeSlot = call->freeAtStart;
  d = rio_allocSlots(vm, 1);
  rio_emit(vm, rio_Op_ne, d, t, rio_constSlot(vm, 0));
  return rio_exprOf(rio_ExprKind_static, rio_TypeId_bool, d * 4);
}

// xs.swap(i, j): two elements trade places, on an array, slice or builder. Both are in xs, so a
// view one holds stays as safe in the other.
static void rio_swapCall(rio_Vm *vm, rio_Expr *a) {
  int k = rio_type(vm, a->type)->kind, elem = rio_type(vm, a->type)->elem, s, i, j, size, x, y;
  if (a->type == rio_TypeId_string || (a->access & rio_Access_readOnly)) {
    rio_FAIL(, "can't swap in this: it's read-only");
  }
  if (k == rio_TypeKind_builder || k == rio_TypeKind_builderView) { // its live elements
    int b = rio_toSlot3(vm, a);
    s = rio_allocSlots(vm, 2);
    rio_emit(vm, rio_Op_lview, s, b, 0);
  } else if (k == rio_TypeKind_slice || k == rio_TypeKind_array) {
    s = rio_toSlot2(vm, a);
  } else {
    rio_FAIL(, "swap() is for arrays, slices and builders");
  }
  rio_coerce(vm, a + 1, rio_TypeId_int);
  rio_coerce(vm, a + 2, rio_TypeId_int);
  i = rio_toSlot(vm, a + 1, 1);
  j = rio_toSlot(vm, a + 2, 1);
  size = rio_type(vm, elem)->kind == rio_TypeKind_param ?
    rio_typeSizeSlot(vm, elem) :
    rio_constSlot(vm, rio_type(vm, elem)->size);
  x = rio_allocSlots(vm, 1);
  y = rio_allocSlots(vm, 1);
  rio_emit(vm, rio_Op_mov, x, size, 0);
  rio_emit(vm, rio_Op_idxv, x, s, i);
  rio_emit(vm, rio_Op_mov, y, size, 0);
  rio_emit(vm, rio_Op_idxv, y, s, j);
  rio_emit(vm, rio_Op_swapv, x, y, size);
}

// The builder methods push, pop, clear, cap, remove, swapRemove, pushAll and swap.
static void rio_listCall(rio_Vm *vm, rio_PendingOp *call) {
  static const signed char args[] = {2, 1, 1, 1, 2, 2, 2, 3}; // counting the builder itself
  rio_Compiler *c = vm->compiler;
  int id = call->b, k, elem, builder, d, s, size;
  rio_Expr *a = &c->values[call->valueBase], r = rio_voidExpr();
  if (rio_argCount(vm, call) != args[id - rio_Builtin_push]) {
    rio_FAIL_AT_TOKEN(, "wrong number of arguments");
  }
  rio_needValue(vm, a);
  k = rio_type(vm, a->type)->kind;
  if (id == rio_Builtin_cap) {
    if (k == rio_TypeKind_builder || k == rio_TypeKind_array) {
      r = rio_exprOf(rio_ExprKind_const, rio_TypeId_int, (int32_t)rio_type(vm, a->type)->count);
    } else if (k == rio_TypeKind_builderView) {
      r = rio_exprOf(rio_ExprKind_static, rio_TypeId_int, (rio_toSlot3(vm, a) + 2) * 4);
      r.access = rio_Access_readOnly;
    } else if (k == rio_TypeKind_slice) {
      r = *a;
      rio_offsetPlace(&r, 4);
      r.type = rio_TypeId_int;
      r.access = rio_Access_readOnly;
    } else {
      rio_FAIL(, "cap() is for builders, arrays and slices");
    }
    rio_callResult(vm, call, r);
    return;
  }
  if (id == rio_Builtin_swap) {
    rio_swapCall(vm, a);
    c->freeSlot = call->freeAtStart;
    rio_callResult(vm, call, r);
    return;
  }
  if (k != rio_TypeKind_builder && k != rio_TypeKind_builderView) rio_FAIL(, "expected a builder");
  elem = rio_type(vm, a->type)->elem;
  size = (int)rio_type(vm, elem)->size;
  builder = rio_toSlot3(vm, a);
  if (id == rio_Builtin_clear) {
    rio_emit(vm, rio_Op_stw, builder, rio_constSlot(vm, 0), 0);
  } else if (id == rio_Builtin_pop) {
    c->freeSlot = call->freeAtStart;
    d = rio_allocSlots(vm, 1);
    rio_emit(vm, rio_Op_popa, d, builder, 0);
    rio_emitElemSize(vm, elem);
    r = rio_exprOf(rio_ExprKind_indirect, elem, d);
    // A place with no home: the next push reuses it, so it's copied, not borrowed.
    r.access = rio_Access_readOnly;
  } else if (id == rio_Builtin_remove || id == rio_Builtin_swapRemove) {
    rio_coerce(vm, a + 1, rio_TypeId_int);
    s = rio_toSlot(vm, a + 1, 1);
    // Within the builder: views stay as safe.
    rio_emit(vm, id == rio_Builtin_remove ? rio_Op_lrem : rio_Op_lswap, builder, s, 0);
    rio_emitElemSize(vm, elem);
  } else if (id == rio_Builtin_pushAll) {
    rio_Expr *x = a + 1;
    int xk;
    rio_needValue(vm, x);
    xk = rio_type(vm, x->type)->kind;
    if (xk == rio_TypeKind_builder || xk == rio_TypeKind_builderView) { // its live elements
      int other = rio_toSlot3(vm, x);
      s = rio_allocSlots(vm, 2);
      rio_emit(vm, rio_Op_lview, s, other, 0);
    } else if (xk == rio_TypeKind_slice || xk == rio_TypeKind_array) {
      s = rio_toSlot2(vm, x);
    } else {
      rio_FAIL(, "pushAll needs a slice, array or builder");
    }
    if (rio_type(vm, x->type)->elem != elem) rio_FAIL(, "type mismatch");
    c->freeSlot = call->freeAtStart;
    d = rio_allocSlots(vm, 1);
    rio_emit(vm, rio_Op_pushs, d, builder, s);
    rio_emitElemSize(vm, elem);
    // Ts copied into memory it was given: calls check.
    if (rio_type(vm, elem)->kind == rio_TypeKind_param) {
      c->procDefs[rio_type(vm, elem)->elem].viewTypes |= (uint8_t)(1u << rio_type(vm, elem)->count);
    }
    r = rio_exprOf(rio_ExprKind_static, rio_TypeId_bool, d * 4);
  } else {
    r = rio_pushCall(vm, call, a + 1, builder, elem, size);
  }
  if (r.kind == rio_ExprKind_void) c->freeSlot = call->freeAtStart;
  rio_callResult(vm, call, r);
}

// ------------------------------------------------------------------ pack unpack getInt setInt

// Does a value of type t pack, going into bytes and coming out of them? 1 if it's plain data; 0 if
// it holds an address anywhere (a view, such as a slice, String, Blob or builder view, or a proc
// value); -1 if it holds a builder, whose length (how much of it is there) can't come from bytes,
// though its elements can (through a view of them).
static int rio_packable(rio_Vm *vm, int t) {
  const rio_Type *ty = rio_type(vm, t);
  int i, all = 1, k;
  switch (ty->kind) {
  case rio_TypeKind_slice:
  case rio_TypeKind_builderView:
  case rio_TypeKind_ref:
  case rio_TypeKind_proc:
  case rio_TypeKind_void: return 0;
  case rio_TypeKind_array: return rio_packable(vm, ty->elem);
  case rio_TypeKind_builder: return rio_packable(vm, ty->elem) ? -1 : 0;
  case rio_TypeKind_struct:
  case rio_TypeKind_union: {
    for (i = 0; i < ty->fieldCount; i++) {
      int f = rio_field(vm, ty->firstField + i)->type;
      if (f != rio_TypeId_void && (k = rio_packable(vm, f)) < 1) {
        if (!k) return 0;
        all = -1;
      }
    }
    return all;
  }
  default: return 1;
  }
}
// Does a value of type t hold enums, Bools or unions (whose values bytes could make ones they can't
// be)?
static int rio_holdsChecked(rio_Vm *vm, int t) {
  const rio_Type *ty = rio_type(vm, t);
  int i;
  switch (ty->kind) {
  case rio_TypeKind_enum:
  case rio_TypeKind_bool:
  case rio_TypeKind_union: return 1;
  case rio_TypeKind_array: return rio_holdsChecked(vm, ty->elem);
  case rio_TypeKind_struct: {
    for (i = 0; i < ty->fieldCount; i++) {
      const rio_Field *f = rio_field(vm, ty->firstField + i);
      if (
        f->type != rio_TypeId_void && !(f->bits && f->type == rio_TypeId_bool) &&
        rio_holdsChecked(vm, f->type)
      ) {
        return 1;
      }
    }
    return 0;
  }
  default: return 0;
  }
}
static const char rio_msgPacksAddress[] = "only plain data packs: no views or proc values in it";
static const char rio_msgPacksBuilder[] =
  "a builder's length can't come from bytes: pack and unpack its elements, xs[]";

// The bytes of x, as 2 slots (address, how many): a view's elements (a builder view's live ones),
// else the value's own memory (into: it's being written, so it must be a place, or a view of one).
static int rio_bytesOf(rio_Vm *vm, rio_Expr *x, int into) {
  int k = rio_type(vm, x->type)->kind, s, d, size, ok;
  if (k == rio_TypeKind_slice || k == rio_TypeKind_builderView) {
    int elem = rio_type(vm, x->type)->elem;
    if ((ok = rio_packable(vm, elem)) < 1) {
      rio_FAIL(0, ok ? rio_msgPacksBuilder : rio_msgPacksAddress);
    }
    if (into && (x->type == rio_TypeId_string || (x->access & rio_Access_readOnly))) {
      rio_FAIL(0, "can't unpack into this: it's read-only");
    }
    if (k == rio_TypeKind_builderView) {
      int b = rio_toSlot3(vm, x);
      s = rio_allocSlots(vm, 2);
      rio_emit(vm, rio_Op_lview, s, b, 0);
    } else {
      s = rio_toSlot2(vm, x);
    }
    size = (int)rio_type(vm, elem)->size;
    if (size == 1) return s;
    d = rio_allocSlots(vm, 2);
    rio_emit(vm, rio_Op_mov, d, s, 0);
    rio_emit(vm, rio_Op_mul, d + 1, s + 1, rio_constSlot(vm, size));
    return d;
  }
  if ((ok = rio_packable(vm, x->type)) < 1) {
    rio_FAIL(0, ok ? rio_msgPacksBuilder : rio_msgPacksAddress);
  }
  // A number, a byte read from a Blob, or a bitfield is an Int: it goes into a slot, which has an
  // address.
  if (x->kind == rio_ExprKind_const || x->type == rio_TypeId_byte || x->bits) {
    s = rio_toSlot(vm, x, 0);
    *x = rio_exprOf(rio_ExprKind_static, rio_valueType(x->type), s * 4);
  }
  size = (int)rio_type(vm, x->type)->size;
  s = rio_toAddrSlot(vm, x);
  d = rio_allocSlots(vm, 2);
  rio_emit(vm, rio_Op_mov, d, s, 0);
  rio_emit(vm, rio_Op_mov, d + 1, rio_constSlot(vm, size), 0);
  return d;
}

// b.pack(at, x), b.pack(x) (appended), b.unpack(at, &x), b.getInt(at, bits), b.setInt(at, bits, n).
static void rio_bytesCall(rio_Vm *vm, rio_PendingOp *call) {
  static const char *const usage[] = {
    "pack takes (at, value), or (value) to append to a byte builder",
    "unpack takes (at, &place), or (at, view)", "getInt takes (at, bits)",
    "setInt takes (at, bits, value)",
  };
  rio_Compiler *c = vm->compiler;
  int id = call->b, n = rio_argCount(vm, call), k, blob, at, r, d, bits, bytes;
  rio_Expr *a = &c->values[call->valueBase], result = rio_voidExpr();
  if (n != (id == rio_Builtin_setInt ? 4 : 3) && !(id == rio_Builtin_pack && n == 2)) {
    rio_FAIL(, usage[id - rio_Builtin_pack]);
  }
  rio_needValue(vm, a);
  k = rio_type(vm, a->type)->kind;
  if (
    rio_type(vm, a->type)->elem != rio_TypeId_byte || k == rio_TypeKind_enum ||
    k == rio_TypeKind_union || k == rio_TypeKind_struct
  ) {
    rio_FAIL(, "pack, unpack, getInt and setInt are for Blobs");
  }
  if (
    (id == rio_Builtin_pack || id == rio_Builtin_setInt) &&
    (a->type == rio_TypeId_string || (a->access & rio_Access_readOnly))
  ) {
    rio_FAIL(, "a String is read-only: pack and setInt need a Blob");
  }
  if (n == 2) { // b.pack(x): appended to a byte builder, all or nothing
    if (k != rio_TypeKind_builder && k != rio_TypeKind_builderView) {
      rio_FAIL(, "pack(value) appends to a byte builder: a Blob takes pack(at, value)");
    }
    rio_needValue(vm, a + 1);
    blob = rio_toSlot3(vm, a);
    r = rio_bytesOf(vm, a + 1, 0);
    if (rio_failed(vm)) return;
    d = rio_allocSlots(vm, 1);
    rio_emit(vm, rio_Op_pushs, d, blob, r);
    rio_emitData(vm, 0, 1);
    rio_callResult(vm, call, rio_exprOf(rio_ExprKind_static, rio_TypeId_bool, d * 4));
    return;
  }
  if (k == rio_TypeKind_builder || k == rio_TypeKind_builderView) { // its live bytes
    int b = rio_toSlot3(vm, a);
    blob = rio_allocSlots(vm, 2);
    rio_emit(vm, rio_Op_lview, blob, b, 0);
  } else {
    blob = rio_toSlot2(vm, a);
  }
  rio_needValue(vm, a + 1);
  rio_coerce(vm, a + 1, rio_TypeId_int);
  at = rio_toSlot(vm, a + 1, 1);
  if (id == rio_Builtin_getInt || id == rio_Builtin_setInt) { // at and the bits: a slot pair
    int where, b;
    rio_needValue(vm, a + 2);
    rio_coerce(vm, a + 2, rio_TypeId_int);
    if (a[2].kind == rio_ExprKind_const) { // else checked when it runs
      bits = a[2].value;
      bytes = (bits < 0 ? -bits : bits) / 8;
      if (bits % 8 || bytes < 1 || bytes > 4) {
        rio_FAIL(, "the bits are 8, 16, 24 or 32 (negative: signed)");
      }
    }
    b = rio_toSlot(vm, a + 2, 1);
    where = rio_allocSlots(vm, 2);
    rio_emit(vm, rio_Op_mov, where, at, 0);
    rio_emit(vm, rio_Op_mov, where + 1, b, 0);
    if (id == rio_Builtin_getInt) {
      d = rio_allocSlots(vm, 1);
      rio_emit(vm, rio_Op_geti, d, blob, where);
      result = rio_exprOf(rio_ExprKind_static, rio_TypeId_int, d * 4);
    } else {
      int v;
      rio_needValue(vm, a + 3);
      rio_coerce(vm, a + 3, rio_TypeId_int);
      v = rio_toSlot(vm, a + 3, 1);
      rio_emit(vm, rio_Op_seti, blob, v, where);
    }
  } else if (id == rio_Builtin_pack) {
    rio_needValue(vm, a + 2);
    r = rio_bytesOf(vm, a + 2, 0);
    if (rio_failed(vm)) return;
    rio_emit(vm, rio_Op_bpack, blob, at, r);
  } else { // unpack: into &place, or a view's elements
    rio_Expr *x = a + 2;
    int xk = rio_type(vm, x->type)->kind;
    if (x->access & rio_Access_ref) {
      x->access = 0;
    } else if (xk != rio_TypeKind_slice && xk != rio_TypeKind_builderView) {
      rio_FAIL(, "unpack changes what it's given: pass &x (or a slice, whose elements it fills)");
    } else {
      rio_needValue(vm, x);
    }
    int elem = xk == rio_TypeKind_slice || xk == rio_TypeKind_builderView ?
      rio_type(vm, x->type)->elem :
      x->type;
    r = rio_bytesOf(vm, x, 1);
    if (rio_failed(vm)) return;
    rio_emit(vm, rio_Op_bpack, blob, at, r);
    vm->code[vm->codeLen - 1].x = 1;
    // Each value unpacked: one its type has, else a runtime error.
    if (rio_holdsChecked(vm, elem)) {
      d = rio_descriptor(vm, elem);
      if (rio_failed(vm)) return;
      rio_emit(vm, rio_Op_bchk, r, d, rio_constSlot(vm, rio_type(vm, elem)->size));
    }
  }
  if (result.kind == rio_ExprKind_void) c->freeSlot = call->freeAtStart;
  rio_callResult(vm, call, result);
}

// ------------------------------------------------------------------ hexBlob, enums, conversions

static int rio_hexDigit(int c) {
  return c >= '0' && c <= '9' ? c - '0' :
    c >= 'a' && c <= 'f' ? c - 'a' + 10 :
    c >= 'A' && c <= 'F' ? c - 'A' + 10 :
    -1;
}

// hexBlob("0a 1b ..."): the bytes those hex digits spell, decoded while compiling, as a Blob of
// their own (writable: a call gives the same bytes each time it runs, like a global). Only a
// literal: the string's bytes are decoded in place, then the Blob takes over its constant.
static void rio_hexBlobCall(rio_Vm *vm, rio_PendingOp *call) {
  rio_Compiler *c = vm->compiler;
  rio_Val *memWords = (rio_Val *)vm->mem;
  rio_Expr *a = &c->values[call->valueBase], r;
  uint32_t k, at, n, i, len = 0;
  int high = -1;
  if (call->argCount != 1) rio_FAIL(, "hexBlob takes one string literal");
  k = (uint32_t)a->value / 4;
  if (
    a->kind != rio_ExprKind_static || a->type != rio_TypeId_string || !a->access ||
    k + 1 >= vm->constCount || !rio_bitGet(c->constIsString, k)
  ) {
    rio_FAIL(, "hexBlob takes a string literal (it's decoded while compiling)");
  }
  at = memWords[k].u & 0x7FFFFFFFu;
  n = memWords[k + 1].u;
  for (i = 0; i < n; i++) {
    int ch = c->pool[at + i], d = rio_hexDigit(ch);
    if (d < 0) {
      if (rio_isSpace(ch)) continue;
      rio_FAIL(, "hexBlob: only hex digits and spaces");
    }
    if (high < 0) {
      high = d;
    } else {
      c->pool[at + len++] = (uint8_t)(high << 4 | d);
      high = -1;
    }
  }
  if (high >= 0) rio_FAIL(, "hexBlob: an odd number of hex digits");
  memWords[k + 1].u = len;
  // The literal was the last thing pooled: give back what's left.
  if (c->poolUsed == at + n) c->poolUsed = at + len;
  r = *a;
  r.type = rio_TypeId_blob;
  r.access = 0;
  c->valueCount = call->valueBase;
  c->freeSlot = call->freeAtStart;
  rio_pushResult(vm, r, call->freeAtStart);
}

// sizeOf(T), sizeOf(x): the bytes a T (or x's type) takes, which is what pack writes for one, as a
// constant. Not a view's: its bytes are its elements', however many it has.
static void rio_sizeOfCall(rio_Vm *vm, rio_PendingOp *call) {
  rio_Compiler *c = vm->compiler;
  rio_Expr *a = &c->values[call->valueBase];
  int k;
  if (rio_argCount(vm, call) != 1) rio_FAIL(, "sizeOf takes a type or a value");
  if (a->kind != rio_ExprKind_type) rio_needValue(vm, a);
  k = rio_type(vm, a->type)->kind;
  if (rio_failed(vm)) return;
  if (k == rio_TypeKind_slice || k == rio_TypeKind_builderView || k == rio_TypeKind_void) {
    rio_FAIL(
      , k == rio_TypeKind_void ? "no value, so no size" :
        "a view's bytes are its elements': s.len() * sizeOf(T)"
    );
  }
  rio_callResult(
    vm, call, rio_exprOf(rio_ExprKind_const, rio_TypeId_int, (int32_t)rio_type(vm, a->type)->size)
  );
}

// offsetOf(S, .a.b): the byte in S where field a's field b starts (a bitfield's: the byte holding
// its lowest bit); bitOffsetOf, the bit (a byte's 8). Constants: the path's offset is worked out as
// it's read (rio_fieldPath), and the call's c is it + 1.
static void rio_offsetOfCall(rio_Vm *vm, rio_PendingOp *call) {
  rio_Compiler *c = vm->compiler;
  rio_Expr *a = &c->values[call->valueBase];
  int32_t bit = (int32_t)call->c - 1;
  if (rio_argCount(vm, call) != 2 || !call->c) {
    rio_FAIL(, "offsetOf takes a struct and a field: offsetOf(S, .field)");
  }
  if (a->kind != rio_ExprKind_type) rio_needValue(vm, a);
  if (rio_failed(vm)) return;
  rio_callResult(
    vm, call,
    rio_exprOf(rio_ExprKind_const, rio_TypeId_int, call->b == rio_Builtin_offsetOf ? bit / 8 : bit)
  );
}

// Enum.fromInt(n): checked; Enum.has(n) -> Bool.
static void rio_enumCall(rio_Vm *vm, rio_PendingOp *call) {
  rio_Compiler *c = vm->compiler;
  rio_Expr *a = &c->values[call->valueBase];
  rio_Type *et = rio_type(vm, call->c);
  int s, d;
  if (rio_argCount(vm, call) != 1) rio_FAIL_AT_TOKEN(, "wrong number of arguments");
  rio_coerce(vm, a, rio_TypeId_int);
  if (a->kind == rio_ExprKind_const) { // known now: check now
    int found = rio_enumIndex(vm, call->c, a->value) >= 0;
    if (call->b == rio_Builtin_fromInt && !found) rio_FAIL(, "not a value of this enum");
    rio_callResult(
      vm, call,
      call->b == rio_Builtin_fromInt ?
        rio_exprOf(rio_ExprKind_const, call->c, a->value) :
        rio_exprOf(rio_ExprKind_const, rio_TypeId_bool, found)
    );
    return;
  }
  s = rio_toSlot(vm, a, 1);
  d = rio_resultSlot(vm, call);
  if (call->b == rio_Builtin_fromInt) {
    rio_emit(vm, rio_Op_mov, d, s, 0);
    rio_emit(vm, rio_Op_enumck, 0, d, 0);
    vm->code[vm->codeLen - 1].x = 1;
    rio_emitData(vm, 0, et->fieldCount);
    rio_pushResult(vm, rio_exprOf(rio_ExprKind_static, call->c, d * 4), call->freeAtStart);
  } else {
    rio_emit(vm, rio_Op_enumck, d, s, 0);
    rio_emitData(vm, 0, et->fieldCount);
    rio_pushResult(vm, rio_exprOf(rio_ExprKind_static, rio_TypeId_bool, d * 4), call->freeAtStart);
  }
}

// s.toInt(base?) s.toFloat(): text (a String, a Blob or a byte builder's) as a number, a maybe: nil
// if it isn't one (rio_parseNumber).
static void rio_parseCall(rio_Vm *vm, rio_PendingOp *call, int to) {
  rio_Compiler *c = vm->compiler;
  rio_Expr *a = &c->values[call->valueBase];
  int k = rio_type(vm, rio_valueType(a->type))->kind, maybe = rio_maybeOf(vm, to), s, base = 0, d;
  if (rio_failed(vm)) return;
  if (k == rio_TypeKind_builder || k == rio_TypeKind_builderView) { // its live bytes
    int b = rio_toSlot3(vm, a);
    s = rio_allocSlots(vm, 2);
    rio_emit(vm, rio_Op_lview, s, b, 0);
  } else {
    s = rio_toSlot2(vm, a);
  }
  if (rio_argCount(vm, call) == 2) { // toInt's base: left out, or 0, is 10
    rio_needValue(vm, a + 1);
    rio_coerce(vm, a + 1, rio_TypeId_int);
    if (rio_valueType(a[1].type) != rio_TypeId_int) rio_FAIL(, "the base is an Int");
    if (a[1].kind == rio_ExprKind_const && a[1].value && (a[1].value < 2 || a[1].value > 36)) {
      rio_FAIL(, "the base is 2 to 36");
    }
    base = rio_toSlot(vm, a + 1, 1);
  } else if (to == rio_TypeId_int) {
    base = rio_constSlot(vm, 10);
  }
  c->valueCount = call->valueBase;
  c->freeSlot = call->freeAtStart;
  d = rio_allocSlots(vm, 2);
  rio_emit(vm, rio_Op_pnum, d, s, base);
  vm->code[vm->codeLen - 1].x = to == rio_TypeId_float;
  rio_pushResult(vm, rio_exprOf(rio_ExprKind_static, maybe, d * 4), call->freeAtStart);
}

// x.toInt() x.toFloat() x.toBool() b.asString().
static void rio_convertCall(rio_Vm *vm, rio_PendingOp *call) {
  rio_Compiler *c = vm->compiler;
  rio_Expr *a = &c->values[call->valueBase], r;
  rio_Type *ft;
  int from, s, d, text, n = rio_argCount(vm, call);
  int to = call->b == rio_Builtin_toInt ? rio_TypeId_int
           : call->b == rio_Builtin_toFloat ? rio_TypeId_float
           : call->b == rio_Builtin_toBool ? rio_TypeId_bool
                                           : rio_TypeId_string;
  rio_needValue(vm, a);
  from = rio_valueType(a->type);
  ft = rio_type(vm, from);
  text = (to == rio_TypeId_int || to == rio_TypeId_float) && ft->elem == rio_TypeId_byte && (
    ft->kind == rio_TypeKind_slice || ft->kind == rio_TypeKind_builder ||
    ft->kind == rio_TypeKind_builderView
  );
  if (text && (n == 1 || (n == 2 && to == rio_TypeId_int))) {
    rio_parseCall(vm, call, to);
    return;
  }
  // Number arrays: element by element.
  if (n == 1 && (to == rio_TypeId_int || to == rio_TypeId_float)) {
    int m, e = rio_numbersIn(vm, from, &m);
    if (e == to) {
      rio_callResult(vm, call, *a);
      return;
    }
    if (e) {
      rio_mathElements(vm, call, to == rio_TypeId_float ? rio_Op_itof : rio_Op_ftoi, 0, to);
      return;
    }
  }
  if (n != 1) {
    rio_FAIL(
      , text ? "toInt takes a base or nothing, toFloat nothing" : "conversions take no arguments"
    );
  }
  r = *a;
  if (to == from) { // nothing to do
  } else if (to == rio_TypeId_string && from == rio_TypeId_blob) { // the same bytes, read-only
    r.type = rio_TypeId_string;
    r.access = rio_Access_readOnly;
  } else if (
    to == rio_TypeId_string && ft->elem == rio_TypeId_byte &&
    (
      ft->kind == rio_TypeKind_builder || ft->kind == rio_TypeKind_builderView ||
      ft->kind == rio_TypeKind_array
    )
  ) {
    rio_sliceWhole(vm, &r); // a byte builder's text, b[] (or a Blob[N]'s bytes): read-only
    if (rio_failed(vm)) return;
    r.type = rio_TypeId_string;
    r.access = rio_Access_readOnly;
  } else if (to == rio_TypeId_int && from == rio_TypeId_bool) {
    r.type = rio_TypeId_int;
  } else if (to == rio_TypeId_bool && from == rio_TypeId_int) {
    if (a->kind == rio_ExprKind_const) {
      r = rio_exprOf(rio_ExprKind_const, rio_TypeId_bool, a->value != 0);
    } else {
      s = rio_toSlot(vm, a, 1);
      c->freeSlot = call->freeAtStart;
      d = rio_allocSlots(vm, 1);
      rio_emit(vm, rio_Op_ne, d, s, rio_constSlot(vm, 0));
      r = rio_exprOf(rio_ExprKind_static, rio_TypeId_bool, d * 4);
    }
  // An enum is its Int.
  } else if (to == rio_TypeId_int && rio_type(vm, from)->kind == rio_TypeKind_enum) {
    r.type = rio_TypeId_int;
  } else if (
    (to == rio_TypeId_float && from == rio_TypeId_int) ||
    (to == rio_TypeId_int && from == rio_TypeId_float)
  ) {
    if (a->kind == rio_ExprKind_const) {
      rio_Val v;
      v.i = a->value;
      if (to == rio_TypeId_float) {
        v.f = (float)v.i;
      } else {
        v.i = rio_floatToInt(v.f);
      }
      r = rio_exprOf(rio_ExprKind_const, to, v.i);
    } else {
      s = rio_toSlot(vm, a, 1);
      c->freeSlot = call->freeAtStart;
      d = rio_allocSlots(vm, 1);
      rio_emit(vm, to == rio_TypeId_float ? rio_Op_itof : rio_Op_ftoi, d, s, 0);
      r = rio_exprOf(rio_ExprKind_static, to, d * 4);
    }
  } else {
    rio_FAIL(, "no such conversion");
  }
  rio_callResult(vm, call, r);
}

// r.len(): how many values (last - first + 1, or 0 when empty); r.has(i): is first <= i <= last.
static void rio_rangeCall(rio_Vm *vm, rio_PendingOp *call) {
  rio_Compiler *c = vm->compiler;
  rio_Expr *a = &c->values[call->valueBase], lo, hi;
  int f, l, d, has = call->b == rio_Builtin_rangeHas;
  if (rio_argCount(vm, call) != (has ? 2 : 1)) {
    rio_FAIL(, has ? "has takes one Int" : "len takes nothing");
  }
  rio_needValue(vm, a);
  lo = hi = *a;
  rio_offsetPlace(&hi, 4);
  lo.type = hi.type = rio_TypeId_int;
  f = rio_toSlot(vm, &lo, 0);
  l = rio_toSlot(vm, &hi, 0);
  if (has) {
    int i, t;
    rio_needValue(vm, a + 1);
    rio_coerce(vm, a + 1, rio_TypeId_int);
    if (rio_valueType(a[1].type) != rio_TypeId_int) rio_FAIL(, "has takes one Int");
    i = rio_toSlot(vm, a + 1, 1);
    t = rio_allocSlots(vm, 1);
    d = rio_allocSlots(vm, 1);
    rio_emit(vm, rio_Op_le, t, f, i);
    rio_emit(vm, rio_Op_le, d, i, l);
    rio_emit(vm, rio_Op_and, d, d, t);
    rio_callResult(vm, call, rio_exprOf(rio_ExprKind_static, rio_TypeId_bool, d * 4));
    return;
  }
  d = rio_allocSlots(vm, 1);
  rio_emit(vm, rio_Op_sub, d, l, f);
  rio_emit(vm, rio_Op_add, d, d, rio_constSlot(vm, 1));
  rio_emit(vm, rio_Op_imax, d, d, rio_constSlot(vm, 0));
  rio_callResult(vm, call, rio_exprOf(rio_ExprKind_static, rio_TypeId_int, d * 4));
}

// A Random's: r.next(), r.within(range), r.float(), r.chance(p), r.normal(mean, sd),
// r.weighted(weights), r.shuffle(xs), r.mix(n); Random.seeded(n). Each one instruction, rnd
// (random.h): its x what, a its result (shuffle: a constant, the element's size), b a slot holding
// the Random's address, c its arguments' first slot (two words: a range's, two Floats, a slice, in
// slots after each other).
static void rio_randomCall(rio_Vm *vm, rio_PendingOp *call) {
  rio_Compiler *c = vm->compiler;
  rio_Expr *a = &c->values[call->valueBase];
  int id = call->b, which = id - rio_Builtin_rndNext, n = rio_argCount(vm, call), addr,
    args = rio_constSlot(vm, 0), d, give = rio_TypeId_void;
  if (id == rio_Builtin_rndSeeded) { // Random.seeded(n): a new one, its state from n
    if (n != 1) rio_FAIL(, "Random.seeded takes one Int: its seed");
    rio_needValue(vm, a);
    rio_coerce(vm, a, rio_TypeId_int);
    if (rio_valueType(a->type) != rio_TypeId_int) {
      rio_FAIL(, "Random.seeded takes one Int: its seed");
    }
    args = rio_toSlot(vm, a, 1);
    d = rio_allocSlots(vm, 4);
    addr = rio_addrConst(vm, (uint32_t)d * 4, 16);
    rio_emit(vm, rio_Op_rnd, rio_constSlot(vm, 0), addr, args);
    vm->code[vm->codeLen - 1].x = rio_Rnd_seeded;
    rio_callResult(vm, call, rio_exprOf(rio_ExprKind_static, rio_TypeId_random, d * 4));
    return;
  }
  rio_needValue(vm, a);
  if (a->type != rio_TypeId_random) rio_FAIL(, "not a Random");
  rio_noteChange(vm, a); // each one changes it: its state moves on
  addr = rio_printOperand(vm, a); // a slot holding its address
  d = rio_allocSlots(vm, 1);
  switch (id) {
  case rio_Builtin_rndNext:
  case rio_Builtin_rndFloat: {
    if (n != 1) {
      rio_FAIL(, id == rio_Builtin_rndNext ? "next takes nothing" : "float takes nothing");
    }
    give = id == rio_Builtin_rndNext ? rio_TypeId_int : rio_TypeId_float;
    break;
  }
  case rio_Builtin_rndWithin: {
    rio_Expr lo, hi;
    if (n != 2) rio_FAIL(, "within takes one Range: r.within(1..=6)");
    rio_needValue(vm, a + 1);
    if (a[1].type != rio_TypeId_range) rio_FAIL(, "within takes one Range: r.within(1..=6)");
    lo = hi = a[1];
    rio_offsetPlace(&hi, 4);
    lo.type = hi.type = rio_TypeId_int;
    args = rio_allocSlots(vm, 2);
    rio_emit(vm, rio_Op_mov, args, rio_toSlot(vm, &lo, 0), 0);
    rio_emit(vm, rio_Op_mov, args + 1, rio_toSlot(vm, &hi, 0), 0);
    give = rio_TypeId_int;
    break;
  }
  case rio_Builtin_rndChance:
  case rio_Builtin_rndMix: {
    int t = id == rio_Builtin_rndChance ? rio_TypeId_float : rio_TypeId_int;
    if (n != 2) {
      rio_FAIL(
        , id == rio_Builtin_rndChance ? "chance takes one Float: how likely, 0 to 1" :
          "mix takes one Int"
      );
    }
    rio_needValue(vm, a + 1);
    rio_coerce(vm, a + 1, t);
    if (rio_valueType(a[1].type) != t) {
      rio_FAIL(
        , id == rio_Builtin_rndChance ? "chance takes one Float: how likely, 0 to 1" :
          "mix takes one Int"
      );
    }
    args = rio_toSlot(vm, a + 1, 1);
    if (id == rio_Builtin_rndChance) give = rio_TypeId_bool;
    break;
  }
  case rio_Builtin_rndNormal: {
    int k;
    if (n != 3) rio_FAIL(, "normal takes two Floats: its mean and its spread (standard deviation)");
    args = rio_allocSlots(vm, 2);
    for (k = 1; k <= 2; k++) {
      rio_needValue(vm, a + k);
      rio_coerce(vm, a + k, rio_TypeId_float);
      if (rio_valueType(a[k].type) != rio_TypeId_float) {
        rio_FAIL(, "normal takes two Floats: its mean and its spread (standard deviation)");
      }
      rio_emit(vm, rio_Op_mov, args + k - 1, rio_toSlot(vm, a + k, 1), 0);
    }
    give = rio_TypeId_float;
    break;
  }
  case rio_Builtin_rndWeighted:
  case rio_Builtin_rndShuffle: {
    rio_Type *t;
    if (n != 2) {
      rio_FAIL(
        , id == rio_Builtin_rndWeighted ? "weighted takes the weights: a []Float" :
          "shuffle takes what it shuffles: a slice (xs[])"
      );
    }
    rio_needValue(vm, a + 1);
    if (id == rio_Builtin_rndWeighted) rio_coerce(vm, a + 1, rio_sliceOf(vm, rio_TypeId_float));
    t = rio_type(vm, a[1].type);
    if (
      t->kind != rio_TypeKind_slice ||
      (id == rio_Builtin_rndWeighted && t->elem != rio_TypeId_float)
    ) {
      rio_FAIL(
        , id == rio_Builtin_rndWeighted ? "weighted takes the weights: a []Float" :
          "shuffle takes what it shuffles: a slice (xs[])"
      );
    }
    rio_noteChange(vm, a + 1);
    args = rio_toSlot2(vm, a + 1);
    // For shuffle, operand a is the element's size.
    if (id == rio_Builtin_rndShuffle) {
      d = rio_constSlot(vm, rio_type(vm, t->elem)->size);
    } else {
      give = rio_TypeId_int;
    }
    break;
  }
  }
  if (rio_failed(vm)) return;
  rio_emit(vm, rio_Op_rnd, d, addr, args);
  vm->code[vm->codeLen - 1].x = (uint8_t)which;
  if (give == rio_TypeId_void) {
    rio_callResult(vm, call, rio_exprOf(rio_ExprKind_void, rio_TypeId_void, 0));
  } else {
    rio_callResult(vm, call, rio_exprOf(rio_ExprKind_static, give, d * 4));
  }
}

// dbg(x): logs x as it's written, " =" and its value (as log does), and is x, so it drops into an
// expression: dbg(a + 1) * 2 logs "a + 1 = 4" and is 8. Its text, from the call's source: where its
// argument started (punAt) and its ')' (c), from the source's start; a run of spaces or lines one
// space; cut at 60 characters; "dbg" if the source it was in is gone (a long one, read in parts).
static void rio_dbgCall(rio_Vm *vm, rio_PendingOp *call) {
  rio_Compiler *c = vm->compiler;
  rio_Expr v, text;
  rio_PendingOp one = *call;
  char buf[2 * 60 + 8], raw[60 * 2];
  int n = 0, space = 0, keep = (int)c->freeSlot, got = -1;
  uint32_t from = (uint32_t)call->punAt, to = (uint32_t)call->c, at;
  const char *text0 = 0;
  if (rio_argCount(vm, call) != 1) rio_FAIL(, "dbg takes one value: dbg(x)");
  v = c->values[call->valueBase];
  if (v.type == rio_TypeId_void) rio_FAIL(, "dbg needs a value");
  // Log writes each value as it's worked out: dbg's line would land inside its.
  for (at = 0; at < (uint32_t)c->opCount; at++) {
    if (
      c->ops[at].kind == rio_Pending_call && c->ops[at].a == rio_ExprKind_builtin &&
      c->ops[at].b == rio_Builtin_log
    ) {
      rio_FAIL(, "dbg inside log: log shows the value already");
    }
  }
  if (to > from + sizeof raw) to = from + sizeof raw;
  if (from >= c->srcAt && to >= from && to - c->srcAt <= (uint32_t)(c->srcEnd - c->src)) {
    text0 = c->src + (from - c->srcAt), got = (int)(to - from);
  } else if (
    // Read in parts and the window has moved on: read again.
    to >= from && c->text.read && (got = c->text.read(c->text.readData, raw, from, to - from)) >= 0
  ) {
    text0 = raw;
  }
  if (text0) {
    for (at = 0; at < (uint32_t)got && n < 2 * 60; at++) {
      char ch = text0[at];
      if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
        space = n > 0;
        continue;
      }
      if (space) buf[n++] = ' ', space = 0;
      if (ch == '\\') buf[n++] = '\\'; // a backslash as written: rio_stringConst reads escapes
      buf[n++] = ch;
    }
  }
  if (!n) {
    memcpy(buf, "dbg", 3);
    n = 3;
  }
  if (n >= 2 * 60) {
    memcpy(buf + n, "...", 3);
    n += 3;
  }
  buf[n++] = ' ';
  buf[n++] = '=';
  text = rio_stringConst(vm, buf, n);
  if (rio_failed(vm)) return;
  rio_emitX(vm, rio_Op_logs, 0, rio_toSlot2(vm, &text));
  rio_pushResult(vm, v, v.tempStart); // its value, logged as log's second argument: after a space
  one.argCount = 1;
  rio_logArg(vm, &one);
  rio_emit(vm, rio_Op_loge, 0, 0, 0);
  c->freeSlot = (uint32_t)keep; // what it's in kept: it's the call's value
  rio_callResult(vm, call, v);
}

// A sort key's word in a sort descriptor (see sort.h): the key at bit offset bit in an item, of
// this type (bits: a bitfield's width, negative for a signed one, else 0). Returns 0, or why it
// can't be a key.
const char *rio_sortKeyWord(rio_Vm *vm, int type, int32_t bit, int bits, uint32_t *word) {
  rio_Type *t = rio_type(vm, type);
  int kind = rio_SortKey_int;
  if (type == rio_TypeId_bool) {
    return "a Bool doesn't sort: a key is an Int, Float, String, Blob or enum";
  }
  if (t->kind == rio_TypeKind_struct) return "this key is a struct: give its field to sort by";
  if (t->kind == rio_TypeKind_array) return "this key is an array: give its element to sort by";
  if (type == rio_TypeId_float) {
    kind = rio_SortKey_float;
  } else if (type == rio_TypeId_string || type == rio_TypeId_blob) {
    kind = rio_SortKey_bytes;
  } else if (type == rio_TypeId_byte) {
    kind = rio_SortKey_byte;
  } else if (type != rio_TypeId_int && t->kind != rio_TypeKind_enum) {
    return "this can't be a sort key: a key is an Int, Float, String, Blob or enum";
  }
  if (bit / 8 > 0xFFFF) return "this key is too far into the item (64 KB at most)";
  if (!bits) {
    *word = (uint32_t)bit / 8 | (uint32_t)kind << rio_SORT_KEY_KIND;
    return 0;
  }
  // A bitfield: its word's byte, its first bit in that word, and its width.
  *word = (uint32_t)(bit - bit % 32) / 8 | (uint32_t)(bit % 32) << rio_SORT_KEY_BIT_AT |
    (uint32_t)(bits < 0 ? -bits : bits) << rio_SORT_KEY_WIDTH |
    (uint32_t)(bits < 0 ? rio_SortKey_bits : kind) << rio_SORT_KEY_KIND;
  return 0;
}

// xs.sort(keys) and xs.argSort(indices, keys): one sort instruction, its descriptor in the
// constants (see sort.h). Each key was read as the call was (rio_sortKey in expr.c): a void type
// expression whose value is the key's word. With no keys, the items are their own key.
static void rio_sortCall(rio_Vm *vm, rio_PendingOp *call) {
  rio_Compiler *c = vm->compiler;
  rio_Expr *a = &c->values[call->valueBase];
  int first = call->b == rio_Builtin_argSort ? 2 : 1, n = rio_argCount(vm, call), k, items, order,
    elem;
  uint32_t d[2 + rio_SORT_MOST_KEYS];
  const char *why;
  rio_needValue(vm, a);
  if (a->type == rio_TypeId_string || (a->access & rio_Access_readOnly)) {
    rio_FAIL(, "can't sort this: it's read-only");
  }
  elem = rio_type(vm, a->type)->elem;
  if (rio_type(vm, elem)->kind == rio_TypeKind_param) {
    rio_FAIL(, "can't sort a T: its type is known only while running");
  }
  if (first == 2) {
    rio_Type *t;
    if (n < 2) rio_FAIL(, "argSort takes the indices it fills: xs.argSort(indices[])");
    rio_needValue(vm, a + 1);
    t = rio_type(vm, a[1].type);
    if (
      (t->kind != rio_TypeKind_slice && t->kind != rio_TypeKind_array) ||
      t->elem != rio_TypeId_int || (a[1].access & rio_Access_readOnly)
    ) {
      rio_FAIL(, "argSort's indices are a []Int it fills: xs.argSort(indices[])");
    }
  }
  if (n - first > rio_SORT_MOST_KEYS) rio_FAIL(, "a sort takes 8 keys at most");
  for (k = first; k < n; k++) {
    if (a[k].kind != rio_ExprKind_type || a[k].type != rio_TypeId_void) {
      rio_FAIL(
        , "a sort key is a path into the items: .field, [i] or .a.b[2]; > before one sorts it down"
      );
    }
    d[2 + k - first] = (uint32_t)a[k].value;
  }
  if (n == first) { // the items themselves
    int kind = rio_type(vm, elem)->kind;
    if (kind == rio_TypeKind_struct || kind == rio_TypeKind_array) {
      rio_FAIL(
        , kind == rio_TypeKind_struct ?
          "sorting structs takes keys: the fields to sort by, xs.sort(.a, .b)" :
          "sorting arrays takes keys: the elements to sort by, xs.sort([0])"
      );
    }
    why = rio_sortKeyWord(vm, elem, 0, 0, d + 2);
    if (why) rio_FAIL(, why);
    n++;
  }
  d[0] = rio_type(vm, elem)->size;
  d[1] = (uint32_t)(n - first);
  rio_noteChange(vm, first == 2 ? a + 1 : a); // what changes: the items, or argSort's indices
  items = rio_toSlot2(vm, a);
  order = first == 2 ? rio_toSlot2(vm, a + 1) : items;
  rio_emit(vm, rio_Op_sort, items, order, rio_findConsts(vm, d, n - first + 2, 0));
  vm->code[vm->codeLen - 1].x = (uint8_t)(first == 2);
  c->freeSlot = call->freeAtStart;
  rio_callResult(vm, call, rio_voidExpr());
}

void rio_finishBuiltinCall(rio_Vm *vm, rio_PendingOp *call) {
  int id = call->b;
  if (id == rio_Builtin_sort || id == rio_Builtin_argSort) {
    rio_sortCall(vm, call);
    return;
  }
  if (id >= rio_Builtin_rndNext && id <= rio_Builtin_rndSeeded) {
    rio_randomCall(vm, call);
    return;
  }
  if (
    call->argCount && ((id >= rio_Builtin_push && id <= rio_Builtin_print) ||
      id == rio_Builtin_pack || id == rio_Builtin_setInt)
  ) {
    // A method that may change its receiver.
    rio_noteChange(vm, &vm->compiler->values[call->valueBase]);
  }
  if (id == rio_Builtin_rangeLen || id == rio_Builtin_rangeHas) {
    rio_rangeCall(vm, call);
  } else if (id == rio_Builtin_min || id == rio_Builtin_max) {
    rio_minMaxCall(vm, call);
  } else if (id == rio_Builtin_clamp) {
    rio_clampCall(vm, call);
  } else if (id == rio_Builtin_assert) {
    rio_assertCall(vm, call);
  } else if (id == rio_Builtin_dbg) {
    rio_dbgCall(vm, call);
  } else if (id == rio_Builtin_format || id == rio_Builtin_print) {
    rio_finishFormat(vm, call);
  } else if (id == rio_Builtin_hexBlob) {
    rio_hexBlobCall(vm, call);
  } else if (id == rio_Builtin_sizeOf) {
    rio_sizeOfCall(vm, call);
  } else if (id == rio_Builtin_offsetOf || id == rio_Builtin_bitOffsetOf) {
    rio_offsetOfCall(vm, call);
  } else if (id >= rio_Builtin_fromInt) {
    rio_enumCall(vm, call);
  } else if (id >= rio_Builtin_toInt) {
    rio_convertCall(vm, call);
  } else if (id >= rio_Builtin_pack) {
    rio_bytesCall(vm, call);
  } else if (id >= rio_Builtin_push) {
    rio_listCall(vm, call);
  } else {
    rio_mathCall(vm, call);
  }
}

#endif
