// jit.c - native procs (name :: native proc) as Thumb-2 machine code (Cortex-M33, and ARMv7 in
// Thumb mode), made as part of compiling: each one's body, held out of the code as it ended
// (compile.c, rio_holdNative), once the program's finished and its slots are final (rio_finish).
// Its entry in the code is rio_Op_jit, which calls the machine code, then the ret it returns to.
// That code keeps the slots in memory (r0 holds their base, mem's start, so nothing changes for the
// interpreter) and returns the pc of that ret; or, when an instruction fails (a division by zero,
// an index out of bounds), which failure, in which native proc, at which line, for the vm to report
// as it would have. Each backward branch checks for rio_interrupt. A native proc calls another
// native one directly (no recursion: each has one frame, so a call is just a branch), and a host
// proc's C directly, its arguments in the slots as the vm lays them out. Around a call, slots held
// in registers go back to memory and are loaded again after. Log, a Random's numbers and most math
// go to rio_jitOp in C; sqrt, abs (and floor and ceil, on ARMv8) are instructions. The code is the
// same wherever it is (branches and the instructions it hands rio_jitOp are found from where it
// is), so it moves with the program's tables, and an image keeps it. Elsewhere rio_jit makes
// nothing: native procs stay bytecode there (checked by the same rules: compile.c).
#include <stddef.h>
#include "internal.h"


#include <stdlib.h>
// ------------------------------------------------------------------ what qualifies (internal.h:
// rio_jitSupports and the rest, the compiler's too)

// Where the machine code finds things from the vm (r1): rio_Vm's first fields, and a rio_Ffi as the
// board has it (32-bit ARM), so the code made here is the same size as the board's, wherever it's
// made (rio_jitMeasure).
#define rio_OFFSET_INTERRUPTED 0u
#define rio_OFFSET_TRAPPED 4u
#define rio_OFFSET_BOUNDS 8u // boundsIndex, then boundsLength
#define rio_JIT_FFI_SIZE 16u
#define rio_JIT_FFI_FN 8u
#define rio_OFFSET_FFI_FN(i) (16u + (uint32_t)(i) * rio_JIT_FFI_SIZE + rio_JIT_FFI_FN)
#ifdef rio_JIT_THUMB
typedef char rio_jitOffsets[
  offsetof(rio_Vm, interrupted) == rio_OFFSET_INTERRUPTED &&
  offsetof(rio_Vm, trapped) == rio_OFFSET_TRAPPED &&
  offsetof(rio_Vm, boundsIndex) == rio_OFFSET_BOUNDS &&
  offsetof(rio_Vm, boundsLength) == rio_OFFSET_BOUNDS + 4 && offsetof(rio_Vm, ffi) == 16 &&
  sizeof(rio_Ffi) == rio_JIT_FFI_SIZE && offsetof(rio_Ffi, fn) == rio_JIT_FFI_FN ? 1 : -1
];
#endif

#if defined(rio_METER)
// Are [first, last] all instructions this compiles (data words skipped)? *memory: whether any touch
// memory. nativeProc(ctx, pc): whether the proc at pc is native code (a call only to one).
static int rio_jitCompilable(
  rio_Vm *vm, const rio_Instr *code, uint32_t first, uint32_t last, int *memory,
  int (*nativeProc)(void *ctx, uint32_t pc), void *ctx
) {
  uint32_t pc;
  *memory = 0;
  for (pc = first; pc <= last; pc++) {
    int op = code[pc].op;
    if (!rio_jitSupports(op)) return 0;
    if (rio_touchesMemory(op)) *memory = 1;
    if (op == rio_Op_call && !nativeProc(ctx, code[pc].c)) return 0; // calls only to native procs
    if (
      (op == rio_Op_ldw || op == rio_Op_ldb || op == rio_Op_stw || op == rio_Op_stb ||
        op == rio_Op_ldw2 || op == rio_Op_stw2) && code[pc].c >= 4088
    ) {
      return 0; // offsets this big: left to the vm
    }
    if (rio_hasData(op)) {
      if (pc + 1 > last || (rio_isIndexed(op) && code[pc + 1].a >= 4096)) return 0;
      pc++;
    }
    // Padded: the vm's.
    if (op == rio_Op_ffi && (rio_OFFSET_FFI_FN(code[pc].c) >= 4096 || vm->ffi[code[pc].c].pad)) {
      return 0;
    }
  }
  return pc == last + 1;
}

#endif

// The machine code: to run, on ARM with Thumb-2; elsewhere, to measure: rio_jitMeasure.
#if !defined(rio_NO_COMPILER)
// ------------------------------------------------------------------ the output

// Condition codes.
enum {
  rio_Cond_eq = 0, rio_Cond_ne = 1, rio_Cond_hs = 2, rio_Cond_lo = 3, rio_Cond_mi = 4,
    rio_Cond_pl = 5,
  rio_Cond_hi = 8, rio_Cond_ls = 9, rio_Cond_ge = 10, rio_Cond_lt = 11, rio_Cond_gt = 12,
    rio_Cond_le = 13,
  rio_Cond_always = -1,
};
// r0 holds the slots (mem), r1 the vm; r2, r3, r12 and lr are scratch; r4-r11 hold busy slots.
enum {
  rio_Reg_r0 = 0, rio_Reg_r1 = 1, rio_Reg_r2 = 2, rio_Reg_r3 = 3, rio_Reg_r12 = 12, rio_Reg_lr = 14,
};

typedef struct {
  rio_JitTarget *t;
  uint16_t *out; // the code, in halfwords
  uint32_t len, cap;
  int held[16]; // register -> the slot it holds, or -1
  const rio_Val *consts; // constant slots: below constCap, values known (but constIsString's)
  uint32_t constCap;
  const uint8_t *constIsString;
  uint16_t *labels; // scratch for one proc: where each instruction's code starts (halfwords),
  uint8_t *isTarget; // which are jump targets, its branches and its exits
  struct rio_JitFix *fixes;
  uint32_t *exitTos, *exitAts;
  uint32_t fixCap; // fixes and exits: as many as rio_jitFixes counts
  // r11 holds the address of slot base, its frame's start, when that's past r0's reach (0: none).
  uint32_t base;
  uint32_t tag; // the proc's native number << 16, for its failures
  const uint16_t (*lines)[2]; // its lines (the last first), and the line before them
  uint32_t lineCount, firstLine;
} rio_Jit;


static void rio_put16(rio_Jit *g, uint32_t x) { // past cap: only counted
  if (g->len < g->cap) g->out[g->len] = (uint16_t)x;
  g->len++;
}

static void rio_put32(rio_Jit *g, uint32_t first, uint32_t second) {
  rio_put16(g, first);
  rio_put16(g, second);
}

static void rio_movw(rio_Jit *g, int rd, uint32_t v) {
  rio_put32(
    g, 0xF240 | ((v >> 1) & 0x400) | ((v >> 12) & 15),
    ((v << 4) & 0x7000) | (uint32_t)rd << 8 | (v & 0xFF)
  );
}

static void rio_movt(rio_Jit *g, int rd, uint32_t v) {
  rio_put32(
    g, 0xF2C0 | ((v >> 1) & 0x400) | ((v >> 12) & 15),
    ((v << 4) & 0x7000) | (uint32_t)rd << 8 | (v & 0xFF)
  );
}

static void rio_loadImm(rio_Jit *g, int rd, uint32_t v) {
  rio_movw(g, rd, v & 0xFFFF);
  if (v >> 16) rio_movt(g, rd, v >> 16);
}

// rt = slot s (or its constant value).
static void rio_loadSlot(rio_Jit *g, int rt, uint32_t s) {
  if (s < g->constCap && !(g->constIsString[s >> 3] >> (s & 7) & 1)) {
    rio_loadImm(g, rt, g->consts[s].u);
    g->held[rt] = -1;
    return;
  }
  if (g->held[rt] == (int)s) return;
  if (s < 1024) rio_put32(g, 0xF8D0, (uint32_t)rt << 12 | s * 4); // ldr.w rt, [r0, #s*4]
  // ldr.w rt, [r11, #...].
  else if (g->base && s >= g->base && s - g->base < 1024) {
    rio_put32(g, 0xF8DB, (uint32_t)rt << 12 | (s - g->base) * 4);
  } else {
    rio_movw(g, rt, s);
    // ldr.w rt, [r0, rt, lsl #2] (r12 untouched).
    rio_put32(g, 0xF850, (uint32_t)rt << 12 | 0x20 | (uint32_t)rt);
  }
  g->held[rt] = (int)s;
}

static void rio_storeSlot(rio_Jit *g, int rt, uint32_t s) {
  int r;
  if (s < 1024) rio_put32(g, 0xF8C0, (uint32_t)rt << 12 | s * 4);
  // str.w rt, [r11, #...].
  else if (g->base && s >= g->base && s - g->base < 1024) {
    rio_put32(g, 0xF8CB, (uint32_t)rt << 12 | (s - g->base) * 4);
  } else {
    rio_movw(g, rio_Reg_r12, s);
    rio_put32(g, 0xF840, (uint32_t)rt << 12 | 0x20 | rio_Reg_r12);
  }
  for (r = 0; r < 16; r++) {
    if (g->held[r] == (int)s) g->held[r] = -1;
  }
  g->held[rt] = (int)s;
}

static void rio_forgetRegs(rio_Jit *g) {
  int r;
  for (r = 0; r < 16; r++) g->held[r] = -1;
}

// add.w and friends: rd = rn op rm.
static void rio_dataOp(rio_Jit *g, uint32_t op, int rd, int rn, int rm) {
  rio_put32(g, op | (uint32_t)rn, (uint32_t)rd << 8 | (uint32_t)rm);
}
static void rio_cmp(rio_Jit *g, int rn, int rm) {
  rio_put32(g, 0xEBB0 | (uint32_t)rn, 0x0F00 | (uint32_t)rm);
}
static void rio_cmpZero(rio_Jit *g, int rn) { rio_put32(g, 0xF1B0 | (uint32_t)rn, 0x0F00); }

// Branches are patched once targets are known: each records where it is, and where it goes (with
// the high bit, an instruction of the body; else what the code returns there: rio_JIT_RET,
// rio_JIT_PASS, or a failure). An index out of bounds also says where its index and length are
// (index: its register, else 0; length: 0x8000 | its register, or the Thumb immediate it was
// compared with), for its exit to hand them to the vm.
typedef struct rio_JitFix {
  uint32_t at, to;
  int8_t cond;
  uint8_t index;
  uint16_t length;
} rio_JitFix;

static void rio_branch(rio_Jit *g, int cond, rio_JitFix *fixes, uint32_t *count, uint32_t to) {
  if (*count < g->fixCap) { // rio_jitFixes counted them all
    fixes[*count].at = g->len;
    fixes[*count].cond = (int8_t)cond;
    fixes[*count].to = to;
    fixes[*count].index = 0;
    fixes[*count].length = 0;
    (*count)++;
  }
  rio_put32(g, 0, 0);
}

// b<cond>.w, b.w or bl (link: a call) at halfword at, to halfword target.
static int rio_patchBranch(rio_Jit *g, uint32_t at, int cond, uint32_t target, int link) {
  int32_t offset = ((int32_t)target - (int32_t)(at + 2)) * 2;
  uint32_t sign = offset < 0;
  if (at + 1 >= g->cap) return 0;
  if (cond >= 0) { // b<cond>.w
    if (offset < -(1 << 20) || offset >= (1 << 20)) return -1;
    g->out[at] = (uint16_t)(
      0xF000 | sign << 10 | (uint32_t)cond << 6 | ((uint32_t)offset >> 12 & 0x3F)
    );
    g->out[at + 1] = (uint16_t)(
      0x8000 | ((uint32_t)offset >> 18 & 1) << 13 | ((uint32_t)offset >> 19 & 1) << 11 |
        ((uint32_t)offset >> 1 & 0x7FF)
    );
  } else { // b.w, bl
    uint32_t i1 = (uint32_t)offset >> 23 & 1, i2 = (uint32_t)offset >> 22 & 1;
    if (offset < -(1 << 24) || offset >= (1 << 24)) return -1;
    g->out[at] = (uint16_t)(0xF000 | sign << 10 | ((uint32_t)offset >> 12 & 0x3FF));
    g->out[at + 1] = (uint16_t)(
      (link ? 0xD000 : 0x9000) | ((!i1) ^ sign) << 13 | ((!i2) ^ sign) << 11 |
        ((uint32_t)offset >> 1 & 0x7FF)
    );
  }
  return 0;
}

// ------------------------------------------------------------------ what compiles

// Math done in place: sqrt, abs, and on ARMv8 (which has vrint) floor and ceil.
#if !defined(rio_JIT_THUMB) || __ARM_ARCH >= 8 // measured elsewhere: as the board's, ARMv8-M
#define rio_JIT_HAS_VRINT 1
#else
#define rio_JIT_HAS_VRINT 0
#endif
static int rio_isInlineMath(int which) {
  return which == rio_Math1_sqrt || which == rio_Math1_abs || (
    rio_JIT_HAS_VRINT && (which == rio_Math1_floor || which == rio_Math1_ceil)
  );
}

// What the code returns where a branch leaves it: its proc's ret's pc, or a native proc it called
// failed (its failure is in r12), or pc failed so (kind).
#define rio_JIT_RET 0x7FFFFFFEu
#define rio_JIT_PASS 0x7FFFFFFFu
static uint32_t rio_jitFailTo(rio_Jit *g, uint32_t pc, int kind) {
  uint32_t i, line = g->firstLine;
  for (i = 0; i < g->lineCount; i++) { // the last first
    if (g->lines[i][0] <= pc) {
      line = g->lines[i][1];
      break;
    }
  }
  return (uint32_t)kind << 24 | g->tag | line;
}

// ------------------------------------------------------------------ registers

// r4-r11 hold the proc's busiest slots and constants (r4-r10, when r11 is a base).
#define rio_JIT_REGS 8

// The slots r4.. hold (static: an MCU's main stack can be just 2 KB, the RP2350's default).
static uint32_t rio_regSlot[rio_JIT_REGS];
static int rio_regCount;

// The register allocated to slot s, or -1.
static int rio_regOf(uint32_t s) {
  int i;
  for (i = 0; i < rio_regCount; i++) {
    if (rio_regSlot[i] == s) return 4 + i;
  }
  return -1;
}

// The register holding slot s: its own, or scratch loaded with it.
static int rio_srcReg(rio_Jit *g, uint32_t s, int scratch) {
  int r = rio_regOf(s);
  if (r >= 0) return r;
  rio_loadSlot(g, scratch, s);
  return scratch;
}

// Where a result for slot s goes first: its own register, or r2.
static int rio_dstReg(uint32_t s) {
  int r = rio_regOf(s);
  return r >= 0 ? r : rio_Reg_r2;
}

static void rio_movReg(rio_Jit *g, int rd, int rm) {
  if (rd != rm) rio_put32(g, 0xEA4F, (uint32_t)rd << 8 | (uint32_t)rm);
}

// The result for slot s is in r: into s's register, or memory.
static void rio_finishResult(rio_Jit *g, uint32_t s, int r) {
  int a = rio_regOf(s);
  if (a >= 0) {
    rio_movReg(g, a, r);
  } else {
    if (r == rio_Reg_r2 || r == rio_Reg_r3 || r == rio_Reg_lr) g->held[r] = -1;
    rio_storeSlot(g, r, s);
  }
}

// It <cond>, for the one instruction after.
static void rio_it(rio_Jit *g, int cond) { rio_put16(g, 0xBF08 | (uint32_t)cond << 4); }
// mov.w rd, #v (v < 256).
static void rio_movImm8(rio_Jit *g, int rd, uint32_t v) {
  rio_put32(g, 0xF04F, (uint32_t)rd << 8 | v);
}

// rd = rn + v (v < 4096; else through r12).
static void rio_addImm(rio_Jit *g, int rd, int rn, uint32_t v) {
  // Addw.
  if (v < 4096) {
    rio_put32(
      g, 0xF200 | (v >> 11 & 1) << 10 | (uint32_t)rn,
      (v >> 8 & 7) << 12 | (uint32_t)rd << 8 | (v & 0xFF)
    );
  } else {
    rio_loadImm(g, rio_Reg_r12, v);
    rio_dataOp(g, 0xEB00, rd, rn, rio_Reg_r12);
  }
}

// memory: r12 = M + base + i * size (r12 may hold base or i); then ldr/str rt, [r12, #offset].
static void rio_elementAddr(rio_Jit *g, int rb, int ri, uint32_t size) {
  uint32_t k = 0;
  while (k < 31 && (1u << k) < size) k++;
  if ((1u << k) == size) { // add.w r12, rb, ri, lsl #k
    rio_put32(
      g, 0xEB00 | (uint32_t)rb, (k >> 2) << 12 | rio_Reg_r12 << 8 | (k & 3) << 6 | (uint32_t)ri
    );
  } else {
    rio_loadImm(g, rio_Reg_lr, size);
    rio_put32(g, 0xFB00 | rio_Reg_lr, 0xF000 | rio_Reg_r12 << 8 | (uint32_t)ri); // mul r12, lr, ri
    rio_dataOp(g, 0xEB00, rio_Reg_r12, rio_Reg_r12, rb);
    g->held[rio_Reg_lr] = -1;
  }
  rio_dataOp(g, 0xEB00, rio_Reg_r12, rio_Reg_r12, rio_Reg_r0); // + M (r0)
  g->held[rio_Reg_r12] = -1;
}

// v as a Thumb-2 modified immediate (i:imm3:imm8, 12 bits), or -1 if it isn't one.
static int rio_thumbImm(uint32_t v) {
  uint32_t rot, b = v & 0xFF;
  if (v < 256) return (int)v;
  if (v == (b | b << 16)) return (int)(0x100 | b);
  if (v == ((v >> 8 & 0xFF) << 8 | (v >> 8 & 0xFF) << 24)) return (int)(0x200 | (v >> 8 & 0xFF));
  if (v == b * 0x01010101u) return (int)(0x300 | b);
  for (rot = 8; rot < 32; rot++) { // 1bcdefgh rotated right by rot
    uint32_t u = v << rot | v >> (32 - rot);
    if (u < 256 && (u & 0x80)) return (int)(rot << 7 | (u & 0x7F));
  }
  return -1;
}

// Fails at pc unless i, in register ri, is below the length in slot s (unsigned: a negative index
// too). It compares with cmp.w, with the length itself when it's a constant that fits, else its
// register; the branch's exit, shared by the checks alike, passes both on (rio_compileProc).
static void rio_checkIndex(
  rio_Jit *g, int ri, uint32_t s, uint32_t pc, rio_JitFix *fixes, uint32_t *fixCount
) {
  int imm = s < g->constCap && rio_regOf(s) < 0 &&
    !(g->constIsString[s >> 3] >> (s & 7) & 1) ? rio_thumbImm(g->consts[s].u) : -1;
  uint32_t length = (uint32_t)imm, count = *fixCount;
  if (imm >= 0) {
    rio_put32(
      g, 0xF1B0 | (uint32_t)(imm >> 11 & 1) << 10 | (uint32_t)ri,
      (uint32_t)(imm >> 8 & 7) << 12 | 0x0F00 | (uint32_t)(imm & 0xFF)
    );
  } else {
    int rl = rio_srcReg(g, s, rio_Reg_r2);
    rio_cmp(g, ri, rl);
    length = 0x8000u | (uint32_t)rl;
  }
  rio_branch(g, rio_Cond_hs, fixes, fixCount, rio_jitFailTo(g, pc, rio_JitFail_index));
  if (*fixCount > count) { // recorded
    fixes[count].index = (uint8_t)ri;
    fixes[count].length = (uint16_t)length;
  }
}

// An element of size bytes at offset in it reached by register (rio_elementOp): log2 of its size,
// or -1.
static int rio_byIndex(uint32_t size, uint32_t offset) {
  return offset ? -1 : size == 1 ? 0 : size == 2 ? 1 : size == 4 ? 2 : size == 8 ? 3 : -1;
}

// Ldr / ldrb / str / strb rt, [r12, #offset] (offset < 4096: rio_jitCompilable checks).
static void rio_memOp(rio_Jit *g, uint32_t op, int rt, uint32_t offset) {
  rio_put32(g, op | rio_Reg_r12, (uint32_t)rt << 12 | offset);
}
#define rio_LDR 0xF8D0
#define rio_LDRB 0xF890
#define rio_STR 0xF8C0
#define rio_STRB 0xF880

// Element i (register ri) of 1 << k bytes at rb (a mem offset), loaded into or stored from rt (op:
// rio_LDR and the rest), by register: r12 = rb + r0, then op rt, [r12, ri, lsl #k] (the register
// form: bit 7 off).
static void rio_elementOp(rio_Jit *g, uint32_t op, int rt, int rb, int ri, int k) {
  rio_dataOp(g, 0xEB00, rio_Reg_r12, rb, rio_Reg_r0);
  g->held[rio_Reg_r12] = -1;
  rio_put32(g, (op & ~0x80u) | rio_Reg_r12, (uint32_t)rt << 12 | (uint32_t)k << 4 | (uint32_t)ri);
}

// The VFP: s0 and s1 (free to use), through core registers.
static void rio_vmovToS(rio_Jit *g, int sn, int r) { // vmov sn, r
  rio_put32(g, 0xEE00 | (uint32_t)(sn >> 1), (uint32_t)r << 12 | 0x0A10 | (uint32_t)(sn & 1) << 7);
}
static void rio_vmovFromS(rio_Jit *g, int r, int sn) { // vmov r, sn
  rio_put32(g, 0xEE10 | (uint32_t)(sn >> 1), (uint32_t)r << 12 | 0x0A10 | (uint32_t)(sn & 1) << 7);
}
static void rio_vcmpS0S1(rio_Jit *g) { // vcmp.f32 s0, s1; vmrs APSR_nzcv, fpscr
  rio_put32(g, 0xEEB4, 0x0A60);
  rio_put32(g, 0xEEF1, 0xFA10);
}

// Which slots an instruction reads or writes (bit 0: a, 1: b, 2: c), for choosing registers.
static int rio_slotUses(int op) {
  switch (op) {
  case rio_Op_jmp:
  case rio_Op_call:
  case rio_Op_ret: return 0;
  case rio_Op_m1: return 3;
  case rio_Op_jz:
  case rio_Op_jnz: return 1;
  case rio_Op_jlt:
  case rio_Op_jle:
  case rio_Op_jeq:
  case rio_Op_jne:
  case rio_Op_fori:
  case rio_Op_jfeq:
  case rio_Op_jfne:
  case rio_Op_jflt:
  case rio_Op_jfle:
  case rio_Op_jfnlt:
  case rio_Op_jfnle:
    return 3;
  case rio_Op_mov:
  case rio_Op_neg:
  case rio_Op_bnot:
  case rio_Op_not:
  case rio_Op_iabs:
  case rio_Op_fneg:
  case rio_Op_itof:
  case rio_Op_ftoi:
  case rio_Op_lea:
  case rio_Op_each:
    return 3;
  case rio_Op_ldw:
  case rio_Op_ldb: return 3;
  case rio_Op_stw:
  case rio_Op_stb: return 3;
  case rio_Op_mov2:
  case rio_Op_ldw2:
  case rio_Op_stw2: return 0; // pairs: kept in memory
  }
  if (rio_isLog(op) || rio_isWholeInMemory(op) || op == rio_Op_sort) return 0;
  return 7;
}

// Picks the slots to keep in registers for [first, last]. memory: the code touches memory, which
// may be a slot: then only constants get registers.
static void rio_allocateRegs(
  const rio_Instr *code, uint32_t first, uint32_t last, uint32_t constCap, int memory, int most
) {
  static uint32_t slots[64], weight[64]; // slots past the 64th aren't counted
  uint32_t n = 0, pc, i, k, best;
  for (pc = first; pc <= last; pc++) {
    uint32_t operands[3];
    int uses = rio_slotUses(code[pc].op), j;
    operands[0] = code[pc].a;
    operands[1] = code[pc].b;
    operands[2] = code[pc].c;
    for (j = 0; j < 3; j++) {
      if (!(uses >> j & 1) || (memory && operands[j] >= constCap)) continue;
      for (i = 0; i < n && slots[i] != operands[j]; i++) {}
      if (i == n) {
        if (n == 64) continue;
        slots[n] = operands[j];
        weight[n++] = 0;
      }
      // (a variable saves a load and a store; a constant, a move or two, loaded once before the
      // loop).
      weight[i] += operands[j] < constCap ? 2 : 4;
    }
    if (rio_hasData(code[pc].op)) pc++;
  }
  for (rio_regCount = 0; rio_regCount < most; rio_regCount++) { // the heaviest
    for (k = n, best = 0, i = 0; i < n; i++) {
      if (weight[i] > best) {
        best = weight[i];
        k = i;
      }
    }
    if (k == n || best < 2) break;
    rio_regSlot[rio_regCount] = slots[k];
    weight[k] = 0;
  }
}

// The slots registers hold, to memory and back, around code that reads or writes them there.
static void rio_spillRegs(rio_Jit *g) {
  int k;
  for (k = 0; k < rio_regCount; k++) {
    if (rio_regSlot[k] >= g->constCap) rio_storeSlot(g, 4 + k, rio_regSlot[k]);
  }
}

static void rio_reloadRegs(rio_Jit *g) {
  int k;
  rio_forgetRegs(g);
  for (k = 0; k < rio_regCount; k++) {
    if (rio_regSlot[k] >= g->constCap) rio_loadSlot(g, 4 + k, rio_regSlot[k]);
  }
  rio_forgetRegs(g);
}

static void rio_spillSlot(rio_Jit *g, uint32_t s) {
  int r = rio_regOf(s);
  if (r >= 0 && s >= g->constCap) rio_storeSlot(g, r, s);
}

// rio_jitOp(slots, vm, the instruction at pc), with r0 and r1 kept. The instruction it reads is a
// copy of it (and of the instruction after it: a data word, it may be), in the code, branched over;
// its address from where it is (adr). fails: what it is when rio_jitOp says it failed
// (rio_JitFail_...), or 0: it can't.
static void rio_callJitOp(
  rio_Jit *g, const rio_Instr *code, uint32_t pc, uint32_t n, rio_JitFix *fixes, uint32_t *fixCount,
  int fails
) {
  rio_Instr two[2];
  uint32_t k, copy, here;
  if (g->len & 1) rio_put16(g, 0xBF00); // nop: the copy 4-byte aligned
  rio_put16(g, 0xE007); // b over the 16 bytes
  copy = g->len;
  two[0] = code[pc];
  two[1] = pc + 1 < n ? code[pc + 1] : code[pc];
  for (k = 0; k < sizeof two / 2; k++) rio_put16(g, ((const uint16_t *)(const void *)two)[k]);
  rio_put16(g, 0xB403); // push {r0, r1}
  // Adr r2, copy: sub.w r2, pc, #here (pc: this, + 4, 4-byte aligned).
  here = ((g->len * 2 + 4) & ~3u) - copy * 2;
  rio_put32(
    g, 0xF2AF | (here >> 11 & 1) << 10, (here >> 8 & 7) << 12 | rio_Reg_r2 << 8 | (here & 0xFF)
  );
#ifdef rio_JIT_THUMB
  rio_loadImm(g, rio_Reg_r12, (uint32_t)(uintptr_t)rio_jitOp);
#else
  // Measured: an address as the board's, in its flash or RAM, both halves.
  rio_loadImm(g, rio_Reg_r12, 0x10000001u);
#endif
  rio_put16(g, 0x47E0); // blx r12
  if (fails) rio_movReg(g, rio_Reg_r12, rio_Reg_r0);
  rio_put16(g, 0xBC03); // pop {r0, r1}
  rio_forgetRegs(g);
  if (fails) {
    rio_cmpZero(g, rio_Reg_r12);
    rio_branch(g, rio_Cond_ne, fixes, fixCount, rio_jitFailTo(g, pc, fails));
  }
}

// ------------------------------------------------------------------ compiling a region

// Machine code for a native proc's body, code [0, n) (calls only to native procs made already:
// t->entries); 0, or -1 with why and where (*at).
static int rio_compileProc(
  rio_Jit *g, const rio_Instr *code, uint32_t n, uint32_t ret, const char **why, uint32_t *at
) {
  // In the scratch, not on the stack: an MCU's main stack can be just 2 KB (the RP2350's default).
  const uint32_t first = 0, last = n - 1;
  uint16_t *labels = g->labels; // halfwords, up to 128 KB of code
  uint32_t *exitTos = g->exitTos, *exitAts = g->exitAts;
  uint8_t *isTarget = g->isTarget;
  rio_JitFix *fixes = g->fixes;
  int i, memory = 0;
  uint32_t pc, exitCount = 0, fixCount = 0;
  memset(isTarget, 0, n);
  for (pc = first; pc <= last; pc++) {
    if (rio_touchesMemory(code[pc].op)) memory = 1;
    if (rio_isJump(code[pc].op)) {
      if (code[pc].c > last) {
        *why = "native proc: a jump out of its body (the compiler's mistake)";
        *at = pc;
        return -1;
      }
      isTarget[code[pc].c] = 1;
    }
    if (rio_hasData(code[pc].op)) pc++;
  }
  rio_allocateRegs(
    code, first, last, g->constCap, memory, g->base ? rio_JIT_REGS - 1 : rio_JIT_REGS
  );
  // push.w {r3-r11, lr} (r3 too: the stack stays 8-byte aligned for calls).
  rio_put32(g, 0xE92D, 0x4FF8);
  if (g->base) rio_addImm(g, 11, rio_Reg_r0, g->base * 4); // r11 = the address of slot base
  rio_forgetRegs(g);
  for (i = 0; i < rio_regCount; i++) rio_loadSlot(g, 4 + i, rio_regSlot[i]);
  rio_forgetRegs(g);
  for (pc = first; pc <= last; pc++) {
    const rio_Instr *in = &code[pc];
    uint32_t slotA = in->a, slotB = in->b, slotC = in->c;
    int rb, rc, rd, rv;
    if (isTarget[pc - first]) { // a jump target: 4-byte aligned (nop), so it's fetched at once
      rio_forgetRegs(g);
      if (g->len & 1) rio_put16(g, 0xBF00);
    }
    labels[pc - first] = (uint16_t)g->len;
    switch (in->op) {
    case rio_Op_mov: {
      rb = rio_srcReg(g, slotB, rio_Reg_r2);
      rio_finishResult(g, slotA, rb);
      break;
    }
    case rio_Op_add:
    case rio_Op_sub:
    case rio_Op_and:
    case rio_Op_or:
    case rio_Op_xor: {
      uint32_t op = in->op == rio_Op_add ? 0xEB00 : in->op == rio_Op_sub ? 0xEBA0 :
        in->op == rio_Op_and ? 0xEA00 : in->op == rio_Op_or ? 0xEA40 : 0xEA80;
      rb = rio_srcReg(g, slotB, rio_Reg_r2);
      rc = rio_srcReg(g, slotC, rio_Reg_r3);
      rd = rio_dstReg(slotA);
      rio_dataOp(g, op, rd, rb, rc);
      rio_finishResult(g, slotA, rd);
      break;
    }
    case rio_Op_mul: {
      rb = rio_srcReg(g, slotB, rio_Reg_r2);
      rc = rio_srcReg(g, slotC, rio_Reg_r3);
      rd = rio_dstReg(slotA);
      rio_put32(g, 0xFB00 | (uint32_t)rb, 0xF000 | (uint32_t)rd << 8 | (uint32_t)rc);
      rio_finishResult(g, slotA, rd);
      break;
    }
    // A zero divisor: the interpreter runs this one and reports it.
    case rio_Op_div:
    case rio_Op_mod: {
      rc = rio_srcReg(g, slotC, rio_Reg_r3);
      rio_cmpZero(g, rc);
      rio_branch(g, rio_Cond_eq, fixes, &fixCount, rio_jitFailTo(g, pc, rio_JitFail_div));
      rb = rio_srcReg(g, slotB, rio_Reg_r2);
      rd = rio_dstReg(slotA);
      // Sdiv r12, rb, rc (-1 and INT_MIN wrap, like the vm).
      rio_put32(g, 0xFB90 | (uint32_t)rb, 0xF0F0 | rio_Reg_r12 << 8 | (uint32_t)rc);
      if (in->op == rio_Op_mod) { // mls rd, r12, rc, rb
        rio_put32(
          g, 0xFB00 | rio_Reg_r12, (uint32_t)rb << 12 | (uint32_t)rd << 8 | 0x10 | (uint32_t)rc
        );
      } else {
        rio_movReg(g, rd, rio_Reg_r12);
      }
      rio_finishResult(g, slotA, rd);
      break;
    }
    case rio_Op_shl:
    case rio_Op_shr:
    case rio_Op_ushr: {
      rb = rio_srcReg(g, slotB, rio_Reg_r2);
      rc = rio_srcReg(g, slotC, rio_Reg_r3);
      rio_put32(g, 0xF000 | (uint32_t)rc, rio_Reg_r3 << 8 | 0x1F); // and.w r3, rc, #31
      g->held[rio_Reg_r3] = -1;
      rd = rio_dstReg(slotA);
      // lsl.w, lsr.w, asr.w.
      rio_put32(
        g, (in->op == rio_Op_shl ? 0xFA00 : in->op == rio_Op_ushr ? 0xFA20 : 0xFA40) | (uint32_t)rb,
        0xF000 | (uint32_t)rd << 8 | rio_Reg_r3
      );
      rio_finishResult(g, slotA, rd);
      break;
    }
    case rio_Op_neg: {// rsb.w rd, rb, #0
      rb = rio_srcReg(g, slotB, rio_Reg_r2);
      rd = rio_dstReg(slotA);
      rio_put32(g, 0xF1C0 | (uint32_t)rb, (uint32_t)rd << 8);
      rio_finishResult(g, slotA, rd);
      break;
    }
    case rio_Op_bnot: {// mvn.w
      rb = rio_srcReg(g, slotB, rio_Reg_r2);
      rd = rio_dstReg(slotA);
      rio_put32(g, 0xEA6F, (uint32_t)rd << 8 | (uint32_t)rb);
      rio_finishResult(g, slotA, rd);
      break;
    }
    case rio_Op_iabs: {
      rb = rio_srcReg(g, slotB, rio_Reg_r2);
      rd = rio_dstReg(slotA);
      rio_cmpZero(g, rb);
      rio_movReg(g, rd, rb);
      rio_it(g, rio_Cond_lt);
      rio_put32(g, 0xF1C0 | (uint32_t)rd, (uint32_t)rd << 8);
      rio_finishResult(g, slotA, rd);
      break;
    }
    case rio_Op_imin:
    case rio_Op_imax: { // in r2: rc is never r2
      rb = rio_srcReg(g, slotB, rio_Reg_r2);
      rc = rio_srcReg(g, slotC, rio_Reg_r3);
      rio_cmp(g, rb, rc);
      rio_movReg(g, rio_Reg_r2, rb);
      rio_it(g, in->op == rio_Op_imin ? rio_Cond_gt : rio_Cond_lt);
      rio_put32(g, 0xEA4F, rio_Reg_r2 << 8 | (uint32_t)rc);
      rio_finishResult(g, slotA, rio_Reg_r2);
      break;
    }
    case rio_Op_not: {
      rb = rio_srcReg(g, slotB, rio_Reg_r2);
      rd = rio_dstReg(slotA);
      rio_cmpZero(g, rb);
      rio_movImm8(g, rd, 0);
      rio_it(g, rio_Cond_eq);
      rio_movImm8(g, rd, 1);
      rio_finishResult(g, slotA, rd);
      break;
    }
    case rio_Op_eq:
    case rio_Op_ne:
    case rio_Op_lt:
    case rio_Op_le: {
      int cond = in->op == rio_Op_eq ? rio_Cond_eq : in->op == rio_Op_ne ? rio_Cond_ne :
        in->op == rio_Op_lt ? rio_Cond_lt : rio_Cond_le;
      rb = rio_srcReg(g, slotB, rio_Reg_r2);
      rc = rio_srcReg(g, slotC, rio_Reg_r3);
      rd = rio_dstReg(slotA);
      rio_cmp(g, rb, rc);
      rio_movImm8(g, rd, 0);
      rio_it(g, cond);
      rio_movImm8(g, rd, 1);
      rio_finishResult(g, slotA, rd);
      break;
    }
    case rio_Op_lea: {
      rb = rio_srcReg(g, slotB, rio_Reg_r2);
      rd = rio_dstReg(slotA);
      rio_addImm(g, rd, rb, slotC);
      rio_finishResult(g, slotA, rd);
      break;
    }
    // fn(vm, slots + a), then a trap is an error here; r0 and r1 kept around the call.
    case rio_Op_ffi: {
      if (rio_OFFSET_FFI_FN(slotC) >= 4096 || g->t->vm->ffi[slotC].pad) {
        *why =
          "native proc: this host proc can't be called from machine code "
          "(it's past the 4 KB its loads reach, or an older image's)";
        *at = pc;
        return -1;
      }
      rio_put16(g, 0xB403); // push {r0, r1}
      rio_movReg(g, rio_Reg_r2, rio_Reg_r1); // r2 = vm
      // r12 = vm->ffi[c].fn.
      rio_put32(g, 0xF8D0 | rio_Reg_r2, rio_Reg_r12 << 12 | rio_OFFSET_FFI_FN(slotC));
      if (slotA * 4 < 4096) rio_addImm(g, rio_Reg_r1, rio_Reg_r0, slotA * 4);
      // r1 = &slot a: from r11.
      else if (g->base && slotA >= g->base && (slotA - g->base) * 4 < 4096) {
        rio_addImm(g, rio_Reg_r1, 11, (slotA - g->base) * 4);
      } else {
        rio_loadImm(g, rio_Reg_r3, slotA * 4);
        rio_dataOp(g, 0xEB00, rio_Reg_r1, rio_Reg_r0, rio_Reg_r3);
      }
      rio_movReg(g, rio_Reg_r0, rio_Reg_r2);
      rio_put16(g, 0x47E0); // blx r12
      // Pop {r0, r1} (measured: keeping the slots in memory beats spilling registers around each
      // call, for pset loops).
      rio_put16(g, 0xBC03);
      rio_forgetRegs(g);
      rio_put32(g, 0xF8D1, rio_Reg_r12 << 12 | rio_OFFSET_TRAPPED);
      rio_cmpZero(g, rio_Reg_r12);
      rio_branch(g, rio_Cond_ne, fixes, &fixCount, rio_jitFailTo(g, pc, rio_JitFail_trap));
      break;
    }
    // A native proc, made already: it returns its ret's pc, or a failure to pass on.
    case rio_Op_call: {
      int k = g->t->nativeOf(g->t->ctx, slotC);
      rio_spillRegs(g);
      rio_put16(g, 0xB403); // push {r0, r1}
      if (rio_patchBranch(g, g->len, -1, g->t->entries[k], 1)) {
        *why = "native proc: its code is too far from a native proc it calls";
        *at = pc;
        return -1;
      }
      g->len += 2; // bl (written in place: its target's known)
      rio_movReg(g, rio_Reg_r12, rio_Reg_r0);
      rio_put16(g, 0xBC03); // pop {r0, r1}
      rio_reloadRegs(g);
      rio_put32(g, 0xF5B0 | rio_Reg_r12, 0x3F80); // cmp.w r12, #0x10000
      rio_branch(g, rio_Cond_hs, fixes, &fixCount, rio_JIT_PASS);
      break;
    }
    case rio_Op_ret: {// out to its entry's ret: the vm returns, or a native caller carries on
      rio_branch(g, rio_Cond_always, fixes, &fixCount, rio_JIT_RET);
      break;
    }
    case rio_Op_m1:
      if (rio_isInlineMath(in->x)) {
        rb = rio_srcReg(g, slotB, rio_Reg_r2);
        rio_vmovToS(g, 0, rb);
        if (in->x == rio_Math1_sqrt) {
          rio_put32(g, 0xEEB1, 0x0AC0); // vsqrt
        } else if (in->x == rio_Math1_abs) {
          rio_put32(g, 0xEEB0, 0x0AC0); // vabs
        } else {
          // vrintm / vrintp: floor / ceil
          rio_put32(g, in->x == rio_Math1_floor ? 0xFEBB : 0xFEBA, 0x0A40);
        }
        rd = rio_dstReg(slotA);
        rio_vmovFromS(g, rd, 0);
        if (rd == rio_Reg_r2) g->held[rio_Reg_r2] = -1;
        rio_finishResult(g, slotA, rd);
        break;
      }
      // Fall through.
    case rio_Op_m2: {// the operands to memory, the call, and the result back
      rio_spillSlot(g, slotB);
      if (in->op == rio_Op_m2) rio_spillSlot(g, slotC);
      rio_callJitOp(g, code, pc, n, fixes, &fixCount, 0);
      if (rio_regOf(slotA) >= 0) rio_loadSlot(g, rio_regOf(slotA), slotA);
      rio_forgetRegs(g);
      break;
    }
    case rio_Op_rnd: // a Random's numbers (its state in memory, and maybe an array shuffled): in C
    case rio_Op_sort: {// a sort (argSort's may fail), in C
      rio_spillRegs(g);
      rio_callJitOp(
        g, code, pc, n, fixes, &fixCount, in->op == rio_Op_sort && in->x ? rio_JitFail_sort : 0
      );
      rio_reloadRegs(g);
      break;
    }
    case rio_Op_copy:
    case rio_Op_copyv:
    case rio_Op_zero:
    case rio_Op_swapv:
    case rio_Op_idxv:
    case rio_Op_vadd:
    case rio_Op_vsub:
    case rio_Op_vmul:
    case rio_Op_vdiv:
    case rio_Op_vmod:
    case rio_Op_fvadd:
    case rio_Op_fvsub:
    case rio_Op_fvmul:
    case rio_Op_fvdiv: {
      // Whole values in memory (a big one copied, cleared, swapped; whole arrays' math), as the vm
      // does them, in slotC: its memmove's quicker than a loop here, and smaller. (Memory's
      // touched: only constants are in registers, so nothing's spilled).
      rio_callJitOp(
        g, code, pc, n, fixes, &fixCount, in->op == rio_Op_idxv ? rio_JitFail_index : in->op ==
          rio_Op_vdiv || in->op == rio_Op_vmod ? rio_JitFail_div : 0
      );
      if (rio_hasData(in->op)) {
        pc++;
        labels[pc - first] = (uint16_t)g->len;
      }
      break;
    }
    case rio_Op_logi:
    case rio_Op_logf:
    case rio_Op_logs:
    case rio_Op_logb:
    case rio_Op_logn:
    case rio_Op_logv:
    case rio_Op_loge: {
      rio_spillRegs(g);
      rio_callJitOp(g, code, pc, n, fixes, &fixCount, 0);
      if (in->op == rio_Op_logn) {
        pc++;
        labels[pc - first] = (uint16_t)g->len;
      }
      break;
    }
    // A whole value in slots, slotC of them from slotB to slotA (a vector or struct passed or kept;
    // a big one's in memory: copy): a word at a time, in the order that's safe when they overlap,
    // as mov does each.
    case rio_Op_movn: {
      uint32_t k;
      for (k = 0; k < slotC; k++) {
        uint32_t w = slotA <= slotB ? k : slotC - 1 - k;
        rb = rio_srcReg(g, slotB + w, rio_Reg_r2);
        rio_finishResult(g, slotA + w, rb);
      }
      break;
    }
    case rio_Op_mov2: {// both read before either is written: they may overlap
      rb = rio_srcReg(g, slotB, rio_Reg_r2);
      rio_movReg(g, rio_Reg_r2, rb);
      rc = rio_srcReg(g, slotB + 1, rio_Reg_r3);
      rio_movReg(g, rio_Reg_r3, rc);
      g->held[rio_Reg_r2] = g->held[rio_Reg_r3] = -1;
      rio_finishResult(g, slotA, rio_Reg_r2);
      rio_finishResult(g, slotA + 1, rio_Reg_r3);
      break;
    }
    // memory (bytes of M, whose start is r0): a[b + c] and the like.
    case rio_Op_ldw:
    case rio_Op_ldb: {
      rb = rio_srcReg(g, slotB, rio_Reg_r2);
      rio_dataOp(g, 0xEB00, rio_Reg_r12, rb, rio_Reg_r0); // add.w r12, rb, r0
      g->held[rio_Reg_r12] = -1;
      rd = rio_dstReg(slotA);
      rio_memOp(g, in->op == rio_Op_ldw ? rio_LDR : rio_LDRB, rd, slotC);
      if (rd == rio_Reg_r2) g->held[rio_Reg_r2] = -1;
      rio_finishResult(g, slotA, rd);
      break;
    }
    case rio_Op_stw:
    case rio_Op_stb: {
      rv = rio_srcReg(g, slotB, rio_Reg_lr);
      rb = rio_srcReg(g, slotA, rio_Reg_r2);
      rio_dataOp(g, 0xEB00, rio_Reg_r12, rb, rio_Reg_r0);
      g->held[rio_Reg_r12] = -1;
      rio_memOp(g, in->op == rio_Op_stw ? rio_STR : rio_STRB, rv, slotC);
      rio_forgetRegs(g);
      break;
    }
    case rio_Op_ldw2: {
      rb = rio_srcReg(g, slotB, rio_Reg_r2);
      rio_dataOp(g, 0xEB00, rio_Reg_r12, rb, rio_Reg_r0);
      g->held[rio_Reg_r12] = -1;
      rio_memOp(g, rio_LDR, rio_Reg_r2, slotC);
      rio_memOp(g, rio_LDR, rio_Reg_r3, slotC + 4);
      g->held[rio_Reg_r2] = g->held[rio_Reg_r3] = -1;
      rio_finishResult(g, slotA, rio_Reg_r2);
      rio_finishResult(g, slotA + 1, rio_Reg_r3);
      break;
    }
    case rio_Op_stw2: {
      rio_loadSlot(g, rio_Reg_lr, slotB);
      rio_loadSlot(g, rio_Reg_r3, slotB + 1);
      rb = rio_srcReg(g, slotA, rio_Reg_r2);
      rio_dataOp(g, 0xEB00, rio_Reg_r12, rb, rio_Reg_r0);
      g->held[rio_Reg_r12] = -1;
      rio_memOp(g, rio_STR, rio_Reg_lr, slotC);
      rio_memOp(g, rio_STR, rio_Reg_r3, slotC + 4);
      rio_forgetRegs(g);
      break;
    }
    // A[i]: an index out of bounds is the interpreter's to report.
    case rio_Op_ldx:
    case rio_Op_ldxb:
    case rio_Op_idx: {
      uint32_t size = rio_dataSize(in + 1), offset = in[1].a;
      int ri = rio_srcReg(g, slotC, rio_Reg_r3);
      rio_checkIndex(g, ri, slotB + 1, pc, fixes, &fixCount);
      rb = rio_srcReg(g, slotB, rio_Reg_r2);
      if (in->op == rio_Op_idx) { // the element's address, not its value
        rio_elementAddr(g, rb, ri, size);
        // r2 = r12 - r0: subs.w r2, r12, r0.
        rio_put32(g, 0xEBB0 | rio_Reg_r12, rio_Reg_r2 << 8 | rio_Reg_r0);
        g->held[rio_Reg_r2] = -1;
        rio_finishResult(g, slotA, rio_Reg_r2);
      } else {
        uint32_t op = in->op == rio_Op_ldx ? rio_LDR : rio_LDRB;
        int k = rio_byIndex(size, offset);
        rd = rio_dstReg(slotA);
        if (k >= 0) {
          rio_elementOp(g, op, rd, rb, ri, k);
        } else {
          rio_elementAddr(g, rb, ri, size);
          rio_memOp(g, op, rd, offset);
        }
        if (rd == rio_Reg_r2) g->held[rio_Reg_r2] = -1;
        rio_finishResult(g, slotA, rd);
      }
      pc++;
      labels[pc - first] = (uint16_t)g->len;
      break;
    }
    case rio_Op_stx:
    case rio_Op_stxb: {
      uint32_t size = rio_dataSize(in + 1), offset = in[1].a,
        op = in->op == rio_Op_stx ? rio_STR : rio_STRB;
      int ri = rio_srcReg(g, slotB, rio_Reg_r3);
      rio_checkIndex(g, ri, slotA + 1, pc, fixes, &fixCount);
      rb = rio_srcReg(g, slotA, rio_Reg_r2);
      if (rio_byIndex(size, offset) < 0) rio_elementAddr(g, rb, ri, size); // first: it may use lr
      g->held[rio_Reg_lr] = -1;
      rv = rio_srcReg(g, slotC, rio_Reg_lr); // loads don't touch r12
      if (rio_byIndex(size, offset) >= 0) {
        rio_elementOp(g, op, rv, rb, ri, rio_byIndex(size, offset));
      } else {
        rio_memOp(g, op, rv, offset);
      }
      rio_forgetRegs(g);
      pc++;
      labels[pc - first] = (uint16_t)g->len;
      break;
    }
    // Floats, in s0 and s1.
    case rio_Op_fadd:
    case rio_Op_fsub:
    case rio_Op_fmul:
    case rio_Op_fdiv: {
      uint32_t op = in->op == rio_Op_fmul ? 0xEE20 : in->op == rio_Op_fdiv ? 0xEE80 : 0xEE30;
      rb = rio_srcReg(g, slotB, rio_Reg_r2);
      rc = rio_srcReg(g, slotC, rio_Reg_r3);
      rio_vmovToS(g, 0, rb);
      rio_vmovToS(g, 1, rc);
      rio_put32(g, op, 0x0A20 | (in->op == rio_Op_fsub ? 0x40 : 0)); // vop.f32 s0, s0, s1
      rd = rio_dstReg(slotA);
      rio_vmovFromS(g, rd, 0);
      if (rd == rio_Reg_r2) g->held[rio_Reg_r2] = -1;
      rio_finishResult(g, slotA, rd);
      break;
    }
    case rio_Op_fneg:
    case rio_Op_itof:
    case rio_Op_ftoi: {
      rb = rio_srcReg(g, slotB, rio_Reg_r2);
      rio_vmovToS(g, 0, rb);
      if (in->op == rio_Op_fneg) {
        rio_put32(g, 0xEEB1, 0x0A40); // vneg
      } else if (in->op == rio_Op_itof) {
        rio_put32(g, 0xEEB8, 0x0AC0); // vcvt.f32.s32
      } else {
        // vcvt.s32.f32: toward zero, saturating, and NaN to 0, like rio_floatToInt.
        rio_put32(g, 0xEEBD, 0x0AC0);
      }
      rd = rio_dstReg(slotA);
      rio_vmovFromS(g, rd, 0);
      if (rd == rio_Reg_r2) g->held[rio_Reg_r2] = -1;
      rio_finishResult(g, slotA, rd);
      break;
    }
    // NaN compares unordered: false, except !=
    case rio_Op_feq:
    case rio_Op_fne:
    case rio_Op_flt:
    case rio_Op_fle: {
      int cond = in->op == rio_Op_feq ? rio_Cond_eq : in->op == rio_Op_fne ? rio_Cond_ne :
        in->op == rio_Op_flt ? rio_Cond_mi : rio_Cond_ls;
      rb = rio_srcReg(g, slotB, rio_Reg_r2);
      rc = rio_srcReg(g, slotC, rio_Reg_r3);
      rio_vmovToS(g, 0, rb);
      rio_vmovToS(g, 1, rc);
      rio_vcmpS0S1(g);
      rd = rio_dstReg(slotA);
      rio_movImm8(g, rd, 0);
      rio_it(g, cond);
      rio_movImm8(g, rd, 1);
      if (rd == rio_Reg_r2) g->held[rio_Reg_r2] = -1;
      rio_finishResult(g, slotA, rd);
      break;
    }
    case rio_Op_fmin:
    case rio_Op_fmax: { // b < c ? b : c, and b > c ? b : c (NaN: c)
      rb = rio_srcReg(g, slotB, rio_Reg_r2);
      rc = rio_srcReg(g, slotC, rio_Reg_r3);
      rio_vmovToS(g, 0, rb);
      rio_vmovToS(g, 1, rc);
      rio_vcmpS0S1(g);
      rio_movReg(g, rio_Reg_lr, rc);
      rio_it(g, in->op == rio_Op_fmin ? rio_Cond_mi : rio_Cond_gt);
      rio_put32(g, 0xEA4F, rio_Reg_lr << 8 | (uint32_t)rb);
      g->held[rio_Reg_lr] = -1;
      rio_finishResult(g, slotA, rio_Reg_lr);
      break;
    }
    case rio_Op_jmp:
    case rio_Op_jz:
    case rio_Op_jnz:
    case rio_Op_jlt:
    case rio_Op_jle:
    case rio_Op_jeq:
    case rio_Op_jne:
    case rio_Op_fori:
    case rio_Op_each:
    case rio_Op_jfeq:
    case rio_Op_jfne:
    case rio_Op_jflt:
    case rio_Op_jfle:
    case rio_Op_jfnlt:
    case rio_Op_jfnle: {
      // compare: 1 with zero, 2 two registers, 3 two floats.
      int cond = rio_Cond_always, inside = slotC >= first && slotC <= last,
        back = inside && slotC <= pc, ra = 0, rbb = 0, compare = 0;
      if (in->op == rio_Op_jz || in->op == rio_Op_jnz) {
        ra = rio_srcReg(g, slotA, rio_Reg_r2);
        compare = 1;
        cond = in->op == rio_Op_jz ? rio_Cond_eq : rio_Cond_ne;
      // Fori: a += 1 while a < b; each: a += b[1] while a < b (unsigned).
      } else if (in->op == rio_Op_fori || in->op == rio_Op_each) {
        ra = rio_srcReg(g, slotA, rio_Reg_r2);
        rd = rio_dstReg(slotA);
        // add.w rd, ra, #1.
        if (in->op == rio_Op_fori) {
          rio_put32(g, 0xF100 | (uint32_t)ra, (uint32_t)rd << 8 | 1);
        } else {
          rc = rio_srcReg(g, slotB + 1, rio_Reg_r3);
          rio_dataOp(g, 0xEB00, rd, ra, rc);
          g->held[rio_Reg_r3] = -1;
        }
        if (rd == rio_Reg_r2) g->held[rio_Reg_r2] = -1;
        rio_finishResult(g, slotA, rd);
        ra = rio_regOf(slotA) >= 0 ? rio_regOf(slotA) : rio_Reg_r2;
        rbb = rio_srcReg(g, slotB, rio_Reg_r3);
        compare = 2;
        cond = in->op == rio_Op_fori ? rio_Cond_lt : rio_Cond_lo;
      } else if (in->op >= rio_Op_jfeq && in->op <= rio_Op_jfnle) {
        ra = rio_srcReg(g, slotA, rio_Reg_r2);
        rbb = rio_srcReg(g, slotB, rio_Reg_r3);
        compare = 3;
        cond = in->op == rio_Op_jfeq ? rio_Cond_eq : in->op == rio_Op_jfne ? rio_Cond_ne :
          in->op == rio_Op_jflt ? rio_Cond_mi
               : in->op == rio_Op_jfle ? rio_Cond_ls : in->op == rio_Op_jfnlt ? rio_Cond_pl :
                 rio_Cond_hi;
      } else if (in->op != rio_Op_jmp) {
        ra = rio_srcReg(g, slotA, rio_Reg_r2);
        rbb = rio_srcReg(g, slotB, rio_Reg_r3);
        compare = 2;
        cond = in->op == rio_Op_jlt ? rio_Cond_lt : in->op == rio_Op_jle ? rio_Cond_le :
          in->op == rio_Op_jeq ? rio_Cond_eq : rio_Cond_ne;
      }
      // Check for an interrupt on the way back (in a proc: a failure, as there's no going back in).
      if (back) {
        // ldr.w r12, [r1, #interrupted].
        rio_put32(g, 0xF8D1, rio_Reg_r12 << 12 | rio_OFFSET_INTERRUPTED);
        rio_cmpZero(g, rio_Reg_r12);
        rio_branch(g, rio_Cond_ne, fixes, &fixCount, rio_jitFailTo(g, pc, rio_JitFail_interrupt));
        g->held[rio_Reg_r12] = -1;
      }
      if (compare == 1) {
        rio_cmpZero(g, ra);
      } else if (compare == 2) {
        rio_cmp(g, ra, rbb);
      } else if (compare == 3) {
        rio_vmovToS(g, 0, ra);
        rio_vmovToS(g, 1, rbb);
        rio_vcmpS0S1(g);
      }
      rio_branch(g, cond, fixes, &fixCount, slotC | 0x80000000u);
      break;
    }
    default: {
      *why = "native proc: this can't be machine code (the compiler's mistake: rio_jitSupports)";
      *at = pc;
      return -1;
    }
    }
  }
  rio_branch(g, rio_Cond_always, fixes, &fixCount, rio_JIT_RET); // falling off its end
  // Jumps inside go to their labels; the rest to an exit each (exitTos: the first fix to it): an
  // index out of bounds and its length to the vm, the registers back to their slots, and what it
  // returns. Each exit is shared by the branches alike, so a check costs just its compare and branch.
  for (i = 0; i < (int)fixCount; i++) {
    uint32_t to = fixes[i].to, j, there;
    if (to & 0x80000000u) {
      there = labels[to & 0x7FFFFFFFu];
    } else {
      for (
        j = 0; j < exitCount && (fixes[exitTos[j]].to != to ||
          fixes[exitTos[j]].index != fixes[i].index || fixes[exitTos[j]].length != fixes[i].length);
        j++
      ) {}
      if (j == exitCount) {
        int r;
        uint32_t length = fixes[i].length;
        exitTos[exitCount] = (uint32_t)i;
        exitAts[exitCount++] = g->len;
        if (fixes[i].index) {
          if (!(length & 0x8000u)) { // mov.w r2, #its constant
            rio_put32(
              g, 0xF04F | (length >> 11 & 1) << 10,
              (length >> 8 & 7) << 12 | rio_Reg_r2 << 8 | (length & 0xFF)
            );
            length = rio_Reg_r2;
          }
          // strd index, length, [r1, #rio_OFFSET_BOUNDS]: the vm's boundsIndex and boundsLength.
          rio_put32(
            g, 0xE9C0 | rio_Reg_r1,
            (uint32_t)fixes[i].index << 12 | (length & 15) << 8 | rio_OFFSET_BOUNDS / 4
          );
        }
        for (r = 0; r < rio_regCount; r++) {
          if (rio_regSlot[r] >= g->constCap) rio_storeSlot(g, 4 + r, rio_regSlot[r]);
        }
        if (to == rio_JIT_PASS) {
          rio_movReg(g, rio_Reg_r0, rio_Reg_r12);
        } else {
          rio_loadImm(g, rio_Reg_r0, to == rio_JIT_RET ? ret : to);
        }
        rio_put32(g, 0xE8BD, 0x8FF8); // r0 = to; pop.w {r3-r11, pc}
      }
      there = exitAts[j];
    }
    if (rio_patchBranch(g, fixes[i].at, fixes[i].cond, there, 0)) {
      *why = "native proc: too long for machine code (a branch can't reach)";
      *at = 0;
      return -1;
    }
  }
  return 0;
}

int rio_jitProc(
  rio_JitTarget *t, int k, const rio_Instr *code, uint32_t n, uint32_t frame,
  const uint16_t (*lines)[2], uint32_t lineCount, uint32_t firstLine, uint32_t ret,
  const char **why, uint32_t *at
) {
  rio_Jit g;
  uint32_t fixes = rio_jitFixes(code, n);
  uint8_t *s = t->scratch;
  if (rio_jitScratch(n, fixes) > t->scratchSize) { // the survey counted it
    *why = "native proc: no room to make its machine code (the compiler's mistake)";
    *at = 0;
    return -1;
  }
  memset(&g, 0, sizeof g);
  g.t = t;
  g.out = t->out;
  g.cap = t->cap;
  g.len = (t->len + 1) & ~1u; // each proc 4-byte aligned
  if (g.len > t->len && g.len <= g.cap) g.out[t->len] = 0xBF00;
  g.consts = (const rio_Val *)(const void *)t->vm->mem;
  g.constCap = t->vm->constCount; // starting data, after the constants, changes
  g.constIsString = t->constIsString;
  g.fixes = (rio_JitFix *)(void *)s;
  s += fixes * sizeof(rio_JitFix);
  g.exitTos = (uint32_t *)(void *)s;
  g.exitAts = g.exitTos + fixes;
  s += fixes * 8u;
  g.labels = (uint16_t *)(void *)s;
  g.isTarget = s + n * 2u;
  g.fixCap = fixes;
  g.tag = (uint32_t)k << 16;
  g.lines = lines;
  g.lineCount = lineCount;
  g.firstLine = firstLine;
  g.base = frame >= 1024 ? frame : 0; // its frame past r0's reach: r11 for it
  t->entries[k] = g.len;
  if (rio_compileProc(&g, code, n, ret, why, at)) return -1;
  t->len = g.len;
  return 0;
}

#endif

#ifdef rio_METER
// ------------------------------------------------------------------ the plan (rio_jitPlan)

// rio_jitAll's choice, made without compiling: procs that qualify (no memory touched), callees
// first, then loops, biggest first. (Where the board's compiling fails, out of room or registers,
// it differs.)
typedef struct {
  const rio_Vm *vm;
  const rio_Instr *code;
  uint16_t (*ranges)[2];
  uint8_t *isProc;
  int count;
} rio_Plan;
// A call's: the proc's index, as the board's check has it.
static int rio_planNativeProc(void *ctx, uint32_t proc) {
  rio_Plan *p = (rio_Plan *)ctx;
  int k;
  if (proc >= (uint32_t)p->vm->procCount) return 0;
  for (k = 0; k < p->count; k++) {
    if (p->isProc[k] && p->ranges[k][0] == p->vm->procs[proc].entry) return 1;
  }
  return 0;
}
// A range's first instruction becomes rio_Op_jit, which nothing compiles over.
static int rio_planStarts(const rio_Plan *p, uint32_t first, uint32_t last) {
  int k;
  for (k = 0; k < p->count; k++) {
    if (p->ranges[k][0] >= first && p->ranges[k][0] <= last) return 1;
  }
  return 0;
}
int rio_jitPlan(rio_Vm *vm, uint8_t *native) {
  rio_Instr *code, *packed = vm->code;
  uint16_t *unitOf, (*kept)[2], ranges[rio_JIT_MAX_NATIVE][2];
  uint8_t isProc[rio_JIT_MAX_NATIVE];
  uint32_t packedLen = vm->codeLen, n, pc, k, first, last, u;
  rio_Plan p;
  memset(native, 0, packedLen);
  if (vm->inRepl || !packedLen) return 0;
  code = (rio_Instr *)malloc((packedLen + 1) * sizeof *code);
  unitOf = (uint16_t *)malloc((packedLen + 1) * sizeof *unitOf);
  kept = (uint16_t (*)[2])malloc(((size_t)vm->procCount + 1) * sizeof *kept);
  if (!code || !unitOf || !kept) {
    free(code);
    free(unitOf);
    free(kept);
    return -1;
  }
  n = rio_unpackInto(vm, code, unitOf, kept);
  p.vm = vm;
  p.code = code;
  p.ranges = ranges;
  p.isProc = isProc;
  p.count = 0;
  // Declared native: first, memory or not.
  for (k = 0; k < (uint32_t)vm->procCount && p.count < rio_JIT_MAX_NATIVE; k++) {
    int memory;
    first = vm->procs[k].entry;
    last = (uint32_t)vm->procs[k].end - 1u;
    if (
      !vm->procs[k].native || vm->procs[k].end <= first || last <= first ||
      rio_planStarts(&p, first, last) ||
      !rio_jitCompilable(vm, code, first, last, &memory, rio_planNativeProc, &p)
    ) {
      continue;
    }
    ranges[p.count][0] = (uint16_t)first;
    ranges[p.count][1] = (uint16_t)last;
    isProc[p.count++] = 1;
  }
  rio_procsInUnits(vm, (const uint16_t (*)[2])kept);
  vm->code = packed;
  vm->codeLen = packedLen;
  for (k = 0; k < (uint32_t)p.count; k++) {
    for (pc = ranges[k][0]; pc <= ranges[k][1]; pc++) {
      for (u = unitOf[pc]; u < unitOf[pc + 1]; u++) native[u] = 1;
    }
  }
  free(code);
  free(unitOf);
  free(kept);
  return p.count;
}
#endif
