// internal.h - what Rio's own files share beyond the public API in rio.h: the instruction set, the
// kinds of symbols and types, the runtime tables in script memory, and small helpers. Hosts don't
// include it.
#ifndef rio_INTERNAL_H
#define rio_INTERNAL_H
#include <string.h>
#include "rio.h"
#include "print.h"
#include "random.h"
#include "sort.h"
// The kinds of Random, which are the rnd instruction's x (see random.h).
rio_RANDOM_KINDS
// The kinds of value print.h prints. A value's descriptor starts with one.
rio_PRINT_KINDS

#if defined(__GNUC__) || defined(__clang__)
#ifndef rio_NO_CGOTO
#define rio_CGOTO 1 // the interpreter dispatches by computed goto, not a switch
#endif
#define rio_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define rio_NOINLINE __declspec(noinline)
#else
#define rio_NOINLINE
#endif

// rio_HOT_SECTION names a linker section for the interpreter loop, so a host can place it in fast
// memory. With the Pico SDK, ".time_critical.rio" puts it in SRAM instead of flash.
#if defined(rio_HOT_SECTION) && (defined(__GNUC__) || defined(__clang__))
#define rio_HOT __attribute__((section(rio_HOT_SECTION)))
#define rio_HOT_DATA __attribute__((section(rio_HOT_SECTION "_data")))
#else
#define rio_HOT
#define rio_HOT_DATA
#endif

// The most words a host function takes when it is called with zeros for the parameters it gained
// since an image was made (see rio_Ffi's pad).
#define rio_FFI_PAD_WORDS 64

// ------------------------------------------------------------------ the instruction set

// Operands a, b and c are slots, word indexes into script memory, unless noted. Constants are slots
// too, below rio_Vm's constCap. "data" is the word after an instruction, whose op is rio_Op_data:
// a size spread over its b and c (see rio_dataSize), and sometimes a slot or an offset in its a.
// The order of the ops matters: images store these numbers, compares map onto compare-and-branch
// jumps, and ranges of them are tested.
//
//   mov                    a = b
//   add sub mul div mod    a = b op c, Ints. div and mod fail on 0, and wrap on -1.
//   and or xor shl shr     a = b op c, Ints
//   ushr                   a = b >>> c: b's bits shifted right, zeros in from the top
//   neg bnot not           a = op b
//   fadd fsub fmul fdiv    a = b op c, Floats
//   fneg                   a = -b
//   eq ne lt le            a = b op c, Ints
//   feq fne flt fle        a = b op c, Floats
//   seq sne                a = string b ==/!= string c, two slots each: address and length
//   scmp                   a = -1, 0 or 1 as string b sorts before, with or after string c: by
//                          bytes, then by length, so a prefix sorts first
//   itof ftoi              a = b converted
//   ldw ldb                a = the word or byte at address b + c, c a constant
//   lea                    a = b + c, c a constant
//   m1 m2                  a = math function x of b, or of b and c: see rio_Math1 and rio_Math2
//   iabs imin imax fmin fmax
//   ldx ldxb               a = the word or byte at element c of slice b, data a bytes into it,
//                          checked against the slice's bounds
// Everything up to here writes one scalar to slot a: see rio_Op_lastScalar.
//   mov2                   a, a+1 = b, b+1
//   ldw2                   a, a+1 = the two words at address b + c
//   stw stb                the word or byte at address a + c = b
//   stw2                   the two words at address a + c = b, b+1
//   stx stxb               element b of slice a, data a bytes into it, = c (bounds-checked)
//   idx                    a = the address of element c of slice b (bounds-checked)
//   slice                  a, a+1 = slice b from index c to the index in slot data a
//                          (bounds-checked)
//   copy                   c bytes from address b to address a
//   movn                   c words from slot b to slot a
//   zero                   zero b | c << 16 bytes at address a
//   enumck                 is b one of the data-size values in the slots from c? x set: fail if
//                          not; else a = the answer
//   enumname               a, a+1 = the name of enum value b: values at c, names at data a
//   vadd vsub vmul vdiv vmod       element by element: address a = b op c, for data-size numbers.
//   fvadd fvsub fvmul fvdiv        x & 16: b is a scalar. x & 32: c is a scalar.
// Builders. A builder view is three slots: the address of the length word, the address of the
// data, and the capacity.
//   lidx                   a = the address of element c of builder view b, checked against its
//                          length
//   pusha                  a = the address of a new last element of builder view b, or 0 if full
//   pushs                  a = append slice c to builder view b, or 0 if it doesn't fit
//   pusht                  a = append the text of c to Blob builder view b. x: 0 Int, 1 Float,
//                          2 Bool.
//   pushv                  a = append the text of value c to Blob builder view b, by the
//                          descriptor in constant data size (see print.h: c is a slice's or a
//                          builder view's slots, else holds an address), as the Format at the
//                          address in slot data a says (0: none)
//   pushf                  a = append the text of c to Blob builder view b, as the Format at the
//                          address in slot data a says. x: 0 Int, 1 Float, 2 Bool, 3 text, with c
//                          and c+1 a slice.
//   popa                   a = the address of the removed last element of builder view b
//   lrem lswap             remove element b of builder view a, keeping the order, or moving the
//                          last element into its place
//                          For lidx, pusha, pushs, popa, lrem and lswap, the element size is the
//                          data's, or the size in slot data.a when it names one: a generic proc's
//                          T.
//   lview                  a, a+1 = a slice of builder view b's live elements
// Bytes. A Blob is two slots, address and length, as a slice is. at is a byte offset in it,
// checked against its bounds.
//   bpack                  x 0: copy bytes c (address, how many) into Blob a at b. x 1: copy
//                          them out of it.
//   geti                   a = the little-endian int in Blob b at c, c+1 bits wide: 8, 16, 24 or
//                          32, negative for a signed one
//   seti                   write the low c+1 bits of b into Blob a at c, little-endian
//   bchk                   fail unless each value at a (address, bytes: c bytes each) holds only
//                          what its type can, by the descriptor in constant b (see print.h: enums,
//                          Bools and union tags), as unpack leaves them
//   pnum                   a, a+1 = the text b (address, length) as a number, a maybe (see
//                          rio_parseNumber). x 0: an Int in base c (0 means 10; fails unless 2 to
//                          36). x 1: a Float.
// Jumps go to pc c.
//   jmp jz jnz             always, if a == 0, if a != 0
//   jeq jne jlt jle        if a op b, Ints
//   jfeq jfne jflt jfle    if a op b, Floats
//   jfnlt jfnle            if not (a < b), if not (a <= b), Floats: this differs from >= on NaN
//   each                   a += b+1, an element size; loop while a < b
//   fori                   a += 1; loop while a < b
//   forby                  a += b+1, the step, and loop, unless that passes b, the end. A stepped
//                          loop's counter stays between its first and last values, so this never
//                          wraps.
//   call                   call the proc at pc c
//   ret                    return; from top-level code, stop
//   calli                  call proc value a, copying its c argument words from slot b
//   getret                 a... = the c result words of proc value b
//   ffi                    call host function c, with its arguments at slot a
//   logi logf logs logb    add a value to the log line. x set: a space first.
//   logn                   add enum value a by name: values at b, names at c
//   logv                   add value a by the descriptor in constant b (see print.h; a is as
//                          pushv's c)
//   loge                   end the log line
//   fail                   a failed assert: a = its message, 0 for none. x 1: a runtime error,
//                          with a its message.
//   halt                   stop
//   jit                    run native proc a (see rio_jit), then carry on where it says
// A size known only while running, a generic proc's T, is in a slot. idxv finds it in a, then
// writes a.
//   idxv                   a = the address of element c of slice b, each a bytes (bounds-checked)
//   copyv                  c bytes from address b to address a, c a slot
//   swapv                  swap c bytes at address a with those at address b, c a slot
//   sort                   sort the slice in slots a, a+1 by the descriptor in constant c (see
//                          sort.h). x 1: argSort, into the []Int in slots b, b+1; fails unless
//                          it's as long.
#define rio_OPS(X)                                                                                \
  X(mov) X(add) X(sub) X(mul) X(div) X(mod) X(and) X(or) X(xor) X(shl) X(shr) X(ushr)            \
  X(neg) X(bnot) X(not) X(fadd) X(fsub) X(fmul) X(fdiv) X(fneg)                                   \
  X(eq) X(ne) X(lt) X(le) X(feq) X(fne) X(flt) X(fle) X(seq) X(sne)                               \
  X(itof) X(ftoi) X(ldw) X(ldb) X(lea) X(m1) X(m2) X(iabs) X(imin) X(imax) X(fmin) X(fmax)        \
  X(ldx) X(ldxb)                                                                                  \
  X(mov2) X(ldw2) X(stw) X(stb) X(stw2) X(stx) X(stxb) X(idx) X(slice) X(copy) X(movn) X(zero)    \
  X(enumck) X(enumname)                                                                           \
  X(vadd) X(vsub) X(vmul) X(vdiv) X(vmod) X(fvadd) X(fvsub) X(fvmul) X(fvdiv)                     \
  X(lidx) X(pusha) X(pushs) X(pusht) X(pushv) X(pushf) X(popa) X(lrem) X(lswap) X(lview)          \
  X(bpack) X(geti) X(seti) X(bchk) X(pnum)                                                        \
  X(jmp) X(jz) X(jnz) X(jeq) X(jne) X(jlt) X(jle) X(jfeq) X(jfne) X(jflt) X(jfle) X(jfnlt)        \
  X(jfnle)                                                                                        \
  X(each) X(fori) X(forby)                                                                        \
  X(call) X(ret) X(calli) X(getret) X(ffi) X(logi) X(logf) X(logs) X(logb) X(logn) X(logv)        \
  X(loge)                                                                                         \
  X(fail) X(halt) X(jit) X(idxv) X(copyv) X(swapv) X(scmp) X(rnd)                                 \
  X(sort)

#define rio_OP_ENUM(o) rio_Op_##o,
typedef enum {
  rio_OPS(rio_OP_ENUM)
  rio_Op_count,
  rio_Op_data = 255,               // not an instruction: the data word after one
  rio_Op_lastScalar = rio_Op_fmax, // the ops up to here write one scalar to slot a
} rio_Op;

// The short forms of instructions (see rio/plans/smaller-instructions.md). A short instruction is
// 4 bytes, a rio_Short: op, a, b and c, 8 bits each. The ops that matter most have one, used when
// their operands fit. Any other instruction is 8 bytes, a rio_Instr or two units, followed by its
// 8-byte data word if it has one. A short op is 128 or more, from rio_Op_s_mov on.
//
// The string after each op says how each operand reads:
//   S  a slot of the running proc's frame, as slot - frameStart + 128, so the slot is slots + it.
//      Wide operands have the same bias, so one base serves both: see rio_FRAME_BIAS.
//   I  a number under 256
//   J  a jump's target, relative to the instruction, in units, from -128 to 127
//   P  a proc's number
//   -  unused
// rio_SHORT_MORE lists more forms of some ops, each after the rio_SHORT_OPS: its name, its wide op
// and its operands. These read slots counted from the start of memory, not from the frame:
//   K  a slot under 256: the constants, which are low in memory
//   G  any slot, as 16 bits from the short instruction's b and c, the other operand being in a
// The packer tries an op's first form, then its others in order.
#define rio_SHORT_OPS(X)                                                                          \
  X(mov, "SS-") X(add, "SSS") X(sub, "SSS") X(mul, "SSS") X(and, "SSS") X(or, "SSS")             \
  X(eq, "SSS") X(ne, "SSS") X(lt, "SSS") X(le, "SSS") X(imin, "SSS") X(imax, "SSS")              \
  X(fadd, "SSS") X(fsub, "SSS") X(fmul, "SSS") X(flt, "SSS") X(fle, "SSS")                        \
  X(ldw, "SSI") X(ldb, "SSI") X(ldw2, "SSI") X(lea, "SSI") X(stw, "SSI") X(stb, "SSI")           \
  X(stw2, "SSI") X(movn, "SSI") X(mov2, "SS-")                                                    \
  X(jmp, "--J") X(jz, "S-J") X(jnz, "S-J") X(jeq, "SSJ") X(jne, "SSJ") X(jlt, "SSJ")             \
  X(jle, "SSJ") X(fori, "SSJ") X(each, "SSJ")                                                     \
  X(call, "--P") X(ret, "---") X(ffi, "S-I") X(jit, "I--")
#define rio_SHORT_MORE(X)                                                                         \
  X(movg, mov, "SG-") X(stg, mov, "GS-") X(mov2g, mov2, "SG-") X(st2g, mov2, "GS-")               \
  X(addk, add, "SSK") X(subk, sub, "SSK") X(mulk, mul, "SSK") X(andk, and, "SSK")                 \
  X(ork, or, "SSK") X(eqk, eq, "SSK") X(nek, ne, "SSK") X(ltk, lt, "SSK") X(lek, le, "SSK")       \
  X(imink, imin, "SSK") X(imaxk, imax, "SSK") X(faddk, fadd, "SSK") X(fsubk, fsub, "SSK")         \
  X(fmulk, fmul, "SSK") X(fltk, flt, "SSK") X(flek, fle, "SSK")
#define rio_SHORT_ENUM(o, k) rio_Op_s_##o,
#define rio_SHORT_ENUM_MORE(o, w, k) rio_Op_s_##o,
enum {
  rio_Op_s_before = 127, rio_SHORT_OPS(rio_SHORT_ENUM) rio_Op_s_more,
  rio_Op_s_moreBefore = rio_Op_s_more - 1, rio_SHORT_MORE(rio_SHORT_ENUM_MORE) rio_Op_s_end,
};
typedef struct { uint8_t op, a, b, c; } rio_Short;
#define rio_SHORT_BIAS rio_FRAME_BIAS
extern const uint8_t rio_shortOf[rio_Op_count]; // a wide op's first short op, or 0
extern const uint8_t rio_wideOf[rio_Op_s_end - 128]; // a short op's wide op
extern const char rio_shortKinds[rio_Op_s_end - 128][4];
int rio_shortField(const char *kinds, int k);

// Whether proc k is one nothing calls, compiled without its code. The survey records the procs
// that are called in vm->written.
static inline int rio_uncalled(const rio_Vm *vm, int k) {
  return vm->written && k >= 0 && !(vm->written[k / 8] >> (k % 8) & 1);
}
void rio_noteCall(rio_Vm *vm, int k);

// The size held in an instruction's b and c: a data word's, or the zero instruction's own.
static inline uint32_t rio_dataSize(const rio_Instr *instr) {
  return (uint32_t)instr->b | (uint32_t)instr->c << 16;
}

static inline int rio_isJump(int op) { return op >= rio_Op_jmp && op <= rio_Op_forby; }
// Whether b op c is the same as c op b, so the packer may swap them to reach a short form.
static inline int rio_commutes(int op) {
  return op == rio_Op_add || op == rio_Op_mul || op == rio_Op_and || op == rio_Op_or ||
    op == rio_Op_eq || op == rio_Op_ne || op == rio_Op_imin || op == rio_Op_imax ||
    op == rio_Op_fadd || op == rio_Op_fmul;
}

// Which operands of an instruction are slots: bit 1 for a, 2 for b, 4 for c. Unused operands are
// 0, which never moves. The slot in a data word, as a slice or builder instruction has, isn't
// among them: the interpreter counts it from the start of memory.
static inline int rio_slotOperands(int op) {
  switch (op) {
  case rio_Op_ldw:
  case rio_Op_ldb:
  case rio_Op_lea:
  case rio_Op_ldw2:
  case rio_Op_stw:
  case rio_Op_stb:
  case rio_Op_stw2:
  case rio_Op_copy:
  case rio_Op_movn:
    return 3;
  case rio_Op_zero:
  case rio_Op_ffi: return 1;
  case rio_Op_call:
  case rio_Op_data:
  case rio_Op_jit: return 0;
  case rio_Op_calli:
  case rio_Op_getret: return 3;
  default: return rio_isJump(op) ? 3 : 7;
  }
}

// The code comes in two forms.
//
// The compiled form is what the compiler writes, and what the JIT and the C backend read. Its pcs
// count instructions, vm->codeLen of them, a data word counting as one. Its operands name slots
// counted from the start of memory, and a call names its proc's entry.
//
// The run form is what the interpreter runs. Its pcs count 4-byte units: a wide instruction is two
// (see rio/plans/smaller-instructions.md). A proc's code names its slots counted from its frame's
// start, biased: an operand is slot - frameStart + rio_FRAME_BIAS, as a signed 16-bit number in a
// wide instruction or an unsigned 8-bit one in a short instruction. So the base moves with the
// running proc: the interpreter's slots pointer is mem + frameStart - rio_FRAME_BIAS, one base for
// both forms, and a proc's own slots are small numbers. Top-level code counts from the start of
// memory the same way, with base 0. A call names its proc by number.
//
// Jump targets, the procs' entries and ends, and vm->codeLen go with the form.
// rio_codeFrames(vm, 1) turns the code from vm->framedAt (in units) on into the run form: the
// compiler does this once the frames are placed, and the REPL a piece at a time, the procs from
// vm->framedProcs on being new. rio_codeFrames(vm, 0) turns all of it back, and 1 again afterwards.
// The line table and the modules' ranges stay in instructions: rio_unitIndex turns a running pc
// into an instruction index.
#define rio_FRAME_BIAS 128
void rio_codeFrames(rio_Vm *vm, int run);
// The units the instruction at pc takes, its data word included: 1 short, 2 wide, 4 with a data
// word.
static inline uint32_t rio_unitsAt(const uint32_t *units, uint32_t pc, uint32_t len) {
  if ((units[pc] & 255) >= 128) return 1;
  return pc + 2 < len && (units[pc + 2] & 255) == rio_Op_data ? 4 : 2;
}
// The instruction index of a running pc, counting data words, for the line table and the modules.
uint32_t rio_unitIndex(const rio_Vm *vm, uint32_t pc);

// The instructions with a data word after them, holding the element size and offset.
static inline int rio_isIndexed(int op) {
  return op == rio_Op_ldx || op == rio_Op_ldxb || op == rio_Op_stx || op == rio_Op_stxb ||
    op == rio_Op_idx;
}
// Math on whole arrays, element by element. The data word after them holds how many elements.
static inline int rio_isElementwise(int op) { return op >= rio_Op_vadd && op <= rio_Op_fvdiv; }
static inline int rio_hasData(int op) {
  return rio_isIndexed(op) || op == rio_Op_logn || rio_isElementwise(op);
}
static inline int rio_isLog(int op) { return op >= rio_Op_logi && op <= rio_Op_loge; }

#define rio_JIT_MAX_NATIVE 256 // native loops and procs

#define rio_JIT_MAX_LEN 1024 // the longest loop compiled, in instructions

// Whole values in memory: a big one copied, cleared or swapped, and math on whole arrays. Native
// code does these in C, through rio_jitOp.
static inline int rio_isWholeInMemory(int op) {
  return op == rio_Op_copy || op == rio_Op_copyv || op == rio_Op_zero || op == rio_Op_swapv ||
    op == rio_Op_idxv || rio_isElementwise(op);
}
// The instructions that read or write memory. A host function may write through the pointers it
// is given, and a Random's state is in memory.
static inline int rio_touchesMemory(int op) {
  return rio_isIndexed(op) || op == rio_Op_ldw || op == rio_Op_ldb || op == rio_Op_stw ||
    op == rio_Op_stb || op == rio_Op_ldw2 || op == rio_Op_stw2 || op == rio_Op_ffi ||
    op == rio_Op_rnd || op == rio_Op_sort || rio_isWholeInMemory(op);
}

// What the JIT compiles (see jit.c), and so what a native proc may hold. The compiler checks it in
// rio_endProc.
static inline int rio_jitSupports(int op) {
  switch (op) {
  case rio_Op_mov:
  case rio_Op_add:
  case rio_Op_sub:
  case rio_Op_mul:
  case rio_Op_div:
  case rio_Op_mod:
  case rio_Op_and:
  case rio_Op_or:
  case rio_Op_xor:
  case rio_Op_shl:
  case rio_Op_shr:
  case rio_Op_ushr:
  case rio_Op_neg:
  case rio_Op_bnot:
  case rio_Op_not:
  case rio_Op_eq:
  case rio_Op_ne:
  case rio_Op_lt:
  case rio_Op_le:
  case rio_Op_iabs:
  case rio_Op_imin:
  case rio_Op_imax:
  case rio_Op_lea:
  case rio_Op_mov2:
  case rio_Op_movn:
  case rio_Op_fadd:
  case rio_Op_fsub:
  case rio_Op_fmul:
  case rio_Op_fdiv:
  case rio_Op_fneg:
  case rio_Op_feq:
  case rio_Op_fne:
  case rio_Op_flt:
  case rio_Op_fle:
  case rio_Op_itof:
  case rio_Op_ftoi:
  case rio_Op_fmin:
  case rio_Op_fmax:
  case rio_Op_m1:
  case rio_Op_m2:
  case rio_Op_call:
  case rio_Op_ret:
    return 1;
  }
  return (rio_isJump(op) && op != rio_Op_forby) || rio_touchesMemory(op) || rio_isLog(op);
}

// Unpacks the code in its compiled form (see rio_codeFrames: slots counted from the start of
// memory, pcs by instruction, calls by entry) into buf, which has room for vm->codeLen
// instructions, never needing more. Returns how many instructions. unitOf[i] gets instruction i's
// pc in units, with room for vm->codeLen + 1. The procs' entries and ends turn into instructions
// too, their unit positions saved in kept (room for vm->procCount) for rio_procsInUnits to put
// back. The JIT unpacks into its own room, the C backend into a buffer of its own.
uint32_t rio_unpackInto(rio_Vm *vm, rio_Instr *buf, uint16_t *unitOf, uint16_t (*kept)[2]);
void rio_procsInUnits(rio_Vm *vm, const uint16_t (*kept)[2]);

// The math builtins, by their index in the m1 and m2 instructions' x.
typedef enum {
  rio_Math1_sqrt, rio_Math1_sin, rio_Math1_cos, rio_Math1_tan, rio_Math1_asin, rio_Math1_acos,
  rio_Math1_atan, rio_Math1_exp, rio_Math1_ln, rio_Math1_floor, rio_Math1_ceil, rio_Math1_round,
  rio_Math1_abs, rio_Math1_count,
} rio_Math1;
typedef enum { rio_Math2_atan2, rio_Math2_pow, rio_Math2_fmod, rio_Math2_count } rio_Math2;
extern float (*const rio_math1[rio_Math1_count])(float);
extern float (*const rio_math2[rio_Math2_count])(float, float);

// ------------------------------------------------------------------ symbols and types

// The kinds of symbols, rio_Symbol's kind. Exports in memory use the same numbers.
typedef enum {
  rio_SymKind_var,         // value: its address
  rio_SymKind_const,       // value: the constant, or for a String, its constant's address
  rio_SymKind_type,
  rio_SymKind_proc,        // value: the proc's index
  rio_SymKind_ffi,
  rio_SymKind_builtin,     // value: a rio_Builtin
  rio_SymKind_method,      // a proc declared on its type, which is in type
  // self, a & parameter, or a for-each element. value: the slot holding its address.
  rio_SymKind_ref,
  rio_SymKind_module,      // value: the module's index
  rio_SymKind_readOnlyRef, // a ref that can't be assigned through, such as a String's elements
  rio_SymKind_narrowed,    // a union variable narrowed to one of its types: a read-only copy
} rio_SymKind;

// The kinds of types, rio_Type's kind.
typedef enum {
  rio_TypeKind_void, rio_TypeKind_int, rio_TypeKind_float, rio_TypeKind_byte, rio_TypeKind_slice,
  rio_TypeKind_array, rio_TypeKind_struct, rio_TypeKind_bool, rio_TypeKind_builder,
  rio_TypeKind_builderView, rio_TypeKind_enum, rio_TypeKind_union, rio_TypeKind_proc,
  // A generic proc's T, whose size is known only while running. elem: the proc, or rio_NO_PROC for
  // a generic type's T. count: which of its type parameters it is.
  rio_TypeKind_param,
  // A generic type, such as Less :: (proc[T](...)), filled in where it's named, as in Less[Point].
  // elem: the type with its Ts in it. count: how many Ts. size: the first T's type.
  rio_TypeKind_generic,
  // ?&T, a field's view of 0 or 1 T: the T's address, 0 for nil. elem: the T.
  rio_TypeKind_ref,
} rio_TypeKind;

#define rio_NO_PROC 0xFFFF

// The built-in types, first in every type table.
typedef enum {
  rio_TypeId_void, rio_TypeId_int, rio_TypeId_float, rio_TypeId_byte, rio_TypeId_string,
  rio_TypeId_blob, rio_TypeId_bool, rio_TypeId_builtinCount,
} rio_TypeId;

// Up to this many words, an array or struct lives in slots and is copied without being asked, as
// in x := v or array arithmetic's temporaries. Bigger ones need []T or a written type.
#define rio_SMALL_WORDS 16
// Over this many words, an aggregate passed or returned by value goes by address (see
// plans/big-values.md): a parameter is the address of the caller's value or of a copy, and a
// result is filled in where the caller says. Programs behave the same at any setting, only faster
// or slower.
#ifndef rio_BY_ADDRESS_WORDS
#define rio_BY_ADDRESS_WORDS 16
#endif
// A value too big for a temporary goes by address, so the limit for that can't be higher.
#if rio_BY_ADDRESS_WORDS > rio_SMALL_WORDS
#error "rio_BY_ADDRESS_WORDS is at most rio_SMALL_WORDS"
#endif

// "None" for 16-bit jump lists, slots and pcs.
#define rio_NONE 0xFFFF

// ------------------------------------------------------------------ runtime tables in memory

// A name the host can look up.
typedef struct {
  uint32_t nameAt;
  uint16_t nameLen;
  uint8_t kind, pad; // kind: rio_SymKind_proc or rio_SymKind_var
  int32_t value;     // the proc's index, or the global's address
} rio_Export;

// The code of a module, or of an included part, so runtime errors can name its file.
typedef struct {
  uint16_t start, end;
  uint32_t fileAt;
} rio_ModuleCode;

// ------------------------------------------------------------------ helpers

static inline uint32_t rio_align4(uint32_t n) { return (n + 3) & ~3u; }

// Bit sets of slots or constants.
static inline int rio_bitGet(const uint8_t *bits, uint32_t i) {
  return bits[i >> 3] >> (i & 7) & 1;
}
static inline void rio_bitSet(uint8_t *bits, uint32_t i) {
  bits[i >> 3] |= (uint8_t)(1u << (i & 7));
}
static inline void rio_bitClear(uint8_t *bits, uint32_t i) {
  bits[i >> 3] &= (uint8_t)~(1u << (i & 7));
}

// Float to Int, truncating toward zero and saturating, with 0 for NaN.
static inline int32_t rio_floatToInt(float f) {
  if (f != f) return 0;
  if (f >= 2147483648.f) return 0x7FFFFFFF;
  if (f <= -2147483648.f) return (int32_t)0x80000000u;
  return (int32_t)f;
}

// Write a number's text into out, without a terminator, and return its length.
int rio_formatInt(char *out, int32_t v);
int rio_formatFloat(char *out, float f);
// Appends text to an error message being built in out, which already holds len characters,
// stopping short of rio_ERROR_BUF_SIZE. Returns the new length; the text isn't terminated.
int rio_appendText(char *out, int len, const char *text);

// Records an error as "line:col: message", leaving out the position parts that are 0, and keeps the
// parts for rio_errorInfo. Returns the text's length.
int rio_setError(rio_Vm *vm, int kind, int line, int col, int len, const char *message);

// Native code (jit.c) returns the pc to carry on from, which is its proc's ret in the code, or a
// failure for the interpreter to report as it would have: kind << 24 | the native proc's number
// << 16 | the line.
typedef enum {
  rio_JitFail_div = 1, rio_JitFail_index = 2, rio_JitFail_trap = 3, rio_JitFail_interrupt = 4,
  rio_JitFail_sort = 5,
} rio_JitFail;
// The sort instruction's failure, argSort's, wherever it runs.
#define rio_MSG_ARG_SORT "argSort's indices aren't as many as the items"
// The most native procs in a program: rio_Op_jit's a is one byte in its short form.
#define rio_JIT_MOST 255
// The entry of native proc k, in memory. At rio_Vm's jitAt there is a word for each native proc's
// offset, then the code.
#define rio_jitEntry(vm, k)                                                                        \
  ((rio_JitFn)(uintptr_t)(                                                                         \
    (uintptr_t)((vm)->mem + (vm)->jitAt +                                                          \
      ((const uint32_t *)(const void *)((vm)->mem + (vm)->jitAt))[k]) | 1u                         \
  ))

// Where the JIT writes machine code, and what it needs to know. rio_jitProc makes one native
// proc's body into machine code (jit.c). The body was held out of the code as the proc ended
// (compile.c): code[0, n) in the compiler's form, with slots counted from the start of memory,
// jumps from the body's start and calls by proc number. frame: the frame's first slot. lines:
// (pc, line) entries, the last first, with firstLine the line before them. ret: the pc of its
// entry's ret in the code, where it returns to. Returns 0, or -1 with *why, and *at, the pc it's
// about, if it can't be made.
typedef struct {
  rio_Vm *vm;
  // The machine code, in halfwords, from the native area's start, which is 4-byte aligned.
  uint16_t *out;
  uint32_t len, cap; // len past cap says how much more room there would need to be
  uint32_t *entries; // each native proc's entry, in halfwords from out, as it is made
  int (*nativeOf)(void *ctx, uint32_t proc); // a proc's native number, or -1
  void *ctx;
  // The constants, below vm->constCount, whose words aren't known yet: read them from memory.
  const uint8_t *constIsString;
  uint8_t *scratch; // room for one proc: rio_jitScratch(n, fixes)
  uint32_t scratchSize;
} rio_JitTarget;
int rio_jitProc(
  rio_JitTarget *t, int k, const rio_Instr *code, uint32_t n, uint32_t frame,
  const uint16_t (*lines)[2], uint32_t lineCount, uint32_t firstLine, uint32_t ret,
  const char **why, uint32_t *at
);
#if defined(__ARM_ARCH_ISA_THUMB) && __ARM_ARCH_ISA_THUMB >= 2 && !defined(rio_NO_JIT)
#define rio_JIT_THUMB 1 // native procs become machine code (jit.c)
#endif
// Readies the machine code in memory, where it runs, by syncing the caches.
void rio_jitReady(rio_Vm *vm);
// The build that machine code is for: an image's must match. 0 where there is none.
uint32_t rio_jitStamp(void);
// The most branches a body's machine code has, for its share of the scratch (see rio_jitScratch).
static inline uint32_t rio_jitFixes(const rio_Instr *code, uint32_t n) {
  uint32_t pc, fixes = 1;
  for (pc = 0; pc < n; pc++) {
    int op = code[pc].op;
    if (rio_isJump(op)) {
      fixes += 2; // the jump, and the interrupt check of a backward one
    } else if (
      op == rio_Op_div || op == rio_Op_mod || rio_isIndexed(op) || op == rio_Op_ffi ||
      op == rio_Op_call || op == rio_Op_ret || op == rio_Op_idxv || op == rio_Op_vdiv ||
      op == rio_Op_vmod
    ) {
      fixes++;
    }
    if (rio_hasData(op)) pc++;
  }
  return fixes;
}
// The scratch that making the machine code of a body of n instructions takes: a label and a mark
// for each instruction, and for each branch its fix (12 bytes) and its exit (8).
static inline uint32_t rio_jitScratch(uint32_t n, uint32_t fixes) {
  return ((n * 3 + 7) & ~7u) + fixes * 20u + 16u;
}

// From vm.c. rio_start runs from pc, unless Rio is already running. frame: the running proc's
// frame, or 0 for top-level code. rio_logOp runs a log instruction; the JIT shares it.
int rio_start(rio_Vm *vm, uint32_t pc, uint32_t frame);
void rio_logOp(rio_Vm *vm, const rio_Val *slots, const rio_Instr *ip);

#endif
