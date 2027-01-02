// vm.c - the interpreter: runs the bytecode the compiler makes.
//
// rio_run and rio_call, at the end of this file, start it. The instruction set is listed in
// internal.h. Operands are slots, word indexes into script memory (vm->mem). Rio has no recursion,
// so each proc has a single frame at a fixed place in memory: there is no stack of frames and no
// frame pointer. A call only pushes where to return to and the caller's frame, on a small return
// stack in memory. Native procs run as machine code made by jit.c, which calls back into rio_jitOp
// here for the instructions it leaves to C.
#include <stddef.h>
#include "internal.h"
#ifndef rio_NO_COMPILER
#include "compiler.h"
#endif

// ------------------------------------------------------------------ errors and logging

// Returns the file of the module whose code holds pc, or NULL for the main source. Modules can
// nest, so the innermost one, the smallest range that holds pc, wins.
static const char *rio_fileOfPc(rio_Vm *vm, uint32_t pc) {
  const char *file = 0;
  uint32_t smallest = 0x10000, k;
#ifndef rio_NO_COMPILER
  if (vm->inRepl && vm->compiler) return rio_replFileOfPc(vm, pc);
#endif
  for (k = 0; k < vm->moduleCount; k++) {
    rio_ModuleCode *module = (rio_ModuleCode *)(void *)(vm->mem + vm->modulesAt) + k;
    if (
      pc >= module->start && pc < module->end &&
      (uint32_t)(module->end - module->start) < smallest
    ) {
      smallest = module->end - module->start;
      file = (const char *)vm->mem + module->fileAt;
    }
  }
  return file;
}

// Calls a host function whose image was made when it had fewer parameters. The arguments the image
// passes are copied, zeros are added for the newer parameters, and the result is copied back.
static rio_NOINLINE void rio_callPaddedFfi(rio_Vm *vm, const rio_Ffi *f, rio_Val *args) {
  rio_Val padded[rio_FFI_PAD_WORDS];
  int givenWords = f->argWords - f->pad, i;
  for (i = 0; i < givenWords; i++) padded[i] = args[i];
  for (; i < f->argWords; i++) padded[i].u = 0;
  f->fn(vm, padded);
  for (i = 0; i < f->resultWords; i++) args[i] = padded[i];
}

// Records a runtime error at pc, with its line and file, and returns -1.
static int rio_runtimeError(rio_Vm *vm, const char *message, uint32_t pc) {
  char copy[rio_ERROR_BUF_SIZE];
  // A message from rio_trap is in errorText itself, which rio_setError overwrites: copy it first.
  if (message == vm->errorText) {
    memcpy(copy, message, sizeof copy);
    message = copy;
  }
  pc = rio_unitIndex(vm, pc); // the line table and the modules count instructions, not units
  rio_setError(vm, rio_ErrorKind_runtime, rio_pcLine(vm, pc), 0, 0, message);
  vm->errorFile = rio_fileOfPc(vm, pc);
  return -1;
}

// An index out of bounds, with the index and the length, as text (at least 64 bytes): the vm's
// error and native code's alike.
static const char *rio_boundsText(char *text, uint32_t i, uint32_t len) {
  int n = rio_appendText(text, 0, "index ");
  n += rio_formatInt(text + n, (int32_t)i);
  n = rio_appendText(text, n, " out of bounds (length ");
  n += rio_formatInt(text + n, (int32_t)len);
  n = rio_appendText(text, n, ")");
  text[n] = 0;
  return text;
}

// Reports an index out of bounds. Kept out of the interpreter loop, as rio_assertFailed is: each
// check only passes them on.
static rio_NOINLINE int rio_boundsError(rio_Vm *vm, uint32_t i, uint32_t len, uint32_t pc) {
  char text[64];
  return rio_runtimeError(vm, rio_boundsText(text, i, len), pc);
}

// Reports a failed assert, with its message if it has one. plain: the message alone, without
// "assertion failed". This is kept out of the interpreter loop because it is rare, and because
// building the message there crashed LLVM 20's optimizer.
static rio_NOINLINE int rio_assertFailed(rio_Vm *vm, uint32_t messageSlot, int plain, uint32_t pc) {
  char text[rio_ERROR_BUF_SIZE];
  int textLen = plain ? 0 : rio_appendText(text, 0, "assertion failed");
  if (messageSlot) {
    rio_Val *slots = (rio_Val *)vm->mem;
    uint32_t messageLen = slots[messageSlot + 1].u;
    if (!plain) textLen = rio_appendText(text, textLen, ": ");
    if (messageLen > (uint32_t)(rio_ERROR_BUF_SIZE - 1 - textLen)) {
      messageLen = (uint32_t)(rio_ERROR_BUF_SIZE - 1 - textLen);
    }
    memcpy(text + textLen, vm->mem + slots[messageSlot].u, messageLen);
    textLen += (int)messageLen;
  }
  text[textLen] = 0;
  return rio_runtimeError(vm, text, pc);
}

// The value printer from print.h, used by the logv and pushv instructions.
rio_PRINTER(rio_PRINT_CODE)
// The random number generators from random.h, used by the rnd instruction.
rio_RANDOM(rio_RANDOM_CODE)
// The sort from sort.h, used by the sort instruction.
rio_SORT(rio_SORT_CODE)

// Appends n bytes to the log line, dropping what doesn't fit.
static void rio_logAppend(rio_Vm *vm, const char *s, int n) {
  while (n-- > 0 && vm->logLen < rio_LOG_BUF_SIZE) vm->logBuf[vm->logLen++] = *s++;
}

// Runs one log instruction: adds a value to the log line, or ends the line and hands it to the
// host's log function. Used by the interpreter and by native code.
void rio_logOp(rio_Vm *vm, const rio_Val *slots, const rio_Instr *ip) {
  const uint8_t *mem = vm->mem;
  char text[32];
  if (ip->op != rio_Op_loge && ip->x) rio_logAppend(vm, " ", 1);
  switch (ip->op) {
  case rio_Op_logi: {
    rio_logAppend(vm, text, rio_formatInt(text, slots[(int16_t)ip->a].i));
    break;
  }
  case rio_Op_logf: {
    rio_logAppend(vm, text, rio_formatFloat(text, slots[(int16_t)ip->a].f));
    break;
  }
  case rio_Op_logs: { // text as it is shown: control bytes and invalid UTF-8 become \xHH
    rio_Out o;
    o.out = (uint8_t *)vm->logBuf;
    o.len = (uint32_t)vm->logLen;
    o.cap = rio_LOG_BUF_SIZE;
    o.capped = 1;
    o.full = 0;
    o.spec = 0;
    rio_outShown(&o, mem + slots[(int16_t)ip->a].u, slots[(int16_t)ip->a + 1].u, 0);
    vm->logLen = (int)o.len;
    break;
  }
  case rio_Op_logb: {
    if (slots[(int16_t)ip->a].i) {
      rio_logAppend(vm, "true", 4);
    } else {
      rio_logAppend(vm, "false", 5);
    }
    break;
  }
  case rio_Op_logn: {
    // An enum value, by name. The values run from 0 to count - 1, and their names are slot pairs
    // (address, length) from slot c. A value outside that range is logged as a number.
    uint32_t count = rio_dataSize(ip + 1), i = slots[(int16_t)ip->a].u;
    int32_t v = slots[(int16_t)ip->a].i;
    if (i < count) {
      rio_logAppend(
        vm, (const char *)mem + slots[(int16_t)ip->c + 2 * i].i, slots[(int16_t)ip->c + 2 * i + 1].i
      );
    } else {
      rio_logAppend(vm, text, rio_formatInt(text, v));
    }
    break;
  }
  case rio_Op_logv: {
    // A struct, array, builder, union or other value, printed by its descriptor, as much as fits
    // on the line. The descriptor's slot is passed counted from the start of memory.
    rio_Out o;
    o.out = (uint8_t *)vm->logBuf;
    o.len = (uint32_t)vm->logLen;
    o.cap = rio_LOG_BUF_SIZE;
    o.capped = 1;
    o.full = 0;
    o.spec = 0;
    rio_printValue(
      mem, &o, (uint32_t)(slots + (int16_t)ip->b - (const rio_Val *)mem), slots[(int16_t)ip->a].u,
      slots[(int16_t)ip->a + 1].u, slots[(int16_t)ip->a + 2].u
    );
    vm->logLen = (int)o.len;
    break;
  }
  case rio_Op_loge: {
    if (vm->logFn) vm->logFn(vm->logData, vm->logBuf, vm->logLen);
    vm->logLen = 0;
    break;
  }
  }
}

// Math on whole arrays: the vadd, vsub, ... instructions. For each of the n numbers, where n is in
// the data word: dest[i] = left[i] op right[i]. a, b and c are the instruction's operand slots: a
// holds dest's address. b holds left's address, or when x & 16 is set, left is the single number in
// b. Likewise c and right, with x & 32. Each element is written before the next one is read.
// Returns 1 on a division by zero, else 0. The interpreter and native code both use this, out of
// the interpreter loop, because these instructions are rare and the code is big.
static rio_NOINLINE int rio_elementwise(
  uint8_t *mem, const rio_Instr *ip, const rio_Val *a, const rio_Val *b, const rio_Val *c
) {
  rio_Val leftScalar = *b, rightScalar = *c, *dest = (rio_Val *)(void *)(mem + a->u), x, y;
  const rio_Val
    *left = ip->x & 16 ? &leftScalar : (const rio_Val *)(const void *)(mem + leftScalar.u),
    *right = ip->x & 32 ? &rightScalar : (const rio_Val *)(const void *)(mem + rightScalar.u);
  uint32_t n = rio_dataSize(ip + 1), i, leftStep = ip->x & 16 ? 0 : 1,
    rightStep = ip->x & 32 ? 0 : 1;
#define rio_FOR_EACH_ELEMENT(body)                         \
  for (i = 0; i < n; i++) {                                \
    x = left[i * leftStep], y = right[i * rightStep];      \
    body;                                                  \
  }                                                        \
  break;
  // One loop per operation: quicker than a switch for every element.
  switch (ip->op) {
  case rio_Op_vadd: rio_FOR_EACH_ELEMENT(dest[i].u = x.u + y.u)
  case rio_Op_vsub: rio_FOR_EACH_ELEMENT(dest[i].u = x.u - y.u)
  case rio_Op_vmul: rio_FOR_EACH_ELEMENT(dest[i].u = x.u * y.u)
  case rio_Op_vdiv:
    rio_FOR_EACH_ELEMENT(
      if (!y.i) return 1;
      dest[i].i = y.i == -1 ? (int32_t)(0u - x.u) : x.i / y.i
    )
  case rio_Op_vmod: rio_FOR_EACH_ELEMENT(if (!y.i) return 1; dest[i].i = y.i == -1 ? 0 : x.i % y.i)
  case rio_Op_fvadd: rio_FOR_EACH_ELEMENT(dest[i].f = x.f + y.f)
  case rio_Op_fvsub: rio_FOR_EACH_ELEMENT(dest[i].f = x.f - y.f)
  case rio_Op_fvmul: rio_FOR_EACH_ELEMENT(dest[i].f = x.f * y.f)
  default: rio_FOR_EACH_ELEMENT(dest[i].f = x.f / y.f)
  }
#undef rio_FOR_EACH_ELEMENT
  return 0;
}

// Runs, for native code (jit.c), an instruction it leaves to C: logging, random numbers, sorting,
// most math functions, and whole values in memory: copying, clearing or swapping a big one, and math
// on whole arrays, done just as the interpreter does them. Native code passes slots counted from the
// start of memory, and the operands are unsigned, as in the compiled form of the code (see
// rio_codeFrames). Returns 1 if it failed (an index out of bounds, a division by zero, argSort's
// indices not as many as the items), else 0.
int rio_jitOp(rio_Val *slots, rio_Vm *vm, const rio_Instr *ip) {
  uint8_t *mem = vm->mem;
  rio_Val *a = &slots[ip->a], *b = &slots[ip->b], *c = &slots[ip->c];
  switch (ip->op) {
  case rio_Op_m1: {
    a->f = rio_math1[ip->x](b->f);
    break;
  }
  case rio_Op_m2: {
    a->f = rio_math2[ip->x](b->f, c->f);
    break;
  }
  case rio_Op_rnd: {
    rio_rnd(mem, ip->x, (uint32_t *)(void *)(mem + b->u), a, c);
    break;
  }
  case rio_Op_sort: return rio_sort(mem, a->u, a[1].u, b->u, b[1].u, ip->x, &c->u);
  case rio_Op_copy: {
    memmove(mem + a->u, mem + b->u, ip->c);
    break;
  }
  case rio_Op_copyv: {
    memmove(mem + a->u, mem + b->u, c->u);
    break;
  }
  case rio_Op_zero: {
    memset(mem + a->u, 0, rio_dataSize(ip));
    break;
  }
  case rio_Op_idxv: {
    if (c->u >= b[1].u) { // as native code's own checks hand them on
      vm->boundsIndex = c->u;
      vm->boundsLength = b[1].u;
      return 1;
    }
    a->u = b->u + c->u * a->u;
    break;
  }
  case rio_Op_swapv: {
    uint8_t *x = mem + a->u, *y = mem + b->u, t;
    uint32_t n = c->u;
    while (n--) t = *x, *x++ = *y, *y++ = t;
    break;
  }
  default: {
    if (rio_isElementwise(ip->op)) return rio_elementwise(mem, ip, a, b, c);
    rio_logOp(vm, slots, ip);
  }
  }
  return 0;
}

#ifdef rio_JIT_THUMB
// On ARM Thumb-2, the board's processor, jit.c makes real machine code for native procs.
int rio_jit(rio_Vm *vm) {
  // The machine code reads these two flags at an offset from vm that must be under 4 KB.
  if (offsetof(rio_Vm, interrupted) >= 4096 || offsetof(rio_Vm, trapped) >= 4096) return -1;
  vm->native = 1;
  return 0;
}
// Makes the machine code ready to run where it now is in memory, after it was moved or loaded
// there: the processor's caches must see the new code.
void rio_jitReady(rio_Vm *vm) {
  if (!vm->jitAt) return;
#if defined(__linux__) || defined(__APPLE__)
  __builtin___clear_cache((char *)vm->mem + vm->jitAt, (char *)vm->mem + vm->jitEnd);
#else
  __asm volatile("dsb 0xF\n isb 0xF" ::: "memory");
#endif
}
// Identifies the build the machine code is made for. An image's machine code holds rio_jitOp's
// address, so it only runs in the build that made it, and the image records this stamp to check.
uint32_t rio_jitStamp(void) { return (uint32_t)(uintptr_t)rio_jitOp; }
// Here the machine code is the board's own, so measuring it is the same as making it to run.
int rio_jitMeasure(rio_Vm *vm) { return rio_jit(vm); }
#else
// Makes native code as the board would, only to measure its size: it is never run here.
int rio_jitMeasure(rio_Vm *vm) {
  vm->native = vm->measuring = 1;
  return 0;
}
// There is no machine code on this processor, so native procs stay bytecode.
int rio_jit(rio_Vm *vm) {
  (void)vm;
  return -1;
}
void rio_jitReady(rio_Vm *vm) { (void)vm; }
uint32_t rio_jitStamp(void) { return 0; }
#endif

// Turns a failure reported by native code into a runtime error. The failure is
// kind << 24 | native proc number << 16 | line. The error names the file of the proc whose entry
// is the jit instruction that runs that native proc.
static rio_NOINLINE int rio_jitFailed(rio_Vm *vm, uint32_t failure) {
  const char *message = "";
  uint32_t nativeProc = failure >> 16 & 255, i, pc = 0;
  char copy[rio_ERROR_BUF_SIZE];
  switch (failure >> 24) {
  case rio_JitFail_index: {// the index and length: in the vm, from the check
    message = rio_boundsText(copy, vm->boundsIndex, vm->boundsLength);
    break;
  }
  case rio_JitFail_div: {
    message = "division by zero";
    break;
  }
  case rio_JitFail_trap: {// a host function called rio_trap
    vm->trapped = 0;
    memcpy(copy, vm->errorText, sizeof copy); // rio_setError overwrites errorText
    message = copy;
    break;
  }
  case rio_JitFail_interrupt: {
    vm->interrupted = 0;
    message = "interrupted";
    break;
  }
  case rio_JitFail_sort: {
    message = rio_MSG_ARG_SORT;
    break;
  }
  }
  // Find the proc whose first instruction is the jit instruction, short or wide, for nativeProc.
  for (i = 0; i < (uint32_t)vm->procCount; i++) {
    uint32_t entryUnit = ((const uint32_t *)(const void *)vm->code)[vm->procs[i].entry];
    if (
      vm->procs[i].native && vm->procs[i].end > vm->procs[i].entry &&
      ((entryUnit & 255) == rio_Op_s_jit ? entryUnit >> 8 & 255 :
        ((const rio_Instr *)(const void *)&entryUnit)->op == rio_Op_jit ?
          ((const rio_Instr *)(const void *)&entryUnit)->a : 0xFFFF) == nativeProc
    ) {
      pc = vm->procs[i].entry;
      break;
    }
  }
  rio_setError(vm, rio_ErrorKind_runtime, (int)(failure & 0xFFFF), 0, 0, message);
  vm->errorFile = rio_fileOfPc(vm, rio_unitIndex(vm, pc));
  return -1;
}

// ------------------------------------------------------------------ the interpreter

// The word at byte address p of memory.
#define rio_WORD(p) (*(rio_Val *)(mem + (p)))
// Slot s counted from the start of memory, not from the frame. Data words name slots this way,
// since they don't move with the frame.
#define rio_MEM_SLOT(s) (((rio_Val *)(void *)mem)[s])
// The instruction at pc, and the pc of instruction pointer p. Pcs count 4-byte units, as
// rio_codeFrames explains.
#define rio_INSTR_AT(pc) ((const rio_Instr *)(const void *)(units + (pc)))
#define rio_PC_OF(p) ((uint32_t)((const uint32_t *)(const void *)(p) - units))
// The current pc, for errors.
#define rio_PC rio_PC_OF(ip)

// Runs code from pc, in the frame that starts at slot frame. slots points at the running proc's
// frame, and an instruction's operands count from there, biased by rio_FRAME_BIAS (see
// rio_codeFrames). Returns 0 when the code returns or halts, or -1 on a runtime error.
//
// For GCC, global common subexpression elimination is turned off: it would merge every handler's
// computed goto into one, adding a branch to each instruction. GCC's own manual advises this for
// interpreters.
#if defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("no-gcse")))
#endif
rio_HOT static int rio_interpret(rio_Vm *vm, uint32_t pc, uint32_t frame) {
  const uint32_t *units = (const uint32_t *)(const void *)vm->code;
  const rio_Instr *ip = rio_INSTR_AT(pc);
  // Each call pushes two words: where it returns to, and its caller's frame.
  uint32_t *callStack = (uint32_t *)(void *)(vm->mem + vm->callStackAt);
  uint8_t *mem = vm->mem;
  rio_Val *slots = (rio_Val *)mem + frame - rio_FRAME_BIAS;
  int depth = 0;

  // Instructions are dispatched by computed goto where the compiler supports it (rio_CGOTO), with
  // a table of handler labels indexed by opcode, else by a switch in a loop.
#ifdef rio_CGOTO
#define rio_LABEL(o) &&rio_handler_##o,
#ifdef rio_HOT_SECTION
  rio_HOT_DATA // the table goes in the fast section too: every dispatch reads it
#endif
#define rio_SHORT_LABEL(o, k) &&rio_handler_s_##o,
#define rio_SHORT_LABEL_MORE(o, w, k) &&rio_handler_s_##o,
  static const void *const labels[256] = {
    rio_OPS(rio_LABEL)
    [128] = rio_SHORT_OPS(rio_SHORT_LABEL) rio_SHORT_MORE(rio_SHORT_LABEL_MORE)
  };
#define rio_CASE(o) rio_handler_##o:
#ifdef rio_METER // count each instruction in one place, so the handlers stay small (rio_meter)
#define rio_DISPATCH() goto metered
#else
#define rio_DISPATCH() goto *labels[ip->op]
#endif
#define rio_NEXT() \
  do {             \
    ip++;          \
    rio_DISPATCH(); \
  } while (0)
#ifdef rio_METER
metered:
  // Count the instruction by opcode, 256 higher in code the JIT would compile (see rio_meter).
  if (vm->meter) {
    vm->meter[ip->op | (vm->meterNative ?
      (uint32_t)vm->meterNative[(const uint32_t *)(const void *)ip - units] << 8 : 0)]++;
  }
  goto *labels[ip->op];
#else
  rio_DISPATCH();
#endif
#else
#define rio_CASE(o) case rio_Op_##o:
#define rio_DISPATCH() continue
#define rio_NEXT() \
  {                \
    ip++;          \
    continue;      \
  }
#ifdef rio_METER
  // Count the instruction as above, then dispatch on it.
  for (;;) switch (
    (vm->meter ? (void)vm->meter[ip->op | (vm->meterNative ?
      (uint32_t)vm->meterNative[(const uint32_t *)(const void *)ip - units] << 8 : 0)]++ :
      (void)0), ip->op
  ) {
#else
  for (;;) switch (ip->op) {
#endif
#endif

// Jumps to pc c. A backward jump checks for rio_interrupt, so endless loops can be stopped.
#define rio_JUMP()                                               \
  {                                                              \
    if (ip->c <= rio_PC && vm->interrupted) goto interrupted;    \
    ip = rio_INSTR_AT(ip->c);                                    \
    rio_DISPATCH();                                              \
  }
// A loop's bottom always jumps back, so it can skip rio_JUMP's direction test. This measured 5-12%
// faster on the RP2350 (Cortex-M33), but 25% slower on x86 with clang because of code layout, so
// it is used only on ARM.
#if defined(__arm__) || defined(__thumb__)
#define rio_LOOP()                         \
  {                                        \
    if (vm->interrupted) goto interrupted; \
    ip = rio_INSTR_AT(ip->c);              \
    rio_DISPATCH();                        \
  }
#else
#define rio_LOOP() rio_JUMP()
#endif
// Moves past an instruction followed by a data word.
#define rio_NEXT_AFTER_DATA() \
  {                 \
    ip += 2;        \
    rio_DISPATCH(); \
  }

  // Wide instructions. Operands are signed 16-bit slot numbers relative to slots.
  rio_CASE(mov) {
    slots[(int16_t)ip->a] = slots[(int16_t)ip->b];
    rio_NEXT();
  }
  rio_CASE(add) {
    slots[(int16_t)ip->a].u = slots[(int16_t)ip->b].u + slots[(int16_t)ip->c].u;
    rio_NEXT();
  }
  rio_CASE(sub) {
    slots[(int16_t)ip->a].u = slots[(int16_t)ip->b].u - slots[(int16_t)ip->c].u;
    rio_NEXT();
  }
  rio_CASE(mul) {
    slots[(int16_t)ip->a].u = slots[(int16_t)ip->b].u * slots[(int16_t)ip->c].u;
    rio_NEXT();
  }
  rio_CASE(div) {
    int32_t y = slots[(int16_t)ip->c].i;
    if (!y) return rio_runtimeError(vm, "division by zero", rio_PC);
    // Dividing by -1 is done as negation, so INT_MIN / -1 wraps instead of trapping.
    slots[(int16_t)ip->a].i = y == -1 ? (int32_t)(0u - slots[(int16_t)ip->b].u) :
      slots[(int16_t)ip->b].i / y;
    rio_NEXT();
  }
  rio_CASE(mod) {
    int32_t y = slots[(int16_t)ip->c].i;
    if (!y) return rio_runtimeError(vm, "division by zero", rio_PC);
    slots[(int16_t)ip->a].i = y == -1 ? 0 : slots[(int16_t)ip->b].i % y;
    rio_NEXT();
  }
  rio_CASE(and) {
    slots[(int16_t)ip->a].u = slots[(int16_t)ip->b].u & slots[(int16_t)ip->c].u;
    rio_NEXT();
  }
  rio_CASE(or) {
    slots[(int16_t)ip->a].u = slots[(int16_t)ip->b].u | slots[(int16_t)ip->c].u;
    rio_NEXT();
  }
  rio_CASE(xor) {
    slots[(int16_t)ip->a].u = slots[(int16_t)ip->b].u ^ slots[(int16_t)ip->c].u;
    rio_NEXT();
  }
  rio_CASE(shl) {
    slots[(int16_t)ip->a].u = slots[(int16_t)ip->b].u << (slots[(int16_t)ip->c].u & 31);
    rio_NEXT();
  }
  rio_CASE(shr) {
    slots[(int16_t)ip->a].i = slots[(int16_t)ip->b].i >> (slots[(int16_t)ip->c].u & 31);
    rio_NEXT();
  }
  rio_CASE(ushr) {
    slots[(int16_t)ip->a].u = slots[(int16_t)ip->b].u >> (slots[(int16_t)ip->c].u & 31);
    rio_NEXT();
  }
  rio_CASE(neg) {
    slots[(int16_t)ip->a].u = 0u - slots[(int16_t)ip->b].u;
    rio_NEXT();
  }
  rio_CASE(bnot) {
    slots[(int16_t)ip->a].u = ~slots[(int16_t)ip->b].u;
    rio_NEXT();
  }
  rio_CASE(not) {
    slots[(int16_t)ip->a].i = !slots[(int16_t)ip->b].i;
    rio_NEXT();
  }
  rio_CASE(fadd) {
    slots[(int16_t)ip->a].f = slots[(int16_t)ip->b].f + slots[(int16_t)ip->c].f;
    rio_NEXT();
  }
  rio_CASE(fsub) {
    slots[(int16_t)ip->a].f = slots[(int16_t)ip->b].f - slots[(int16_t)ip->c].f;
    rio_NEXT();
  }
  rio_CASE(fmul) {
    slots[(int16_t)ip->a].f = slots[(int16_t)ip->b].f * slots[(int16_t)ip->c].f;
    rio_NEXT();
  }
  rio_CASE(fdiv) {
    slots[(int16_t)ip->a].f = slots[(int16_t)ip->b].f / slots[(int16_t)ip->c].f;
    rio_NEXT();
  }
  rio_CASE(fneg) {
    slots[(int16_t)ip->a].f = -slots[(int16_t)ip->b].f;
    rio_NEXT();
  }
  rio_CASE(eq) {
    slots[(int16_t)ip->a].i = slots[(int16_t)ip->b].i == slots[(int16_t)ip->c].i;
    rio_NEXT();
  }
  rio_CASE(ne) {
    slots[(int16_t)ip->a].i = slots[(int16_t)ip->b].i != slots[(int16_t)ip->c].i;
    rio_NEXT();
  }
  rio_CASE(lt) {
    slots[(int16_t)ip->a].i = slots[(int16_t)ip->b].i < slots[(int16_t)ip->c].i;
    rio_NEXT();
  }
  rio_CASE(le) {
    slots[(int16_t)ip->a].i = slots[(int16_t)ip->b].i <= slots[(int16_t)ip->c].i;
    rio_NEXT();
  }
  rio_CASE(feq) {
    slots[(int16_t)ip->a].i = slots[(int16_t)ip->b].f == slots[(int16_t)ip->c].f;
    rio_NEXT();
  }
  rio_CASE(fne) {
    slots[(int16_t)ip->a].i = slots[(int16_t)ip->b].f != slots[(int16_t)ip->c].f;
    rio_NEXT();
  }
  rio_CASE(flt) {
    slots[(int16_t)ip->a].i = slots[(int16_t)ip->b].f < slots[(int16_t)ip->c].f;
    rio_NEXT();
  }
  rio_CASE(fle) {
    slots[(int16_t)ip->a].i = slots[(int16_t)ip->b].f <= slots[(int16_t)ip->c].f;
    rio_NEXT();
  }
  rio_CASE(scmp) {
    // Compares two strings' bytes, then their lengths, so a prefix sorts first.
    uint32_t lenB = slots[(int16_t)ip->b + 1].u, lenC = slots[(int16_t)ip->c + 1].u;
    int order = memcmp(
      mem + slots[(int16_t)ip->b].u, mem + slots[(int16_t)ip->c].u, lenB < lenC ? lenB : lenC
    );
    slots[(int16_t)ip->a].i = order ? (order < 0 ? -1 : 1) : (lenB < lenC ? -1 : lenB > lenC);
    rio_NEXT();
  }
  rio_CASE(seq) {
    const rio_Val *s = &slots[(int16_t)ip->b], *t = &slots[(int16_t)ip->c];
    slots[(int16_t)ip->a].i = s[1].i == t[1].i && !memcmp(
      mem + s[0].i, mem + t[0].i, (size_t)s[1].i
    );
    rio_NEXT();
  }
  rio_CASE(sne) {
    const rio_Val *s = &slots[(int16_t)ip->b], *t = &slots[(int16_t)ip->c];
    slots[(int16_t)ip->a].i = !(
      s[1].i == t[1].i && !memcmp(mem + s[0].i, mem + t[0].i, (size_t)s[1].i)
    );
    rio_NEXT();
  }
  rio_CASE(itof) {
    slots[(int16_t)ip->a].f = (float)slots[(int16_t)ip->b].i;
    rio_NEXT();
  }
  rio_CASE(ftoi) {
    slots[(int16_t)ip->a].i = rio_floatToInt(slots[(int16_t)ip->b].f);
    rio_NEXT();
  }
  rio_CASE(ldw) {
    slots[(int16_t)ip->a] = rio_WORD(slots[(int16_t)ip->b].i + ip->c);
    rio_NEXT();
  }
  rio_CASE(ldb) {
    slots[(int16_t)ip->a].i = mem[slots[(int16_t)ip->b].i + ip->c];
    rio_NEXT();
  }
  rio_CASE(lea) {
    slots[(int16_t)ip->a].i = slots[(int16_t)ip->b].i + ip->c;
    rio_NEXT();
  }
  rio_CASE(m1) {
    slots[(int16_t)ip->a].f = rio_math1[ip->x](slots[(int16_t)ip->b].f);
    rio_NEXT();
  }
  rio_CASE(m2) {
    slots[(int16_t)ip->a].f = rio_math2[ip->x](slots[(int16_t)ip->b].f, slots[(int16_t)ip->c].f);
    rio_NEXT();
  }
  // A Random's state is at the address in slot b (see random.h).
  rio_CASE(rnd) {
    rio_rnd(
      mem, ip->x, (uint32_t *)(void *)(mem + slots[(int16_t)ip->b].u), &slots[(int16_t)ip->a],
      &slots[(int16_t)ip->c]
    );
    rio_NEXT();
  }
  // Sorts the slice in slots a, a+1 (see sort.h); argSort: fills the []Int in slots b, b+1.
  rio_CASE(sort) {
    const rio_Val *items = &slots[(int16_t)ip->a], *order = &slots[(int16_t)ip->b];
    if (
      rio_sort(mem, items[0].u, items[1].u, order[0].u, order[1].u, ip->x, &slots[(int16_t)ip->c].u)
    ) {
      return rio_runtimeError(vm, rio_MSG_ARG_SORT, rio_PC);
    }
    rio_NEXT();
  }
  rio_CASE(iabs) {
    slots[(int16_t)ip->a].u = slots[(int16_t)ip->b].i < 0 ? 0u - slots[(int16_t)ip->b].u :
      slots[(int16_t)ip->b].u;
    rio_NEXT();
  }
  rio_CASE(imin) {
    slots[(int16_t)ip->a].i =
      slots[(int16_t)ip->b].i < slots[(int16_t)ip->c].i ? slots[(int16_t)ip->b].i :
      slots[(int16_t)ip->c].i;
    rio_NEXT();
  }
  rio_CASE(imax) {
    slots[(int16_t)ip->a].i =
      slots[(int16_t)ip->b].i > slots[(int16_t)ip->c].i ? slots[(int16_t)ip->b].i :
      slots[(int16_t)ip->c].i;
    rio_NEXT();
  }
  rio_CASE(fmin) {
    slots[(int16_t)ip->a].f =
      slots[(int16_t)ip->b].f < slots[(int16_t)ip->c].f ? slots[(int16_t)ip->b].f :
      slots[(int16_t)ip->c].f;
    rio_NEXT();
  }
  rio_CASE(fmax) {
    slots[(int16_t)ip->a].f =
      slots[(int16_t)ip->b].f > slots[(int16_t)ip->c].f ? slots[(int16_t)ip->b].f :
      slots[(int16_t)ip->c].f;
    rio_NEXT();
  }

  // Indexing: slice b is two slots (address, length), indexed by c. The data word holds the
  // element size, and in its a, an offset into the element.
  rio_CASE(ldx) {
    uint32_t i = slots[(int16_t)ip->c].u, n = slots[(int16_t)ip->b + 1].u;
    if (i >= n) return rio_boundsError(vm, i, n, rio_PC);
    slots[(int16_t)ip->a] = rio_WORD(slots[(int16_t)ip->b].u + i * rio_dataSize(ip + 1) + ip[1].a);
    rio_NEXT_AFTER_DATA();
  }
  rio_CASE(ldxb) {
    uint32_t i = slots[(int16_t)ip->c].u, n = slots[(int16_t)ip->b + 1].u;
    if (i >= n) return rio_boundsError(vm, i, n, rio_PC);
    slots[(int16_t)ip->a].u = mem[slots[(int16_t)ip->b].u + i * rio_dataSize(ip + 1) + ip[1].a];
    rio_NEXT_AFTER_DATA();
  }
  rio_CASE(mov2) { // both are read first, since the two pairs may overlap
    rio_Val x = slots[(int16_t)ip->b], y = slots[(int16_t)ip->b + 1];
    slots[(int16_t)ip->a] = x;
    slots[(int16_t)ip->a + 1] = y;
    rio_NEXT();
  }
  rio_CASE(ldw2) {
    int32_t p = slots[(int16_t)ip->b].i + ip->c;
    rio_Val x = rio_WORD(p), y = rio_WORD(p + 4);
    slots[(int16_t)ip->a] = x;
    slots[(int16_t)ip->a + 1] = y;
    rio_NEXT();
  }
  rio_CASE(stw) {
    rio_WORD(slots[(int16_t)ip->a].i + ip->c) = slots[(int16_t)ip->b];
    rio_NEXT();
  }
  rio_CASE(stb) {
    mem[slots[(int16_t)ip->a].i + ip->c] = (uint8_t)slots[(int16_t)ip->b].u;
    rio_NEXT();
  }
  rio_CASE(stw2) {
    int32_t p = slots[(int16_t)ip->a].i + ip->c;
    rio_WORD(p) = slots[(int16_t)ip->b];
    rio_WORD(p + 4) = slots[(int16_t)ip->b + 1];
    rio_NEXT();
  }
  rio_CASE(stx) {
    uint32_t i = slots[(int16_t)ip->b].u, n = slots[(int16_t)ip->a + 1].u;
    if (i >= n) return rio_boundsError(vm, i, n, rio_PC);
    rio_WORD(slots[(int16_t)ip->a].u + i * rio_dataSize(ip + 1) + ip[1].a) = slots[(int16_t)ip->c];
    rio_NEXT_AFTER_DATA();
  }
  rio_CASE(stxb) {
    uint32_t i = slots[(int16_t)ip->b].u, n = slots[(int16_t)ip->a + 1].u;
    if (i >= n) return rio_boundsError(vm, i, n, rio_PC);
    mem[slots[(int16_t)ip->a].u + i * rio_dataSize(ip + 1) + ip[1].a] =
      (uint8_t)slots[(int16_t)ip->c].u;
    rio_NEXT_AFTER_DATA();
  }
  rio_CASE(idx) {
    uint32_t i = slots[(int16_t)ip->c].u, n = slots[(int16_t)ip->b + 1].u;
    if (i >= n) return rio_boundsError(vm, i, n, rio_PC);
    slots[(int16_t)ip->a].u = slots[(int16_t)ip->b].u + i * rio_dataSize(ip + 1);
    rio_NEXT_AFTER_DATA();
  }
  rio_CASE(slice) {
    int32_t lo = slots[(int16_t)ip->c].i, hi = rio_MEM_SLOT(ip[1].a).i,
      n = slots[(int16_t)ip->b + 1].i;
    if (lo < 0 || hi < lo || hi > n) return rio_runtimeError(vm, "slice out of bounds", rio_PC);
    slots[(int16_t)ip->a].i = slots[(int16_t)ip->b].i + lo * (int32_t)rio_dataSize(ip + 1);
    slots[(int16_t)ip->a + 1].i = hi - lo;
    rio_NEXT_AFTER_DATA();
  }
  rio_CASE(copy) {
    memmove(mem + slots[(int16_t)ip->a].i, mem + slots[(int16_t)ip->b].i, ip->c);
    rio_NEXT();
  }
  rio_CASE(copyv) {
    memmove(
      mem + slots[(int16_t)ip->a].u, mem + slots[(int16_t)ip->b].u, slots[(int16_t)ip->c].u
    );
    rio_NEXT();
  }
  rio_CASE(idxv) {
    uint32_t i = slots[(int16_t)ip->c].u, n = slots[(int16_t)ip->b + 1].u;
    if (i >= n) return rio_boundsError(vm, i, n, rio_PC);
    slots[(int16_t)ip->a].u = slots[(int16_t)ip->b].u + i * slots[(int16_t)ip->a].u;
    rio_NEXT();
  }
  rio_CASE(swapv) {
    uint8_t *x = mem + slots[(int16_t)ip->a].u, *y = mem + slots[(int16_t)ip->b].u, t;
    uint32_t n = slots[(int16_t)ip->c].u;
    while (n--) t = *x, *x++ = *y, *y++ = t;
    rio_NEXT();
  }
  rio_CASE(movn) {
    memmove(slots + (int16_t)ip->a, slots + (int16_t)ip->b, ip->c * sizeof(rio_Val));
    rio_NEXT();
  }
  rio_CASE(enumname) {
    // Slots a and a+1 get the name of enum value b. The values run from 0 to count - 1, and their
    // names are slot pairs from the slot in the data word's a, counted from the start of memory.
    uint32_t count = rio_dataSize(ip + 1), i = slots[(int16_t)ip->b].u, names = ip[1].a;
    if (i < count) {
      slots[(int16_t)ip->a] = rio_MEM_SLOT(names + 2 * i);
      slots[(int16_t)ip->a + 1] = rio_MEM_SLOT(names + 2 * i + 1);
    } else {
      slots[(int16_t)ip->a].u = 0;
      slots[(int16_t)ip->a + 1].u = 0;
    }
    rio_NEXT_AFTER_DATA();
  }
  rio_CASE(enumck) {
    // Is b one of the enum's values, 0 to count - 1? With x set, it's a runtime error if not;
    // otherwise slot a gets the answer.
    uint32_t count = rio_dataSize(ip + 1), i = slots[(int16_t)ip->b].u;
    if (ip->x) {
      if (i >= count) return rio_runtimeError(vm, "not a value of that enum", rio_PC);
    } else {
      slots[(int16_t)ip->a].i = i < count;
    }
    rio_NEXT_AFTER_DATA();
  }
  rio_CASE(zero) {
    memset(mem + slots[(int16_t)ip->a].i, 0, rio_dataSize(ip));
    rio_NEXT();
  }

  rio_CASE(vadd)
  rio_CASE(vsub)
  rio_CASE(vmul)
  rio_CASE(vdiv)
  rio_CASE(vmod)
  rio_CASE(fvadd)
  rio_CASE(fvsub)
  rio_CASE(fvmul)
  rio_CASE(fvdiv) {
    if (
      rio_elementwise(
        mem, ip, &slots[(int16_t)ip->a], &slots[(int16_t)ip->b], &slots[(int16_t)ip->c]
      )
    ) {
      return rio_runtimeError(vm, "division by zero", rio_PC);
    }
    rio_NEXT_AFTER_DATA();
  }

// Builders. A builder view is three slots, s to s+2: the address of the length word, the address of
// the data, and the capacity. This is its length, never more than its capacity.
#define rio_BUILDER_LEN(s)                                         \
  (rio_WORD(slots[(int16_t)(s)].u).u < slots[(int16_t)(s) + 2].u ? \
    rio_WORD(slots[(int16_t)(s)].u).u : slots[(int16_t)(s) + 2].u)
  // A builder's element size: the data word's, or when the data word's a names a slot, the size in
  // that slot. That is how a generic proc's T gets its size.
#define rio_ELEM_SIZE(ip) ((ip)[1].a ? rio_MEM_SLOT((ip)[1].a).u : rio_dataSize((ip) + 1))
  rio_CASE(lidx) {
    uint32_t i = slots[(int16_t)ip->c].u;
    if (i >= rio_BUILDER_LEN(ip->b)) return rio_boundsError(vm, i, rio_BUILDER_LEN(ip->b), rio_PC);
    slots[(int16_t)ip->a].u = slots[(int16_t)ip->b + 1].u + i * rio_ELEM_SIZE(ip);
    rio_NEXT_AFTER_DATA();
  }
  rio_CASE(pusha) {
    uint32_t lenAt = slots[(int16_t)ip->b].u, cap = slots[(int16_t)ip->b + 2].u,
      len = rio_BUILDER_LEN(ip->b);
    if (len >= cap) slots[(int16_t)ip->a].u = 0;
    else {
      rio_WORD(lenAt).u = len + 1;
      slots[(int16_t)ip->a].u = slots[(int16_t)ip->b + 1].u + len * rio_ELEM_SIZE(ip);
    }
    rio_NEXT_AFTER_DATA();
  }
  rio_CASE(pushs) {
    uint32_t lenAt = slots[(int16_t)ip->b].u, cap = slots[(int16_t)ip->b + 2].u,
      len = rio_BUILDER_LEN(ip->b);
    uint32_t from = slots[(int16_t)ip->c].u, count = slots[(int16_t)ip->c + 1].u,
      size = rio_ELEM_SIZE(ip);
    if (count > cap - len) slots[(int16_t)ip->a].i = 0;
    else {
      memmove(mem + slots[(int16_t)ip->b + 1].u + len * size, mem + from, count * size);
      rio_WORD(lenAt).u = len + count;
      slots[(int16_t)ip->a].i = 1;
    }
    rio_NEXT_AFTER_DATA();
  }
  rio_CASE(pushv) { // a value's text, by its descriptor in the data word: all of it or nothing
    rio_Out o;
    uint32_t lenAt = slots[(int16_t)ip->b].u, len = rio_BUILDER_LEN(ip->b);
    o.out = mem + slots[(int16_t)ip->b + 1].u;
    o.len = len;
    o.cap = slots[(int16_t)ip->b + 2].u;
    o.capped = 0;
    o.full = 0;
    o.spec = ip[1].a ? rio_MEM_SLOT(ip[1].a).u : 0;
    rio_printValue(
      mem, &o, rio_dataSize(ip + 1), slots[(int16_t)ip->c].u, slots[(int16_t)ip->c + 1].u,
      slots[(int16_t)ip->c + 2].u
    );
    if (o.full) slots[(int16_t)ip->a].i = 0;
    else {
      rio_WORD(lenAt).u = o.len;
      slots[(int16_t)ip->a].i = 1;
    }
    rio_NEXT_AFTER_DATA();
  }
  rio_CASE(pushf) {
    // A value's text, as its format settings say: their address is in the slot the data word
    // names. All of it or nothing.
    rio_Out o;
    uint32_t lenAt = slots[(int16_t)ip->b].u, len = rio_BUILDER_LEN(ip->b);
    o.out = mem + slots[(int16_t)ip->b + 1].u;
    o.len = len;
    o.cap = slots[(int16_t)ip->b + 2].u;
    o.capped = 0;
    o.full = 0;
    o.spec = 0;
    rio_outFormatted(
      mem, &o, rio_MEM_SLOT(rio_dataSize(ip + 1)).u, ip->x, slots[(int16_t)ip->c].u,
      ip->x == 3 ? slots[(int16_t)ip->c + 1].u : 0
    );
    if (o.full) slots[(int16_t)ip->a].i = 0;
    else {
      rio_WORD(lenAt).u = o.len;
      slots[(int16_t)ip->a].i = 1;
    }
    rio_NEXT_AFTER_DATA();
  }
  rio_CASE(pusht) {
    char text[40];
    uint32_t lenAt = slots[(int16_t)ip->b].u, cap = slots[(int16_t)ip->b + 2].u,
      len = rio_BUILDER_LEN(ip->b), textLen;
    if (ip->x == 1) textLen = (uint32_t)rio_formatFloat(text, slots[(int16_t)ip->c].f);
    else if (ip->x == 2) {
      textLen = slots[(int16_t)ip->c].i ? 4u : 5u;
      memcpy(text, slots[(int16_t)ip->c].i ? "true" : "false", textLen);
    } else {
      textLen = (uint32_t)rio_formatInt(text, slots[(int16_t)ip->c].i);
    }
    if (textLen > cap - len) slots[(int16_t)ip->a].i = 0;
    else {
      memcpy(mem + slots[(int16_t)ip->b + 1].u + len, text, textLen);
      rio_WORD(lenAt).u = len + textLen;
      slots[(int16_t)ip->a].i = 1;
    }
    rio_NEXT();
  }
  rio_CASE(popa) {
    uint32_t len = rio_BUILDER_LEN(ip->b);
    if (!len) return rio_runtimeError(vm, "pop from empty builder", rio_PC);
    rio_WORD(slots[(int16_t)ip->b].u).u = --len;
    slots[(int16_t)ip->a].u = slots[(int16_t)ip->b + 1].u + len * rio_ELEM_SIZE(ip);
    rio_NEXT_AFTER_DATA();
  }
  rio_CASE(lrem) {
    uint32_t data = slots[(int16_t)ip->a + 1].u, len = rio_BUILDER_LEN(ip->a),
      i = slots[(int16_t)ip->b].u,
      size = rio_ELEM_SIZE(ip);
    if (i >= len) return rio_boundsError(vm, i, len, rio_PC);
    memmove(mem + data + i * size, mem + data + (i + 1) * size, (len - i - 1) * size);
    rio_WORD(slots[(int16_t)ip->a].u).u = len - 1;
    rio_NEXT_AFTER_DATA();
  }
  rio_CASE(lswap) {
    uint32_t data = slots[(int16_t)ip->a + 1].u, len = rio_BUILDER_LEN(ip->a),
      i = slots[(int16_t)ip->b].u,
      size = rio_ELEM_SIZE(ip);
    if (i >= len) return rio_boundsError(vm, i, len, rio_PC);
    if (i != --len) memmove(mem + data + i * size, mem + data + len * size, size);
    rio_WORD(slots[(int16_t)ip->a].u).u = len;
    rio_NEXT_AFTER_DATA();
  }
  rio_CASE(lview) {
    uint32_t data = slots[(int16_t)ip->b + 1].u, len = rio_BUILDER_LEN(ip->b);
    slots[(int16_t)ip->a].u = data;
    slots[(int16_t)ip->a + 1].u = len;
    rio_NEXT();
  }

// Blobs. Fails with message what unless the count bytes at byte offset at all lie within the Blob
// in slots s (address) and s+1 (length).
#define rio_CHECK_IN_BLOB(s, at, count, what)                     \
  if ((at) < 0 || (uint32_t)(count) > slots[(int16_t)(s) + 1].u ||   \
      (uint32_t)(at) > slots[(int16_t)(s) + 1].u - (uint32_t)(count)) { \
    return rio_runtimeError(vm, what, rio_PC);                    \
  }
  rio_CASE(bpack) {
    int32_t at = slots[(int16_t)ip->b].i;
    uint32_t from = slots[(int16_t)ip->c].u, count = slots[(int16_t)ip->c + 1].u, to;
    rio_CHECK_IN_BLOB(ip->a, at, count, ip->x ? "unpack out of bounds" : "pack out of bounds");
    to = slots[(int16_t)ip->a].u + (uint32_t)at;
    if (ip->x) {
      memmove(mem + from, mem + to, count);
    } else {
      memmove(mem + to, mem + from, count);
    }
    rio_NEXT();
  }
  rio_CASE(bchk) {
    uint32_t at = slots[(int16_t)ip->a].u, n = slots[(int16_t)ip->a + 1].u,
      size = slots[(int16_t)ip->c].u, i;
    for (i = 0; size && i + size <= n; i += size) {
      if (!rio_holdsOk(mem, (uint32_t)(slots + (int16_t)ip->b - (rio_Val *)mem), at + i)) {
        return rio_runtimeError(vm, "unpacked a value its type doesn't have", rio_PC);
      }
    }
    rio_NEXT();
  }
  rio_CASE(geti) {
    int32_t at = slots[(int16_t)ip->c].i, bits = slots[(int16_t)ip->c + 1].i;
    uint32_t byteCount = (uint32_t)(bits < 0 ? -bits : bits) / 8, value = 0, i;
    const uint8_t *p;
    if (byteCount < 1 || byteCount > 4 || bits % 8) {
      return rio_runtimeError(vm, "getInt takes 8, 16, 24 or 32 bits", rio_PC);
    }
    rio_CHECK_IN_BLOB(ip->b, at, byteCount, "getInt out of bounds");
    p = mem + slots[(int16_t)ip->b].u + (uint32_t)at;
    for (i = 0; i < byteCount; i++) value |= (uint32_t)p[i] << (8 * i);
    // Negative bits means signed: copy the top bit into the bits above it.
    if (bits < 0 && byteCount < 4 && (value >> (8 * byteCount - 1) & 1)) {
      value |= ~0u << (8 * byteCount);
    }
    slots[(int16_t)ip->a].u = value;
    rio_NEXT();
  }
  rio_CASE(seti) {
    int32_t at = slots[(int16_t)ip->c].i, bits = slots[(int16_t)ip->c + 1].i;
    uint32_t byteCount = (uint32_t)(bits < 0 ? -bits : bits) / 8,
      value = slots[(int16_t)ip->b].u, i;
    uint8_t *p;
    if (byteCount < 1 || byteCount > 4 || bits % 8) {
      return rio_runtimeError(vm, "setInt takes 8, 16, 24 or 32 bits", rio_PC);
    }
    rio_CHECK_IN_BLOB(ip->a, at, byteCount, "setInt out of bounds");
    p = mem + slots[(int16_t)ip->a].u + (uint32_t)at;
    for (i = 0; i < byteCount; i++) p[i] = (uint8_t)(value >> (8 * i));
    rio_NEXT();
  }
  rio_CASE(pnum) {
    int32_t base = ip->x ? 0 : slots[(int16_t)ip->c].i ? slots[(int16_t)ip->c].i : 10;
    uint32_t value = 0;
    int found;
    if (!ip->x && (base < 2 || base > 36)) {
      return rio_runtimeError(vm, "toInt's base is 2 to 36", rio_PC);
    }
    found = rio_parseNumber(
      mem + slots[(int16_t)ip->b].u, slots[(int16_t)ip->b + 1].u, base, &value
    );
    slots[(int16_t)ip->a].i = found;
    slots[(int16_t)ip->a + 1].u = found ? value : 0;
    rio_NEXT();
  }

  // Jumps and loops.
  rio_CASE(jmp) rio_JUMP();
  rio_CASE(jz) {
    if (!slots[(int16_t)ip->a].i) rio_JUMP();
    rio_NEXT();
  }
  rio_CASE(jnz) {
    if (slots[(int16_t)ip->a].i) rio_JUMP();
    rio_NEXT();
  }
  rio_CASE(jlt) {
    if (slots[(int16_t)ip->a].i < slots[(int16_t)ip->b].i) rio_JUMP();
    rio_NEXT();
  }
  rio_CASE(jle) {
    if (slots[(int16_t)ip->a].i <= slots[(int16_t)ip->b].i) rio_JUMP();
    rio_NEXT();
  }
  rio_CASE(jeq) {
    if (slots[(int16_t)ip->a].i == slots[(int16_t)ip->b].i) rio_JUMP();
    rio_NEXT();
  }
  rio_CASE(jne) {
    if (slots[(int16_t)ip->a].i != slots[(int16_t)ip->b].i) rio_JUMP();
    rio_NEXT();
  }
  rio_CASE(jflt) {
    if (slots[(int16_t)ip->a].f < slots[(int16_t)ip->b].f) rio_JUMP();
    rio_NEXT();
  }
  rio_CASE(jfnlt) {
    if (!(slots[(int16_t)ip->a].f < slots[(int16_t)ip->b].f)) rio_JUMP();
    rio_NEXT();
  }
  rio_CASE(jfnle) {
    if (!(slots[(int16_t)ip->a].f <= slots[(int16_t)ip->b].f)) rio_JUMP();
    rio_NEXT();
  }
  rio_CASE(jfle) {
    if (slots[(int16_t)ip->a].f <= slots[(int16_t)ip->b].f) rio_JUMP();
    rio_NEXT();
  }
  rio_CASE(jfeq) {
    if (slots[(int16_t)ip->a].f == slots[(int16_t)ip->b].f) rio_JUMP();
    rio_NEXT();
  }
  rio_CASE(jfne) {
    if (slots[(int16_t)ip->a].f != slots[(int16_t)ip->b].f) rio_JUMP();
    rio_NEXT();
  }
  rio_CASE(each) {
    if ((slots[(int16_t)ip->a].u += slots[(int16_t)ip->b + 1].u) < slots[(int16_t)ip->b].u) {
      rio_LOOP();
    }
    rio_NEXT();
  }
  rio_CASE(fori) {
    if (
      (slots[(int16_t)ip->a].i = (int32_t)(slots[(int16_t)ip->a].u + 1u)) < slots[(int16_t)ip->b].i
    ) {
      rio_LOOP();
    }
    rio_NEXT();
  }
  rio_CASE(forby) {
    // The distances are unsigned, which is safe because the counter always stays between the
    // loop's first and last values.
    uint32_t counter = slots[(int16_t)ip->a].u, end = slots[(int16_t)ip->b].u,
      step = slots[(int16_t)ip->b + 1].u;
    if ((int32_t)step > 0 ? end - counter >= step : counter - end >= 0u - step) {
      slots[(int16_t)ip->a].u = counter + step;
      rio_LOOP();
    }
    rio_NEXT();
  }

  // Calls and returns.
  rio_CASE(call) { // call proc c
    const rio_Proc *p = &vm->procs[ip->c];
    callStack[depth++] = rio_PC_OF(ip + 1);
    callStack[depth++] = (uint32_t)(slots - (rio_Val *)mem);
    if (vm->interrupted) goto interrupted;
    slots = (rio_Val *)mem + p->frameStart - rio_FRAME_BIAS;
    ip = rio_INSTR_AT(p->entry);
    rio_DISPATCH();
  }
  rio_CASE(ret) { // returning from top-level code stops the run
    if (!depth) return 0;
    slots = (rio_Val *)mem + (int32_t)callStack[--depth];
    ip = rio_INSTR_AT(callStack[--depth]);
    rio_DISPATCH();
  }
  rio_CASE(calli) {
    // Calls proc value a, copying its c argument words from slot b to its parameters. A proc value
    // is the proc's number plus 1, so 0 means unset.
    uint32_t proc = slots[(int16_t)ip->a].u - 1u;
    if (proc >= (uint32_t)vm->procCount) {
      return rio_runtimeError(vm, "this proc value isn't set", rio_PC);
    }
    if (ip->c) {
      memmove(
        (rio_Val *)mem + vm->procs[proc].frameStart, slots + (int16_t)ip->b, ip->c * sizeof(rio_Val)
      );
    }
    if (vm->interrupted) goto interrupted;
    callStack[depth++] = rio_PC_OF(ip + 1);
    callStack[depth++] = (uint32_t)(slots - (rio_Val *)mem);
    slots = (rio_Val *)mem + vm->procs[proc].frameStart - rio_FRAME_BIAS;
    ip = rio_INSTR_AT(vm->procs[proc].entry);
    rio_DISPATCH();
  }
  rio_CASE(getret) { // copies the c result words of proc value b to slot a
    memmove(
      slots + (int16_t)ip->a, (rio_Val *)mem + vm->procs[slots[(int16_t)ip->b].u - 1u].result,
      ip->c * sizeof(rio_Val)
    );
    rio_NEXT();
  }
  rio_CASE(ffi) { // calls host function c, with its arguments at slot a
    if (vm->ffi[ip->c].pad) {
      rio_callPaddedFfi(vm, &vm->ffi[ip->c], slots + (int16_t)ip->a);
    } else {
      vm->ffi[ip->c].fn(vm, slots + (int16_t)ip->a);
    }
    if (vm->trapped) {
      vm->trapped = 0;
      return rio_runtimeError(vm, vm->errorText, rio_PC);
    }
    rio_NEXT();
  }
  rio_CASE(logi)
  rio_CASE(logf)
  rio_CASE(logs)
  rio_CASE(logb)
  rio_CASE(logv)
  rio_CASE(loge) {
    rio_logOp(vm, slots, ip);
    rio_NEXT();
  }
  rio_CASE(logn) {
    rio_logOp(vm, slots, ip);
    rio_NEXT_AFTER_DATA();
  }
  // An assert without a message names slot 0, which always holds the constant 0.
  rio_CASE(fail) {
    return rio_assertFailed(
      vm, (uint32_t)(slots + (int16_t)ip->a - (rio_Val *)mem), ip->x, rio_PC
    );
  }
  rio_CASE(halt) return 0;
  rio_CASE(jit) {
    // Runs native proc a's machine code. It returns the pc to carry on from (its return address),
    // or a failure (see rio_jitFailed). Machine code names slots from the start of memory, and its
    // pcs count units, as the interpreter's do.
    uint32_t result;
    if (vm->interrupted) goto interrupted;
    result = rio_jitEntry(vm, ip->a)((rio_Val *)mem, vm);
    if (result >> 16) return rio_jitFailed(vm, result);
    ip = rio_INSTR_AT(result);
    rio_DISPATCH();
  }

  // Short instructions (rio_Short in internal.h): one 4-byte unit with three 8-bit operands. Their
  // slot operands count from slots, like a wide instruction's.
#define rio_SHORT_INSTR ((const rio_Short *)(const void *)ip)
#define rio_SHORT_SLOT_A slots[rio_SHORT_INSTR->a]
#define rio_SHORT_SLOT_B slots[rio_SHORT_INSTR->b]
#define rio_SHORT_SLOT_C slots[rio_SHORT_INSTR->c]
#define rio_SHORT_NEXT() \
  {                 \
    ip = (const rio_Instr *)(const void *)((const uint32_t *)(const void *)ip + 1); \
    rio_DISPATCH(); \
  }
  // A short jump's c is a signed offset in units from this instruction.
#define rio_SHORT_JUMP() \
  {                 \
    int32_t offset_ = (int8_t)rio_SHORT_INSTR->c; \
    if (offset_ <= 0 && vm->interrupted) goto interrupted; \
    ip = (const rio_Instr *)(const void *)((const uint32_t *)(const void *)ip + offset_); \
    rio_DISPATCH(); \
  }
  rio_CASE(s_mov) {
    rio_SHORT_SLOT_A = rio_SHORT_SLOT_B;
    rio_SHORT_NEXT();
  }
  // rio_SHORT_CONSTANT: a constant, the slot under 256 named by c, counted from the start of
  // memory. rio_SHORT_MEM_INDEX: any slot counted from the start of memory, 16 bits from b (low)
  // and c (high); the frame slot is then in a.
#define rio_SHORT_CONSTANT rio_MEM_SLOT(rio_SHORT_INSTR->c)
#define rio_SHORT_MEM_INDEX (rio_SHORT_INSTR->b | (uint32_t)rio_SHORT_INSTR->c << 8)
  rio_CASE(s_movg) {
    rio_SHORT_SLOT_A = rio_MEM_SLOT(rio_SHORT_MEM_INDEX);
    rio_SHORT_NEXT();
  }
  rio_CASE(s_stg) {
    rio_MEM_SLOT(rio_SHORT_MEM_INDEX) = rio_SHORT_SLOT_A;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_mov2g) {
    rio_Val x = rio_MEM_SLOT(rio_SHORT_MEM_INDEX), y = rio_MEM_SLOT(rio_SHORT_MEM_INDEX + 1);
    slots[rio_SHORT_INSTR->a] = x;
    slots[rio_SHORT_INSTR->a + 1] = y;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_st2g) {
    rio_Val x = slots[rio_SHORT_INSTR->a], y = slots[rio_SHORT_INSTR->a + 1];
    rio_MEM_SLOT(rio_SHORT_MEM_INDEX) = x;
    rio_MEM_SLOT(rio_SHORT_MEM_INDEX + 1) = y;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_addk) {
    rio_SHORT_SLOT_A.u = rio_SHORT_SLOT_B.u + rio_SHORT_CONSTANT.u;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_subk) {
    rio_SHORT_SLOT_A.u = rio_SHORT_SLOT_B.u - rio_SHORT_CONSTANT.u;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_mulk) {
    rio_SHORT_SLOT_A.u = rio_SHORT_SLOT_B.u * rio_SHORT_CONSTANT.u;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_andk) {
    rio_SHORT_SLOT_A.u = rio_SHORT_SLOT_B.u & rio_SHORT_CONSTANT.u;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_ork) {
    rio_SHORT_SLOT_A.u = rio_SHORT_SLOT_B.u | rio_SHORT_CONSTANT.u;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_eqk) {
    rio_SHORT_SLOT_A.i = rio_SHORT_SLOT_B.i == rio_SHORT_CONSTANT.i;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_nek) {
    rio_SHORT_SLOT_A.i = rio_SHORT_SLOT_B.i != rio_SHORT_CONSTANT.i;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_ltk) {
    rio_SHORT_SLOT_A.i = rio_SHORT_SLOT_B.i < rio_SHORT_CONSTANT.i;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_lek) {
    rio_SHORT_SLOT_A.i = rio_SHORT_SLOT_B.i <= rio_SHORT_CONSTANT.i;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_imink) {
    int32_t k = rio_SHORT_CONSTANT.i;
    rio_SHORT_SLOT_A.i = rio_SHORT_SLOT_B.i < k ? rio_SHORT_SLOT_B.i : k;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_imaxk) {
    int32_t k = rio_SHORT_CONSTANT.i;
    rio_SHORT_SLOT_A.i = rio_SHORT_SLOT_B.i > k ? rio_SHORT_SLOT_B.i : k;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_faddk) {
    rio_SHORT_SLOT_A.f = rio_SHORT_SLOT_B.f + rio_SHORT_CONSTANT.f;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_fsubk) {
    rio_SHORT_SLOT_A.f = rio_SHORT_SLOT_B.f - rio_SHORT_CONSTANT.f;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_fmulk) {
    rio_SHORT_SLOT_A.f = rio_SHORT_SLOT_B.f * rio_SHORT_CONSTANT.f;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_fltk) {
    rio_SHORT_SLOT_A.i = rio_SHORT_SLOT_B.f < rio_SHORT_CONSTANT.f;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_flek) {
    rio_SHORT_SLOT_A.i = rio_SHORT_SLOT_B.f <= rio_SHORT_CONSTANT.f;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_add) {
    rio_SHORT_SLOT_A.u = rio_SHORT_SLOT_B.u + rio_SHORT_SLOT_C.u;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_sub) {
    rio_SHORT_SLOT_A.u = rio_SHORT_SLOT_B.u - rio_SHORT_SLOT_C.u;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_mul) {
    rio_SHORT_SLOT_A.u = rio_SHORT_SLOT_B.u * rio_SHORT_SLOT_C.u;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_and) {
    rio_SHORT_SLOT_A.u = rio_SHORT_SLOT_B.u & rio_SHORT_SLOT_C.u;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_or) {
    rio_SHORT_SLOT_A.u = rio_SHORT_SLOT_B.u | rio_SHORT_SLOT_C.u;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_eq) {
    rio_SHORT_SLOT_A.i = rio_SHORT_SLOT_B.i == rio_SHORT_SLOT_C.i;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_ne) {
    rio_SHORT_SLOT_A.i = rio_SHORT_SLOT_B.i != rio_SHORT_SLOT_C.i;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_lt) {
    rio_SHORT_SLOT_A.i = rio_SHORT_SLOT_B.i < rio_SHORT_SLOT_C.i;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_le) {
    rio_SHORT_SLOT_A.i = rio_SHORT_SLOT_B.i <= rio_SHORT_SLOT_C.i;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_imin) {
    rio_SHORT_SLOT_A.i =
      rio_SHORT_SLOT_B.i < rio_SHORT_SLOT_C.i ? rio_SHORT_SLOT_B.i : rio_SHORT_SLOT_C.i;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_imax) {
    rio_SHORT_SLOT_A.i =
      rio_SHORT_SLOT_B.i > rio_SHORT_SLOT_C.i ? rio_SHORT_SLOT_B.i : rio_SHORT_SLOT_C.i;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_fadd) {
    rio_SHORT_SLOT_A.f = rio_SHORT_SLOT_B.f + rio_SHORT_SLOT_C.f;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_fsub) {
    rio_SHORT_SLOT_A.f = rio_SHORT_SLOT_B.f - rio_SHORT_SLOT_C.f;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_fmul) {
    rio_SHORT_SLOT_A.f = rio_SHORT_SLOT_B.f * rio_SHORT_SLOT_C.f;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_flt) {
    rio_SHORT_SLOT_A.i = rio_SHORT_SLOT_B.f < rio_SHORT_SLOT_C.f;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_fle) {
    rio_SHORT_SLOT_A.i = rio_SHORT_SLOT_B.f <= rio_SHORT_SLOT_C.f;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_ldw) {
    rio_SHORT_SLOT_A = rio_WORD(rio_SHORT_SLOT_B.i + rio_SHORT_INSTR->c);
    rio_SHORT_NEXT();
  }
  rio_CASE(s_ldb) {
    rio_SHORT_SLOT_A.i = mem[rio_SHORT_SLOT_B.i + rio_SHORT_INSTR->c];
    rio_SHORT_NEXT();
  }
  rio_CASE(s_lea) {
    rio_SHORT_SLOT_A.i = rio_SHORT_SLOT_B.i + rio_SHORT_INSTR->c;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_ldw2) {
    int32_t p = rio_SHORT_SLOT_B.i + rio_SHORT_INSTR->c;
    rio_Val x = rio_WORD(p), y = rio_WORD(p + 4);
    slots[rio_SHORT_INSTR->a] = x;
    slots[rio_SHORT_INSTR->a + 1] = y;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_stw) {
    rio_WORD(rio_SHORT_SLOT_A.i + rio_SHORT_INSTR->c) = rio_SHORT_SLOT_B;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_stb) {
    mem[rio_SHORT_SLOT_A.i + rio_SHORT_INSTR->c] = (uint8_t)rio_SHORT_SLOT_B.u;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_stw2) {
    int32_t p = rio_SHORT_SLOT_A.i + rio_SHORT_INSTR->c;
    rio_WORD(p) = slots[rio_SHORT_INSTR->b];
    rio_WORD(p + 4) = slots[rio_SHORT_INSTR->b + 1];
    rio_SHORT_NEXT();
  }
  rio_CASE(s_movn) {
    memmove(&rio_SHORT_SLOT_A, &rio_SHORT_SLOT_B, rio_SHORT_INSTR->c * sizeof(rio_Val));
    rio_SHORT_NEXT();
  }
  rio_CASE(s_mov2) { // both are read first, since the two pairs may overlap
    rio_Val x = slots[rio_SHORT_INSTR->b], y = slots[rio_SHORT_INSTR->b + 1];
    slots[rio_SHORT_INSTR->a] = x;
    slots[rio_SHORT_INSTR->a + 1] = y;
    rio_SHORT_NEXT();
  }
  rio_CASE(s_jmp) rio_SHORT_JUMP();
  rio_CASE(s_jz) {
    if (!rio_SHORT_SLOT_A.i) rio_SHORT_JUMP();
    rio_SHORT_NEXT();
  }
  rio_CASE(s_jnz) {
    if (rio_SHORT_SLOT_A.i) rio_SHORT_JUMP();
    rio_SHORT_NEXT();
  }
  rio_CASE(s_jeq) {
    if (rio_SHORT_SLOT_A.i == rio_SHORT_SLOT_B.i) rio_SHORT_JUMP();
    rio_SHORT_NEXT();
  }
  rio_CASE(s_jne) {
    if (rio_SHORT_SLOT_A.i != rio_SHORT_SLOT_B.i) rio_SHORT_JUMP();
    rio_SHORT_NEXT();
  }
  rio_CASE(s_jlt) {
    if (rio_SHORT_SLOT_A.i < rio_SHORT_SLOT_B.i) rio_SHORT_JUMP();
    rio_SHORT_NEXT();
  }
  rio_CASE(s_jle) {
    if (rio_SHORT_SLOT_A.i <= rio_SHORT_SLOT_B.i) rio_SHORT_JUMP();
    rio_SHORT_NEXT();
  }
  rio_CASE(s_fori) {
    if ((rio_SHORT_SLOT_A.i = (int32_t)(rio_SHORT_SLOT_A.u + 1u)) < rio_SHORT_SLOT_B.i) {
      rio_SHORT_JUMP();
    }
    rio_SHORT_NEXT();
  }
  rio_CASE(s_each) {
    if ((rio_SHORT_SLOT_A.u += slots[rio_SHORT_INSTR->b + 1].u) < rio_SHORT_SLOT_B.u) {
      rio_SHORT_JUMP();
    }
    rio_SHORT_NEXT();
  }
  rio_CASE(s_call) { // call proc c
    const rio_Proc *p = &vm->procs[rio_SHORT_INSTR->c];
    callStack[depth++] = rio_PC + 1;
    callStack[depth++] = (uint32_t)(slots - (rio_Val *)mem);
    if (vm->interrupted) goto interrupted;
    slots = (rio_Val *)mem + p->frameStart - rio_FRAME_BIAS;
    ip = rio_INSTR_AT(p->entry);
    rio_DISPATCH();
  }
  rio_CASE(s_ret) {
    if (!depth) return 0;
    slots = (rio_Val *)mem + (int32_t)callStack[--depth];
    ip = rio_INSTR_AT(callStack[--depth]);
    rio_DISPATCH();
  }
  rio_CASE(s_jit) { // the short form of the jit instruction
    uint32_t result;
    if (vm->interrupted) goto interrupted;
    result = rio_jitEntry(vm, rio_SHORT_INSTR->a)((rio_Val *)mem, vm);
    if (result >> 16) return rio_jitFailed(vm, result);
    ip = rio_INSTR_AT(result);
    rio_DISPATCH();
  }
  rio_CASE(s_ffi) {
    if (vm->ffi[rio_SHORT_INSTR->c].pad) {
      rio_callPaddedFfi(vm, &vm->ffi[rio_SHORT_INSTR->c], &rio_SHORT_SLOT_A);
    } else {
      vm->ffi[rio_SHORT_INSTR->c].fn(vm, &rio_SHORT_SLOT_A);
    }
    if (vm->trapped) {
      vm->trapped = 0;
      return rio_runtimeError(vm, vm->errorText, rio_PC);
    }
    rio_SHORT_NEXT();
  }
#ifndef rio_CGOTO
  default: return rio_runtimeError(vm, "bad opcode", rio_PC);
  }
#endif

interrupted:
  vm->interrupted = 0;
  return rio_runtimeError(vm, "interrupted", rio_PC);
}
#undef rio_LABEL
#undef rio_CASE
#undef rio_DISPATCH
#undef rio_NEXT
#undef rio_NEXT_AFTER_DATA
#undef rio_JUMP
#undef rio_LOOP
#undef rio_BUILDER_LEN
#undef rio_WORD
#undef rio_MEM_SLOT
#undef rio_PC
#undef rio_SHORT_LABEL
#undef rio_SHORT_JUMP
#undef rio_SHORT_NEXT
#undef rio_SHORT_SLOT_C
#undef rio_SHORT_CONSTANT
#undef rio_SHORT_MEM_INDEX
#undef rio_SHORT_LABEL_MORE
#undef rio_SHORT_SLOT_B
#undef rio_SHORT_SLOT_A
#undef rio_SHORT_INSTR

// ------------------------------------------------------------------ entry points

// Runs code from pc, in the frame at slot frame. Procs that can't run at the same time share frame
// memory, so starting Rio again from inside a host function would break that: it isn't allowed.
int rio_start(rio_Vm *vm, uint32_t pc, uint32_t frame) {
  int result;
  if (vm->running) {
    rio_setError(
      vm, rio_ErrorKind_runtime, 0, 0, 0,
      "rio is already running (called from an FFI function?)"
    );
    return -1;
  }
  vm->running = 1;
  result = rio_interpret(vm, pc, frame);
  vm->running = 0;
  return result;
}

// Runs the top-level code.
int rio_run(rio_Vm *vm) {
  if (!vm->running) vm->errorKind = rio_ErrorKind_none;
  vm->interrupted = 0;
  return vm->ready ? rio_start(vm, 0, 0) : -1;
}

// Calls proc number proc. The host sets its arguments first, through rio_procArgs.
int rio_call(rio_Vm *vm, int proc) {
  if (!vm->running) vm->errorKind = rio_ErrorKind_none;
  vm->interrupted = 0;
  return vm->ready && proc >= 0 && proc < vm->procCount ?
    rio_start(vm, vm->procs[proc].entry, vm->procs[proc].frameStart) : -1;
}

#ifdef rio_METER
// Turns instruction counting on (counts) or off (NULL). native, if given, marks the code units the
// JIT would compile, so their counts go 256 entries higher.
void rio_meter(rio_Vm *vm, uint64_t *counts, const uint8_t *native) {
  vm->meter = counts;
  vm->meterNative = counts ? native : 0;
}
#endif
