// statements.c - statements, and the blocks they open: procs, if/else, loops and switches, each
// closed by its end. Blocks live on a stack (rio_Block) instead of in recursive calls. The rules:
// docs/spec/statements.md, and for procs, docs/spec/declarations.md.
#include "compiler.h"
#ifndef rio_NO_COMPILER

// ------------------------------------------------------------------ blocks and scopes

rio_Block *rio_pushBlock(rio_Vm *vm, int kind) {
  rio_Compiler *c = vm->compiler;
  rio_Block *b;
  if (c->blockCount >= (int)c->limits.blocks) {
    rio_FAIL_FULL(&c->blocks[0], rio_Table_blocks, "blocks nested too deep");
  }
  b = &c->blocks[c->blockCount++];
  if ((uint32_t)c->blockCount > c->high.blocks) c->high.blocks = (uint32_t)c->blockCount;
  memset(b, 0, sizeof *b); // made whole: its table's memory may be stale, as rio_newField says
  b->kind = (uint8_t)kind;
  b->flow = (uint8_t)((c->unreachable ? rio_Flow_startUnreachable : 0) | rio_Flow_branchesEnd);
  b->symCount = (uint16_t)c->symCount;
  b->nameBytes = (uint16_t)c->nameBytes;
  b->liveSlots = (uint16_t)c->liveSlots;
  b->a = b->b = b->breaks = b->continues = b->condJump = rio_NONE;
  b->knownAfter = 255;
  return b;
}

static rio_Block *rio_topBlock(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  return c->blockCount ? &c->blocks[c->blockCount - 1] : 0;
}

// A block's names end and its slots get reused, except any whose address was taken: a view of them
// may outlive the block, so they keep their memory (and their one type) for good.
void rio_endScope(rio_Vm *vm, const rio_Block *b) {
  rio_Compiler *c = vm->compiler;
  uint32_t s, top = b->liveSlots;
  for (s = b->liveSlots; s < c->liveSlots; s++) {
    if (rio_bitGet(c->exposed, s)) top = s + 1;
  }
  c->symCount = b->symCount;
  c->nameBytes = b->nameBytes;
  c->liveSlots = c->freeSlot = top;
}

// Reaching ends, for missing returns: the end of a branch (if, else, case), after which the next
// one starts as the block did.
static void rio_endBranch(rio_Compiler *c, rio_Block *b) {
  if (!c->unreachable) b->flow &= (uint8_t)~rio_Flow_branchesEnd;
  c->unreachable = (int16_t)(b->flow & rio_Flow_startUnreachable);
}

// After a block with branches: its end can't be reached if one of them always runs and none gets to
// its end.
static void rio_endBranches(rio_Compiler *c, rio_Block *b) {
  rio_endBranch(c, b);
  if ((b->flow & rio_Flow_complete) && (b->flow & rio_Flow_branchesEnd)) c->unreachable = 1;
}

// The open loop labeled name, innermost first, within this proc; -1 if none.
static int rio_findLabel(rio_Vm *vm, const char *name, int n) {
  rio_Compiler *c = vm->compiler;
  int i;
  for (i = c->blockCount - 1; i >= 0 && c->blocks[i].kind != rio_Block_proc; i--) {
    rio_Block *b = &c->blocks[i];
    if (b->kind >= rio_Block_loop && b->labelLen == n && !memcmp(b->label, name, (size_t)n)) {
      return i;
    }
  }
  return -1;
}

// An if or switch as a value (below).
static void rio_branchEnds(rio_Vm *vm, rio_Block *b);
static void rio_valueEnds(rio_Vm *vm, rio_Block *b);
static void rio_valueDone(rio_Vm *vm, int index);

// ------------------------------------------------------------------ if, case and else

// `if a` is short for a switch on conditions, `switch` then `case a`: the block is one (an if
// block, whose counter is 1 until its first case), and each case is tested in turn, the first true
// one run.

// A condition's test: a jump past the case when it's false, and any `is` narrowing for inside it.
static void rio_condition(rio_Vm *vm, rio_Block *b) {
  rio_Compiler *c = vm->compiler;
  rio_Expr e, cond;
  c->isTestCount = 0;
  b->knownBefore = b->knownCount;
  // If name := x: the name lives in this branch, and is tested.
  if (c->tok.kind == rio_Tok_id && c->peek.kind == rio_Tok_colonEq) {
    c->refTest = 1;
    rio_declareVar(vm);
    if (c->refTest > 1) { // a ?&T field: true when it isn't nil, its name the T's place inside
      b->a = (uint16_t)rio_emit(vm, rio_Op_jz, c->refTest - 2, 0, rio_NONE);
      c->refTest = 0;
      return;
    }
    c->refTest = 0;
    e = rio_symbolExpr(vm, c->symCount - 1);
    // The test's temporaries start here, as a parsed expression's do.
    e.tempStart = (uint16_t)c->freeSlot;
  } else {
    e = rio_parseExpr(vm);
  }
  rio_maybeTest(vm, &e, 1); // if x, for a maybe x: x is its value inside
  cond = e;
  b->a = (uint16_t)rio_jumpIfFalse(vm, &e);
  rio_narrowIsTests(vm, &cond, b);
}

// What the first n conditions being false says (if not x, if x == nil: x its value), for a branch
// after them, or for after the if.
static void rio_narrowKnown(rio_Vm *vm, const rio_Block *b, int n) {
  int i;
  for (i = 0; i < n && i < b->knownCount; i++) rio_narrow(vm, b->knownAt[i], b->knownMember[i], 0);
}

// A branch of an if ends: if it gets to its end, after the if is known only what the conditions
// before it said (knownAfter: of the first such branch; an else, or none, has them all).
static void rio_knownAfter(rio_Compiler *c, rio_Block *b, int isElse) {
  if (!c->unreachable && b->knownAfter == 255) {
    b->knownAfter = isElse ? b->knownCount : b->knownBefore;
  }
}

// The branch before ends: a jump from it to the end, and its failed test lands here.
static void rio_nextBranch(rio_Vm *vm, rio_Block *b) {
  rio_Compiler *c = vm->compiler;
  rio_next(vm);
  rio_endScope(vm, b);
  rio_knownAfter(c, b, 0);
  rio_endBranch(c, b);
  b->b = (uint16_t)rio_jumpListAdd(vm, b->b, rio_emit(vm, rio_Op_jmp, 0, 0, rio_NONE));
  rio_patchJumps(vm, b->a, rio_label(vm));
  rio_narrowKnown(vm, b, b->knownCount);
}

static void rio_ifStatement(rio_Vm *vm) {
  rio_Block *b;
  rio_next(vm);
  b = rio_pushBlock(vm, rio_Block_if);
  b->counter = 0;
  rio_condition(vm, b);
}

// switch with nothing after it: its cases are conditions.
static void rio_conditionSwitch(rio_Vm *vm) {
  rio_Block *b = rio_pushBlock(vm, rio_Block_if);
  b->counter = 1;
}

// case cond, in an if or a switch on conditions: tested when the cases before weren't true.
static void rio_conditionCase(rio_Vm *vm, rio_Block *b) {
  if (b->counter == 1) { // the first: nothing before it
    rio_next(vm);
    b->counter = 0;
  } else {
    rio_branchEnds(vm, b);
    rio_nextBranch(vm, b);
  }
  rio_condition(vm, b);
}

// A switch's else: what no case matched.
static void rio_switchElse(rio_Vm *vm, rio_Block *b);

// Else: what no condition before was true for.
static void rio_elseStatement(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  rio_Block *b = rio_topBlock(vm);
  if (b && b->kind == rio_Block_switch) {
    rio_switchElse(vm, b);
    return;
  }
  if (b && b->kind == rio_Block_else) rio_FAIL_AT_TOKEN(, "an if has one else, which comes last");
  if (!b || b->kind != rio_Block_if) rio_FAIL_AT_TOKEN(, "'else' without 'if'");
  if (b->counter == 1) rio_FAIL_AT_TOKEN(, "a switch's body starts with case");
  if (c->peek.kind == rio_Tok_if && !c->peek.newline) {
    rio_FAIL_AT_TOKEN(, "write case for another condition: if a ... case b ... else ... end");
  }
  rio_branchEnds(vm, b);
  rio_nextBranch(vm, b);
  b->kind = rio_Block_else;
  b->flow |= rio_Flow_complete;
  b->a = rio_NONE;
}

// ------------------------------------------------------------------ loops

// For x in xs, for x, i in xs: walks an element pointer up to the end, by the element's size
// (kept in limit + 1).
static void rio_forEach(
  rio_Vm *vm, rio_Block *b, rio_Expr *e, const char *name, int nameLen, const char *indexName,
  int indexLen, int pointer, int end, int index
) {
  rio_Compiler *c = vm->compiler;
  rio_Type *type;
  int s, size, sizeSlot, readOnly, indexType = rio_TypeId_int, local, fromParam, byAddr;
  rio_needValue(vm, e);
  type = rio_type(vm, e->type);
  // What reading through the element may view.
  local = type->kind == rio_TypeKind_array && rio_isViewKind(rio_type(vm, type->elem)->kind) ?
    e->localView : rio_isLocalView(vm, e);
  fromParam = e->fromParam;
  byAddr = e->byAddr;
  if (type->kind == rio_TypeKind_builder) rio_noteChange(vm, e); // its elements, through a view
  // A builder's loop walks the elements there when the loop starts.
  if (type->kind == rio_TypeKind_builder || type->kind == rio_TypeKind_builderView) {
    int builder = rio_toSlot3(vm, e), view = rio_allocSlots(vm, 2);
    rio_emit(vm, rio_Op_lview, view, builder, 0);
    *e = rio_exprOf(rio_ExprKind_static, rio_sliceOf(vm, type->elem), view * 4);
    type = rio_type(vm, e->type);
  }
  if (type->kind != rio_TypeKind_array && type->kind != rio_TypeKind_slice) {
    rio_FAIL(, "for needs a range, array, slice or builder");
  }
  if (type->kind == rio_TypeKind_array && rio_isTemp(vm, e)) {
    rio_FAIL(, "a computed array has no home to view: store it in a variable first");
  }
  size = (int)rio_type(vm, type->elem)->size;
  // A []T's element size is known only while running.
  sizeSlot = rio_type(vm, type->elem)->kind == rio_TypeKind_param ?
    rio_typeSizeSlot(vm, type->elem) :
    rio_constSlot(vm, size);
  readOnly = e->access || e->type == rio_TypeId_string;
  // For v, d in counts: d is the enum.
  if (type->kind == rio_TypeKind_array && type->firstField) indexType = type->firstField;
  s = rio_toSlot2(vm, e);
  rio_emit(vm, rio_Op_mov, pointer, s, 0);
  if (size != 1) { // end = address + length * size
    rio_emit(vm, rio_Op_mul, end, s + 1, sizeSlot);
    rio_emit(vm, rio_Op_add, end, s, end);
  } else {
    rio_emit(vm, rio_Op_add, end, s, s + 1);
  }
  rio_emit(vm, rio_Op_mov, end + 1, sizeSlot, 0);
  if (indexName) rio_emit(vm, rio_Op_mov, index, rio_constSlot(vm, 0), 0);
  c->freeSlot = c->liveSlots;
  if (c->curProc >= 0) {
    rio_markLocalView(vm, (uint32_t)pointer * 4, 1, local);
    rio_markParamView(vm, (uint32_t)pointer * 4, 1, fromParam);
    // An array's element is still the array's memory.
    rio_byAddrRef(vm, pointer, byAddr && type->kind == rio_TypeKind_array);
  }
  rio_addSymbol(
    vm, name, nameLen, readOnly ? rio_SymKind_readOnlyRef : rio_SymKind_ref, type->elem, pointer
  );
  if (indexName) rio_addSymbol(vm, indexName, indexLen, rio_SymKind_var, indexType, index * 4);
  b->kind = rio_Block_each;
  b->counter = (uint16_t)pointer;
  b->limit = (uint16_t)end;
  b->b = (uint16_t)index;
  // The loop is tested at its bottom: skip it all when empty.
  b->breaks = (uint16_t)rio_emit(vm, rio_Op_jle, end, pointer, rio_NONE);
  b->a = (uint16_t)rio_label(vm);
}

// For x in it, for x, i in it: it is a struct with a method next() -> ?T, called before each turn;
// the loop ends at its first nil, and x is its value. A variable (or a field, or what a &T reaches)
// is stepped in place, so after a break it carries on where it stopped; anything else, such as a
// literal or a call's result, is kept for the loop. i counts the turns from 0.
static void rio_forNext(
  rio_Vm *vm, rio_Block *b, rio_Expr *e, const char *name, int nameLen, const char *indexName,
  int indexLen, int index
) {
  rio_Compiler *c = vm->compiler;
  int type = rio_valueType(e->type), k, addr, res, i;
  rio_ProcDef *p;
  rio_Type *maybeType;
  int local, from; // what a view it returns may view: what self does
  rio_needValue(vm, e);
  if ((k = rio_lookupMethod(vm, type, "next", 4)) < 0) {
    rio_FAIL(, "for needs a range, array, slice or builder, or a struct with next() -> ?T");
  }
  p = &c->procDefs[c->syms[k].value];
  if (!p->defined) rio_FAIL(, "recursion is not allowed");
  maybeType = rio_type(vm, p->resultType);
  if (
    p->isStatic || p->resultType == rio_TypeId_void || maybeType->kind != rio_TypeKind_union ||
    !maybeType->elem
  ) {
    rio_FAIL(, "a loop's next returns a maybe: next :: proc() -> ?T");
  }
  if (p->paramCount - 1 > p->optional) {
    rio_FAIL(, "a loop calls next with nothing: its parameters are optional, or none");
  }
  // Not a place it can step: it gets a copy of its own, for the loop.
  if (rio_isTemp(vm, e) || e->access) {
    rio_Expr held = rio_exprOf(
      rio_ExprKind_static, type, rio_allocSlots(vm, rio_typeWords(vm, type)) * 4
    );
    rio_store(vm, &held, e);
    *e = held;
  }
  rio_noteChange(vm, e); // stepped in place
  local = from = 0;
  rio_placeMarks(vm, e, &local, &from);
  addr = rio_allocSlots(vm, 1); // where it is, kept: each turn passes it as self
  rio_emit(vm, rio_Op_mov, addr, rio_toAddrSlot(vm, e), 0);
  res = rio_allocSlots(vm, rio_typeWords(vm, p->resultType));
  if (indexName) rio_emit(vm, rio_Op_mov, index, rio_constSlot(vm, 0), 0);
  c->liveSlots = c->freeSlot;
  b->a = (uint16_t)rio_label(vm);
  rio_emit(vm, rio_Op_mov, (int)(c->params[p->firstParam].addr / 4), addr, 0);
  for (i = 1; i < p->paramCount; i++) { // its optional parameters: zero
    rio_Param *param = &c->params[p->firstParam + i];
    int w, words = rio_typeWords(vm, param->type);
    if (rio_byAddressParam(vm, param)) { // by address: the address of zeroed room
      uint32_t room = rio_bigRoom(vm, rio_type(vm, param->type)->size);
      rio_emit(
        vm, rio_Op_zero, rio_addrConst(vm, room, rio_type(vm, param->type)->size),
        (int)(rio_type(vm, param->type)->size & 0xFFFF),
        (int)(rio_type(vm, param->type)->size >> 16)
      );
      rio_emit(
        vm, rio_Op_mov, (int)(param->addr / 4),
        rio_addrConst(vm, room, rio_type(vm, param->type)->size), 0
      );
      continue;
    }
    for (w = 0; w < words; w++) {
      rio_emit(vm, rio_Op_mov, (int)(param->addr / 4) + w, rio_constSlot(vm, 0), 0);
    }
  }
  // A result by address is filled in right there.
  if (rio_byAddress(maybeType)) {
    rio_emit(
      vm, rio_Op_mov, (int)(p->resultAt / 4), rio_addrConst(vm, (uint32_t)res * 4, maybeType->size),
      0
    );
  }
  rio_noteCall(vm, (int)(p - c->procDefs));
  rio_emit(vm, rio_Op_call, 0, 0, (uint16_t)(p - c->procDefs)); // by its number
  if (p->callsValues) rio_callsValues(vm);
  { // its result, copied out (the next call would overwrite it): nil ends the loop
    rio_Expr src = rio_exprOf(rio_ExprKind_static, p->resultType, (int32_t)p->resultAt),
      dst = rio_exprOf(rio_ExprKind_static, p->resultType, res * 4);
    if (!rio_byAddress(maybeType)) rio_store(vm, &dst, &src);
    rio_resultMarks(vm, &dst, local, from);
  }
  b->kind = rio_Block_next;
  b->b = (uint16_t)index;
  b->breaks = (uint16_t)rio_emit(vm, rio_Op_jz, res, 0, rio_NONE);
  rio_addSymbol(vm, name, nameLen, rio_SymKind_var, maybeType->elem, (res + 1) * 4);
  if (indexName) rio_addSymbol(vm, indexName, indexLen, rio_SymKind_var, rio_TypeId_int, index * 4);
}

// The loop over [counter, limit), both stored already: name is the counter, of type (an Int, or an
// enum).
static void rio_countUp(
  rio_Vm *vm, rio_Block *b, const char *name, int nameLen, int type, int counter, int limit
) {
  rio_addSymbol(vm, name, nameLen, rio_SymKind_var, type, counter * 4);
  b->counter = (uint16_t)counter;
  b->limit = (uint16_t)limit;
  b->breaks = (uint16_t)rio_emit(vm, rio_Op_jle, limit, counter, rio_NONE);
  b->a = (uint16_t)rio_label(vm);
}

// For d in Enum, for d, i in Enum: its values, 0 to n - 1, in order (i: the same, as an Int).
static void rio_forEnum(
  rio_Vm *vm, rio_Block *b, int type, const char *name, int nameLen, const char *indexName,
  int indexLen, int counter, int limit
) {
  rio_emit(vm, rio_Op_mov, counter, rio_constSlot(vm, 0), 0);
  rio_emit(vm, rio_Op_mov, limit, rio_constSlot(vm, rio_type(vm, type)->fieldCount), 0);
  vm->compiler->freeSlot = vm->compiler->liveSlots;
  if (indexName) {
    rio_addSymbol(vm, indexName, indexLen, rio_SymKind_var, rio_TypeId_int, counter * 4);
  }
  rio_countUp(vm, b, name, nameLen, type, counter, limit);
}

// Is the next word by (for x in r by 2: a contextual keyword, only there).
static int rio_isBy(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  return (
    c->tok.kind == rio_Tok_id && !c->tok.newline && c->tok.len == 2 && !memcmp(c->tok.text, "by", 2)
  );
}

// For x in r, for x in r by step (r: its first and last, in slots first and last): up from first by
// a positive step, down from last by a negative one, never past the other end. A constant step is
// checked now; another, once as the loop starts (0 is a runtime error). The counter is in counter,
// the end and step in limit.
static void rio_forStepped(
  rio_Vm *vm, rio_Block *b, const char *name, int nameLen, int first, int last, int counter,
  int limit
) {
  rio_Compiler *c = vm->compiler;
  int constStep = 1, stepSlot = 0, skip, empty;
  if (rio_isBy(vm)) {
    rio_Expr step;
    rio_next(vm);
    step = rio_parseExpr(vm);
    rio_needValue(vm, &step);
    rio_coerce(vm, &step, rio_TypeId_int);
    if (rio_valueType(step.type) != rio_TypeId_int) rio_FAIL(, "a loop's step is an Int");
    if (step.kind == rio_ExprKind_const) {
      constStep = step.value;
      if (!constStep) rio_FAIL(, "a loop's step can't be 0");
    } else {
      constStep = 0;
      stepSlot = rio_toSlot(vm, &step, 1);
    }
  }
  empty = rio_emit(vm, rio_Op_jlt, last, first, rio_NONE); // last before first: nothing
  if (constStep) { // the end first: the counter's slot may hold first
    rio_emit(vm, rio_Op_mov, limit, constStep > 0 ? last : first, 0);
    rio_emit(vm, rio_Op_mov, counter, constStep > 0 ? first : last, 0);
    rio_emit(vm, rio_Op_mov, limit + 1, rio_constSlot(vm, (uint32_t)constStep), 0);
  } else {
    rio_Expr why = rio_stringConst(vm, "a loop's step is 0", 18);
    int swap;
    rio_emit(vm, rio_Op_mov, limit + 1, stepSlot, 0);
    skip = rio_emit(vm, rio_Op_jnz, limit + 1, 0, rio_NONE);
    rio_emit(vm, rio_Op_fail, rio_toSlot2(vm, &why), 0, 0);
    vm->code[vm->codeLen - 1].x = 1;
    rio_patchJumps(vm, skip, rio_label(vm));
    rio_emit(vm, rio_Op_mov, limit, last, 0);
    rio_emit(vm, rio_Op_mov, counter, first, 0);
    // A negative step starts from last.
    skip = rio_emit(vm, rio_Op_jle, rio_constSlot(vm, 0), limit + 1, rio_NONE);
    swap = rio_allocSlots(vm, 1);
    rio_emit(vm, rio_Op_mov, swap, counter, 0);
    rio_emit(vm, rio_Op_mov, counter, limit, 0);
    rio_emit(vm, rio_Op_mov, limit, swap, 0);
    rio_patchJumps(vm, skip, rio_label(vm));
  }
  c->freeSlot = c->liveSlots;
  rio_addSymbol(vm, name, nameLen, rio_SymKind_var, rio_TypeId_int, counter * 4);
  b->counter = (uint16_t)counter;
  b->limit = (uint16_t)limit;
  b->b = 1; // stepped: it ends with forby
  b->breaks = (uint16_t)empty;
  b->a = (uint16_t)rio_label(vm);
}

// For x in a..<b, for x in a..=b (and by: stepped).
static void rio_forRange(
  rio_Vm *vm, rio_Block *b, rio_Expr *e, const char *name, int nameLen, int counter, int limit
) {
  rio_Compiler *c = vm->compiler;
  rio_Expr dst = rio_exprOf(rio_ExprKind_static, rio_TypeId_int, counter * 4);
  int inclusive;
  rio_store(vm, &dst, e);
  c->freeSlot = c->liveSlots;
  inclusive = c->tok.kind == rio_Tok_rangeIncl;
  rio_next(vm);
  *e = rio_parseExpr(vm);
  if (rio_isBy(vm)) { // stepped: its last, then the step
    if (!inclusive) {
      rio_Expr one = rio_exprOf(rio_ExprKind_const, rio_TypeId_int, 1);
      one.tempStart = (uint16_t)c->freeSlot;
      rio_binaryOp(vm, '-', e, &one);
    }
    if (rio_valueType(e->type) != rio_TypeId_int) rio_FAIL(, "a range is of Ints");
    rio_forStepped(vm, b, name, nameLen, counter, rio_toSlot(vm, e, 1), counter, limit);
    return;
  }
  if (inclusive) { // a..=b is a..<b + 1
    rio_Expr one = rio_exprOf(rio_ExprKind_const, rio_TypeId_int, 1);
    one.tempStart = (uint16_t)c->freeSlot;
    rio_binaryOp(vm, '+', e, &one);
  }
  dst = rio_exprOf(rio_ExprKind_static, rio_TypeId_int, limit * 4);
  rio_store(vm, &dst, e);
  c->freeSlot = c->liveSlots;
  rio_countUp(vm, b, name, nameLen, rio_TypeId_int, counter, limit);
}

// For x in ..., for x, i in ...: a range, or the elements of a sequence (or an enum's values).
static void rio_forIn(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  const char *name = rio_keep(vm, c->tok.text, c->tok.len), *indexName = 0;
  int nameLen = c->tok.len, indexLen = 0, counter, limit, index = rio_NONE;
  rio_Block *b;
  rio_Expr e;
  if (nameLen == 1 && name[0] == '_') nameLen = 0; // for _ in ...: no name (one no lookup finds)
  rio_next(vm);
  if (c->tok.kind == ',') {
    rio_next(vm);
    if (c->tok.kind != rio_Tok_id) rio_FAIL_AT_TOKEN(, "index name expected");
    indexName = rio_keep(vm, c->tok.text, c->tok.len);
    indexLen = c->tok.len == 1 && indexName[0] == '_' ? 0 : c->tok.len;
    rio_next(vm);
  }
  if (c->tok.kind != rio_Tok_in) rio_FAIL_AT_TOKEN(, "'in' expected");
  rio_next(vm);
  b = rio_pushBlock(vm, rio_Block_for);
  c->freeSlot = c->liveSlots;
  counter = rio_allocSlots(vm, 1);
  limit = rio_allocSlots(vm, 2);
  if (indexName) index = rio_allocSlots(vm, 1);
  c->liveSlots = c->freeSlot;
  {
    int stops = c->rangeStops;
    c->rangeStops = 1; // a..<b here is the loop's: read below
    e = rio_parseExpr(vm);
    c->rangeStops = stops;
  }
  // For x in r, r a range value.
  if (
    e.type == rio_TypeId_range && c->tok.kind != rio_Tok_rangeExcl &&
    c->tok.kind != rio_Tok_rangeIncl
  ) {
    rio_Expr hi = e;
    int first;
    if (indexName) rio_FAIL(, "a range loop has no index: its variable is the index");
    rio_needValue(vm, &e);
    hi = e;
    rio_offsetPlace(&hi, 4);
    e.type = hi.type = rio_TypeId_int;
    first = rio_toSlot(vm, &e, 0);
    rio_forStepped(vm, b, name, nameLen, first, rio_toSlot(vm, &hi, 0), counter, limit);
    return;
  }
  if (rio_isBy(vm)) rio_FAIL_AT_TOKEN(, "by steps a range: for i in a..<b by 2");
  // For d in Enum: its values, in order.
  if (e.kind == rio_ExprKind_type && rio_type(vm, e.type)->kind == rio_TypeKind_enum) {
    rio_forEnum(vm, b, e.type, name, nameLen, indexName, indexLen, counter, limit);
    return;
  }
  if (c->tok.kind != rio_Tok_rangeExcl && c->tok.kind != rio_Tok_rangeIncl) {
    // For x in it: it.next().
    if (
      e.kind != rio_ExprKind_type &&
      rio_type(vm, rio_valueType(e.type))->kind == rio_TypeKind_struct
    ) {
      rio_forNext(vm, b, &e, name, nameLen, indexName, indexLen, index);
    } else {
      rio_forEach(vm, b, &e, name, nameLen, indexName, indexLen, counter, limit, index);
    }
    return;
  }
  if (indexName) rio_FAIL(, "a range loop has no index: its variable is the index");
  rio_forRange(vm, b, &e, name, nameLen, counter, limit);
}

// For (forever), for cond (while), or for ... in.
static void rio_forStatement(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  rio_Block *b;
  rio_next(vm);
  if (c->tok.newline || c->tok.kind == rio_Tok_end || c->tok.kind == rio_Tok_do) {
    b = rio_pushBlock(vm, rio_Block_loop);
    b->a = (uint16_t)rio_label(vm);
  } else if (c->tok.kind == rio_Tok_id && (c->peek.kind == rio_Tok_in || c->peek.kind == ',')) {
    rio_forIn(vm);
  } else if (c->tok.kind == '&' && c->peek.kind == rio_Tok_id) {
    // for &x in xs: what for x in xs already is.
    rio_FAIL_AT_TOKEN(
      , "for x in xs gives the elements themselves (changing x changes xs): drop the &"
    );
  } else {
    // The condition is tested at the top; its end may move it to the bottom (rio_endLoop).
    int top = rio_label(vm), jump;
    rio_Expr e = rio_parseExpr(vm);
    jump = rio_jumpIfFalse(vm, &e);
    b = rio_pushBlock(vm, rio_Block_loop);
    b->a = (uint16_t)top;
    b->breaks = b->condJump = (uint16_t)jump;
  }
}

// The end of a for or while loop: jump back to the top. A while loop whose condition is short and
// simple is rotated instead: the condition is repeated at the bottom, inverted, jumping back into
// the body, so each iteration takes one branch instead of two.
static void rio_endLoop(rio_Vm *vm, rio_Block *b) {
  rio_Compiler *c = vm->compiler;
  int n, condJump = b->condJump;
  int rotate = condJump != rio_NONE && vm->code[condJump].op != rio_Op_jmp && condJump - b->a <= 24;
  for (n = b->a; rotate && n < condJump; n++) {
    if (rio_isJump(vm->code[n].op)) rotate = 0;
  }
  if (rotate) {
    rio_patchJumps(vm, b->continues, rio_label(vm));
    c->lineOverride = rio_compiledLine(vm, b->a); // the copy keeps the condition's line
    for (n = b->a; n <= condJump; n++) {
      rio_Instr in = vm->code[n];
      rio_emit(vm, in.op, in.a, in.b, in.c);
      vm->code[vm->codeLen - 1].x = in.x;
    }
    c->lineOverride = 0;
    rio_invertJump(&vm->code[vm->codeLen - 1]);
    vm->code[vm->codeLen - 1].c = (uint16_t)(condJump + 1);
  } else {
    rio_patchJumps(vm, b->continues, b->a);
    rio_emit(vm, rio_Op_jmp, 0, 0, b->a);
  }
}

// ------------------------------------------------------------------ the end of a proc's body

// What code made instruction op, said plainly, as why it can't be native. The error gives the
// line with it.
static const char *rio_nativeWhat(int op) {
  switch (op) {
  case rio_Op_calli:
  case rio_Op_getret:
    return "native proc: this can't be native code: "
      "a proc value called (call a native proc by its name)";
  case rio_Op_seq:
  case rio_Op_sne:
  case rio_Op_scmp:
  case rio_Op_slice:
  case rio_Op_lview:
    return "native proc: this can't be native code: strings or slices compared or cut";
  case rio_Op_pusha:
  case rio_Op_pushs:
  case rio_Op_pusht:
  case rio_Op_pushv:
  case rio_Op_pushf:
  case rio_Op_popa:
  case rio_Op_lrem:
  case rio_Op_lswap:
  case rio_Op_lidx:
    return "native proc: this can't be native code: "
      "a list or builder grown or shrunk (push, pop, remove)";
  case rio_Op_bpack:
  case rio_Op_geti:
  case rio_Op_seti:
  case rio_Op_bchk:
  case rio_Op_pnum:
    return "native proc: this can't be native code: a Blob packed, unpacked or printed into";
  case rio_Op_enumck:
  case rio_Op_enumname: return "native proc: this can't be native code: an enum checked or named";
  case rio_Op_fail:
  case rio_Op_halt: return "native proc: this can't be native code: an assert or a stop";
  case rio_Op_ffi: return "native proc: this can't be native code: a host proc called";
  case rio_Op_forby:
    return "native proc: this can't be native code: a for with by (step it in a while loop)";
  }
  return "native proc: this can't be native code "
    "(strings, builders, unions and proc values can't yet)";
}

// Why a proc can't be native code, if it can't. name :: native proc is checked as it's compiled,
// on every machine, by the JIT's own rules, so it's the same everywhere. The code is [first, last],
// in the compiler's form, and calls only procs declared native (isNative). Returns 0 if it can be
// native, else what to say, and where in *at.
static const char *rio_nativeWhyNot(
  const rio_Instr *code, uint32_t first, uint32_t last, int (*isNative)(void *ctx, uint32_t proc),
  void *ctx, uint32_t *at
) {
  uint32_t pc;
  if (last - first + 1 > rio_JIT_MAX_LEN) {
    *at = first;
    return "native proc: too long for native code (1024 instructions at most): split it";
  }
  for (pc = first; pc <= last; pc++) {
    int op = code[pc].op;
    *at = pc;
    if (!rio_jitSupports(op)) return rio_nativeWhat(op); // what it is; *at gives its line
    if (op == rio_Op_call && !isNative(ctx, code[pc].c)) {
      return "native proc: it calls a proc that isn't native (declare it a native proc too)";
    }
    if (
      (op == rio_Op_ldw || op == rio_Op_ldb || op == rio_Op_stw || op == rio_Op_stb ||
        op == rio_Op_ldw2 || op == rio_Op_stw2) && code[pc].c >= 4088
    ) {
      return "native proc: a field this far into a value can't be reached in native code";
    }
    if (rio_hasData(op)) {
      if (pc + 1 > last || (rio_isIndexed(op) && code[pc + 1].a >= 4096)) {
        return "native proc: elements this big can't be reached in native code";
      }
      pc++;
    }
  }
  return 0;
}

// A native proc's body held out of the code, for its machine code (made once the program's
// finished: rio_finish), its lines with it; in the code, its entry only: rio_Op_jit k, which runs
// the machine code, and the ret it returns to. Both passes alike (the survey counts the bodies'
// room and the scratch making their machine code takes: limits.native); the counting one keeps
// nothing.
static void rio_holdNative(rio_Vm *vm, int k) {
  rio_Compiler *c = vm->compiler;
  rio_ProcDef *p = &c->procDefs[k];
  rio_NativeBody header;
  uint32_t n = (uint32_t)p->end - p->entry, lines = 0, bytes, pc, scratch;
  uint16_t entry[2];
  uint8_t *to = c->nativeBodies + c->nativeUsed;
  if (c->nativeCount >= rio_JIT_MOST) {
    rio_failAt(
      vm, (int)rio_compiledLine(vm, p->entry), 1, 0,
      "native proc: too many native procs (255 at most)"
    );
    return;
  }
  // Its lines: the newest, at the table's bottom.
  for (pc = c->poolCap; pc < c->lineTableTop; pc += 4, lines++) {
    memcpy(entry, c->pool + pc, 4);
    if (entry[0] < p->entry) break;
  }
  bytes = ((uint32_t)sizeof header + n * (uint32_t)sizeof(rio_Instr) + lines * 4u + 3u) & ~3u;
  scratch = rio_jitScratch(n, rio_jitFixes(vm->code + p->entry, n));
  if (scratch > c->nativeScratch) c->nativeScratch = scratch;
  if (!c->counting) {
    // The counting pass counted them.
    if (c->nativeUsed + bytes + c->nativeScratch > c->limits.native) {
      rio_FAIL(, "survey: the native procs' room");
    }
    header.proc = (uint16_t)k;
    header.native = (uint16_t)c->nativeCount;
    header.instrs = (uint16_t)n;
    header.lines = (uint16_t)lines;
    header.firstLine = (uint16_t)rio_compiledLine(vm, p->entry);
    header.pad = 0;
    memcpy(to, &header, sizeof header);
    to += sizeof header;
    memcpy(to, vm->code + p->entry, n * sizeof(rio_Instr));
    for (pc = 0; pc < n; pc++) { // its jumps from its start
      rio_Instr *in = (rio_Instr *)(void *)(to + pc * sizeof(rio_Instr));
      if (rio_isJump(in->op)) in->c = (uint16_t)(in->c - p->entry);
      if (rio_hasData(in->op)) pc++;
    }
    to += n * sizeof(rio_Instr);
    for (pc = 0; pc < lines; pc++) {
      memcpy(entry, c->pool + c->poolCap + pc * 4, 4);
      entry[0] = (uint16_t)(entry[0] - p->entry);
      memcpy(to + pc * 4, entry, 4);
    }
    p->heldNative = 1;
  }
  c->nativeUsed += bytes;
  c->lineCount -= lines; // its lines out of the table, and its code out of the code
  c->poolCap += lines * 4;
  vm->codeLen = p->entry;
  c->lastLine = 0xFFFFFFFFu; // the entry's line noted afresh
  rio_label(vm); // nothing fuses with what was before the body
  rio_emit(vm, rio_Op_jit, (int)c->nativeCount++, 0, 0);
  rio_emit(vm, rio_Op_ret, 0, 0, 0);
  p->end = (uint16_t)vm->codeLen;
}

// Is proc k declared native? A native proc calls only native procs.
static int rio_procIsNative(void *c, uint32_t k) {
  return ((rio_Compiler *)c)->procDefs[k].wantsNative;
}

static void rio_endProc(rio_Vm *vm, rio_Block *b) {
  rio_Compiler *c = vm->compiler;
  rio_ProcDef *p = &c->procDefs[b->b];
  c->unreachable = 0;
  // Nothing calls it: its code is dropped now, and its room is the next code's. A callback is kept,
  // since it may be a value.
  if (rio_uncalled(vm, b->b) && !p->usedAsValue) {
    uint16_t entry[2];
    vm->codeLen = p->entry;
    // Its lines too: the newest, at the table's bottom.
    for (; c->lineCount && c->poolCap < c->lineTableTop; c->lineCount--, c->poolCap += 4) {
      memcpy(entry, c->pool + c->poolCap, 4);
      if (entry[0] < p->entry) break;
    }
    c->lastLine = 0xFFFFFFFFu; // the next code's line noted afresh
  } else {
    rio_emit(vm, rio_Op_ret, 0, 0, 0);
  }
  p->defined = 1;
  p->end = (uint16_t)vm->codeLen;
  p->frameEnd = (uint16_t)c->slotHigh;
  // name :: native proc: native code it can be, or why not.
  if (p->wantsNative && p->end > p->entry && !rio_failed(vm)) {
    uint32_t at;
    const char *why = rio_nativeWhyNot(
      vm->code, p->entry, (uint32_t)p->end - 1u, rio_procIsNative, c, &at
    );
    if (why) {
      rio_failAt(vm, (int)rio_compiledLine(vm, at), 1, 0, why);
      return;
    }
    if (vm->native && !vm->inRepl && !vm->checking) rio_holdNative(vm, b->b);
  }
  rio_surveyEnd(vm, b->b);
  // Its code packed and out of the array: plans/packed-procs.md.
  if (c->packing && p->end > p->entry && !rio_failed(vm)) {
    rio_packProc(vm, b->b, b->a);
    // The jump around it, if it stayed.
    if (b->a < vm->codeLen) {
      rio_patchJumps(vm, b->a, rio_label(vm));
    } else {
      rio_label(vm);
    }
  } else {
    // Its code, packed in place: nothing reads it again, nor fuses with it.
    if (c->counting && p->end > p->entry && !rio_failed(vm)) rio_surveyUnits(vm, b->b);
    rio_patchJumps(vm, b->a, rio_label(vm));
  }
  c->curProc = -1;
  c->roomCount = c->byAddrRefCount = 0; // its rooms are its own
  c->symCount = b->symCount;
  c->nameBytes = b->nameBytes;
  c->liveSlots = c->freeSlot = c->slotHigh;
  c->blockCount--;
}

// The end of the proc being compiled, which host.c's checks make without an `end`.
void rio_finishProc(rio_Vm *vm) { rio_endProc(vm, rio_topBlock(vm)); }

static void rio_endSwitch(rio_Vm *vm, rio_Block *b);

// The end of the innermost block, at its end (or, for a one-line block, where its end would be:
// line and col, for a missing return).
static void rio_endBlock(rio_Vm *vm, int line, int col) {
  rio_Compiler *c = vm->compiler;
  rio_Block *b = rio_topBlock(vm);
  int value = b->value;
  if (value) rio_valueEnds(vm, b);
  if (b->kind == rio_Block_switch) {
    rio_endSwitch(vm, b);
    rio_endScope(vm, b);
    c->blockCount--;
    if (value) rio_valueDone(vm, value - 1);
    return;
  }
  if (b->kind == rio_Block_proc) {
    if (c->procDefs[b->b].resultType != rio_TypeId_void && !c->unreachable) {
      rio_failAt(vm, line, col, 3, "missing return: a proc with a result returns on every path");
      return;
    }
    rio_endProc(vm, b);
    return;
  }
  if (b->kind == rio_Block_loop) {
    rio_endLoop(vm, b);
  } else if (b->kind == rio_Block_for) {
    rio_patchJumps(vm, b->continues, rio_label(vm));
    rio_emit(vm, b->b == 1 ? rio_Op_forby : rio_Op_fori, b->counter, b->limit, b->a);
  } else if (b->kind == rio_Block_each) {
    rio_patchJumps(vm, b->continues, rio_label(vm));
    if (b->b != rio_NONE) rio_emit(vm, rio_Op_add, b->b, b->b, rio_constSlot(vm, 1)); // the index
    rio_emit(vm, rio_Op_each, b->counter, b->limit, b->a);
  } else if (b->kind == rio_Block_next) {
    rio_patchJumps(vm, b->continues, rio_label(vm));
    if (b->b != rio_NONE) rio_emit(vm, rio_Op_add, b->b, b->b, rio_constSlot(vm, 1)); // the index
    rio_emit(vm, rio_Op_jmp, 0, 0, b->a);
  } else { // if/else: the earlier branches' jumps to the end
    rio_knownAfter(c, b, b->kind == rio_Block_else);
    // No else: when no condition was true.
    if (b->knownAfter == 255) b->knownAfter = b->knownCount;
    rio_patchJumps(vm, b->b, rio_label(vm));
  }
  rio_patchJumps(vm, b->kind >= rio_Block_loop ? b->breaks : b->a, rio_label(vm));
  if (b->kind < rio_Block_loop) {
    rio_endBranches(c, b);
  } else {
    // A loop with no condition, never broken, has no way out.
    c->unreachable = (int16_t)(
      (b->flow & rio_Flow_startUnreachable) ||
      (b->kind == rio_Block_loop && b->condJump == rio_NONE && !(b->flow & rio_Flow_broken))
    );
  }
  rio_endScope(vm, b);
  c->blockCount--;
  if (value) rio_valueDone(vm, value - 1);
  if ((b->kind == rio_Block_if || b->kind == rio_Block_else) && !c->unreachable) {
    rio_narrowKnown(vm, b, b->knownAfter); // if not x do return: x its value from here
  }
}

static void rio_endStatement(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  int line = c->tok.line, col = c->tok.col;
  if (!rio_topBlock(vm)) rio_FAIL_AT_TOKEN(, "'end' without block");
  rio_next(vm);
  rio_endBlock(vm, line, col);
}

// do, on a line of its own: a block for names, until its end.
static void rio_doStatement(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  rio_next(vm);
  if (!c->tok.newline && c->tok.kind != rio_Tok_eof && c->tok.kind != ';') {
    rio_FAIL_AT_TOKEN(
      , "a do block starts on a line of its own (a one-line do follows if, for, proc, case or else)"
    );
  }
  rio_pushBlock(vm, rio_Block_do)->flow |= rio_Flow_complete; // its one branch always runs
}

// break / break outer, continue / continue outer: the innermost loop, or the one labeled outer.
static void rio_breakStatement(rio_Vm *vm, int isBreak) {
  rio_Compiler *c = vm->compiler;
  rio_Block *b;
  int i;
  for (i = c->blockCount - 1; i >= 0 && c->blocks[i].kind != rio_Block_proc; i--) {
    if (c->blocks[i].kind >= rio_Block_loop) break;
  }
  if (i < 0 || c->blocks[i].kind == rio_Block_proc) rio_FAIL_AT_TOKEN(, "not inside a loop");
  rio_next(vm);
  if (c->tok.kind == rio_Tok_id && !c->tok.newline) {
    if ((i = rio_findLabel(vm, c->tok.text, c->tok.len)) < 0) {
      rio_FAIL_AT_TOKEN(, "no loop with this label around here");
    }
    rio_next(vm);
  }
  b = &c->blocks[i];
  c->unreachable = 1;
  if (isBreak) b->flow |= rio_Flow_broken;
  if (isBreak) {
    b->breaks = (uint16_t)rio_jumpListAdd(vm, b->breaks, rio_emit(vm, rio_Op_jmp, 0, 0, rio_NONE));
  } else {
    b->continues = (uint16_t)rio_jumpListAdd(
      vm, b->continues, rio_emit(vm, rio_Op_jmp, 0, 0, rio_NONE)
    );
  }
}

static void rio_returnStatement(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  rio_ProcDef *p;
  if (c->curProc < 0) rio_FAIL_AT_TOKEN(, "return outside proc");
  rio_next(vm);
  p = &c->procDefs[c->curProc];
  if (p->resultType != rio_TypeId_void) {
    rio_Expr dst = rio_resultPlace(vm, c->curProc), e;
    // Not read on from the next line: the parser needn't know the result type to end a return.
    if (c->tok.newline) rio_FAIL_AT_TOKEN(, "a return's value starts on its line");
    // return if ...: each branch's value, returned.
    if (c->tok.kind == rio_Tok_if || c->tok.kind == rio_Tok_switch) {
      rio_valueBlock(vm, rio_Value_return, &dst, -1, 0, 0);
      return;
    }
    c->targetType = p->resultType;
    e = rio_parseExpr(vm);
    // -> ?&T: return &place, a view of it.
    if ((e.access & rio_Access_ref) && rio_type(vm, p->resultType)->kind == rio_TypeKind_ref) {
      rio_refValue(vm, &e, p->resultType);
    }
    rio_checkReturned(vm, &e, p->resultType);
    rio_store(vm, &dst, &e);
  }
  rio_emit(vm, rio_Op_ret, 0, 0, 0);
  c->unreachable = 1;
}

// ------------------------------------------------------------------ switch

// switch x / switch name := x: the subject goes in a slot of its own, for each case to compare.
static void rio_switchStatement(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  rio_Block *b;
  rio_Expr e;
  int type, kind, s, subject, narrowable;
  rio_next(vm);
  if (c->tok.newline || c->tok.kind == rio_Tok_eof || c->tok.kind == ';') {
    rio_conditionSwitch(vm);
    return;
  }
  rio_pushBlock(vm, rio_Block_switch);
  // The name lives in the switch.
  if (c->tok.kind == rio_Tok_id && c->peek.kind == rio_Tok_colonEq) {
    rio_declareVar(vm);
    e = rio_symbolExpr(vm, c->symCount - 1);
  } else {
    e = rio_parseExpr(vm);
  }
  rio_needValue(vm, &e);
  type = rio_valueType(e.type);
  kind = rio_type(vm, type)->kind;
  if (
    kind != rio_TypeKind_int && kind != rio_TypeKind_enum && kind != rio_TypeKind_union &&
    type != rio_TypeId_string
  ) {
    rio_FAIL(, "switch needs an Int, an enum, a union or a String");
  }
  // A union variable: cases can narrow it.
  narrowable = rio_narrowableAt(vm, &e);
  if (kind == rio_TypeKind_union) { // its tag
    rio_Expr tag = e;
    tag.type = rio_TypeId_int;
    tag.access = 0;
    subject = rio_toSlot(vm, &tag, 1);
  } else if (type == rio_TypeId_string) {
    subject = rio_toSlot2(vm, &e); // where it is, and its length
  } else {
    subject = rio_toSlot(vm, &e, 1);
  }
  c->freeSlot = c->liveSlots;
  s = rio_allocSlots(vm, type == rio_TypeId_string ? 2 : 1);
  c->liveSlots = c->freeSlot;
  if (s != subject) rio_emit(vm, rio_Op_mov, s, subject, 0);
  if (type == rio_TypeId_string && s != subject) rio_emit(vm, rio_Op_mov, s + 1, subject + 1, 0);
  if (c->switchCount >= 16) rio_FAIL(, "switches nested too deep");
  b = rio_topBlock(vm);
  b->counter = (uint16_t)s;
  b->limit = (uint16_t)type;
  b->condJump = b->breaks = rio_NONE;
  b->b = narrowable >= 0 && (narrowable & rio_REF_AT) ? 4 : 0; // 4: a is a reference's slot
  b->a = (uint16_t)(
    narrowable < 0 ? rio_NONE : narrowable & rio_REF_AT ? narrowable & ~rio_REF_AT : narrowable / 4
  );
  b->caseSymCount = (uint16_t)c->symCount;
  b->caseNameBytes = (uint16_t)c->nameBytes;
  b->caseLiveSlots = (uint16_t)c->liveSlots;
  b->switchIndex = (uint16_t)c->switchCount++;
  memset(c->switchCases[b->switchIndex], 0, sizeof c->switchCases[0]);
}

// The next case (or else) of a switch starts from the scope right after the subject, after the case
// before it jumps to the end, and the previous case's failed test lands here.
static void rio_nextCase(rio_Vm *vm, rio_Block *b) {
  rio_Block scope;
  if (b->b & 1) rio_endBranch(vm->compiler, b);
  if (b->b & 1) {
    b->breaks = (uint16_t)rio_jumpListAdd(vm, b->breaks, rio_emit(vm, rio_Op_jmp, 0, 0, rio_NONE));
  }
  rio_patchJumps(vm, b->condJump, rio_label(vm));
  b->condJump = rio_NONE;
  scope = *b;
  scope.symCount = b->caseSymCount;
  scope.nameBytes = b->caseNameBytes;
  scope.liveSlots = b->caseLiveSlots;
  rio_endScope(vm, &scope);
  // Lifted above any slot whose address was taken.
  b->caseLiveSlots = (uint16_t)vm->compiler->liveSlots;
}

// case v, v...: one jump per value; the last one skips to the next case.
static void rio_caseStatement(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  rio_Block *b = rio_topBlock(vm);
  int body = rio_NONE;
  if (b && b->kind == rio_Block_if) {
    rio_conditionCase(vm, b);
    return;
  }
  if (b && b->kind == rio_Block_else) rio_FAIL_AT_TOKEN(, "the else comes last");
  if (!b || b->kind != rio_Block_switch) rio_FAIL_AT_TOKEN(, "'case' outside an if or a switch");
  if (b->b & 2) rio_FAIL_AT_TOKEN(, "the else of a switch comes last");
  if (b->b & 1) rio_branchEnds(vm, b);
  rio_next(vm);
  rio_nextCase(vm, b);
  while (!rio_failed(vm)) {
    rio_Expr v;
    int valueSlot, isUnion = rio_type(vm, b->limit)->kind == rio_TypeKind_union;
    c->targetType = b->limit;
    // case []Int: a type written out.
    if (isUnion && c->tok.kind == '[') {
      v = rio_exprOf(rio_ExprKind_type, rio_parseType(vm), 0);
    } else {
      v = rio_parseExpr(vm);
    }
    if (isUnion) { // case T: the index of the type
      int j = v.kind == rio_ExprKind_type || (v.kind == rio_ExprKind_const && v.type == b->limit) ?
        rio_unionMember(vm, b->limit, &v) : -1;
      if (j < 0) rio_FAIL(, "not one of this union's types");
      v = rio_exprOf(rio_ExprKind_const, b->limit, j);
    } else {
      rio_coerce(vm, &v, b->limit);
    }
    if (rio_failed(vm)) return;
    if (v.kind != rio_ExprKind_const && b->limit != rio_TypeId_string) {
      rio_FAIL(, "case values are constants");
    }
    if (rio_type(vm, b->limit)->kind == rio_TypeKind_enum || isUnion) { // coverage: each value once
      int j = isUnion ? v.value : rio_enumIndex(vm, b->limit, v.value);
      if (j >= 0 && j < 256) {
        uint64_t *row = &c->switchCases[b->switchIndex][j >> 6];
        if (*row >> (j & 63) & 1) rio_FAIL(, "this value already has a case");
        *row |= (uint64_t)1 << (j & 63);
      }
    }
    if (b->limit == rio_TypeId_string) { // a String: compared, the result in a slot of its own
      int equal;
      if (
        !(v.kind == rio_ExprKind_static && (uint32_t)v.value / 4 < vm->constCount &&
          rio_bitGet(c->constIsString, (uint32_t)v.value / 4))
      ) {
        rio_FAIL(, "case values are constants");
      }
      c->freeSlot = c->liveSlots;
      equal = rio_allocSlots(vm, 1);
      rio_emit(vm, rio_Op_seq, equal, b->counter, v.value / 4);
      if (c->tok.kind != ',') {
        b->condJump = (uint16_t)rio_emit(vm, rio_Op_jz, equal, 0, rio_NONE);
        break;
      }
      body = rio_jumpListAdd(vm, body, rio_emit(vm, rio_Op_jnz, equal, 0, rio_NONE));
      rio_next(vm);
      continue;
    }
    valueSlot = rio_constSlot(vm, (uint32_t)v.value);
    if (c->tok.kind != ',') { // the last value: not it, to the next case
      b->condJump = (uint16_t)rio_emit(vm, rio_Op_jne, b->counter, valueSlot, rio_NONE);
      // One type: the variable is that type inside.
      if (isUnion && body == rio_NONE && b->a != rio_NONE) {
        rio_patchJumps(vm, body, rio_label(vm));
        b->b |= 1;
        rio_narrow(vm, b->b & 4 ? rio_REF_AT | (int32_t)b->a : (int32_t)b->a * 4, v.value, 0);
        return;
      }
      break;
    }
    body = rio_jumpListAdd(vm, body, rio_emit(vm, rio_Op_jeq, b->counter, valueSlot, rio_NONE));
    rio_next(vm);
  }
  rio_patchJumps(vm, body, rio_label(vm));
  b->b |= 1;
}

static void rio_switchElse(rio_Vm *vm, rio_Block *b) {
  if (b->b & 2) rio_FAIL_AT_TOKEN(, "a switch has one else");
  if (b->b & 1) rio_branchEnds(vm, b);
  rio_next(vm);
  rio_nextCase(vm, b);
  b->b |= 3;
  b->flow |= rio_Flow_complete;
}

// No case matched: fall out; with no else, every enum value (or union type) needs a case.
static void rio_endSwitch(rio_Vm *vm, rio_Block *b) {
  rio_Compiler *c = vm->compiler;
  int i;
  rio_patchJumps(vm, b->condJump, rio_label(vm));
  rio_patchJumps(vm, b->breaks, rio_label(vm));
  if (
    !(b->b & 2) && (rio_type(vm, b->limit)->kind == rio_TypeKind_enum ||
      rio_type(vm, b->limit)->kind == rio_TypeKind_union)
  ) {
    rio_Type *subjectType = rio_type(vm, b->limit);
    // Another module's: it may gain values, so a switch on it can't count on having them all.
    for (i = 0; i < c->symCount; i++) {
      if (c->syms[i].kind == rio_SymKind_type && c->syms[i].type == b->limit) {
        if (c->syms[i].module && c->syms[i].module != c->curModule) {
          rio_FAIL(, "a switch on another module's enum needs an else (it may gain values)");
        }
        break;
      }
    }
    if (subjectType->fieldCount > 256) rio_FAIL(, "a switch on an enum this big needs an else");
    for (i = 0; i < subjectType->fieldCount; i++) {
      if (!(c->switchCases[b->switchIndex][i >> 6] >> (i & 63) & 1)) {
        rio_Field *f = rio_field(vm, subjectType->firstField + i);
        char text[rio_ERROR_BUF_SIZE];
        int n = rio_appendText(
          text, 0, subjectType->kind == rio_TypeKind_union ?
            "this switch has no case for " : "this switch has no case for ."
        ), j;
        for (j = 0; j < f->nameLen && n < 80; j++) text[n++] = c->names[f->name + j];
        n = rio_appendText(text, n, " (add one, or an else)");
        text[n] = 0;
        rio_FAIL(, text);
      }
    }
    b->flow |= rio_Flow_complete; // every value has a case
  }
  if (b->b & 1) rio_endBranches(c, b);
  c->switchCount--;
}

// ------------------------------------------------------------------ if and switch as values

// x := if ..., x = switch ..., return if ... (docs/spec/statements.md#if-and-switch-as-values): the
// block opens as the statement would, and each branch ends with its value, its last line, stored
// where it goes. type: a declaration's, if written (else -1: its first value's).
void rio_valueBlock(
  rio_Vm *vm, int how, const rio_Expr *dst, int type, const char *name, int nameLen
) {
  rio_Compiler *c = vm->compiler;
  rio_ValueBlock *v;
  int k = c->valueBlockCount;
  if (k >= 8) rio_FAIL_AT_TOKEN(, "ifs and switches as values nested too deep");
  v = &c->valueBlocks[k];
  memset(v, 0, sizeof *v);
  v->how = (uint8_t)how;
  v->dst = rio_exprOf(rio_ExprKind_static, rio_TypeId_void, 0);
  // Its name, now (it's exported now, if marked), but hidden until the end.
  if (how == rio_Value_declare) {
    v->sym = c->symCount;
    v->nameLen = nameLen;
    rio_addSymbol(vm, name, nameLen, rio_SymKind_var, rio_TypeId_void, 0);
    if (rio_failed(vm)) return;
    c->syms[v->sym].nameLen = 0;
  }
  if (dst && dst->kind == rio_ExprKind_indirect) { // its address, kept through the branches
    int a, s;
    if (dst->bits) {
      rio_FAIL(, "a bitfield can't take an if's or switch's value: give it a variable's");
    }
    v->dst = *dst;
    a = rio_toAddrSlot(vm, &v->dst);
    c->freeSlot = c->liveSlots;
    s = rio_allocSlots(vm, 1);
    c->liveSlots = c->freeSlot;
    if (s != a) rio_emit(vm, rio_Op_mov, s, a, 0);
    v->dst = rio_exprOf(rio_ExprKind_indirect, dst->type, s);
  } else if (dst) {
    v->dst = *dst;
  } else if (type >= 0) {
    // A declaration's variable, with its type written out: made before the branches, so they don't
    // use its slots.
    rio_Type *ty = rio_type(vm, type);
    if (ty->kind == rio_TypeKind_builder || ty->kind == rio_TypeKind_builderView) {
      rio_FAIL(
        , "a builder takes no if's or switch's value: declare it, then fill it in each branch"
      );
    }
    if (rio_isBig(ty)) {
      v->dst = rio_exprOf(rio_ExprKind_static, type, (int32_t)rio_allocHigh(vm, ty->size));
    } else {
      c->freeSlot = c->liveSlots;
      v->dst = rio_exprOf(
        rio_ExprKind_static, type, rio_allocSlots(vm, rio_typeWords(vm, type)) * 4
      );
      c->liveSlots = c->freeSlot;
    }
  }
  c->valueBlockCount++;
  if (c->tok.kind == rio_Tok_if) {
    rio_ifStatement(vm);
  } else {
    rio_switchStatement(vm);
  }
  if (!rio_failed(vm)) rio_topBlock(vm)->value = (uint8_t)(k + 1);
}

// A value block's branch, at its last line: its value, stored.
static void rio_branchValue(rio_Vm *vm, rio_Block *b, rio_Expr *e) {
  rio_Compiler *c = vm->compiler;
  rio_ValueBlock *v = &c->valueBlocks[b->value - 1];
  int k;
  // A proc as the value: if ... do byScore else byName.
  if (e->kind == rio_ExprKind_proc || e->kind == rio_ExprKind_ffi) {
    rio_toProcValue(
      vm, e, v->dst.type != rio_TypeId_void &&
        rio_type(vm, v->dst.type)->kind == rio_TypeKind_proc ? v->dst.type : -1
    );
  }
  if (e->type == rio_TypeId_void) {
    rio_FAIL(, "this line has no value: a branch's last line is its value");
  }
  rio_needValue(vm, e);
  if (rio_failed(vm)) return;
  // A declaration's first value: its type, and its variable, above this branch's slots.
  if (v->dst.type == rio_TypeId_void) {
    int type = rio_valueType(e->type);
    rio_Type *ty = rio_type(vm, type);
    if (ty->kind == rio_TypeKind_builder || ty->kind == rio_TypeKind_builderView) {
      rio_FAIL(
        , "a builder takes no if's or switch's value: declare it, then fill it in each branch"
      );
    }
    if (rio_isBig(ty)) {
      v->dst = rio_exprOf(rio_ExprKind_static, type, (int32_t)rio_allocHigh(vm, ty->size));
    } else {
      int d = rio_allocSlots(vm, rio_typeWords(vm, type)), top = d + rio_typeWords(vm, type);
      v->dst = rio_exprOf(rio_ExprKind_static, type, d * 4);
      // The branches after this one start above it.
      if (b->liveSlots < top) b->liveSlots = (uint16_t)top;
      if (b->caseLiveSlots < top) b->caseLiveSlots = (uint16_t)top;
    }
  }
  k = rio_type(vm, v->dst.type)->kind;
  // A union's member: the store wraps it in the union.
  if (k != rio_TypeKind_union || e->type == v->dst.type) rio_coerce(vm, e, v->dst.type);
  if (v->how == rio_Value_return) rio_checkReturned(vm, e, v->dst.type);
  if (k == rio_TypeKind_slice || k == rio_TypeKind_builderView) {
    v->local |= (uint8_t)rio_isLocalView(vm, e);
    v->fromParam |= (uint8_t)e->fromParam;
  }
  rio_store(vm, &v->dst, e);
  v->given = 1;
}

// A value block's branch ends (at the case, else or end after it): it gave its value, or can't get
// here.
static void rio_branchEnds(rio_Vm *vm, rio_Block *b) {
  rio_Compiler *c = vm->compiler;
  rio_ValueBlock *v;
  if (!b->value) return;
  v = &c->valueBlocks[b->value - 1];
  if (!v->given && !c->unreachable) {
    rio_FAIL_AT_TOKEN(
      , "this branch has no value: its last line is its value (or it ends with return or break)"
    );
  }
  v->given = 0;
}

// A value block's end: its last branch, and a branch for every case.
static void rio_valueEnds(rio_Vm *vm, rio_Block *b) {
  rio_branchEnds(vm, b);
  if (rio_failed(vm)) return;
  if (b->kind == rio_Block_if) rio_FAIL_AT_TOKEN(, "an if as a value needs an else");
  if (
    b->kind == rio_Block_switch && !(b->b & 2) &&
    rio_type(vm, b->limit)->kind != rio_TypeKind_enum &&
    rio_type(vm, b->limit)->kind != rio_TypeKind_union
  ) {
    rio_FAIL_AT_TOKEN(
      , "a switch as a value needs an else (or, on an enum or a union, a case for each)"
    );
  }
}

// After a value block, closed: a declaration's name (in the scope around it), or a return.
static void rio_valueDone(rio_Vm *vm, int index) {
  rio_Compiler *c = vm->compiler;
  rio_ValueBlock *v = &c->valueBlocks[index];
  c->valueBlockCount = index;
  if (v->how == rio_Value_declare) {
    int type = v->dst.type, k = rio_type(vm, type)->kind;
    if (type == rio_TypeId_void) {
      rio_FAIL(, "no branch gives a value, so this has no type: write it (x: T = if ...)");
    }
    if (
      (k == rio_TypeKind_slice || k == rio_TypeKind_builderView) && c->curProc >= 0 &&
      v->dst.value < rio_SLOTS_END
    ) {
      rio_markLocalView(vm, (uint32_t)v->dst.value, rio_typeWords(vm, type), v->local);
      rio_markParamView(vm, (uint32_t)v->dst.value, rio_typeWords(vm, type), v->fromParam);
    }
    c->syms[v->sym].nameLen = (uint16_t)v->nameLen;
    c->syms[v->sym].type = (uint16_t)type;
    c->syms[v->sym].value = v->dst.value;
  } else if (v->how == rio_Value_return) {
    rio_emit(vm, rio_Op_ret, 0, 0, 0);
    c->unreachable = 1;
  }
}

// ------------------------------------------------------------------ expression statements

// In the REPL, a bare expression prints its value.
static void rio_autoPrint(rio_Vm *vm, rio_Expr *e) {
  rio_Type *type = rio_type(vm, e->type);
  int k = type->kind;
  if (k == rio_TypeKind_slice && type->elem == rio_TypeId_byte) {
    rio_emitX(vm, rio_Op_logs, 0, rio_toSlot2(vm, e));
  } else if (k == rio_TypeKind_float) {
    rio_emitX(vm, rio_Op_logf, 0, rio_toSlot(vm, e, 1));
  } else if (k == rio_TypeKind_bool) {
    rio_emitX(vm, rio_Op_logb, 0, rio_toSlot(vm, e, 1));
  } else if (k == rio_TypeKind_enum) {
    rio_logEnumName(vm, e, 0);
  } else if (k == rio_TypeKind_int || k == rio_TypeKind_byte) {
    rio_emitX(vm, rio_Op_logi, 0, rio_toSlot(vm, e, 1));
  } else if (
    k == rio_TypeKind_struct || k == rio_TypeKind_array || k == rio_TypeKind_slice ||
    k == rio_TypeKind_builder || k == rio_TypeKind_builderView || k == rio_TypeKind_union
  ) { // by descriptor
    int s = rio_printOperand(vm, e), d = rio_descriptor(vm, e->type);
    if (rio_failed(vm)) return;
    rio_emit(vm, rio_Op_logv, s, d, 0);
  } else {
    return;
  }
  rio_emit(vm, rio_Op_loge, 0, 0, 0);
}

// x = ... on a narrowed x assigns the whole union, and x is the union again from here on (the value
// is read with x still narrowed, so x = Circle{r = x.w} works).
static void rio_assignNarrowed(rio_Vm *vm, rio_Expr *target) {
  rio_Compiler *c = vm->compiler;
  int k = c->tok.kind == '=' ? rio_narrowedSymbol(vm, target) : -1, i, n;
  rio_Expr source;
  if (k < 0) {
    rio_FAIL(, "this is a copy of what the union holds: assign the whole union to change it");
  }
  n = c->syms[k].nameLen;
  c->syms[k].nameLen = 0; // hidden for a moment: the name finds the union
  i = rio_lookup(vm, c->names + c->syms[k].name, n);
  c->syms[k].nameLen = (uint16_t)n;
  if (i < 0) rio_FAIL(, "undefined name");
  *target = rio_symbolExpr(vm, i);
  rio_next(vm);
  c->targetType = target->type;
  source = rio_parseExpr(vm);
  rio_store(vm, target, &source);
  c->syms[k].nameLen = 0; // hidden for good
}

// An expression, maybe assigned to: x = v, x op= v.
static void rio_expressionStatement(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  rio_Block *top = rio_topBlock(vm);
  rio_Expr target, source, current;
  int op, k;
  // _ = f(): dropped on purpose.
  if (
    c->tok.kind == rio_Tok_id && c->tok.len == 1 && c->tok.text[0] == '_' && c->peek.kind == '='
  ) {
    rio_next(vm);
    rio_next(vm);
    target = rio_parseExpr(vm);
    if (!rio_failed(vm) && (target.kind == rio_ExprKind_void || target.type == rio_TypeId_void)) {
      rio_FAIL(, "nothing to drop: this has no value");
    }
    return;
  }
  if (top && top->value && c->valueBlocks[top->value - 1].dst.type != rio_TypeId_void) {
    // A branch's value, maybe: {1, 2}, .small, nil.
    c->targetType = c->valueBlocks[top->value - 1].dst.type;
  }
  target = rio_parseExpr(vm);
  if (c->tok.kind != '=' && c->tok.kind != rio_Tok_opAssign) {
    if (
      top && top->value && c->tok.newline &&
      (c->tok.kind == rio_Tok_case || c->tok.kind == rio_Tok_else || c->tok.kind == rio_Tok_end)
    ) {
      rio_branchValue(vm, top, &target); // a value block's branch's last line: its value
      return;
    }
    if (vm->inRepl && c->curProc < 0 && !c->blockCount && target.kind <= rio_ExprKind_indirect) {
      rio_autoPrint(vm, &target);
      return;
    }
    if (
      !rio_failed(vm) && target.kind != rio_ExprKind_void && target.type != rio_TypeId_void &&
      !(top && top->value && c->tok.kind == rio_Tok_eof)
    ) {
      // The last case: at the end of a REPL piece in a value block, more is coming.
      rio_FAIL(, "this value isn't used: write _ = ... to drop it");
    }
    return;
  }
  if (target.access & rio_Access_narrowed) {
    rio_assignNarrowed(vm, &target);
    return;
  }
  if (
    (target.kind != rio_ExprKind_static && target.kind != rio_ExprKind_indirect) || target.access ||
    (target.kind == rio_ExprKind_static && target.value < (int32_t)vm->constCap * 4)
  ) {
    rio_FAIL(, "cannot assign to this");
  }
  rio_noteChange(vm, &target);
  if (c->tok.kind == '=') {
    rio_next(vm);
    // x = if ...: each branch's value, into x.
    if (c->tok.kind == rio_Tok_if || c->tok.kind == rio_Tok_switch) {
      rio_valueBlock(vm, rio_Value_place, &target, -1, 0, 0);
      return;
    }
    c->targetType = target.type;
    source = rio_parseExpr(vm);
    rio_store(vm, &target, &source);
    return;
  }
  op = c->tok.op; // x op= v
  k = rio_type(vm, target.type)->kind;
  rio_next(vm);
  if (k == rio_TypeKind_array || k == rio_TypeKind_struct) { // element by element, in place
    c->targetType = target.type; // p += {1, 0}
    source = rio_parseExpr(vm);
    rio_elementwiseOp(vm, op, &target, &source, &target);
    return;
  }
  current = target;
  if (
    !(target.kind == rio_ExprKind_static && (k == rio_TypeKind_int || k == rio_TypeKind_float) &&
      target.value < rio_SLOTS_END && !target.bits)
  ) {
    int s = rio_toSlot(vm, &current, 0); // read it once (an element: its address stays put)
    current = rio_exprOf(rio_ExprKind_static, rio_valueType(target.type), s * 4);
    current.tempStart = (uint16_t)s;
  }
  source = rio_parseExpr(vm);
  rio_binaryOp(vm, op, &current, &source);
  rio_store(vm, &target, &current);
}

// ------------------------------------------------------------------ declarations

// Name :: proc / struct / class / enum / union, or Name :: a constant expression (a type, proc or
// module is an alias). A top-level constant a -D define names takes the define's value.
static void rio_constantDecl(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  const char *name = rio_keep(vm, c->tok.text, c->tok.len);
  int nameLen = c->tok.len, line = c->tok.line, col = c->tok.col, k;
  rio_Expr e;
  rio_next(vm);
  rio_next(vm);
  if (rio_atHost(vm)) {
    rio_hostDecl(vm, name, nameLen, -1, line, col);
    return;
  }
  if (rio_tokIs(vm, "static", 6) && c->peek.kind == rio_Tok_proc) {
    rio_FAIL_AT_TOKEN(, "static is for a proc on a type: T.name :: static proc");
  }
  // callback: a word only there.
  if (rio_tokIs(vm, "callback", 8) && c->peek.kind == rio_Tok_proc) {
    rio_next(vm);
    rio_procDef(vm, name, nameLen, -1, 2);
    return;
  }
  // native: a word only there; native code it must be.
  if (rio_tokIs(vm, "native", 6) && c->peek.kind == rio_Tok_proc) {
    rio_next(vm);
    rio_procDef(vm, name, nameLen, -1, 4);
    return;
  }
  if (rio_atClass(vm)) { // class: a word only there, ending its line or before its [K, V]
    rio_structDef(vm, name, nameLen, 1);
    return;
  }
  switch (c->tok.kind) {
  case rio_Tok_proc: {
    rio_procDef(vm, name, nameLen, -1, 0);
    return;
  }
  case rio_Tok_struct: {
    rio_structDef(vm, name, nameLen, 0);
    return;
  }
  case rio_Tok_enum: {
    rio_enumDef(vm, name, nameLen);
    return;
  }
  case rio_Tok_union: {
    rio_unionDef(vm, name, nameLen);
    return;
  }
  }
  // Another name for a type written out: [2]Float, Blob[64].
  if (
    c->tok.kind == '[' || (c->tok.kind == rio_Tok_id && c->peek.kind == '[' &&
      (k = rio_lookup(vm, c->tok.text, c->tok.len)) >= 0 && c->syms[k].kind == rio_SymKind_type)
  ) {
    k = rio_parseType(vm);
    if (!rio_failed(vm)) rio_addSymbol(vm, name, nameLen, rio_SymKind_type, k, 0);
    return;
  }
  c->namingType = 1;
  e = rio_parseExpr(vm);
  c->namingType = 0;
  if (
    c->curProc < 0 && !c->blockCount &&
    (e.kind == rio_ExprKind_const || e.type == rio_TypeId_string)
  ) {
    int define = rio_lookup(vm, name, nameLen) - c->firstDefine;
    if (define >= 0 && define < vm->defineCount) e = rio_defineValue(vm, define, e.type);
  }
  if (e.kind == rio_ExprKind_type) {
    rio_addSymbol(vm, name, nameLen, rio_SymKind_type, e.type, 0);
  } else if (e.kind == rio_ExprKind_proc) {
    rio_addSymbol(vm, name, nameLen, rio_SymKind_proc, 0, e.value);
  } else if (e.kind == rio_ExprKind_module) {
    rio_addSymbol(vm, name, nameLen, rio_SymKind_module, 0, e.value);
  } else if (e.kind == rio_ExprKind_const) {
    rio_addSymbol(vm, name, nameLen, rio_SymKind_const, e.type, e.value);
  } else if (e.kind == rio_ExprKind_static && e.access && e.type == rio_TypeId_string) {
    rio_addSymbol(vm, name, nameLen, rio_SymKind_const, rio_TypeId_string, e.value);
  } else {
    rio_FAIL(, "constant expression expected");
  }
}

// name* :: / name* := / name*: exports the name: the * is dropped, and the next symbol is exported.
static void rio_exportMark(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  int after = rio_peekAfterNext(vm);
  if (after == rio_Tok_colonColon || after == rio_Tok_colonEq || after == ':') {
    rio_Token name = c->tok;
    if (c->curProc >= 0 || c->blockCount) {
      rio_FAIL_AT_TOKEN(, "only top-level names can be exported");
    }
    rio_next(vm);
    c->tok = name;
    c->exporting = 1;
  }
}

// ------------------------------------------------------------------ statements

static void rio_statementAfterLabel(rio_Vm *vm, int t) {
  rio_Compiler *c = vm->compiler;
  int i;
  if (t == rio_Tok_id && c->peek.kind == '*') rio_exportMark(vm);
  if (t == '(' && rio_atTypeMethod(vm)) {
    rio_typeMethodDecl(vm);
    return;
  }
  if (
    t == rio_Tok_id && c->peek.kind == '.' && (i = rio_lookup(vm, c->tok.text, c->tok.len)) >= 0 &&
    c->syms[i].kind == rio_SymKind_type && rio_atMethodDef(vm)
  ) {
    rio_methodDef(vm, c->syms[i].type);
  } else if (t == rio_Tok_id && c->peek.kind == rio_Tok_colonColon) {
    rio_constantDecl(vm);
  } else if (t == rio_Tok_id && (c->peek.kind == ':' || c->peek.kind == rio_Tok_colonEq)) {
    rio_declareVar(vm);
  } else {
    switch (t) {
    case rio_Tok_switch: {
      rio_switchStatement(vm);
      break;
    }
    case rio_Tok_case: {
      rio_caseStatement(vm);
      break;
    }
    case rio_Tok_if: {
      rio_ifStatement(vm);
      break;
    }
    case rio_Tok_else: {
      rio_elseStatement(vm);
      break;
    }
    case rio_Tok_for: {
      rio_forStatement(vm);
      break;
    }
    case rio_Tok_end: {
      rio_endStatement(vm);
      break;
    }
    case rio_Tok_do: {
      rio_doStatement(vm);
      break;
    }
    case rio_Tok_return: {
      rio_returnStatement(vm);
      break;
    }
    case rio_Tok_break: {
      rio_breakStatement(vm, 1);
      break;
    }
    case rio_Tok_continue: {
      rio_breakStatement(vm, 0);
      break;
    }
    case '{': { // {a, b} := s; or in a value block, maybe a branch's value: {1, 2}
      if (
        rio_topBlock(vm) && rio_topBlock(vm)->value &&
        c->valueBlocks[rio_topBlock(vm)->value - 1].dst.type != rio_TypeId_void
      ) {
        rio_expressionStatement(vm);
      } else {
        rio_destructure(vm);
      }
      break;
    }
    default: rio_expressionStatement(vm);
    }
  }
}

// `header do statement`: after if, for or a proc's header, a block of one statement that ends with
// its line; after case or else, a branch of one statement, with case, else or end next. The
// statement doesn't open a block of its own, so one-line blocks don't nest.
static void rio_oneLine(rio_Vm *vm, int t, int blocksBefore) {
  rio_Compiler *c = vm->compiler;
  int opened = c->blockCount > blocksBefore, line = c->tok.line, col = c->tok.col, kind;
  if (!opened && t != rio_Tok_case && t != rio_Tok_else) {
    rio_FAIL_AT_TOKEN(, "do follows if, for, proc, case or else");
  }
  if (opened && rio_topBlock(vm)->kind == rio_Block_switch) {
    rio_FAIL_AT_TOKEN(, "a switch's cases start lines of their own: case .a do ...");
  }
  rio_next(vm);
  t = c->tok.kind;
  if (c->tok.newline || t == rio_Tok_eof || t == ';') {
    rio_FAIL_AT_TOKEN(, "a statement follows do, on the same line (or leave out do, for a block)");
  }
  if (
    t == rio_Tok_if || t == rio_Tok_for || t == rio_Tok_switch || t == rio_Tok_do ||
    t == rio_Tok_case || t == rio_Tok_else || t == rio_Tok_end
  ) {
    rio_FAIL_AT_TOKEN(, "one-line blocks don't nest: write the outer block out, with its end");
  }
  kind = rio_topBlock(vm)->kind;
  c->freeSlot = c->liveSlots;
  rio_statementAfterLabel(vm, t);
  if (rio_failed(vm)) return;
  if (c->blockCount != blocksBefore + opened) {
    rio_FAIL(, "one-line blocks don't nest: write the outer block out, with its end");
  }
  if (c->tok.kind == ';') {
    rio_FAIL_AT_TOKEN(
      , "a one-line block holds one statement: for more, leave out do and end the block"
    );
  }
  if (opened) rio_endBlock(vm, line, col);
  c->afterOneLine = !opened ? 1 : kind == rio_Block_if ? 2 : 0;
}

void rio_statement(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  rio_Block *top = rio_topBlock(vm);
  int t = c->tok.kind, blocksBefore = c->blockCount, labelLen = 0, afterOneLine;
  const char *label = 0;
  c->stmtLine = c->tok.line; // where what it declares is: rio_addSymbol's
  c->stmtCol = c->tok.col;
  c->stmtAt = c->tok.at;
  c->freeSlot = c->liveSlots;
  c->isTestCount = 0; // x is T tests narrow within their statement: none from before
  // At the proc's own level: no statement before is still using its rooms.
  if (c->blockCount == (c->curProc >= 0)) {
    int i;
    for (i = 0; i < c->roomCount; i++) c->rooms[i].busy = 0;
  }
  // Outer: for ...
  if (
    t == rio_Tok_id && c->peek.kind == ':' && !c->peek.newline &&
    rio_peekAfterNext(vm) == rio_Tok_for
  ) {
    if (rio_findLabel(vm, c->tok.text, c->tok.len) >= 0) {
      rio_FAIL_AT_TOKEN(, "a loop with this label is already open here");
    }
    if (c->tok.len > (int)sizeof c->blocks[0].label) rio_FAIL_AT_TOKEN(, "label too long");
    label = rio_keep(vm, c->tok.text, c->tok.len);
    labelLen = c->tok.len;
    rio_next(vm);
    rio_next(vm);
    t = c->tok.kind;
  }
  if (
    top && ((top->kind == rio_Block_switch && !(top->b & 3)) || (top->kind == rio_Block_if &&
      top->counter == 1)) && t != rio_Tok_case && t != rio_Tok_else && t != rio_Tok_end
  ) {
    rio_FAIL_AT_TOKEN(, "a switch's body starts with case");
  }
  if (t == ';') {
    rio_next(vm);
    return;
  }
  afterOneLine = c->afterOneLine;
  c->afterOneLine = 0;
  if (afterOneLine == 1 && t != rio_Tok_case && t != rio_Tok_else && t != rio_Tok_end) {
    rio_FAIL_AT_TOKEN(, "a one-line case or else has just its line: case, else or end comes next");
  }
  if (
    afterOneLine == 2 && (t == rio_Tok_case || t == rio_Tok_else) &&
    (!top || (top->kind != rio_Block_if && top->kind != rio_Block_switch))
  ) {
    rio_FAIL_AT_TOKEN(
      , "a one-line if has no case or else: leave out do, and end the if after them"
    );
  }
  if (t == rio_Tok_import) {
    rio_importStatement(vm);
  } else if (t == rio_Tok_include) {
    rio_includeStatement(vm);
  } else {
    rio_statementAfterLabel(vm, t);
    if (label && c->blockCount > blocksBefore) {
      rio_Block *loop = rio_topBlock(vm);
      memcpy(loop->label, label, (size_t)labelLen); // its own copy: it's needed through the loop
      loop->labelLen = (uint16_t)labelLen;
    }
    if (c->tok.kind == rio_Tok_do && !c->tok.newline && !rio_failed(vm)) {
      rio_oneLine(vm, t, blocksBefore);
    }
  }
  if (c->exporting) {
    c->exporting = 0;
    rio_FAIL(, "nothing here to export");
  }
  c->freeSlot = c->liveSlots;
  if (c->tok.kind != rio_Tok_eof && c->tok.kind != ';' && !c->tok.newline) {
    rio_FAIL(, "expected end of statement");
  }
}

#endif
