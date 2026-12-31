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
    if (pc >= module->start && pc < module->end &&
        (uint32_t)(module->end - module->start) < smallest) {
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

// Reports a failed assert, with its message if it has one. plain: the message alone, without
// "assertion failed". This is kept out of the interpreter loop because it is rare, and because
// building the message there crashed LLVM 20's optimizer.
static rio_NOINLINE int rio_assertFailed(rio_Vm *vm, uint32_t messageSlot, int plain, uint32_t pc) {
  char text[rio_ERROR_BUF_SIZE];
  int textLen = plain ? 0 : rio_appendText(text, 0, "assertion failed");
  if (messageSlot) {
    rio_Val *R = (rio_Val *)vm->mem;
    uint32_t messageLen = R[messageSlot + 1].u;
    if (!plain) textLen = rio_appendText(text, textLen, ": ");
    if (messageLen > (uint32_t)(rio_ERROR_BUF_SIZE - 1 - textLen)) {
      messageLen = (uint32_t)(rio_ERROR_BUF_SIZE - 1 - textLen);
    }
    memcpy(text + textLen, vm->mem + R[messageSlot].u, messageLen);
    textLen += (int)messageLen;
  }
  text[textLen] = 0;
  return rio_runtimeError(vm, text, pc);
}

// The value printer from print.h, used by the logv and pushv instructions.
rio_PRINTER(rio_PRINT_CODE)
// The random number generators from random.h, used by the rnd instruction.
rio_RANDOM(rio_RANDOM_CODE)

// Appends n bytes to the log line, dropping what doesn't fit.
static void rio_logAppend(rio_Vm *vm, const char *s, int n) {
  while (n-- > 0 && vm->logLen < rio_LOG_BUF_SIZE) vm->logBuf[vm->logLen++] = *s++;
}

// Runs one log instruction: adds a value to the log line, or ends the line and hands it to the
// host's log function. Used by the interpreter and by native code.
void rio_logOp(rio_Vm *vm, const rio_Val *R, const rio_Instr *ip) {
  const uint8_t *M = vm->mem;
  char text[32];
  if (ip->op != rio_Op_loge && ip->x) rio_logAppend(vm, " ", 1);
  switch (ip->op) {
  case rio_Op_logi: rio_logAppend(vm, text, rio_formatInt(text, R[(int16_t)ip->a].i)); break;
  case rio_Op_logf: rio_logAppend(vm, text, rio_formatFloat(text, R[(int16_t)ip->a].f)); break;
  case rio_Op_logs: { // text as it is shown: control bytes and invalid UTF-8 become \xHH
    rio_Out o;
    o.out = (uint8_t *)vm->logBuf; o.len = (uint32_t)vm->logLen; o.cap = rio_LOG_BUF_SIZE;
    o.capped = 1; o.full = 0; o.spec = 0;
    rio_outShown(&o, M + R[(int16_t)ip->a].u, R[(int16_t)ip->a + 1].u, 0);
    vm->logLen = (int)o.len;
    break;
  }
  case rio_Op_logb:
    if (R[(int16_t)ip->a].i) rio_logAppend(vm, "true", 4);
    else rio_logAppend(vm, "false", 5);
    break;
  case rio_Op_logn: {
    // An enum value, by name. The values run from 0 to count - 1, and their names are slot pairs
    // (address, length) from slot c. A value outside that range is logged as a number.
    uint32_t count = rio_dataSize(ip + 1), i = R[(int16_t)ip->a].u;
    int32_t v = R[(int16_t)ip->a].i;
    if (i < count) {
      rio_logAppend(vm, (const char *)M + R[(int16_t)ip->c + 2 * i].i,
        R[(int16_t)ip->c + 2 * i + 1].i);
    } else {
      rio_logAppend(vm, text, rio_formatInt(text, v));
    }
    break;
  }
  case rio_Op_logv: {
    // A struct, array, builder, union or other value, printed by its descriptor, as much as fits
    // on the line. The descriptor's slot is passed counted from the start of memory.
    rio_Out o;
    o.out = (uint8_t *)vm->logBuf; o.len = (uint32_t)vm->logLen; o.cap = rio_LOG_BUF_SIZE;
    o.capped = 1; o.full = 0; o.spec = 0;
    rio_printValue(M, &o, (uint32_t)(R + (int16_t)ip->b - (const rio_Val *)M),
      R[(int16_t)ip->a].u, R[(int16_t)ip->a + 1].u, R[(int16_t)ip->a + 2].u);
    vm->logLen = (int)o.len;
    break;
  }
  case rio_Op_loge:
    if (vm->logFn) vm->logFn(vm->logData, vm->logBuf, vm->logLen);
    vm->logLen = 0;
    break;
  }
}

// Math on whole arrays: the vadd, vsub, ... instructions. For each of the n numbers, where n is in
// the data word: dest[i] = left[i] op right[i]. A, B and C are the instruction's operand slots: A
// holds dest's address. B holds left's address, or when x & 16 is set, left is the single number in
// B. Likewise C and right, with x & 32. Each element is written before the next one is read.
// Returns 1 on a division by zero, else 0. The interpreter and native code both use this, out of
// the interpreter loop, because these instructions are rare and the code is big.
static rio_NOINLINE int rio_elementwise(uint8_t *M, const rio_Instr *ip, const rio_Val *A,
    const rio_Val *B, const rio_Val *C) {
  rio_Val leftScalar = *B, rightScalar = *C, *dest = (rio_Val *)(void *)(M + A->u), x, y;
  const rio_Val
    *left = ip->x & 16 ? &leftScalar : (const rio_Val *)(const void *)(M + leftScalar.u),
    *right = ip->x & 32 ? &rightScalar : (const rio_Val *)(const void *)(M + rightScalar.u);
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
    rio_FOR_EACH_ELEMENT(if (!y.i) return 1;
      dest[i].i = y.i == -1 ? (int32_t)(0u - x.u) : x.i / y.i)
  case rio_Op_vmod: rio_FOR_EACH_ELEMENT(if (!y.i) return 1; dest[i].i = y.i == -1 ? 0 : x.i % y.i)
  case rio_Op_fvadd: rio_FOR_EACH_ELEMENT(dest[i].f = x.f + y.f)
  case rio_Op_fvsub: rio_FOR_EACH_ELEMENT(dest[i].f = x.f - y.f)
  case rio_Op_fvmul: rio_FOR_EACH_ELEMENT(dest[i].f = x.f * y.f)
  default: rio_FOR_EACH_ELEMENT(dest[i].f = x.f / y.f)
  }
#undef rio_FOR_EACH_ELEMENT
  return 0;
}

// Runs, for native code (jit.c), an instruction it leaves to C: logging, random numbers, most math
// functions, and whole values in memory: copying, clearing or swapping a big one, and math on whole
// arrays, done just as the interpreter does them. Native code passes R counted from the start of
// memory, and the operands are unsigned, as in the compiled form of the code (see rio_codeFrames).
// Returns 1 if it failed (an index out of bounds or a division by zero), else 0.
int rio_jitOp(rio_Val *R, rio_Vm *vm, const rio_Instr *ip) {
  uint8_t *M = vm->mem;
  rio_Val *A = &R[ip->a], *B = &R[ip->b], *C = &R[ip->c];
  switch (ip->op) {
  case rio_Op_m1: A->f = rio_math1[ip->x](B->f); break;
  case rio_Op_m2: A->f = rio_math2[ip->x](B->f, C->f); break;
  case rio_Op_rnd: rio_rnd(M, ip->x, (uint32_t *)(void *)(M + B->u), A, C); break;
  case rio_Op_copy: memmove(M + A->u, M + B->u, ip->c); break;
  case rio_Op_copyv: memmove(M + A->u, M + B->u, C->u); break;
  case rio_Op_zero: memset(M + A->u, 0, rio_dataSize(ip)); break;
  case rio_Op_idxv:
    if (C->u >= B[1].u) return 1;
    A->u = B->u + C->u * A->u;
    break;
  case rio_Op_swapv: {
    uint8_t *x = M + A->u, *y = M + B->u, t;
    uint32_t n = C->u;
    while (n--) t = *x, *x++ = *y, *y++ = t;
    break;
  }
  default:
    if (rio_isElementwise(ip->op)) return rio_elementwise(M, ip, A, B, C);
    rio_logOp(vm, R, ip);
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
  const char *message = "index out of bounds";
  uint32_t nativeProc = failure >> 16 & 255, i, pc = 0;
  char copy[rio_ERROR_BUF_SIZE];
  switch (failure >> 24) {
  case rio_JitFail_div: message = "division by zero"; break;
  case rio_JitFail_trap: // a host function called rio_trap
    vm->trapped = 0;
    memcpy(copy, vm->errorText, sizeof copy); // rio_setError overwrites errorText
    message = copy;
    break;
  case rio_JitFail_interrupt: vm->interrupted = 0; message = "interrupted"; break;
  }
  // Find the proc whose first instruction is the jit instruction, short or wide, for nativeProc.
  for (i = 0; i < (uint32_t)vm->procCount; i++) {
    uint32_t entryUnit = ((const uint32_t *)(const void *)vm->code)[vm->procs[i].entry];
    if (vm->procs[i].native && vm->procs[i].end > vm->procs[i].entry &&
        ((entryUnit & 255) == rio_Op_s_jit ? entryUnit >> 8 & 255
          : ((const rio_Instr *)(const void *)&entryUnit)->op == rio_Op_jit
            ? ((const rio_Instr *)(const void *)&entryUnit)->a : 0xFFFF) == nativeProc) {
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
#define rio_WORD(p) (*(rio_Val *)(M + (p)))
// Slot s counted from the start of memory, not from the frame. Data words name slots this way,
// since they don't move with the frame.
#define rio_MEM_SLOT(s) (((rio_Val *)(void *)M)[s])
// The instruction at pc, and the pc of instruction pointer p. Pcs count 4-byte units, as
// rio_codeFrames explains.
#define rio_INSTR_AT(pc) ((const rio_Instr *)(const void *)(units + (pc)))
#define rio_PC_OF(p) ((uint32_t)((const uint32_t *)(const void *)(p) - units))
// The current pc, for errors.
#define rio_PC rio_PC_OF(ip)

// Runs code from pc, in the frame that starts at slot frame. R points at the running proc's slots,
// and an instruction's operands count from there, biased by rio_FRAME_BIAS (see rio_codeFrames).
// Returns 0 when the code returns or halts, or -1 on a runtime error.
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
  uint8_t *M = vm->mem;
  rio_Val *R = (rio_Val *)M + frame - rio_FRAME_BIAS;
  int depth = 0;

  // Instructions are dispatched by computed goto where the compiler supports it (rio_CGOTO), with
  // a table of handler labels indexed by opcode, else by a switch in a loop.
#ifdef rio_CGOTO
#define rio_LABEL(o) &&rio_L_##o,
#ifdef rio_HOT_SECTION
  rio_HOT_DATA // the table goes in the fast section too: every dispatch reads it
#endif
#define rio_SLABEL(o, k) &&rio_L_s_##o,
#define rio_SLABEL_MORE(o, w, k) &&rio_L_s_##o,
  static const void *const labels[256] = {
    rio_OPS(rio_LABEL)[128] = rio_SHORT_OPS(rio_SLABEL) rio_SHORT_MORE(rio_SLABEL_MORE)};
#define rio_CASE(o) rio_L_##o:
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
    vm->meter[ip->op | (vm->meterNative
      ? (uint32_t)vm->meterNative[(const uint32_t *)(const void *)ip - units] << 8 : 0)]++;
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
  for (;;) switch ((vm->meter ? (void)vm->meter[ip->op | (vm->meterNative
      ? (uint32_t)vm->meterNative[(const uint32_t *)(const void *)ip - units] << 8 : 0)]++
      : (void)0), ip->op) {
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
#define rio_NEXT2() \
  {                 \
    ip += 2;        \
    rio_DISPATCH(); \
  }

  // Wide instructions. Operands are signed 16-bit slot numbers relative to R.
  rio_CASE(mov) R[(int16_t)ip->a] = R[(int16_t)ip->b]; rio_NEXT();
  rio_CASE(add) R[(int16_t)ip->a].u = R[(int16_t)ip->b].u + R[(int16_t)ip->c].u; rio_NEXT();
  rio_CASE(sub) R[(int16_t)ip->a].u = R[(int16_t)ip->b].u - R[(int16_t)ip->c].u; rio_NEXT();
  rio_CASE(mul) R[(int16_t)ip->a].u = R[(int16_t)ip->b].u * R[(int16_t)ip->c].u; rio_NEXT();
  rio_CASE(div) {
    int32_t y = R[(int16_t)ip->c].i;
    if (!y) return rio_runtimeError(vm, "division by zero", rio_PC);
    // Dividing by -1 is done as negation, so INT_MIN / -1 wraps instead of trapping.
    R[(int16_t)ip->a].i = y == -1 ? (int32_t)(0u - R[(int16_t)ip->b].u) : R[(int16_t)ip->b].i / y;
    rio_NEXT();
  }
  rio_CASE(mod) {
    int32_t y = R[(int16_t)ip->c].i;
    if (!y) return rio_runtimeError(vm, "division by zero", rio_PC);
    R[(int16_t)ip->a].i = y == -1 ? 0 : R[(int16_t)ip->b].i % y;
    rio_NEXT();
  }
  rio_CASE(and) R[(int16_t)ip->a].u = R[(int16_t)ip->b].u & R[(int16_t)ip->c].u; rio_NEXT();
  rio_CASE(or) R[(int16_t)ip->a].u = R[(int16_t)ip->b].u | R[(int16_t)ip->c].u; rio_NEXT();
  rio_CASE(xor) R[(int16_t)ip->a].u = R[(int16_t)ip->b].u ^ R[(int16_t)ip->c].u; rio_NEXT();
  rio_CASE(shl) R[(int16_t)ip->a].u = R[(int16_t)ip->b].u << (R[(int16_t)ip->c].u & 31); rio_NEXT();
  rio_CASE(shr) R[(int16_t)ip->a].i = R[(int16_t)ip->b].i >> (R[(int16_t)ip->c].u & 31); rio_NEXT();
  rio_CASE(ushr)
    R[(int16_t)ip->a].u = R[(int16_t)ip->b].u >> (R[(int16_t)ip->c].u & 31); rio_NEXT();
  rio_CASE(neg) R[(int16_t)ip->a].u = 0u - R[(int16_t)ip->b].u; rio_NEXT();
  rio_CASE(bnot) R[(int16_t)ip->a].u = ~R[(int16_t)ip->b].u; rio_NEXT();
  rio_CASE(not) R[(int16_t)ip->a].i = !R[(int16_t)ip->b].i; rio_NEXT();
  rio_CASE(fadd) R[(int16_t)ip->a].f = R[(int16_t)ip->b].f + R[(int16_t)ip->c].f; rio_NEXT();
  rio_CASE(fsub) R[(int16_t)ip->a].f = R[(int16_t)ip->b].f - R[(int16_t)ip->c].f; rio_NEXT();
  rio_CASE(fmul) R[(int16_t)ip->a].f = R[(int16_t)ip->b].f * R[(int16_t)ip->c].f; rio_NEXT();
  rio_CASE(fdiv) R[(int16_t)ip->a].f = R[(int16_t)ip->b].f / R[(int16_t)ip->c].f; rio_NEXT();
  rio_CASE(fneg) R[(int16_t)ip->a].f = -R[(int16_t)ip->b].f; rio_NEXT();
  rio_CASE(eq) R[(int16_t)ip->a].i = R[(int16_t)ip->b].i == R[(int16_t)ip->c].i; rio_NEXT();
  rio_CASE(ne) R[(int16_t)ip->a].i = R[(int16_t)ip->b].i != R[(int16_t)ip->c].i; rio_NEXT();
  rio_CASE(lt) R[(int16_t)ip->a].i = R[(int16_t)ip->b].i < R[(int16_t)ip->c].i; rio_NEXT();
  rio_CASE(le) R[(int16_t)ip->a].i = R[(int16_t)ip->b].i <= R[(int16_t)ip->c].i; rio_NEXT();
  rio_CASE(feq) R[(int16_t)ip->a].i = R[(int16_t)ip->b].f == R[(int16_t)ip->c].f; rio_NEXT();
  rio_CASE(fne) R[(int16_t)ip->a].i = R[(int16_t)ip->b].f != R[(int16_t)ip->c].f; rio_NEXT();
  rio_CASE(flt) R[(int16_t)ip->a].i = R[(int16_t)ip->b].f < R[(int16_t)ip->c].f; rio_NEXT();
  rio_CASE(fle) R[(int16_t)ip->a].i = R[(int16_t)ip->b].f <= R[(int16_t)ip->c].f; rio_NEXT();
  rio_CASE(scmp) {
    // Compares two strings' bytes, then their lengths, so a prefix sorts first.
    uint32_t lenB = R[(int16_t)ip->b + 1].u, lenC = R[(int16_t)ip->c + 1].u;
    int order = memcmp(M + R[(int16_t)ip->b].u, M + R[(int16_t)ip->c].u, lenB < lenC ? lenB : lenC);
    R[(int16_t)ip->a].i = order ? (order < 0 ? -1 : 1) : (lenB < lenC ? -1 : lenB > lenC);
    rio_NEXT();
  }
  rio_CASE(seq) {
    const rio_Val *s = &R[(int16_t)ip->b], *t = &R[(int16_t)ip->c];
    R[(int16_t)ip->a].i = s[1].i == t[1].i && !memcmp(M + s[0].i, M + t[0].i, (size_t)s[1].i);
    rio_NEXT();
  }
  rio_CASE(sne) {
    const rio_Val *s = &R[(int16_t)ip->b], *t = &R[(int16_t)ip->c];
    R[(int16_t)ip->a].i = !(s[1].i == t[1].i && !memcmp(M + s[0].i, M + t[0].i, (size_t)s[1].i));
    rio_NEXT();
  }
  rio_CASE(itof) R[(int16_t)ip->a].f = (float)R[(int16_t)ip->b].i; rio_NEXT();
  rio_CASE(ftoi) R[(int16_t)ip->a].i = rio_floatToInt(R[(int16_t)ip->b].f); rio_NEXT();
  rio_CASE(ldw) R[(int16_t)ip->a] = rio_WORD(R[(int16_t)ip->b].i + ip->c); rio_NEXT();
  rio_CASE(ldb) R[(int16_t)ip->a].i = M[R[(int16_t)ip->b].i + ip->c]; rio_NEXT();
  rio_CASE(lea) R[(int16_t)ip->a].i = R[(int16_t)ip->b].i + ip->c; rio_NEXT();
  rio_CASE(m1) R[(int16_t)ip->a].f = rio_math1[ip->x](R[(int16_t)ip->b].f); rio_NEXT();
  rio_CASE(m2)
    R[(int16_t)ip->a].f = rio_math2[ip->x](R[(int16_t)ip->b].f, R[(int16_t)ip->c].f); rio_NEXT();
  // A Random's state is at the address in slot b (see random.h).
  rio_CASE(rnd)
    rio_rnd(M, ip->x, (uint32_t *)(void *)(M + R[(int16_t)ip->b].u), &R[(int16_t)ip->a],
      &R[(int16_t)ip->c]);
    rio_NEXT();
  rio_CASE(iabs)
    R[(int16_t)ip->a].u = R[(int16_t)ip->b].i < 0 ? 0u - R[(int16_t)ip->b].u : R[(int16_t)ip->b].u;
    rio_NEXT();
  rio_CASE(imin)
    R[(int16_t)ip->a].i =
      R[(int16_t)ip->b].i < R[(int16_t)ip->c].i ? R[(int16_t)ip->b].i : R[(int16_t)ip->c].i;
    rio_NEXT();
  rio_CASE(imax)
    R[(int16_t)ip->a].i =
      R[(int16_t)ip->b].i > R[(int16_t)ip->c].i ? R[(int16_t)ip->b].i : R[(int16_t)ip->c].i;
    rio_NEXT();
  rio_CASE(fmin)
    R[(int16_t)ip->a].f =
      R[(int16_t)ip->b].f < R[(int16_t)ip->c].f ? R[(int16_t)ip->b].f : R[(int16_t)ip->c].f;
    rio_NEXT();
  rio_CASE(fmax)
    R[(int16_t)ip->a].f =
      R[(int16_t)ip->b].f > R[(int16_t)ip->c].f ? R[(int16_t)ip->b].f : R[(int16_t)ip->c].f;
    rio_NEXT();

  // Indexing: slice b is two slots (address, length), indexed by c. The data word holds the
  // element size, and in its a, an offset into the element.
  rio_CASE(ldx) {
    uint32_t i = R[(int16_t)ip->c].u;
    if (i >= R[(int16_t)ip->b + 1].u) return rio_runtimeError(vm, "index out of bounds", rio_PC);
    R[(int16_t)ip->a] = rio_WORD(R[(int16_t)ip->b].u + i * rio_dataSize(ip + 1) + ip[1].a);
    rio_NEXT2();
  }
  rio_CASE(ldxb) {
    uint32_t i = R[(int16_t)ip->c].u;
    if (i >= R[(int16_t)ip->b + 1].u) return rio_runtimeError(vm, "index out of bounds", rio_PC);
    R[(int16_t)ip->a].u = M[R[(int16_t)ip->b].u + i * rio_dataSize(ip + 1) + ip[1].a];
    rio_NEXT2();
  }
  rio_CASE(mov2) { // both are read first, since the two pairs may overlap
    rio_Val x = R[(int16_t)ip->b], y = R[(int16_t)ip->b + 1];
    R[(int16_t)ip->a] = x;
    R[(int16_t)ip->a + 1] = y;
    rio_NEXT();
  }
  rio_CASE(ldw2) {
    int32_t p = R[(int16_t)ip->b].i + ip->c;
    rio_Val x = rio_WORD(p), y = rio_WORD(p + 4);
    R[(int16_t)ip->a] = x;
    R[(int16_t)ip->a + 1] = y;
    rio_NEXT();
  }
  rio_CASE(stw) rio_WORD(R[(int16_t)ip->a].i + ip->c) = R[(int16_t)ip->b]; rio_NEXT();
  rio_CASE(stb) M[R[(int16_t)ip->a].i + ip->c] = (uint8_t)R[(int16_t)ip->b].u; rio_NEXT();
  rio_CASE(stw2) {
    int32_t p = R[(int16_t)ip->a].i + ip->c;
    rio_WORD(p) = R[(int16_t)ip->b];
    rio_WORD(p + 4) = R[(int16_t)ip->b + 1];
    rio_NEXT();
  }
  rio_CASE(stx) {
    uint32_t i = R[(int16_t)ip->b].u;
    if (i >= R[(int16_t)ip->a + 1].u) return rio_runtimeError(vm, "index out of bounds", rio_PC);
    rio_WORD(R[(int16_t)ip->a].u + i * rio_dataSize(ip + 1) + ip[1].a) = R[(int16_t)ip->c];
    rio_NEXT2();
  }
  rio_CASE(stxb) {
    uint32_t i = R[(int16_t)ip->b].u;
    if (i >= R[(int16_t)ip->a + 1].u) return rio_runtimeError(vm, "index out of bounds", rio_PC);
    M[R[(int16_t)ip->a].u + i * rio_dataSize(ip + 1) + ip[1].a] = (uint8_t)R[(int16_t)ip->c].u;
    rio_NEXT2();
  }
  rio_CASE(idx) {
    uint32_t i = R[(int16_t)ip->c].u;
    if (i >= R[(int16_t)ip->b + 1].u) return rio_runtimeError(vm, "index out of bounds", rio_PC);
    R[(int16_t)ip->a].u = R[(int16_t)ip->b].u + i * rio_dataSize(ip + 1);
    rio_NEXT2();
  }
  rio_CASE(slice) {
    int32_t lo = R[(int16_t)ip->c].i, hi = rio_MEM_SLOT(ip[1].a).i, n = R[(int16_t)ip->b + 1].i;
    if (lo < 0 || hi < lo || hi > n) return rio_runtimeError(vm, "slice out of bounds", rio_PC);
    R[(int16_t)ip->a].i = R[(int16_t)ip->b].i + lo * (int32_t)rio_dataSize(ip + 1);
    R[(int16_t)ip->a + 1].i = hi - lo;
    rio_NEXT2();
  }
  rio_CASE(copy) memmove(M + R[(int16_t)ip->a].i, M + R[(int16_t)ip->b].i, ip->c); rio_NEXT();
  rio_CASE(copyv)
    memmove(M + R[(int16_t)ip->a].u, M + R[(int16_t)ip->b].u, R[(int16_t)ip->c].u); rio_NEXT();
  rio_CASE(idxv) {
    uint32_t i = R[(int16_t)ip->c].u;
    if (i >= R[(int16_t)ip->b + 1].u) return rio_runtimeError(vm, "index out of bounds", rio_PC);
    R[(int16_t)ip->a].u = R[(int16_t)ip->b].u + i * R[(int16_t)ip->a].u;
    rio_NEXT();
  }
  rio_CASE(swapv) {
    uint8_t *x = M + R[(int16_t)ip->a].u, *y = M + R[(int16_t)ip->b].u, t;
    uint32_t n = R[(int16_t)ip->c].u;
    while (n--) t = *x, *x++ = *y, *y++ = t;
    rio_NEXT();
  }
  rio_CASE(movn)
    memmove(R + (int16_t)ip->a, R + (int16_t)ip->b, ip->c * sizeof(rio_Val)); rio_NEXT();
  rio_CASE(enumname) {
    // Slots a and a+1 get the name of enum value b. The values run from 0 to count - 1, and their
    // names are slot pairs from the slot in the data word's a, counted from the start of memory.
    uint32_t count = rio_dataSize(ip + 1), i = R[(int16_t)ip->b].u, names = ip[1].a;
    if (i < count) {
      R[(int16_t)ip->a] = rio_MEM_SLOT(names + 2 * i);
      R[(int16_t)ip->a + 1] = rio_MEM_SLOT(names + 2 * i + 1);
    } else {
      R[(int16_t)ip->a].u = 0;
      R[(int16_t)ip->a + 1].u = 0;
    }
    rio_NEXT2();
  }
  rio_CASE(enumck) {
    // Is b one of the enum's values, 0 to count - 1? With x set, it's a runtime error if not;
    // otherwise slot a gets the answer.
    uint32_t count = rio_dataSize(ip + 1), i = R[(int16_t)ip->b].u;
    if (ip->x) {
      if (i >= count) return rio_runtimeError(vm, "not a value of that enum", rio_PC);
    } else R[(int16_t)ip->a].i = i < count;
    rio_NEXT2();
  }
  rio_CASE(zero) memset(M + R[(int16_t)ip->a].i, 0, rio_dataSize(ip)); rio_NEXT();

  rio_CASE(vadd) rio_CASE(vsub) rio_CASE(vmul) rio_CASE(vdiv) rio_CASE(vmod)
  rio_CASE(fvadd) rio_CASE(fvsub) rio_CASE(fvmul) rio_CASE(fvdiv)
    if (rio_elementwise(M, ip, &R[(int16_t)ip->a], &R[(int16_t)ip->b], &R[(int16_t)ip->c])) {
      return rio_runtimeError(vm, "division by zero", rio_PC);
    }
    rio_NEXT2();

// Builders. A builder view is three slots, s to s+2: the address of the length word, the address of
// the data, and the capacity. This is its length, never more than its capacity.
#define rio_BUILDER_LEN(s)                                                                  \
  (rio_WORD(R[(int16_t)(s)].u).u < R[(int16_t)(s) + 2].u ? rio_WORD(R[(int16_t)(s)].u).u \
    : R[(int16_t)(s) + 2].u)
  // A builder's element size: the data word's, or when the data word's a names a slot, the size in
  // that slot. That is how a generic proc's T gets its size.
#define rio_ELEM_SIZE(ip) ((ip)[1].a ? rio_MEM_SLOT((ip)[1].a).u : rio_dataSize((ip) + 1))
  rio_CASE(lidx) {
    uint32_t i = R[(int16_t)ip->c].u;
    if (i >= rio_BUILDER_LEN(ip->b)) return rio_runtimeError(vm, "index out of bounds", rio_PC);
    R[(int16_t)ip->a].u = R[(int16_t)ip->b + 1].u + i * rio_ELEM_SIZE(ip);
    rio_NEXT2();
  }
  rio_CASE(pusha) {
    uint32_t lenAt = R[(int16_t)ip->b].u, cap = R[(int16_t)ip->b + 2].u,
      len = rio_BUILDER_LEN(ip->b);
    if (len >= cap) R[(int16_t)ip->a].u = 0;
    else {
      rio_WORD(lenAt).u = len + 1;
      R[(int16_t)ip->a].u = R[(int16_t)ip->b + 1].u + len * rio_ELEM_SIZE(ip);
    }
    rio_NEXT2();
  }
  rio_CASE(pushs) {
    uint32_t lenAt = R[(int16_t)ip->b].u, cap = R[(int16_t)ip->b + 2].u,
      len = rio_BUILDER_LEN(ip->b);
    uint32_t from = R[(int16_t)ip->c].u, count = R[(int16_t)ip->c + 1].u, size = rio_ELEM_SIZE(ip);
    if (count > cap - len) R[(int16_t)ip->a].i = 0;
    else {
      memmove(M + R[(int16_t)ip->b + 1].u + len * size, M + from, count * size);
      rio_WORD(lenAt).u = len + count;
      R[(int16_t)ip->a].i = 1;
    }
    rio_NEXT2();
  }
  rio_CASE(pushv) { // a value's text, by its descriptor in the data word: all of it or nothing
    rio_Out o;
    uint32_t lenAt = R[(int16_t)ip->b].u, len = rio_BUILDER_LEN(ip->b);
    o.out = M + R[(int16_t)ip->b + 1].u; o.len = len; o.cap = R[(int16_t)ip->b + 2].u;
    o.capped = 0; o.full = 0;
    o.spec = ip[1].a ? rio_MEM_SLOT(ip[1].a).u : 0;
    rio_printValue(M, &o, rio_dataSize(ip + 1), R[(int16_t)ip->c].u, R[(int16_t)ip->c + 1].u,
      R[(int16_t)ip->c + 2].u);
    if (o.full) R[(int16_t)ip->a].i = 0;
    else {
      rio_WORD(lenAt).u = o.len;
      R[(int16_t)ip->a].i = 1;
    }
    rio_NEXT2();
  }
  rio_CASE(pushf) {
    // A value's text, as its format settings say: their address is in the slot the data word
    // names. All of it or nothing.
    rio_Out o;
    uint32_t lenAt = R[(int16_t)ip->b].u, len = rio_BUILDER_LEN(ip->b);
    o.out = M + R[(int16_t)ip->b + 1].u; o.len = len; o.cap = R[(int16_t)ip->b + 2].u;
    o.capped = 0; o.full = 0; o.spec = 0;
    rio_outFormatted(M, &o, rio_MEM_SLOT(rio_dataSize(ip + 1)).u, ip->x, R[(int16_t)ip->c].u,
      ip->x == 3 ? R[(int16_t)ip->c + 1].u : 0);
    if (o.full) R[(int16_t)ip->a].i = 0;
    else {
      rio_WORD(lenAt).u = o.len;
      R[(int16_t)ip->a].i = 1;
    }
    rio_NEXT2();
  }
  rio_CASE(pusht) {
    char text[40];
    uint32_t lenAt = R[(int16_t)ip->b].u, cap = R[(int16_t)ip->b + 2].u,
      len = rio_BUILDER_LEN(ip->b), textLen;
    if (ip->x == 1) textLen = (uint32_t)rio_formatFloat(text, R[(int16_t)ip->c].f);
    else if (ip->x == 2) {
      textLen = R[(int16_t)ip->c].i ? 4u : 5u;
      memcpy(text, R[(int16_t)ip->c].i ? "true" : "false", textLen);
    } else textLen = (uint32_t)rio_formatInt(text, R[(int16_t)ip->c].i);
    if (textLen > cap - len) R[(int16_t)ip->a].i = 0;
    else {
      memcpy(M + R[(int16_t)ip->b + 1].u + len, text, textLen);
      rio_WORD(lenAt).u = len + textLen;
      R[(int16_t)ip->a].i = 1;
    }
    rio_NEXT();
  }
  rio_CASE(popa) {
    uint32_t len = rio_BUILDER_LEN(ip->b);
    if (!len) return rio_runtimeError(vm, "pop from empty builder", rio_PC);
    rio_WORD(R[(int16_t)ip->b].u).u = --len;
    R[(int16_t)ip->a].u = R[(int16_t)ip->b + 1].u + len * rio_ELEM_SIZE(ip);
    rio_NEXT2();
  }
  rio_CASE(lrem) {
    uint32_t data = R[(int16_t)ip->a + 1].u, len = rio_BUILDER_LEN(ip->a), i = R[(int16_t)ip->b].u,
      size = rio_ELEM_SIZE(ip);
    if (i >= len) return rio_runtimeError(vm, "index out of bounds", rio_PC);
    memmove(M + data + i * size, M + data + (i + 1) * size, (len - i - 1) * size);
    rio_WORD(R[(int16_t)ip->a].u).u = len - 1;
    rio_NEXT2();
  }
  rio_CASE(lswap) {
    uint32_t data = R[(int16_t)ip->a + 1].u, len = rio_BUILDER_LEN(ip->a), i = R[(int16_t)ip->b].u,
      size = rio_ELEM_SIZE(ip);
    if (i >= len) return rio_runtimeError(vm, "index out of bounds", rio_PC);
    if (i != --len) memmove(M + data + i * size, M + data + len * size, size);
    rio_WORD(R[(int16_t)ip->a].u).u = len;
    rio_NEXT2();
  }
  rio_CASE(lview) {
    uint32_t data = R[(int16_t)ip->b + 1].u, len = rio_BUILDER_LEN(ip->b);
    R[(int16_t)ip->a].u = data;
    R[(int16_t)ip->a + 1].u = len;
    rio_NEXT();
  }

// Blobs. Fails with message what unless the count bytes at byte offset at all lie within the Blob
// in slots s (address) and s+1 (length).
#define rio_CHECK_IN_BLOB(s, at, count, what)                     \
  if ((at) < 0 || (uint32_t)(count) > R[(int16_t)(s) + 1].u ||   \
      (uint32_t)(at) > R[(int16_t)(s) + 1].u - (uint32_t)(count)) { \
    return rio_runtimeError(vm, what, rio_PC);                    \
  }
  rio_CASE(bpack) {
    int32_t at = R[(int16_t)ip->b].i;
    uint32_t from = R[(int16_t)ip->c].u, count = R[(int16_t)ip->c + 1].u, to;
    rio_CHECK_IN_BLOB(ip->a, at, count, ip->x ? "unpack out of bounds" : "pack out of bounds");
    to = R[(int16_t)ip->a].u + (uint32_t)at;
    if (ip->x) memmove(M + from, M + to, count);
    else memmove(M + to, M + from, count);
    rio_NEXT();
  }
  rio_CASE(bchk) {
    uint32_t at = R[(int16_t)ip->a].u, n = R[(int16_t)ip->a + 1].u, size = R[(int16_t)ip->c].u, i;
    for (i = 0; size && i + size <= n; i += size) {
      if (!rio_holdsOk(M, (uint32_t)(R + (int16_t)ip->b - (rio_Val *)M), at + i)) {
        return rio_runtimeError(vm, "unpacked a value its type doesn't have", rio_PC);
      }
    }
    rio_NEXT();
  }
  rio_CASE(geti) {
    int32_t at = R[(int16_t)ip->c].i, bits = R[(int16_t)ip->c + 1].i;
    uint32_t byteCount = (uint32_t)(bits < 0 ? -bits : bits) / 8, value = 0, i;
    const uint8_t *p;
    if (byteCount < 1 || byteCount > 4 || bits % 8) {
      return rio_runtimeError(vm, "getInt takes 8, 16, 24 or 32 bits", rio_PC);
    }
    rio_CHECK_IN_BLOB(ip->b, at, byteCount, "getInt out of bounds");
    p = M + R[(int16_t)ip->b].u + (uint32_t)at;
    for (i = 0; i < byteCount; i++) value |= (uint32_t)p[i] << (8 * i);
    // Negative bits means signed: copy the top bit into the bits above it.
    if (bits < 0 && byteCount < 4 && (value >> (8 * byteCount - 1) & 1)) {
      value |= ~0u << (8 * byteCount);
    }
    R[(int16_t)ip->a].u = value;
    rio_NEXT();
  }
  rio_CASE(seti) {
    int32_t at = R[(int16_t)ip->c].i, bits = R[(int16_t)ip->c + 1].i;
    uint32_t byteCount = (uint32_t)(bits < 0 ? -bits : bits) / 8, value = R[(int16_t)ip->b].u, i;
    uint8_t *p;
    if (byteCount < 1 || byteCount > 4 || bits % 8) {
      return rio_runtimeError(vm, "setInt takes 8, 16, 24 or 32 bits", rio_PC);
    }
    rio_CHECK_IN_BLOB(ip->a, at, byteCount, "setInt out of bounds");
    p = M + R[(int16_t)ip->a].u + (uint32_t)at;
    for (i = 0; i < byteCount; i++) p[i] = (uint8_t)(value >> (8 * i));
    rio_NEXT();
  }
  rio_CASE(pnum) {
    int32_t base = ip->x ? 0 : R[(int16_t)ip->c].i ? R[(int16_t)ip->c].i : 10;
    uint32_t value = 0;
    int found;
    if (!ip->x && (base < 2 || base > 36)) {
      return rio_runtimeError(vm, "toInt's base is 2 to 36", rio_PC);
    }
    found = rio_parseNumber(M + R[(int16_t)ip->b].u, R[(int16_t)ip->b + 1].u, base, &value);
    R[(int16_t)ip->a].i = found;
    R[(int16_t)ip->a + 1].u = found ? value : 0;
    rio_NEXT();
  }

  // Jumps and loops.
  rio_CASE(jmp) rio_JUMP();
  rio_CASE(jz) if (!R[(int16_t)ip->a].i) rio_JUMP(); rio_NEXT();
  rio_CASE(jnz) if (R[(int16_t)ip->a].i) rio_JUMP(); rio_NEXT();
  rio_CASE(jlt) if (R[(int16_t)ip->a].i < R[(int16_t)ip->b].i) rio_JUMP(); rio_NEXT();
  rio_CASE(jle) if (R[(int16_t)ip->a].i <= R[(int16_t)ip->b].i) rio_JUMP(); rio_NEXT();
  rio_CASE(jeq) if (R[(int16_t)ip->a].i == R[(int16_t)ip->b].i) rio_JUMP(); rio_NEXT();
  rio_CASE(jne) if (R[(int16_t)ip->a].i != R[(int16_t)ip->b].i) rio_JUMP(); rio_NEXT();
  rio_CASE(jflt) if (R[(int16_t)ip->a].f < R[(int16_t)ip->b].f) rio_JUMP(); rio_NEXT();
  rio_CASE(jfnlt) if (!(R[(int16_t)ip->a].f < R[(int16_t)ip->b].f)) rio_JUMP(); rio_NEXT();
  rio_CASE(jfnle) if (!(R[(int16_t)ip->a].f <= R[(int16_t)ip->b].f)) rio_JUMP(); rio_NEXT();
  rio_CASE(jfle) if (R[(int16_t)ip->a].f <= R[(int16_t)ip->b].f) rio_JUMP(); rio_NEXT();
  rio_CASE(jfeq) if (R[(int16_t)ip->a].f == R[(int16_t)ip->b].f) rio_JUMP(); rio_NEXT();
  rio_CASE(jfne) if (R[(int16_t)ip->a].f != R[(int16_t)ip->b].f) rio_JUMP(); rio_NEXT();
  rio_CASE(each)
    if ((R[(int16_t)ip->a].u += R[(int16_t)ip->b + 1].u) < R[(int16_t)ip->b].u) rio_LOOP();
    rio_NEXT();
  rio_CASE(fori)
    if ((R[(int16_t)ip->a].i = (int32_t)(R[(int16_t)ip->a].u + 1u)) < R[(int16_t)ip->b].i) {
      rio_LOOP();
    }
    rio_NEXT();
  rio_CASE(forby) {
    // The distances are unsigned, which is safe because the counter always stays between the
    // loop's first and last values.
    uint32_t counter = R[(int16_t)ip->a].u, end = R[(int16_t)ip->b].u,
      step = R[(int16_t)ip->b + 1].u;
    if ((int32_t)step > 0 ? end - counter >= step : counter - end >= 0u - step) {
      R[(int16_t)ip->a].u = counter + step;
      rio_LOOP();
    }
    rio_NEXT();
  }

  // Calls and returns.
  rio_CASE(call) { // call proc c
    const rio_Proc *p = &vm->procs[ip->c];
    callStack[depth++] = rio_PC_OF(ip + 1);
    callStack[depth++] = (uint32_t)(R - (rio_Val *)M);
    if (vm->interrupted) goto interrupted;
    R = (rio_Val *)M + p->frameStart - rio_FRAME_BIAS;
    ip = rio_INSTR_AT(p->entry);
    rio_DISPATCH();
  }
  rio_CASE(ret) { // returning from top-level code stops the run
    if (!depth) return 0;
    R = (rio_Val *)M + (int32_t)callStack[--depth];
    ip = rio_INSTR_AT(callStack[--depth]);
    rio_DISPATCH();
  }
  rio_CASE(calli) {
    // Calls proc value a, copying its c argument words from slot b to its parameters. A proc value
    // is the proc's number plus 1, so 0 means unset.
    uint32_t proc = R[(int16_t)ip->a].u - 1u;
    if (proc >= (uint32_t)vm->procCount) {
      return rio_runtimeError(vm, "this proc value isn't set", rio_PC);
    }
    if (ip->c) {
      memmove((rio_Val *)M + vm->procs[proc].frameStart, R + (int16_t)ip->b,
        ip->c * sizeof(rio_Val));
    }
    if (vm->interrupted) goto interrupted;
    callStack[depth++] = rio_PC_OF(ip + 1);
    callStack[depth++] = (uint32_t)(R - (rio_Val *)M);
    R = (rio_Val *)M + vm->procs[proc].frameStart - rio_FRAME_BIAS;
    ip = rio_INSTR_AT(vm->procs[proc].entry);
    rio_DISPATCH();
  }
  rio_CASE(getret) { // copies the c result words of proc value b to slot a
    memmove(R + (int16_t)ip->a, (rio_Val *)M + vm->procs[R[(int16_t)ip->b].u - 1u].result,
      ip->c * sizeof(rio_Val));
    rio_NEXT();
  }
  rio_CASE(ffi) { // calls host function c, with its arguments at slot a
    if (vm->ffi[ip->c].pad) rio_callPaddedFfi(vm, &vm->ffi[ip->c], R + (int16_t)ip->a);
    else vm->ffi[ip->c].fn(vm, R + (int16_t)ip->a);
    if (vm->trapped) {
      vm->trapped = 0;
      return rio_runtimeError(vm, vm->errorText, rio_PC);
    }
    rio_NEXT();
  }
  rio_CASE(logi) rio_CASE(logf) rio_CASE(logs) rio_CASE(logb) rio_CASE(logv) rio_CASE(loge)
    rio_logOp(vm, R, ip);
    rio_NEXT();
  rio_CASE(logn) rio_logOp(vm, R, ip); rio_NEXT2();
  // An assert without a message names slot 0, which always holds the constant 0.
  rio_CASE(fail)
    return rio_assertFailed(vm, (uint32_t)(R + (int16_t)ip->a - (rio_Val *)M), ip->x, rio_PC);
  rio_CASE(halt) return 0;
  rio_CASE(jit) {
    // Runs native proc a's machine code. It returns the pc to carry on from (its return address),
    // or a failure (see rio_jitFailed). Machine code names slots from the start of memory, and its
    // pcs count units, as the interpreter's do.
    uint32_t result;
    if (vm->interrupted) goto interrupted;
    result = rio_jitEntry(vm, ip->a)((rio_Val *)M, vm);
    if (result >> 16) return rio_jitFailed(vm, result);
    ip = rio_INSTR_AT(result);
    rio_DISPATCH();
  }

  // Short instructions (rio_Short in internal.h): one 4-byte unit with three 8-bit operands. Their
  // slot operands count from R, like a wide instruction's.
#define rio_SHORT_IP ((const rio_Short *)(const void *)ip)
#define rio_SA R[rio_SHORT_IP->a]
#define rio_SB R[rio_SHORT_IP->b]
#define rio_SC R[rio_SHORT_IP->c]
#define rio_SNEXT() \
  {                 \
    ip = (const rio_Instr *)(const void *)((const uint32_t *)(const void *)ip + 1); \
    rio_DISPATCH(); \
  }
  // A short jump's c is a signed offset in units from this instruction.
#define rio_SJUMP() \
  {                 \
    int32_t offset_ = (int8_t)rio_SHORT_IP->c; \
    if (offset_ <= 0 && vm->interrupted) goto interrupted; \
    ip = (const rio_Instr *)(const void *)((const uint32_t *)(const void *)ip + offset_); \
    rio_DISPATCH(); \
  }
  rio_CASE(s_mov) rio_SA = rio_SB; rio_SNEXT();
  // K: a constant, the slot under 256 named by c, counted from the start of memory.
  // G: any slot counted from the start of memory, 16 bits from b (low) and c (high). The frame
  // slot is then in a.
#define rio_SK rio_MEM_SLOT(rio_SHORT_IP->c)
#define rio_SG (rio_SHORT_IP->b | (uint32_t)rio_SHORT_IP->c << 8)
  rio_CASE(s_movg) rio_SA = rio_MEM_SLOT(rio_SG); rio_SNEXT();
  rio_CASE(s_stg) rio_MEM_SLOT(rio_SG) = rio_SA; rio_SNEXT();
  rio_CASE(s_mov2g) {
    rio_Val x = rio_MEM_SLOT(rio_SG), y = rio_MEM_SLOT(rio_SG + 1);
    R[rio_SHORT_IP->a] = x;
    R[rio_SHORT_IP->a + 1] = y;
    rio_SNEXT();
  }
  rio_CASE(s_st2g) {
    rio_Val x = R[rio_SHORT_IP->a], y = R[rio_SHORT_IP->a + 1];
    rio_MEM_SLOT(rio_SG) = x;
    rio_MEM_SLOT(rio_SG + 1) = y;
    rio_SNEXT();
  }
  rio_CASE(s_addk) rio_SA.u = rio_SB.u + rio_SK.u; rio_SNEXT();
  rio_CASE(s_subk) rio_SA.u = rio_SB.u - rio_SK.u; rio_SNEXT();
  rio_CASE(s_mulk) rio_SA.u = rio_SB.u * rio_SK.u; rio_SNEXT();
  rio_CASE(s_andk) rio_SA.u = rio_SB.u & rio_SK.u; rio_SNEXT();
  rio_CASE(s_ork) rio_SA.u = rio_SB.u | rio_SK.u; rio_SNEXT();
  rio_CASE(s_eqk) rio_SA.i = rio_SB.i == rio_SK.i; rio_SNEXT();
  rio_CASE(s_nek) rio_SA.i = rio_SB.i != rio_SK.i; rio_SNEXT();
  rio_CASE(s_ltk) rio_SA.i = rio_SB.i < rio_SK.i; rio_SNEXT();
  rio_CASE(s_lek) rio_SA.i = rio_SB.i <= rio_SK.i; rio_SNEXT();
  rio_CASE(s_imink) { int32_t k = rio_SK.i; rio_SA.i = rio_SB.i < k ? rio_SB.i : k; rio_SNEXT(); }
  rio_CASE(s_imaxk) { int32_t k = rio_SK.i; rio_SA.i = rio_SB.i > k ? rio_SB.i : k; rio_SNEXT(); }
  rio_CASE(s_faddk) rio_SA.f = rio_SB.f + rio_SK.f; rio_SNEXT();
  rio_CASE(s_fsubk) rio_SA.f = rio_SB.f - rio_SK.f; rio_SNEXT();
  rio_CASE(s_fmulk) rio_SA.f = rio_SB.f * rio_SK.f; rio_SNEXT();
  rio_CASE(s_fltk) rio_SA.i = rio_SB.f < rio_SK.f; rio_SNEXT();
  rio_CASE(s_flek) rio_SA.i = rio_SB.f <= rio_SK.f; rio_SNEXT();
  rio_CASE(s_add) rio_SA.u = rio_SB.u + rio_SC.u; rio_SNEXT();
  rio_CASE(s_sub) rio_SA.u = rio_SB.u - rio_SC.u; rio_SNEXT();
  rio_CASE(s_mul) rio_SA.u = rio_SB.u * rio_SC.u; rio_SNEXT();
  rio_CASE(s_and) rio_SA.u = rio_SB.u & rio_SC.u; rio_SNEXT();
  rio_CASE(s_or) rio_SA.u = rio_SB.u | rio_SC.u; rio_SNEXT();
  rio_CASE(s_eq) rio_SA.i = rio_SB.i == rio_SC.i; rio_SNEXT();
  rio_CASE(s_ne) rio_SA.i = rio_SB.i != rio_SC.i; rio_SNEXT();
  rio_CASE(s_lt) rio_SA.i = rio_SB.i < rio_SC.i; rio_SNEXT();
  rio_CASE(s_le) rio_SA.i = rio_SB.i <= rio_SC.i; rio_SNEXT();
  rio_CASE(s_imin) rio_SA.i = rio_SB.i < rio_SC.i ? rio_SB.i : rio_SC.i; rio_SNEXT();
  rio_CASE(s_imax) rio_SA.i = rio_SB.i > rio_SC.i ? rio_SB.i : rio_SC.i; rio_SNEXT();
  rio_CASE(s_fadd) rio_SA.f = rio_SB.f + rio_SC.f; rio_SNEXT();
  rio_CASE(s_fsub) rio_SA.f = rio_SB.f - rio_SC.f; rio_SNEXT();
  rio_CASE(s_fmul) rio_SA.f = rio_SB.f * rio_SC.f; rio_SNEXT();
  rio_CASE(s_flt) rio_SA.i = rio_SB.f < rio_SC.f; rio_SNEXT();
  rio_CASE(s_fle) rio_SA.i = rio_SB.f <= rio_SC.f; rio_SNEXT();
  rio_CASE(s_ldw) rio_SA = rio_WORD(rio_SB.i + rio_SHORT_IP->c); rio_SNEXT();
  rio_CASE(s_ldb) rio_SA.i = M[rio_SB.i + rio_SHORT_IP->c]; rio_SNEXT();
  rio_CASE(s_lea) rio_SA.i = rio_SB.i + rio_SHORT_IP->c; rio_SNEXT();
  rio_CASE(s_ldw2) {
    int32_t p = rio_SB.i + rio_SHORT_IP->c;
    rio_Val x = rio_WORD(p), y = rio_WORD(p + 4);
    R[rio_SHORT_IP->a] = x;
    R[rio_SHORT_IP->a + 1] = y;
    rio_SNEXT();
  }
  rio_CASE(s_stw) rio_WORD(rio_SA.i + rio_SHORT_IP->c) = rio_SB; rio_SNEXT();
  rio_CASE(s_stb) M[rio_SA.i + rio_SHORT_IP->c] = (uint8_t)rio_SB.u; rio_SNEXT();
  rio_CASE(s_stw2) {
    int32_t p = rio_SA.i + rio_SHORT_IP->c;
    rio_WORD(p) = R[rio_SHORT_IP->b];
    rio_WORD(p + 4) = R[rio_SHORT_IP->b + 1];
    rio_SNEXT();
  }
  rio_CASE(s_movn) memmove(&rio_SA, &rio_SB, rio_SHORT_IP->c * sizeof(rio_Val)); rio_SNEXT();
  rio_CASE(s_mov2) { // both are read first, since the two pairs may overlap
    rio_Val x = R[rio_SHORT_IP->b], y = R[rio_SHORT_IP->b + 1];
    R[rio_SHORT_IP->a] = x;
    R[rio_SHORT_IP->a + 1] = y;
    rio_SNEXT();
  }
  rio_CASE(s_jmp) rio_SJUMP();
  rio_CASE(s_jz) if (!rio_SA.i) rio_SJUMP(); rio_SNEXT();
  rio_CASE(s_jnz) if (rio_SA.i) rio_SJUMP(); rio_SNEXT();
  rio_CASE(s_jeq) if (rio_SA.i == rio_SB.i) rio_SJUMP(); rio_SNEXT();
  rio_CASE(s_jne) if (rio_SA.i != rio_SB.i) rio_SJUMP(); rio_SNEXT();
  rio_CASE(s_jlt) if (rio_SA.i < rio_SB.i) rio_SJUMP(); rio_SNEXT();
  rio_CASE(s_jle) if (rio_SA.i <= rio_SB.i) rio_SJUMP(); rio_SNEXT();
  rio_CASE(s_fori) if ((rio_SA.i = (int32_t)(rio_SA.u + 1u)) < rio_SB.i) rio_SJUMP(); rio_SNEXT();
  rio_CASE(s_each)
    if ((rio_SA.u += R[rio_SHORT_IP->b + 1].u) < rio_SB.u) rio_SJUMP();
    rio_SNEXT();
  rio_CASE(s_call) { // call proc c
    const rio_Proc *p = &vm->procs[rio_SHORT_IP->c];
    callStack[depth++] = rio_PC + 1;
    callStack[depth++] = (uint32_t)(R - (rio_Val *)M);
    if (vm->interrupted) goto interrupted;
    R = (rio_Val *)M + p->frameStart - rio_FRAME_BIAS;
    ip = rio_INSTR_AT(p->entry);
    rio_DISPATCH();
  }
  rio_CASE(s_ret) {
    if (!depth) return 0;
    R = (rio_Val *)M + (int32_t)callStack[--depth];
    ip = rio_INSTR_AT(callStack[--depth]);
    rio_DISPATCH();
  }
  rio_CASE(s_jit) { // the short form of the jit instruction
    uint32_t result;
    if (vm->interrupted) goto interrupted;
    result = rio_jitEntry(vm, rio_SHORT_IP->a)((rio_Val *)M, vm);
    if (result >> 16) return rio_jitFailed(vm, result);
    ip = rio_INSTR_AT(result);
    rio_DISPATCH();
  }
  rio_CASE(s_ffi) {
    if (vm->ffi[rio_SHORT_IP->c].pad) rio_callPaddedFfi(vm, &vm->ffi[rio_SHORT_IP->c], &rio_SA);
    else vm->ffi[rio_SHORT_IP->c].fn(vm, &rio_SA);
    if (vm->trapped) {
      vm->trapped = 0;
      return rio_runtimeError(vm, vm->errorText, rio_PC);
    }
    rio_SNEXT();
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
#undef rio_NEXT2
#undef rio_JUMP
#undef rio_LOOP
#undef rio_BUILDER_LEN
#undef rio_WORD
#undef rio_MEM_SLOT
#undef rio_PC
#undef rio_SLABEL
#undef rio_SJUMP
#undef rio_SNEXT
#undef rio_SC
#undef rio_SK
#undef rio_SG
#undef rio_SLABEL_MORE
#undef rio_SB
#undef rio_SA
#undef rio_SHORT_IP

// ------------------------------------------------------------------ entry points

// Runs code from pc, in the frame at slot base. Procs that can't run at the same time share frame
// memory, so starting Rio again from inside a host function would break that: it isn't allowed.
int rio_start(rio_Vm *vm, uint32_t pc, uint32_t base) {
  int result;
  if (vm->running) {
    rio_setError(vm, rio_ErrorKind_runtime, 0, 0, 0,
      "rio is already running (called from an FFI function?)");
    return -1;
  }
  vm->running = 1;
  result = rio_interpret(vm, pc, base);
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
  return vm->ready && proc >= 0 && proc < vm->procCount
    ? rio_start(vm, vm->procs[proc].entry, vm->procs[proc].frameStart) : -1;
}

#ifdef rio_METER
// Turns instruction counting on (counts) or off (NULL). native, if given, marks the code units the
// JIT would compile, so their counts go 256 entries higher.
void rio_meter(rio_Vm *vm, uint64_t *counts, const uint8_t *native) {
  vm->meter = counts;
  vm->meterNative = counts ? native : 0;
}
#endif
