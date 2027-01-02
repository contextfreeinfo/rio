// codegen.c - emitting instructions, and the storage they work on: slots, constants and memory
// allocated from the top. Then getting values into slots and storing them, which is where the
// peephole work happens (fused index and load or store, retargeting a result into its destination,
// fused compare and branch).
#include "compiler.h"
#ifndef rio_NO_COMPILER

// ------------------------------------------------------------------ the line table

// Records the line of the instruction about to be emitted: (u16 pc, u16 line) entries grow down
// from the top of the string pool, one per change of line. (The counting sink's pc is in the code
// it holds; lastLinePc counts all of it.)
static void rio_markLine(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  uint32_t line = c->lineOverride ? c->lineOverride : (uint32_t)c->prevLine, at = rio_codeAt(vm);
  uint16_t entry[2];
  // Steps stay under 4096: see rio_packLines.
  if (line == c->lastLine && at - c->lastLinePc < 4096) return;
  if (c->poolCap - c->poolUsed < 4) rio_FAIL_FULL(, rio_Table_room, "out of compiler memory");
  c->poolCap -= 4;
  entry[0] = (uint16_t)vm->codeLen;
  entry[1] = (uint16_t)(line > 0xFFFF ? 0xFFFF : line);
  memcpy(c->pool + c->poolCap, entry, 4);
  c->lineCount++;
  c->lastLine = line;
  c->lastLinePc = at;
}

// The line of pc, while the table is still in the compiler's form.
uint32_t rio_compiledLine(rio_Vm *vm, uint32_t pc) {
  rio_Compiler *c = vm->compiler;
  uint32_t at, line = 0;
  uint16_t entry[2];
  for (at = c->lineTableTop; at > c->poolCap; at -= 4) {
    memcpy(entry, c->pool + at - 4, 4);
    if (entry[0] > pc) break;
    line = entry[1];
  }
  return line;
}

// ------------------------------------------------------------------ instructions

// A string token's bytes, after the strings moved (rio_moreCode): at its pool offset.
void rio_repointToken(rio_Compiler *c, rio_Token *t) {
  if (t->kind == rio_Tok_string) t->text = (const char *)c->pool + t->val.u;
}

// Code compiled into scratch sits just below the string pool, so when it's full it takes room from
// the pool's free middle (between the strings growing up and the line table growing down), half of
// it at most, and the strings move up. Everything holds them by pool offset but a string token's
// text. Returns whether there's more room.
int rio_moreCode(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  uint32_t gap, k, cap;
  int i;
  if (!c || vm->code != c->scratchCode || vm->codeCap >= 65535) return 0;
  gap = c->poolCap - c->poolUsed;
  k = (gap / 2 < 8192 ? gap / 2 : 8192) & ~15u;
  if (k < 16) return 0;
  memmove(c->pool + k, c->pool, c->poolUsed);
  c->pool += k;
  c->poolCap -= k;
  c->lineTableTop -= k;
  // Packed procs: at the top still.
  if (c->storeBytes) memmove(c->pool - c->storeBytes, c->pool - k - c->storeBytes, c->storeBytes);
  for (i = 0; i < c->literalCount && i < (int)(sizeof c->literals / sizeof c->literals[0]); i++) {
    c->literals[i].poolCap -= k;
  }
  rio_repointToken(c, &c->tok);
  rio_repointToken(c, &c->peek);
  rio_repointToken(c, &c->failTok);
  rio_repointToken(c, &c->failPeek);
  cap = (uint32_t)(c->pool - c->storeBytes - (uint8_t *)c->scratchCode) / (uint32_t)sizeof(
    rio_Instr
  );
  vm->codeCap = cap > 65535 ? 65535 : cap;
  return 1;
}

// ------------------------------------------------------------------ the emitter (compiler.h)

int rio_emit(rio_Vm *vm, int op, int a, int b, int c) {
  rio_Instr *in;
  if (vm->codeLen >= vm->codeCap && !rio_moreCode(vm)) {
    rio_FAIL_FULL(0, rio_Table_room, "code too large");
  }
  rio_markLine(vm);
  // For the survey: the proc goes above every callback.
  if (op == rio_Op_calli) vm->compiler->procCallsValue = 1;
  in = &vm->code[vm->codeLen];
  in->op = (uint8_t)op;
  in->x = 0;
  in->a = (uint16_t)a;
  in->b = (uint16_t)b;
  in->c = (uint16_t)c;
  return (int)vm->codeLen++;
}

// An instruction with only a, and its extra operand x.
void rio_emitX(rio_Vm *vm, int op, int x, int a) {
  rio_emit(vm, op, a, 0, 0);
  vm->code[vm->codeLen - 1].x = (uint8_t)x;
}

// The data word after an instruction: a, and a 32-bit size.
void rio_emitData(rio_Vm *vm, int a, uint32_t size) {
  rio_emit(vm, rio_Op_data, a, (int)(size & 0xFFFF), (int)(size >> 16));
}

int rio_newConsts(rio_Vm *vm, int n) {
  uint32_t k = vm->constCount;
  if (vm->constCount + (uint32_t)n > vm->constCap) {
    rio_FAIL_FULL(0, rio_Table_consts, "too many constants");
  }
  vm->constCount += (uint32_t)n;
  if (vm->compiler->counting) rio_surveyConsts(vm, k, (uint32_t)n, 0);
  return (int)k;
}

// The writer checked the room: c->poolCap - c->poolUsed.
uint32_t rio_keepString(rio_Vm *vm, uint32_t n) {
  rio_Compiler *c = vm->compiler;
  uint32_t at = c->poolUsed;
  c->poolUsed += n;
  return at;
}

// The counting sink lets go of the code before the statement, and its line entries, but for the
// last two instructions, which a peephole may still fuse with what comes next (rio_retarget,
// rio_lastIndex, rio_jumpIfFalse): what the real sink would make of them, it makes too.
void rio_sinkStatement(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  uint32_t keep = vm->codeLen < 2 ? vm->codeLen : 2, drop = vm->codeLen - keep;
  if (!c->counting) return;
  if (vm->codeLen > c->held) c->held = vm->codeLen;
  memmove(vm->code, vm->code + drop, keep * sizeof(rio_Instr));
  vm->codeLen = keep;
  c->codeBase += drop;
  // A label before them: they can still fuse, as 0 says.
  c->lastLabel = c->lastLabel >= drop ? c->lastLabel - drop : 0;
  c->poolCap = c->lineTableTop;
}

// The pc here, as a jump target: nothing before it gets fused with what comes after.
int rio_label(rio_Vm *vm) { return (int)(vm->compiler->lastLabel = vm->codeLen); }

// Jump lists: jumps whose target isn't known yet are chained through their c operands, ending in
// rio_NONE. Adds jump to list; returns the new list.
int rio_jumpListAdd(rio_Vm *vm, int list, int jump) {
  // After an error, jump lists are unreliable.
  if (jump == rio_NONE || rio_failed(vm)) return list;
  vm->code[jump].c = (uint16_t)list;
  return jump;
}

// Points every jump in list at pc to.
void rio_patchJumps(rio_Vm *vm, int list, int to) {
  while (list != rio_NONE && !rio_failed(vm)) {
    int next = vm->code[list].c;
    vm->code[list].c = (uint16_t)to;
    list = next;
  }
}

// A call to proc k from the code being compiled: noted, by the survey (the calls, what's reached);
// in the compile after, a proc it didn't reach, called from code that's written, is its mistake.
void rio_noteCall(rio_Vm *vm, int k) {
  rio_Compiler *c = vm->compiler;
  if (c->counting) {
    rio_surveyCall(vm, k);
  } else if (rio_uncalled(vm, k) && !rio_uncalled(vm, c->curProc)) {
    rio_FAIL(, "survey: a proc it didn't reach, called");
  }
}

// ------------------------------------------------------------------ storage

// n slots from the first free one.
int rio_allocSlots(rio_Vm *vm, int n) {
  rio_Compiler *c = vm->compiler;
  int first = (int)c->freeSlot, s;
  c->freeSlot += (uint32_t)n;
  if (c->freeSlot > c->slotHigh) {
    c->slotHigh = c->freeSlot;
    if (c->slotHigh > c->limits.slots || c->slotHigh * 4 > vm->top) {
      rio_FAIL_FULL(0, rio_Table_slots, "out of slots");
    }
  }
  for (s = first; s < (int)c->freeSlot; s++) { // fresh: they view nothing yet
    rio_bitClear(c->localViews, (uint32_t)s);
    rio_bitClear(c->paramViews, (uint32_t)s);
  }
  return first;
}

// bytes for good, from the top of mem down (big values); returns their address.
uint32_t rio_allocHigh(rio_Vm *vm, uint32_t bytes) {
  rio_Compiler *c = vm->compiler;
  bytes = rio_align4(bytes);
  if (vm->top < bytes || vm->top - bytes < c->slotHigh * 4) {
    c->bigWanted = bytes;
    c->bigLeft = vm->top > c->slotHigh * 4 ? vm->top - c->slotHigh * 4 : 0;
    rio_FAIL(0, "out of memory");
  }
  c->bigBytes += bytes;
  if (c->curProc >= 0) c->procDefs[c->curProc].bigBytes += bytes; // for the memory report
  return vm->top -= bytes;
}

// n consecutive constants with these values, reusing ones already there; bit j of addrBits: word j
// is a slot address (those are renumbered later, so they never match plain numbers; words past the
// 32nd never are). Returns the first.
#define rio_ADDR_BIT(bits, j) ((j) < 32 && ((bits) >> (j) & 1))
int rio_findConsts(rio_Vm *vm, const uint32_t *values, int n, int addrBits) {
  rio_Compiler *c = vm->compiler;
  rio_Val *memWords = (rio_Val *)vm->mem;
  uint32_t i;
  int j;
  for (i = 1; i + (uint32_t)n <= vm->constCount; i++) {
    for (j = 0; j < n; j++) {
      uint32_t k = i + (uint32_t)j;
      if (
        memWords[k].u != values[j] || rio_bitGet(c->constIsString, k) ||
        rio_bitGet(c->constIsAddr, k) != rio_ADDR_BIT(addrBits, j)
      ) {
        break;
      }
    }
    if (j == n) {
      if (c->counting) rio_surveyConsts(vm, i, (uint32_t)n, 1);
      return (int)i;
    }
  }
  if (!(i = (uint32_t)rio_newConsts(vm, n))) return 0;
  for (j = 0; j < n; j++) {
    memWords[i + (uint32_t)j].u = values[j];
    if (rio_ADDR_BIT(addrBits, j)) rio_bitSet(c->constIsAddr, i + (uint32_t)j);
  }
  return (int)i;
}

int rio_constSlot(rio_Vm *vm, uint32_t value) { return rio_findConsts(vm, &value, 1, 0); }

// Marks the slots of [addr, addr + bytes) as address-taken (they can't become C locals in AOT, and
// their proc keeps its own frame); returns addr.
uint32_t rio_expose(rio_Vm *vm, uint32_t addr, uint32_t bytes) {
  rio_Compiler *c = vm->compiler;
  uint32_t w;
  for (w = addr / 4; w < c->limits.slots && w * 4 < addr + bytes; w++) {
    if (c->literalCount && !rio_bitGet(c->exposed, w)) { // logged: an open literal may be undone
      if (c->exposedCount < sizeof c->exposedLog / sizeof c->exposedLog[0]) {
        c->exposedLog[c->exposedCount] = (uint16_t)w;
      }
      c->exposedCount++;
    }
    rio_bitSet(c->exposed, w);
  }
  return addr;
}

// A constant holding the address of [addr, addr + bytes).
int rio_addrConst(rio_Vm *vm, uint32_t addr, uint32_t bytes) {
  uint32_t v = rio_expose(vm, addr, bytes);
  return rio_findConsts(vm, &v, 1, 1);
}

// ------------------------------------------------------------------ peepholes

// May the last instruction be changed? not when a jump lands after it, or it's the previous REPL
// piece's.
static int rio_canFuse(rio_Vm *vm) { return vm->compiler->lastLabel != vm->codeLen; }

// The last instruction (and its data word), if it's an idx writing temporary slot d.
static rio_Instr *rio_lastIndex(rio_Vm *vm, int d) {
  rio_Instr *in = vm->codeLen >= 2 ? &vm->code[vm->codeLen - 2] : 0;
  return in && d >= (int)vm->compiler->liveSlots && rio_canFuse(vm) && in->op == rio_Op_idx &&
    in->a == d ? in : 0;
}

// If the last instruction wrote temporary slot `from`, makes it write `to` instead.
int rio_retarget(rio_Vm *vm, int from, int to) {
  rio_Instr *in;
  if (!vm->codeLen || !rio_canFuse(vm) || from < (int)vm->compiler->liveSlots) return 0;
  in = &vm->code[vm->codeLen - 1];
  if (
    in->op == rio_Op_data && vm->codeLen >= 2 &&
    (in[-1].op == rio_Op_ldx || in[-1].op == rio_Op_ldxb)
  ) {
    in--;
  }
  if (
    (in->op > rio_Op_lastScalar && in->op != rio_Op_ldx && in->op != rio_Op_ldxb) || in->a != from
  ) {
    return 0;
  }
  in->a = (uint16_t)to;
  return 1;
}

// ------------------------------------------------------------------ views of local memory

// A proc's own memory keeps its type for good, so a view of it is always memory-safe, but the next
// call rewrites it: returning one, or storing one where it outlives the call, is almost always a
// bug. A view that comes in as a parameter may be one of the caller's, so it's only borrowed: it
// can't be stored where it outlives the call either (its bytes can be copied). And a call's result,
// if it's a view, may view what was passed in, so it's taken as a view of the caller's own memory
// when any argument was. So every rule is about one proc's own code: no proc's body changes what
// its callers may do.

// e is storage of the proc being compiled.
int rio_isLocalMemory(rio_Vm *vm, const rio_Expr *e) {
  rio_ProcDef *p;
  uint32_t a;
  if (vm->compiler->curProc < 0 || e->kind != rio_ExprKind_static) return 0;
  p = &vm->compiler->procDefs[vm->compiler->curProc];
  a = (uint32_t)e->value;
  return (a / 4 >= p->frameStart && a < vm->top) || (a >= vm->top && a < p->bigTop);
}

int rio_isLocalView(rio_Vm *vm, const rio_Expr *e) {
  int k = rio_type(vm, e->type)->kind;
  return e->localView || (
    (k == rio_TypeKind_array || k == rio_TypeKind_builder) &&
    (rio_isLocalMemory(vm, e) || e->byAddr)
  );
}

// A slot's view mark (bits: localViews or paramViews), read and written only within the slots the
// sets are sized for: a big local's memory, above them, isn't a slot. Past them, read as marked (a
// view may be there: the checks stricter, never looser), and written nowhere.
static int rio_viewMarked(rio_Vm *vm, const uint8_t *bits, uint32_t s) {
  return s >= vm->compiler->limits.slots || rio_bitGet(bits, s);
}
static void rio_viewMark(rio_Vm *vm, uint8_t *bits, uint32_t s, int on) {
  if (s >= vm->compiler->limits.slots) return;
  if (on) {
    rio_bitSet(bits, s);
  } else {
    rio_bitClear(bits, s);
  }
}

// e's marks from its slots as well: a value in this proc's slots holds a view of the proc's own
// memory, or one that came in through a parameter, when any of its words does (a struct, array or
// union as a whole).
void rio_slotMarks(rio_Vm *vm, rio_Expr *e) {
  rio_Compiler *c = vm->compiler;
  uint32_t s, end;
  if (
    c->curProc < 0 || e->kind != rio_ExprKind_static || !rio_isLocalMemory(vm, e) ||
    (uint32_t)e->value >= vm->top
  ) {
    return;
  }
  for (s = (uint32_t)e->value / 4, end = s + (uint32_t)rio_typeWords(vm, e->type); s < end; s++) {
    if (rio_viewMarked(vm, c->localViews, s)) e->localView = 1;
    if (rio_viewMarked(vm, c->paramViews, s)) e->fromParam = 1;
  }
}

// e, a field or element named exactly in this proc's slots, holds what its own words do (a store of
// the whole marked them all).
void rio_partMarks(rio_Vm *vm, rio_Expr *e) {
  if (vm->compiler->curProc < 0 || !rio_isLocalMemory(vm, e) || (uint32_t)e->value >= vm->top) {
    return;
  }
  e->localView = 0;
  e->fromParam = 0;
  rio_slotMarks(vm, e);
}

// Marks (or unmarks) the slots at addr as holding a local view.
void rio_markLocalView(rio_Vm *vm, uint32_t addr, int words, int on) {
  uint32_t s = addr / 4;
  for (; words-- > 0; s++) rio_viewMark(vm, vm->compiler->localViews, s, on);
}

// Marks (or unmarks) the slots at addr as holding a view that came in through a parameter.
void rio_markParamView(rio_Vm *vm, uint32_t addr, int words, int fromParam) {
  uint32_t s = addr / 4;
  for (; words-- > 0; s++) rio_viewMark(vm, vm->compiler->paramViews, s, fromParam);
}

// The words of a value of type at addr that hold views: all of a view's (or a union's, whichever
// type it holds), and those in structs and arrays. on: marks them in bits (as holding views of its
// kind); else whether they're all already marked.
static int rio_heldWords(rio_Vm *vm, int type, uint32_t addr, uint8_t *bits, int on) {
  rio_Type *ty = rio_type(vm, type);
  uint32_t i, s, end;
  if (!ty->hasRefs) return 1;
  if (ty->kind == rio_TypeKind_struct) {
    for (i = 0; i < ty->fieldCount; i++) {
      rio_Field *f = rio_field(vm, ty->firstField + i);
      // A static field's views last.
      if (
        !f->bits && !rio_bitGet(vm->compiler->staticFields, ty->firstField + i) &&
        !rio_heldWords(vm, f->type, addr + f->offset, bits, on)
      ) {
        return 0;
      }
    }
    return 1;
  }
  if (ty->kind == rio_TypeKind_array) {
    for (i = 0; i < ty->count; i++) {
      if (!rio_heldWords(vm, ty->elem, addr + i * rio_type(vm, ty->elem)->size, bits, on)) return 0;
    }
    return 1;
  }
  for (s = addr / 4, end = s + (uint32_t)rio_typeWords(vm, type); s < end; s++) {
    if (on) {
      rio_viewMark(vm, bits, s, 1);
    } else if (s >= vm->compiler->limits.slots || !rio_bitGet(bits, s)) {
      // Past the slots: not known to hold one, the stricter answer here.
      return 0;
    }
  }
  return 1;
}

// Marks the words of a value of type at addr that hold views: as holding views of the proc's own
// memory (local), or ones that came in through a parameter (param), if so.
void rio_markHeld(rio_Vm *vm, int type, uint32_t addr, int local, int param) {
  if (local) rio_heldWords(vm, type, addr, vm->compiler->localViews, 1);
  if (param) rio_heldWords(vm, type, addr, vm->compiler->paramViews, 1);
}

// A value of type has memory of its own that a view could view: an array or a builder in it.
static int rio_hasOwnMemory(rio_Vm *vm, int type) {
  rio_Type *ty = rio_type(vm, type);
  uint32_t i;
  if (ty->kind == rio_TypeKind_array || ty->kind == rio_TypeKind_builder) return 1;
  if (ty->kind != rio_TypeKind_struct && ty->kind != rio_TypeKind_union) return 0;
  for (i = 0; i < ty->fieldCount; i++) {
    rio_Field *f = rio_field(vm, ty->firstField + i);
    if (!f->bits && f->type != rio_TypeId_void && rio_hasOwnMemory(vm, f->type)) return 1;
  }
  return 0;
}

// What a view a call returns may view, from a place passed by its address (self, a & parameter):
// the place itself, when it's this proc's own memory with memory of its own in it, and what it
// holds. Adds to local and from, as rio_resultMarks takes them.
void rio_placeMarks(rio_Vm *vm, const rio_Expr *place, int *local, int *from) {
  rio_Expr held = *place;
  rio_slotMarks(vm, &held);
  *local |= held.localView || (rio_isLocalMemory(vm, place) && rio_hasOwnMemory(vm, place->type));
  *from |= held.fromParam;
}

// r, a call's result copied out: a view in it may view what went in, so it's marked as that was
// (local: the proc's own memory went in; from: a view that came in as a parameter).
void rio_resultMarks(rio_Vm *vm, rio_Expr *r, int local, int from) {
  rio_Type *ty = rio_type(vm, r->type);
  if (!rio_isViewKind(ty->kind) && !(rio_isAggregate(ty->kind) && ty->hasRefs)) return;
  r->localView = (uint8_t)local;
  r->fromParam = (uint8_t)from;
  if (rio_isAggregate(ty->kind) && vm->compiler->curProc >= 0) {
    rio_markHeld(vm, r->type, (uint32_t)r->value, local, from);
  }
}

// e is the result of the proc being compiled, or in it.
static int rio_isResult(rio_Vm *vm, const rio_Expr *e) {
  rio_ProcDef *p = &vm->compiler->procDefs[vm->compiler->curProc];
  uint32_t addr = (uint32_t)e->value;
  if (p->resultType == rio_TypeId_void) return 0;
  // Through its slot.
  if (rio_byAddress(rio_type(vm, p->resultType))) {
    return e->kind == rio_ExprKind_indirect && addr == p->resultAt / 4;
  }
  return e->kind == rio_ExprKind_static && addr >= p->resultAt &&
    addr < p->resultAt + (uint32_t)rio_typeWords(vm, p->resultType) * 4;
}

// A value returned (as itself, or wrapped in the result's union) mustn't view the proc's own
// memory, which the next call rewrites, nor hold such a view (an array returned as a view, a view
// of it).
void rio_checkReturned(rio_Vm *vm, const rio_Expr *e, int resultType) {
  rio_Type *ty = rio_type(vm, rio_valueType(e->type));
  rio_Expr held = *e;
  if (
    (rio_isViewKind(ty->kind) || rio_isViewKind(rio_type(vm, resultType)->kind)) &&
    rio_isLocalView(vm, e)
  ) {
    rio_FAIL(
      , "this returns a view of the proc's own memory, which the next call rewrites: make that "
        "memory global, or have the caller pass it in"
    );
  }
  // -> static T: what it returns lasts.
  if (rio_bitGet(vm->compiler->staticResults, (uint32_t)vm->compiler->curProc)) {
    rio_slotMarks(vm, &held);
    if (rio_isLocalView(vm, &held) || held.fromParam) {
      rio_FAIL(
        , "this proc's result is static: return a view that lasts, a literal's, a constant's or a "
          "global's, not a local's or a parameter's"
      );
    }
  }
  if (!rio_isAggregate(ty->kind) || !ty->hasRefs) return;
  rio_slotMarks(vm, &held);
  if (held.localView) {
    rio_FAIL(
      , "this holds a view of the proc's own memory, which the next call rewrites: make that "
        "memory global, or have the caller pass it in"
    );
  }
}

// A view stored into dst: into a local of this proc, that local now holds a view of the proc's own
// memory, or one that came in through a parameter, or no longer does; anywhere else, it mustn't be
// either. Only a store in the local's own block surely runs before the code after it, so only there
// does the local stop holding what it held (a store in an if that may not run can't hide it). And
// in a loop, code before the store runs after it too, so a local from before the loop can't start
// holding such a view there. A struct, array or union holding views goes by what it holds (it's
// copied, so where it is doesn't matter).
static void rio_storeView(rio_Vm *vm, const rio_Expr *dst, const rio_Expr *src) {
  rio_Compiler *c = vm->compiler;
  rio_Expr held = *src;
  int holds = rio_isAggregate(rio_type(vm, dst->type)->kind), isLocal, newLocal;
  if (c->curProc < 0 || c->storingArgs) return;
  if (rio_isResult(vm, dst)) return; // rio_checkReturned's
  if (holds) rio_slotMarks(vm, &held);
  isLocal = holds ? held.localView : rio_isLocalView(vm, src);
  src = &held;
  if (dst->staticField && (isLocal || src->fromParam)) { // a static field: it keeps only what lasts
    rio_FAIL(
      , "this field is static: it holds only views that last, a literal's, a constant's or a "
        "global's, not a local's or a parameter's"
    );
  }
  if (
    dst->kind == rio_ExprKind_static && rio_isLocalMemory(vm, dst) && (uint32_t)dst->value < vm->top
  ) {
    uint32_t at = (uint32_t)dst->value;
    int words = rio_typeWords(vm, dst->type), b = c->blockCount - 1;
    // In its own block.
    if (c->blocks[b].kind == rio_Block_proc || at / 4 >= c->blocks[b].liveSlots) {
      rio_markLocalView(vm, at, words, 0);
      rio_markParamView(vm, at, words, 0);
      rio_markHeld(vm, dst->type, at, isLocal, src->fromParam);
      return;
    }
    // What it starts holding here.
    newLocal = isLocal && !rio_heldWords(vm, dst->type, at, c->localViews, 0);
    if (newLocal || (src->fromParam && !rio_heldWords(vm, dst->type, at, c->paramViews, 0))) {
      for (b = c->blockCount - 1; b >= 0 && c->blocks[b].kind != rio_Block_proc; b--) {
        if (c->blocks[b].kind >= rio_Block_loop && at / 4 < c->blocks[b].liveSlots) {
          rio_FAIL(
            , newLocal ?
              "a view of the proc's own memory, in a loop, into a variable from before it that "
                "held none: give it one where it's declared, or declare it in the loop" :
              "a view that came in as a parameter, in a loop, into a variable from before it "
                "that held none: give it one where it's declared, or declare it in the loop"
          );
        }
      }
    }
    rio_markHeld(vm, dst->type, at, isLocal, src->fromParam);
  } else if (isLocal) {
    rio_FAIL(
      , holds ?
        "this holds a view of the proc's own memory, which would outlive the call: make that "
          "memory global, or have the caller pass it in" :
        "this view of the proc's own memory would outlive the call: make that memory global, or "
          "have the caller pass it in"
    );
  } else if (src->fromParam) {
    rio_FAIL(
      , holds ?
        "this holds a view that came in as a parameter, so it may view the caller's own memory: "
          "copy its bytes to keep them past the call" :
        "this view came in as a parameter, so it may view the caller's own memory: copy its "
          "bytes (a Blob builder's pushAll) to keep them past the call"
    );
  }
}

// ------------------------------------------------------------------ values

// A value in the compiler's temporary slots (a call's or an expression's result), or a literal kept
// with the constants: a computed value, not a variable.
int rio_isTemp(rio_Vm *vm, const rio_Expr *e) {
  rio_Compiler *c = vm->compiler;
  int i;
  if (e->kind != rio_ExprKind_static) return 0;
  if (
    (e->access & rio_Access_literal) ||
    ((uint32_t)e->value >= c->liveSlots * 4 && (uint32_t)e->value < vm->top)
  ) {
    return 1;
  }
  for (i = 0; i < c->roomCount; i++) { // a big room in use: a copy's or a result's
    if (
      c->rooms[i].busy && (uint32_t)e->value >= c->rooms[i].at &&
      (uint32_t)e->value < c->rooms[i].at + c->rooms[i].size
    ) {
      return 1;
    }
  }
  return 0;
}

// ------------------------------------------------------------------ by address
// See plans/big-values.md.

// e is changed, or a reference or a view of it is made: when it's a by-address parameter's place,
// the proc may change its parameters, so its callers copy what they pass it.
void rio_noteChange(rio_Vm *vm, const rio_Expr *e) {
  rio_Compiler *c = vm->compiler;
  if (e->byAddr && c->curProc >= 0) c->procDefs[c->curProc].changesParams = 1;
}

// A parameter passed by address: not a & one, of a type that goes so.
int rio_byAddressParam(rio_Vm *vm, const rio_Param *p) {
  return !p->refType && rio_byAddress(rio_type(vm, p->type));
}

// The words a parameter takes in its proc's frame.
int rio_paramWords(rio_Vm *vm, const rio_Param *p) {
  return p->refType || rio_byAddressParam(vm, p) ? 1 : rio_typeWords(vm, p->type);
}

// The slot holds where the current proc's by-address memory is: a parameter's, or a reference into
// one.
int rio_isByAddrSlot(rio_Vm *vm, int slot) {
  rio_Compiler *c = vm->compiler;
  rio_ProcDef *p;
  int i;
  if (c->curProc < 0) return 0;
  p = &c->procDefs[c->curProc];
  for (i = 0; i < p->paramCount; i++) {
    if (
      (int)(c->params[p->firstParam + i].addr / 4) == slot &&
      rio_byAddressParam(vm, &c->params[p->firstParam + i])
    ) {
      return 1;
    }
  }
  for (i = 0; i < c->byAddrRefCount; i++) {
    if (c->byAddrRefs[i] == slot) return 1;
  }
  return 0;
}

// The slot, a reference's, now holds where by-address memory is (on), or something else.
void rio_byAddrRef(rio_Vm *vm, int slot, int on) {
  rio_Compiler *c = vm->compiler;
  int i;
  for (i = 0; i < c->byAddrRefCount && c->byAddrRefs[i] != slot; i++) {}
  if (!on && i < c->byAddrRefCount) {
    c->byAddrRefs[i] = c->byAddrRefs[--c->byAddrRefCount];
  } else if (on && i == c->byAddrRefCount) {
    if (i < (int)(sizeof c->byAddrRefs / sizeof c->byAddrRefs[0])) {
      c->byAddrRefs[c->byAddrRefCount++] = (uint16_t)slot;
    } else if (c->curProc >= 0) {
      // Too many to follow: as if changed.
      c->procDefs[c->curProc].changesParams = 1;
    }
  }
}

// High memory for a copy or a result, for this statement: a room the proc had and isn't using, or a
// new one (rooms are free again at the next statement at the proc's own level: rio_statement).
uint32_t rio_bigRoom(rio_Vm *vm, uint32_t bytes) {
  rio_Compiler *c = vm->compiler;
  uint32_t at;
  int i;
  bytes = rio_align4(bytes);
  for (i = 0; i < c->roomCount; i++) {
    if (!c->rooms[i].busy && c->rooms[i].size >= bytes) {
      c->rooms[i].busy = 1;
      return c->rooms[i].at;
    }
  }
  at = rio_allocHigh(vm, bytes);
  // Past them: kept for good.
  if (c->roomCount < (int)(sizeof c->rooms / sizeof c->rooms[0]) && !rio_failed(vm)) {
    c->rooms[c->roomCount].at = at;
    c->rooms[c->roomCount].size = bytes;
    c->rooms[c->roomCount++].busy = 1;
  }
  return at;
}

// e, a big room's value, becomes a variable's for good: 1 (the room is no longer reused), else 0.
int rio_takeRoom(rio_Vm *vm, const rio_Expr *e) {
  rio_Compiler *c = vm->compiler;
  int i;
  for (i = 0; i < c->roomCount && e->kind == rio_ExprKind_static; i++) {
    if (c->rooms[i].busy && c->rooms[i].at == (uint32_t)e->value) {
      c->rooms[i] = c->rooms[--c->roomCount];
      return 1;
    }
  }
  return 0;
}

// Room for a value of this type passed or returned by address: temporaries, or a big room.
rio_Expr rio_room(rio_Vm *vm, int type) {
  int words = rio_typeWords(vm, type);
  if (words <= rio_SMALL_WORDS) {
    return rio_exprOf(rio_ExprKind_static, type, rio_allocSlots(vm, words) * 4);
  }
  return rio_exprOf(rio_ExprKind_static, type, (int32_t)rio_bigRoom(vm, rio_type(vm, type)->size));
}

// ------------------------------------------------------------------ literals of constants

// A top-level variable from a literal of constants (rio_constLiteral) starts as its words: they
// become the variable, with nothing run to set it. Such data comes down from the top of the
// constants' room while compiling, and is moved to just after the constants at the end
// (rio_shareFrames), so an image keeps it with them. The literal's own constants go, when nothing
// else has them. 0: no room.
int rio_literalData(rio_Vm *vm, rio_Expr *e) {
  rio_Compiler *c = vm->compiler;
  rio_Val *memWords = (rio_Val *)vm->mem;
  uint32_t words = (uint32_t)rio_typeWords(vm, e->type), k = (uint32_t)e->value / 4, at, i;
  int fresh = c->freshLiteral == (int32_t)k && k + words == vm->constCount;
  if (vm->constCap < words || vm->constCap - words < (fresh ? k : vm->constCount)) return 0;
  at = vm->constCap - words;
  memmove(&memWords[at], &memWords[k], words * 4); // at >= k: from the end, for the marks too
  for (i = words; i-- > 0;) {
    if (rio_bitGet(c->constIsString, k + i)) {
      rio_bitSet(c->constIsString, at + i);
    } else {
      rio_bitClear(c->constIsString, at + i);
    }
  }
  if (fresh) {
    for (i = k; i < at && i < k + words; i++) rio_bitClear(c->constIsString, i);
    vm->constCount = k;
  }
  c->freshLiteral = 0;
  vm->constCap = at;
  e->value = (int32_t)at * 4;
  e->access = 0;
  return 1;
}

// A literal opens: where compiling is now, in case its values all turn out to be constants.
void rio_openLiteral(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  rio_LiteralMark *m;
  if (!c->literalCount) c->exposedCount = 0;
  // Too deep: built as it is.
  if (c->literalCount++ >= (int)(sizeof c->literals / sizeof c->literals[0])) return;
  m = &c->literals[c->literalCount - 1];
  m->codeLen = vm->codeLen;
  m->constCount = vm->constCount;
  m->freeSlot = c->freeSlot;
  m->slotHigh = c->slotHigh;
  m->poolCap = c->poolCap;
  m->lineCount = c->lineCount;
  m->lastLine = c->lastLine;
  m->lastLinePc = c->lastLinePc;
  m->exposedCount = c->exposedCount;
  m->peak = 0;
}

// A literal's code, run while compiling: its temporaries' words, and what each is.
typedef struct {
  rio_Vm *vm;
  uint32_t lo, n; // the temporaries: slots lo to lo + n
  uint32_t *w;
  uint8_t *kind; // rio_LitKind
  int bad; // it did something other than move constants around
} rio_LitRun;
// A String's pool offset, a slot's address: placed later.
enum { rio_LitKind_number, rio_LitKind_string, rio_LitKind_addr };

// slot s's word: a constant, or a temporary.
static uint32_t rio_litRead(rio_LitRun *run, uint32_t s, uint8_t *kind) {
  rio_Compiler *c = run->vm->compiler;
  *kind = rio_LitKind_number;
  if (s < run->vm->constCount) {
    if (rio_bitGet(c->constIsString, s)) {
      *kind = rio_LitKind_string;
    } else if (rio_bitGet(c->constIsAddr, s)) {
      *kind = rio_LitKind_addr;
    }
    return ((rio_Val *)run->vm->mem)[s].u;
  }
  if (s >= run->lo && s - run->lo < run->n) {
    *kind = run->kind[s - run->lo];
    return run->w[s - run->lo];
  }
  run->bad = 1;
  return 0;
}

static void rio_litWrite(rio_LitRun *run, uint32_t s, uint32_t v, uint8_t kind) {
  if (s < run->lo || s - run->lo >= run->n) {
    run->bad = 1;
    return;
  }
  run->w[s - run->lo] = v;
  run->kind[s - run->lo] = kind;
}

// The byte offset in the temporaries that the address constant in slot s points at, with room for
// bytes.
static uint32_t rio_litAddr(rio_LitRun *run, uint32_t s, uint32_t bytes) {
  uint8_t kind;
  uint32_t a = rio_litRead(run, s, &kind);
  if (
    s >= run->vm->constCount || kind != rio_LitKind_addr || a < run->lo * 4 ||
    a - run->lo * 4 + bytes > run->n * 4
  ) {
    run->bad = 1;
    return 0;
  }
  return a - run->lo * 4;
}

// bytes [at, at + bytes) were written as plain bytes: their words are numbers now (only part of a
// String's or an address's written: it's no longer one).
static void rio_litBytes(rio_LitRun *run, uint32_t at, uint32_t bytes) {
  uint32_t w;
  for (w = at / 4; w * 4 < at + bytes; w++) {
    if (run->kind[w] && (at > w * 4 || at + bytes < w * 4 + 4)) run->bad = 1;
    run->kind[w] = rio_LitKind_number;
  }
}

// The end of the temporaries the code from pc writes: past what it writes in slots and through
// addresses.
static uint32_t rio_litEnd(rio_Vm *vm, uint32_t pc, uint32_t end) {
  rio_Val *memWords = (rio_Val *)vm->mem;
  for (; pc < vm->codeLen; pc++) {
    rio_Instr *in = &vm->code[pc];
    uint32_t to = 0;
    switch (in->op) {
    case rio_Op_mov: {
      to = in->a + 1u;
      break;
    }
    case rio_Op_mov2: {
      to = in->a + 2u;
      break;
    }
    case rio_Op_movn: {
      to = in->a + (uint32_t)in->c;
      break;
    }
    case rio_Op_zero:
    case rio_Op_copy:
    case rio_Op_stw:
    case rio_Op_stb: {
      uint32_t bytes = in->op == rio_Op_zero ? (in->b | (uint32_t)in->c << 16) :
        in->op == rio_Op_copy ? in->c : in->c + 4u;
      if (in->a < vm->constCount) to = (memWords[in->a].u + bytes + 3) / 4;
      break;
    }
    }
    if (to > end) end = to;
  }
  return end;
}

// A literal closes, e its value in temporaries. When its code only moved constants around, it's run
// now instead: the words it leaves are kept with the constants, its code is dropped, and e becomes
// them, a read-only computed value (so a 64-Int table is its 64 words, not those and 64
// instructions storing them). A builder isn't, since it's changed in place.
void rio_constLiteral(rio_Vm *vm, rio_Expr *e) {
  rio_Compiler *c = vm->compiler;
  rio_Val *memWords = (rio_Val *)vm->mem;
  rio_LiteralMark *m;
  rio_LitRun run;
  uint32_t words = (rio_type(vm, e->type)->size + 3) / 4, first, pc, i, j, k, at, room, peakConsts,
    peakSlots;
  uint8_t *scratch = c->pool + ((c->poolUsed + 3) & ~3u), kd;
  int strings = 0;
  if (c->literalCount-- > (int)(sizeof c->literals / sizeof c->literals[0])) return;
  m = &c->literals[c->literalCount];
  // The literal it's in: the most this one and any in it took, should that one be undone.
  if (c->literalCount > 0) {
    rio_LiteralMark *in = &c->literals[c->literalCount - 1];
    uint32_t most = m->peak > c->slotHigh ? m->peak : c->slotHigh;
    if (most > in->peak) in->peak = most;
  }
  if (
    rio_failed(vm) || e->kind != rio_ExprKind_static ||
    rio_type(vm, e->type)->kind == rio_TypeKind_builder ||
    c->exposedCount > sizeof c->exposedLog / sizeof c->exposedLog[0]
  ) {
    return;
  }
  run.vm = vm;
  run.lo = m->freeSlot;
  run.n = rio_litEnd(vm, m->codeLen, run.lo) - run.lo;
  run.bad = 0;
  room = c->poolCap > (uint32_t)(scratch - c->pool) ?
    c->poolCap - (uint32_t)(scratch - c->pool) :
    0;
  if (run.n * 5 + 4 > c->scratchMost) c->scratchMost = run.n * 5 + 4;
  // No room to run it: again with more; what's folded never depends on room.
  if (room / 5 < run.n) rio_FAIL_FULL(, rio_Table_room, "out of compiler memory");
  run.w = (uint32_t *)(void *)scratch;
  run.kind = scratch + run.n * 4;
  memset(scratch, 0, run.n * 5);
  for (pc = m->codeLen; pc < vm->codeLen && !run.bad; pc++) {
    rio_Instr *in = &vm->code[pc];
    uint8_t *b = (uint8_t *)run.w;
    uint32_t from, bytes, v;
    switch (in->op) {
    case rio_Op_mov:
    case rio_Op_mov2:
    case rio_Op_movn: {
      for (j = 0; j < (in->op == rio_Op_mov ? 1u : in->op == rio_Op_mov2 ? 2u : in->c); j++) {
        v = rio_litRead(&run, in->b + j, &kd);
        rio_litWrite(&run, in->a + j, v, kd);
      }
      break;
    }
    case rio_Op_zero: {
      bytes = in->b | (uint32_t)in->c << 16;
      at = rio_litAddr(&run, in->a, bytes);
      if (run.bad) break;
      memset(b + at, 0, bytes);
      rio_litBytes(&run, at, bytes);
      break;
    }
    case rio_Op_copy: {
      bytes = in->c;
      at = rio_litAddr(&run, in->a, bytes);
      from = rio_litAddr(&run, in->b, bytes);
      if (run.bad) break;
      memmove(b + at, b + from, bytes);
      if ((at | from | bytes) & 3) {
        rio_litBytes(&run, at, bytes);
      } else {
        memmove(run.kind + at / 4, run.kind + from / 4, bytes / 4);
      }
      break;
    }
    case rio_Op_stw:
    case rio_Op_stb: {
      bytes = in->op == rio_Op_stw ? 4 : 1;
      at = rio_litAddr(&run, in->a, in->c + bytes) + in->c;
      v = rio_litRead(&run, in->b, &kd);
      if (run.bad) break;
      if (bytes == 4 && !(at & 3)) {
        rio_litWrite(&run, run.lo + at / 4, v, kd);
      } else if (kd) {
        run.bad = 1;
      } else {
        memcpy(b + at, &v, bytes); // little-endian: its low byte
        rio_litBytes(&run, at, bytes);
      }
      break;
    }
    default: run.bad = 1;
    }
  }
  first = (uint32_t)e->value / 4;
  if (run.bad || first < run.lo || first - run.lo + words > run.n) return;
  first -= run.lo;
  for (i = 0; i < words; i++) {
    if (run.kind[first + i] == rio_LitKind_addr) return; // a view of a variable: built as it is
    strings |= run.kind[first + i] == rio_LitKind_string;
  }
  // Nor on the table's size.
  if (m->constCount + words > vm->constCap) rio_FAIL_FULL(, rio_Table_consts, "too many constants");
  // Undone: its code, constants, temporaries, lines and address-taken marks (the most used, noted
  // first).
  if (vm->constCount + (c->limits.consts - vm->constCap) > c->constsMost) {
    c->constsMost = vm->constCount + (c->limits.consts - vm->constCap);
  }
  if (c->slotHigh > c->slotsMost) c->slotsMost = c->slotHigh;
  // The most it took, or room for its words, above.
  peakConsts = vm->constCount > m->constCount + words ? vm->constCount : m->constCount + words;
  // A literal in it undone before it: its most too.
  peakSlots = m->peak > c->slotHigh ? m->peak : c->slotHigh;
  if (peakSlots > c->slotsMost) c->slotsMost = peakSlots;
  vm->codeLen = m->codeLen;
  for (k = m->constCount; k < vm->constCount; k++) {
    rio_bitClear(c->constIsString, k);
    rio_bitClear(c->constIsAddr, k);
  }
  vm->constCount = m->constCount;
  c->freeSlot = m->freeSlot;
  c->slotHigh = m->slotHigh;
  c->poolCap = m->poolCap;
  c->lineCount = m->lineCount;
  c->lastLine = m->lastLine;
  c->lastLinePc = m->lastLinePc;
  for (; c->exposedCount > m->exposedCount; c->exposedCount--) {
    rio_bitClear(c->exposed, c->exposedLog[c->exposedCount - 1]);
  }
  // Its words, as constants: the same words already there are shared, unless they hold Strings.
  if (!strings) {
    k = (uint32_t)rio_findConsts(vm, run.w + first, (int)words, 0);
    c->freshLiteral = k + words == vm->constCount && k >= m->constCount ? (int32_t)k : 0;
  } else {
    k = (uint32_t)rio_newConsts(vm, (int)words); // room for them: checked above
    for (i = 0; i < words; i++) {
      memWords[k + i].u = run.w[first + i];
      if (run.kind[first + i] == rio_LitKind_string) rio_bitSet(c->constIsString, k + i);
    }
    c->freshLiteral = (int32_t)k;
  }
  if (c->counting) {
    rio_surveyUndo(
      vm, peakConsts > vm->constCount ? peakConsts - vm->constCount : 0, peakSlots - c->slotHigh
    );
  }
  e->value = (int32_t)k * 4;
  e->access = rio_Access_readOnly | rio_Access_literal;
}

void rio_needValue(rio_Vm *vm, rio_Expr *e) {
  if (e->kind > rio_ExprKind_indirect) {
    rio_FAIL(, e->kind == rio_ExprKind_void ? "no value" : "not a value");
  }
  if (e->access & rio_Access_ref) rio_FAIL(, "&x only goes to a & parameter or name := &x");
}

// The proc being compiled calls through a proc value, itself or through a proc it calls: a callback
// can't, since calls through values could then come around to it.
void rio_callsValues(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  if (c->curProc < 0) return;
  if (c->procDefs[c->curProc].usedAsValue & 2) {
    rio_FAIL(
      , "a callback proc can't call through proc values, or call procs that do (that could recurse)"
    );
  }
  c->procDefs[c->curProc].callsValues = 1;
}

// Proc e, used where a proc value goes (of type `type`, or its own signature when type < 0),
// becomes the value. Only a proc that never calls through a proc value can be one, so calls through
// values can't recurse.
void rio_toProcValue(rio_Vm *vm, rio_Expr *e, int type) {
  rio_Compiler *c = vm->compiler;
  rio_ProcDef *p = &c->procDefs[e->value];
  int params[16], i, refs = 0;
  if (e->kind == rio_ExprKind_proc && p->typeParams) {
    rio_FAIL(, "a generic proc can't be a proc value: there'd be no T to give it");
  }
  if (e->kind == rio_ExprKind_ffi) { // a host proc: through a proc of its own
    rio_ffiProcValue(vm, e, type);
    return;
  }
  if (p->paramCount > 16) rio_FAIL(, "too many parameters for a proc value");
  if (rio_bitGet(c->staticSelves, (uint32_t)e->value)) {
    rio_FAIL(
      , "a proc that keeps what's passed (static) can't be a proc value yet: a call through it "
        "wouldn't check"
    );
  }
  for (i = 0; i < p->paramCount; i++) {
    rio_Param *param = &c->params[p->firstParam + i];
    // A static result is fine: callers just assume less.
    if (rio_bitGet(c->staticParams, (uint32_t)(p->firstParam + i))) {
      rio_FAIL(
        , "a proc that keeps what's passed (static) can't be a proc value yet: a call through it "
          "wouldn't check"
      );
    }
    params[i] = param->refType ? param->refType : param->type;
    refs |= (param->refType != 0) << i;
  }
  i = rio_procTypeOf(vm, params, p->paramCount, p->resultType, p->optional, refs);
  if (type >= 0 && i != type) rio_FAIL(, "this proc's parameters or result don't match");
  if (!(p->usedAsValue & 2)) {
    rio_FAIL(, "only a callback proc can be a proc value: name :: callback proc(...)");
  }
  p->usedAsValue |= 1;
  *e = rio_exprOf(rio_ExprKind_const, i, e->value + 1);
}

// Makes e a value of type `type`, or fails: Int constants become Floats, an enum's value its number
// (where an Int goes: assigned, passed, returned; not back, where E.fromInt checks it), arrays view
// as slices, builders as builder views, and procs become proc values.
void rio_coerce(rio_Vm *vm, rio_Expr *e, int type) {
  int from, fromKind, toKind;
  // A proc where a proc value goes.
  if (
    (e->kind == rio_ExprKind_proc || e->kind == rio_ExprKind_ffi) &&
    rio_type(vm, type)->kind == rio_TypeKind_proc
  ) {
    rio_toProcValue(vm, e, type);
    return;
  }
  rio_needValue(vm, e);
  from = rio_valueType(e->type);
  type = rio_valueType(type);
  if (e->kind == rio_ExprKind_const && from == rio_TypeId_int && type == rio_TypeId_float) {
    rio_Val v;
    v.f = (float)e->value;
    e->value = v.i;
    e->type = rio_TypeId_float;
    return;
  }
  if (from == type) return;
  fromKind = rio_type(vm, from)->kind;
  toKind = rio_type(vm, type)->kind;
  if (fromKind == rio_TypeKind_enum && type == rio_TypeId_int) { // stored as an Int already
    e->type = rio_TypeId_int;
    return;
  }
  if (
    fromKind == rio_TypeKind_array && toKind == rio_TypeKind_slice &&
    rio_sliceOf(vm, rio_type(vm, from)->elem) == type
  ) {
    if (rio_isTemp(vm, e)) {
      rio_FAIL(, "a computed array has no home to view: store it in a variable first");
    }
    rio_noteChange(vm, e);
    return;
  }
  if (
    fromKind == rio_TypeKind_builder && toKind == rio_TypeKind_builderView &&
    rio_type(vm, type)->elem == rio_type(vm, from)->elem
  ) {
    rio_noteChange(vm, e);
    return;
  }
  if (
    (fromKind == rio_TypeKind_array || fromKind == rio_TypeKind_slice) &&
    toKind == rio_TypeKind_builderView
  ) {
    rio_FAIL(
      , "a builder view needs somewhere to keep its length: declare one first, name: [..]T = array"
    );
  }
  if (fromKind == rio_TypeKind_union && rio_type(vm, from)->elem == type) {
    rio_FAIL(, "this may be nil: check first (if x is T, then x is a T there)");
  }
  rio_FAIL(, "type mismatch");
}

// Makes e indirect through a constant holding its address, for an instruction that takes an address
// (bytes: how much of it is used).
static void rio_indirectViaConst(rio_Vm *vm, rio_Expr *e, uint32_t bytes) {
  e->kind = rio_ExprKind_indirect;
  e->value = rio_addrConst(vm, (uint32_t)e->value, bytes);
  e->offset = 0;
}

// A bitfield place's word, as a plain Int place.
static rio_Expr rio_bitsWord(const rio_Expr *e) {
  rio_Expr w = *e;
  w.bitAt = 0;
  w.bits = 0;
  w.bitSigned = 0;
  return w;
}

// A bitfield's value: its word, shifted down to its bits (a signed one's top bit spread over the
// rest).
static int rio_loadBits(rio_Vm *vm, rio_Expr *e) {
  rio_Expr w = rio_bitsWord(e);
  int at = e->bitAt, n = e->bits, s = rio_toSlot(vm, &w, 0), d = rio_allocSlots(vm, 1);
  if (e->bitSigned) {
    if (32 - at - n) {
      rio_emit(vm, rio_Op_shl, d, s, rio_constSlot(vm, (uint32_t)(32 - at - n)));
      s = d;
    }
    rio_emit(vm, rio_Op_shr, d, s, rio_constSlot(vm, (uint32_t)(32 - n)));
  } else {
    if (at) {
      rio_emit(vm, rio_Op_shr, d, s, rio_constSlot(vm, (uint32_t)at));
      s = d;
    }
    rio_emit(vm, rio_Op_and, d, s, rio_constSlot(vm, (1u << n) - 1));
  }
  return d;
}

// dst's bits = src's low bits; the rest of its word stays.
static void rio_storeBits(rio_Vm *vm, rio_Expr *dst, rio_Expr *src) {
  rio_Expr w = rio_bitsWord(dst), out;
  w.type = rio_TypeId_int; // an enum's or a Bool's bitfield: its word's an Int
  uint32_t mask = ((1u << dst->bits) - 1) << dst->bitAt;
  int v = rio_toSlot(vm, src, 0), old = rio_toSlot(vm, &w, 0), d = rio_allocSlots(vm, 1),
    e = rio_allocSlots(vm, 1);
  if (dst->bitAt) {
    rio_emit(vm, rio_Op_shl, e, v, rio_constSlot(vm, dst->bitAt));
  } else {
    rio_emit(vm, rio_Op_mov, e, v, 0);
  }
  rio_emit(vm, rio_Op_and, e, e, rio_constSlot(vm, mask));
  rio_emit(vm, rio_Op_and, d, old, rio_constSlot(vm, ~mask));
  rio_emit(vm, rio_Op_or, d, d, e);
  out = rio_exprOf(rio_ExprKind_static, rio_TypeId_int, d * 4);
  rio_store(vm, &w, &out);
}

// The error for using a type parameter's value as more than an opaque block of bytes.
const char rio_msgOpaque[] =
  "a T can only be copied, compared with ==, taken from a []T, and passed on (its size is known "
    "only while running)";

// A builder op's data: its element's size, or the slot holding it for a generic proc's T.
void rio_emitElemSize(rio_Vm *vm, int elem) {
  if (rio_type(vm, elem)->kind == rio_TypeKind_param) {
    rio_emitData(vm, rio_typeSizeSlot(vm, elem), 0);
  } else {
    rio_emitData(vm, 0, rio_type(vm, elem)->size);
  }
}

// The slot holding the size of type parameter t, in its generic proc.
int rio_typeSizeSlot(rio_Vm *vm, int t) {
  rio_Type *type = rio_type(vm, t);
  return vm->compiler->procDefs[type->elem].sizeSlots + (int)type->count;
}

// A scalar value: the slot holding it. reuse: e's own temporary slot may be written (fusing an
// index with its load).
int rio_toSlot(rio_Vm *vm, rio_Expr *e, int reuse) {
  int k, d;
  rio_needValue(vm, e);
  if (rio_type(vm, e->type)->kind == rio_TypeKind_param) rio_FAIL(0, rio_msgOpaque);
  if (e->bits) { // loaded: it's the value now, not the place, as its holder goes on to be
    d = rio_loadBits(vm, e);
    *e = rio_bitsWord(e);
    return d;
  }
  k = rio_type(vm, e->type)->kind;
  if (
    k != rio_TypeKind_int && k != rio_TypeKind_float && k != rio_TypeKind_byte &&
    k != rio_TypeKind_bool && k != rio_TypeKind_enum && k != rio_TypeKind_proc &&
    k != rio_TypeKind_ref
  ) {
    rio_FAIL(0, "expected a number");
  }
  if (e->kind == rio_ExprKind_const) return rio_constSlot(vm, (uint32_t)e->value);
  if (e->kind == rio_ExprKind_static) {
    if (k != rio_TypeKind_byte && e->value < rio_SLOTS_END) return e->value >> 2; // it is a slot
    rio_indirectViaConst(vm, e, k == rio_TypeKind_byte ? 1 : 4);
  }
  if (reuse && rio_lastIndex(vm, e->value)) { // fuse index + load
    vm->code[vm->codeLen - 2].op = k == rio_TypeKind_byte ? rio_Op_ldxb : rio_Op_ldx;
    vm->code[vm->codeLen - 1].a = (uint16_t)e->offset;
    return e->value;
  }
  d = reuse && e->value >= (int)vm->compiler->liveSlots ? e->value : rio_allocSlots(vm, 1);
  rio_emit(vm, k == rio_TypeKind_byte ? rio_Op_ldb : rio_Op_ldw, d, e->value, e->offset);
  return d;
}

// A slice, String, Blob or array value: 2 consecutive slots (address, length).
int rio_toSlot2(rio_Vm *vm, rio_Expr *e) {
  rio_Type *ty;
  int d;
  rio_needValue(vm, e);
  ty = rio_type(vm, e->type);
  if (ty->kind == rio_TypeKind_array) {
    if (e->kind == rio_ExprKind_static) { // both known: constants
      uint32_t v[2];
      v[0] = rio_expose(vm, (uint32_t)e->value, ty->size);
      v[1] = ty->count;
      return rio_findConsts(vm, v, 2, 1);
    }
    d = rio_allocSlots(vm, 2);
    rio_emit(vm, rio_Op_lea, d, e->value, e->offset);
    rio_emit(vm, rio_Op_mov, d + 1, rio_constSlot(vm, ty->count), 0);
    return d;
  }
  if (ty->kind != rio_TypeKind_slice) rio_FAIL(0, "expected a slice");
  if (e->kind == rio_ExprKind_static) {
    if (e->value < rio_SLOTS_END - 4) return e->value >> 2; // both words are slots
    rio_indirectViaConst(vm, e, 8);
  }
  d = rio_allocSlots(vm, 2);
  rio_emit(vm, rio_Op_ldw2, d, e->value, e->offset);
  return d;
}

// A builder or builder view: 3 consecutive slots (address of the length word, address of the data,
// capacity).
int rio_toSlot3(rio_Vm *vm, rio_Expr *e) {
  rio_Type *ty;
  int d;
  rio_needValue(vm, e);
  ty = rio_type(vm, e->type);
  if (ty->kind == rio_TypeKind_builder) { // the length word comes first, then the elements
    if (e->kind == rio_ExprKind_static) {
      uint32_t v[3];
      v[0] = rio_expose(vm, (uint32_t)e->value, ty->size);
      v[1] = v[0] + 4;
      v[2] = ty->count;
      return rio_findConsts(vm, v, 3, 3);
    }
    d = rio_allocSlots(vm, 3);
    rio_emit(vm, rio_Op_lea, d, e->value, e->offset);
    rio_emit(vm, rio_Op_lea, d + 1, e->value, e->offset + 4);
    rio_emit(vm, rio_Op_mov, d + 2, rio_constSlot(vm, ty->count), 0);
    return d;
  }
  if (ty->kind != rio_TypeKind_builderView) rio_FAIL(0, "expected a builder");
  if (e->kind == rio_ExprKind_static) {
    if (e->value < rio_SLOTS_END - 12) return e->value >> 2; // all three words are slots
    rio_indirectViaConst(vm, e, 12);
  }
  d = rio_allocSlots(vm, 3);
  rio_emit(vm, rio_Op_ldw2, d, e->value, e->offset);
  rio_emit(vm, rio_Op_ldw, d + 2, e->value, e->offset + 8);
  return d;
}

// The slots holding a slice-like or builder view value.
int rio_toViewSlots(rio_Vm *vm, rio_Expr *e) {
  return rio_type(vm, e->type)->kind == rio_TypeKind_builderView ? rio_toSlot3(vm, e) : rio_toSlot2(
    vm, e
  );
}

// A struct or array: a slot holding its address.
int rio_toAddrSlot(rio_Vm *vm, rio_Expr *e) {
  int d;
  rio_needValue(vm, e);
  if (e->bits) rio_FAIL(0, "a bitfield has no address of its own");
  if (e->kind == rio_ExprKind_static) {
    return rio_addrConst(vm, (uint32_t)e->value, rio_type(vm, e->type)->size);
  }
  if (!e->offset) return e->value;
  d = rio_allocSlots(vm, 1);
  rio_emit(vm, rio_Op_lea, d, e->value, e->offset);
  return d;
}

// ------------------------------------------------------------------ storing

static void rio_storeAggregate(rio_Vm *vm, rio_Expr *dst, rio_Expr *src, const rio_Type *ty) {
  int srcAddr, dstAddr;
  if (
    dst->kind == rio_ExprKind_static && src->kind == rio_ExprKind_static &&
    dst->value < rio_SLOTS_END && src->value < rio_SLOTS_END &&
    !((dst->value | src->value | (int32_t)ty->size) & 3) && ty->size <= rio_SMALL_WORDS * 4
  ) {
    // Both in slots: copy the words, without taking either address.
    if (dst->value != src->value) {
      rio_emit(vm, rio_Op_movn, dst->value >> 2, src->value >> 2, (int)(ty->size / 4));
    }
    return;
  }
  srcAddr = rio_toAddrSlot(vm, src);
  dstAddr = rio_toAddrSlot(vm, dst);
  if (ty->size > 0xFFFF) rio_FAIL(, "value too large to copy");
  rio_emit(vm, rio_Op_copy, dstAddr, srcAddr, (int)ty->size);
}

// Three words; ordered so an overlapping source is read before it's overwritten.
static void rio_storeBuilder(rio_Vm *vm, rio_Expr *dst, rio_Expr *src) {
  int s = rio_toSlot3(vm, src);
  if (dst->kind == rio_ExprKind_static && dst->value < rio_SLOTS_END - 12) {
    int d = dst->value >> 2;
    if (d > s) {
      rio_emit(vm, rio_Op_mov, d + 2, s + 2, 0);
      rio_emit(vm, rio_Op_mov2, d, s, 0);
    } else if (d < s) {
      rio_emit(vm, rio_Op_mov2, d, s, 0);
      rio_emit(vm, rio_Op_mov, d + 2, s + 2, 0);
    }
    return;
  }
  if (dst->kind == rio_ExprKind_static) rio_indirectViaConst(vm, dst, 12);
  rio_emit(vm, rio_Op_stw2, dst->value, s, dst->offset);
  rio_emit(vm, rio_Op_stw, dst->value, s + 2, dst->offset + 8);
}

static void rio_storeSlice(rio_Vm *vm, rio_Expr *dst, rio_Expr *src) {
  int s = rio_toSlot2(vm, src);
  if (dst->kind == rio_ExprKind_static && dst->value < rio_SLOTS_END - 4) {
    if (dst->value >> 2 != s) rio_emit(vm, rio_Op_mov2, dst->value >> 2, s, 0);
    return;
  }
  if (dst->kind == rio_ExprKind_static) rio_indirectViaConst(vm, dst, 8);
  rio_emit(vm, rio_Op_stw2, dst->value, s, dst->offset);
}

static void rio_storeScalar(rio_Vm *vm, rio_Expr *dst, rio_Expr *src, int kind) {
  int s;
  // Into a slot.
  if (dst->kind == rio_ExprKind_static && kind != rio_TypeKind_byte && dst->value < rio_SLOTS_END) {
    int d = dst->value >> 2;
    if (
      src->kind == rio_ExprKind_static && rio_type(vm, src->type)->kind != rio_TypeKind_byte &&
      src->value < rio_SLOTS_END && rio_retarget(vm, src->value >> 2, d)
    ) {
      return; // the value was just computed: computed straight into d now
    }
    s = rio_toSlot(vm, src, 1);
    if (s != d) rio_emit(vm, rio_Op_mov, d, s, 0);
    return;
  }
  s = rio_toSlot(vm, src, 1);
  if (dst->kind == rio_ExprKind_indirect && rio_lastIndex(vm, dst->value)) { // fuse index + store
    rio_Instr *in = &vm->code[vm->codeLen - 2];
    in->op = kind == rio_TypeKind_byte ? rio_Op_stxb : rio_Op_stx;
    in->a = in->b;
    in->b = in->c;
    in->c = (uint16_t)s;
    vm->code[vm->codeLen - 1].a = (uint16_t)dst->offset;
    return;
  }
  if (dst->kind == rio_ExprKind_static) {
    rio_indirectViaConst(vm, dst, kind == rio_TypeKind_byte ? 1 : 4);
  }
  rio_emit(vm, kind == rio_TypeKind_byte ? rio_Op_stb : rio_Op_stw, dst->value, s, dst->offset);
}

// &place where a ?&T of type goes: the place's address, as a view of what the place is (as a
// name := &place's slot is, in rio_declareVar).
// A generic ?&T is the place's: its T found from it.
void rio_refValue(rio_Vm *vm, rio_Expr *e, int type) {
  uint16_t tempStart = e->tempStart;
  int local, fromParam, s;
  e->access = 0;
  if (rio_mentions(vm, type, -1)) type = rio_refOf(vm, e->type);
  if (e->type != rio_type(vm, type)->elem) rio_FAIL(, "type mismatch");
  local = rio_isLocalMemory(vm, e) || rio_isLocalView(vm, e) || e->byAddr;
  fromParam = e->fromParam;
  s = rio_toAddrSlot(vm, e);
  *e = rio_exprOf(rio_ExprKind_static, type, s * 4);
  e->tempStart = tempStart;
  e->localView = (uint16_t)local;
  e->fromParam = (uint16_t)fromParam;
}

// dst = src, for a value of dst's type.
void rio_store(rio_Vm *vm, rio_Expr *dst, rio_Expr *src) {
  rio_Type *ty = rio_type(vm, dst->type);
  int k = ty->kind;
  rio_noteChange(vm, dst);
  if (k == rio_TypeKind_ref && (src->access & rio_Access_ref)) rio_refValue(vm, src, dst->type);
  if (
    k == rio_TypeKind_slice || k == rio_TypeKind_builderView || k == rio_TypeKind_ref ||
    (rio_isAggregate(k) && ty->hasRefs)
  ) {
    rio_storeView(vm, dst, src);
  }
  // A value of one of its types: wrapped.
  if (k == rio_TypeKind_union && rio_storeIntoUnion(vm, dst, src)) return;
  rio_coerce(vm, src, dst->type);
  // A T: its bytes, as many as it has, into memory it was given (calls check).
  if (k == rio_TypeKind_param) {
    int s = rio_toAddrSlot(vm, src), d = rio_toAddrSlot(vm, dst);
    vm->compiler->procDefs[ty->elem].viewTypes |= (uint8_t)(1u << ty->count);
    rio_emit(vm, rio_Op_copyv, d, s, rio_typeSizeSlot(vm, dst->type));
    return;
  }
  if (dst->bits) {
    rio_storeBits(vm, dst, src);
  } else if (rio_isAggregate(k)) {
    rio_storeAggregate(vm, dst, src, ty);
  } else if (k == rio_TypeKind_builderView) {
    rio_storeBuilder(vm, dst, src);
  } else if (k == rio_TypeKind_slice) {
    rio_storeSlice(vm, dst, src);
  } else {
    rio_storeScalar(vm, dst, src, k);
  }
}

// ------------------------------------------------------------------ conditions

// Turns a conditional jump into the one taken in the opposite case; 0 if it isn't one.
int rio_invertJump(rio_Instr *in) {
  uint16_t t;
  switch (in->op) {
  case rio_Op_jz: {
    in->op = rio_Op_jnz;
    break;
  }
  case rio_Op_jnz: {
    in->op = rio_Op_jz;
    break;
  }
  case rio_Op_jeq: {
    in->op = rio_Op_jne;
    break;
  }
  case rio_Op_jne: {
    in->op = rio_Op_jeq;
    break;
  }
  case rio_Op_jfeq: {
    in->op = rio_Op_jfne;
    break;
  }
  case rio_Op_jfne: {
    in->op = rio_Op_jfeq;
    break;
  }
  case rio_Op_jflt: {
    in->op = rio_Op_jfnlt;
    break;
  }
  case rio_Op_jfnlt: {
    in->op = rio_Op_jflt;
    break;
  }
  case rio_Op_jfle: {
    in->op = rio_Op_jfnle;
    break;
  }
  case rio_Op_jfnle: {
    in->op = rio_Op_jfle;
    break;
  }
  case rio_Op_jlt: // not a < b is b <= a
  case rio_Op_jle: {// not a <= b is b < a
    in->op = in->op == rio_Op_jlt ? rio_Op_jle : rio_Op_jlt;
    t = in->a;
    in->a = in->b;
    in->b = t;
    break;
  }
  default: return 0;
  }
  return 1;
}

// Emits a jump taken when Bool e is false (rio_NONE: never), fusing a compare just before it into a
// compare-and-branch. Returns the jump, to patch.
int rio_jumpIfFalse(rio_Vm *vm, rio_Expr *e) {
  rio_needValue(vm, e);
  // A maybe, or a ?&T: false when nil.
  if (rio_isMaybe(vm, e->type) || rio_type(vm, e->type)->kind == rio_TypeKind_ref) {
    rio_maybeTest(vm, e, 0);
  }
  if (e->type != rio_TypeId_bool) rio_FAIL(0, "condition must be Bool (or a maybe)");
  if (e->kind == rio_ExprKind_const) {
    return e->value ? rio_NONE : rio_emit(vm, rio_Op_jmp, 0, 0, rio_NONE);
  }
  if (
    e->kind == rio_ExprKind_static && e->value < rio_SLOTS_END &&
    (e->value >> 2) >= (int)vm->compiler->liveSlots && vm->codeLen && rio_canFuse(vm)
  ) {
    rio_Instr *in = &vm->code[vm->codeLen - 1];
    if (in->a == e->value >> 2 && in->op >= rio_Op_eq && in->op <= rio_Op_fle) { // a compare made e
      in->op = (uint8_t)(rio_Op_jeq + (in->op - rio_Op_eq));
      in->a = in->b;
      in->b = in->c;
      in->c = rio_NONE;
      rio_invertJump(in);
      return (int)vm->codeLen - 1;
    }
  }
  return rio_emit(vm, rio_Op_jz, rio_toSlot(vm, e, 1), 0, rio_NONE);
}

#endif
