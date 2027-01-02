// rio.h - Rio's public API: a small statically typed scripting language in C99, with no
// allocation and no recursion.
//
// Everything Rio defines starts with rio_, so it can be built into any host program without name
// clashes. Functions are rio_camelCase, types rio_PascalCase, enum values rio_EnumType_value, and
// macros rio_ALL_CAPS. docs/c-style.md has the rest of Rio's C style.
#ifndef rio_H
#define rio_H
#include <stdint.h>

// ------------------------------------------------------------------ build-time configuration

// Fixed limits for what the host registers before compiling. Override any of them with -D.
// rio_SMALL picks sizes for a microcontroller. The compiler's table sizes are chosen for each
// compile instead: see rio_Limits.
//
// The host can look up main and the main file's names marked name* (see rio_findProc and
// rio_findGlobal). Build with rio_EXPORTS_ALL to make every top-level proc and global findable;
// each then costs a 12-byte entry plus its name.
#ifdef rio_SMALL
#define rio_PICK(big, small) small
#else
#define rio_PICK(big, small) big
#endif
#ifndef rio_MAX_FFI
#define rio_MAX_FFI rio_PICK(512, 16)
#endif
#ifndef rio_MAX_DEFINES
#define rio_MAX_DEFINES rio_PICK(64, 8)
#endif
// The room a compile keeps for the compiler's header. The default, 0, means the header's own size,
// wherever Rio runs. A host whose ports must fit the same programs (Rinc: the board, desktops and
// the web) sets at least a 32-bit build's header size for all of them. Then a compile's tables and
// string pool come out the same everywhere, and a 64-bit host's own header, bigger because of its
// pointers, is kept in the vm instead (vm->compilerHeader).
#ifndef rio_COMPILER_ROOM
#define rio_COMPILER_ROOM 0
#endif

#ifndef rio_MAX_IMPORT_DEPTH
#define rio_MAX_IMPORT_DEPTH 16
#endif
#ifndef rio_LOG_BUF_SIZE
#define rio_LOG_BUF_SIZE rio_PICK(256, 96)
#endif
#ifndef rio_MAX_SOURCES
#define rio_MAX_SOURCES rio_PICK(8, 4)
#endif
#ifndef rio_MAX_AUTO_IMPORTS
#define rio_MAX_AUTO_IMPORTS rio_PICK(8, 2)
#endif
#ifndef rio_ERROR_BUF_SIZE
#define rio_ERROR_BUF_SIZE rio_PICK(192, 96)
#endif

// ------------------------------------------------------------------ basic types

// One word of script memory.
typedef union {
  int32_t i;
  float f;
  uint32_t u;
} rio_Val;

// One bytecode instruction: an opcode, a small extra operand, and three 16-bit operands.
typedef struct {
  uint8_t op, x;
  uint16_t a, b, c;
} rio_Instr;

typedef struct rio_Vm rio_Vm;

// A host function. args[0] on hold the arguments; strings and blobs take two words each, the
// address and the length. The function writes its result to args[0].
typedef void (*rio_FfiFn)(rio_Vm *vm, rio_Val *args);
typedef void (*rio_LogFn)(void *userData, const char *text, int len);

// ------------------------------------------------------------------ setup

// Sets up a vm. mem holds all script data: globals, frames, arrays and strings. By default it also
// holds the compiler's working memory, laid over space that stays zero until the program runs.
//
// code is a buffer for the bytecode, at most 65535 instructions, or NULL to keep the code in mem
// too. Then the code takes only its own size there, below the strings, and codeCap is ignored (see
// rio_Limits' code).
//
// mem is used from its first 16-byte boundary, in whole 16 bytes, so a buffer that isn't aligned
// loses up to 15 bytes. To load an image made with as much memory, give 16 bytes more, or align the
// buffer.
int rio_init(rio_Vm *vm, void *mem, uint32_t memSize, rio_Instr *code, uint32_t codeCap);
void rio_setLog(rio_Vm *vm, rio_LogFn fn, void *userData);

// Registers a host proc. sig lists the parameters, then optionally '>' and the result:
//   i  an Int (32 bits)        f  a Float (32 bits)
//   s  a String                b  a Blob
//   [x] a slice of x, one of those four. [s] is a []String: 2 words, where its elements start and
//       how many there are.
//   {x:Int,y:Int} a struct parameter, as its layout in braces (rio_hostHeader writes these).
//   & before i, f or a struct: a place the host may change.
// For example "ff>f". name and sig must stay valid until rio_compile or rio_loadImage returns.
//
// A plain name is global. A dotted one, such as "pc.cls", is in module pc instead: `import pc`, or
// rio_autoImport, gives pc.cls. If the loader has a source for pc, that source is the module, and
// it must declare each of pc's procs, as in `cls* :: host proc(c: Int)`, which is checked against
// the sig. Otherwise the module is made from the registrations, with nothing to parse.
int rio_addFfi(rio_Vm *vm, const char *name, const char *sig, rio_FfiFn fn);
// Gives the source of host module `module`: its host procs' declarations, its types and its
// constants. Compiling takes it instead of asking the loader, so the declarations go with the host
// that implements them. src must stay valid as long as the vm. Images keep the module's name and
// hash, for messages when one doesn't fit. rio_hashText is FNV-1a with \r skipped, so line endings
// don't change it.
//
// rio_hostSource gives a registered source back, for help or an editor, or NULL. *len gets its
// length.
int rio_addSource(rio_Vm *vm, const char *module, const char *src, uint32_t len);
const char *rio_hostSource(rio_Vm *vm, const char *module, uint32_t *len);
uint32_t rio_hashText(const char *s, uint32_t n);
// Makes a module of host procs (see rio_addFfi) visible everywhere without an import, as
// `name.proc`. If the loader has a source for it, a package named `name`, rio_compile compiles that
// first, so it can hold types and constants too; an enum may stand for an Int in its host procs. A
// REPL's rio_replBegin compiles it before any input. Otherwise the module is made from the
// registrations.
int rio_autoImport(rio_Vm *vm, const char *module);

// ------------------------------------------------------------------ images

// An image is a compiled program, ready to run, for loading into a vm, even one built with
// rio_NO_COMPILER, which leaves the compiler out. Save it right after compiling, before running.
//
// The image holds absolute addresses, so the loading vm needs at least the memory it was compiled
// with, and room for its code. Before loading, register the host functions it calls, by name and in
// any order, each with the sig it had, or with more parameters at its end and the same result: the
// image passes zeros for those. Images work on little-endian hosts only.
//
// rio_saveImage returns the image's size, or 0 if it doesn't fit or there's nothing to save. With
// out NULL it only returns the size.
#ifndef rio_NO_COMPILER
uint32_t rio_saveImage(rio_Vm *vm, void *out, uint32_t cap);
// Writes C for a host to write its host procs against (src/header.c, which the rio command line
// tool uses). It compiles src, a module that declares them, with the compiler in scratch; host
// procs this vm lacks are fine here. Into out (cap bytes) it writes, for each struct a host proc
// takes and each struct inside one, a C struct of the same layout, accessors for its bitfields and
// name_LAYOUT; and for each host proc, name_SIG, its sig. Each name starts with prefix: for "pc",
// pc_Text and pc_text_SIG. Returns the length written, 0-terminated, or 0 for an error (see
// rio_error) or too little room.
uint32_t rio_hostHeader(
  rio_Vm *vm, const char *src, uint32_t len, void *scratch, uint32_t scratchSize,
  const char *prefix, char *out, uint32_t cap
);
// Lays out src, len bytes of Rio code, the one standard way (src/fmt.c, rio fmt), into out (cap
// bytes). Only spaces change, never a token or a line break, and it checks that before giving the
// text back. It needs no vm, and the code needn't compile. Returns the length written,
// 0-terminated; or -1 for too little room, since the same lines with their indents may need more
// than len; or -2 if it couldn't keep the tokens the same. That would be a bug in rio_format: keep
// src as it is.
int32_t rio_format(const char *src, uint32_t len, char *out, uint32_t cap);
// The kinds of Rio's tokens, for colors (src/fmt.c): an editor's, a terminal's such as the
// REPL's, and a language server's semantic tokens (keyword, type, function, number, string,
// comment, operator). They match Rinc's theme roles.
enum {
  rio_Hl_code, rio_Hl_keyword, rio_Hl_type, rio_Hl_call, rio_Hl_number, rio_Hl_string,
  rio_Hl_comment, rio_Hl_punct,
};
typedef void (*rio_HighlightFn)(void *userData, uint32_t at, uint32_t len, int kind);
// Passes each of src's tokens, in order, to fn: where it is in src, how long it is, and its kind
// (rio_Hl_*). The kinds are a word of Rio's, a type (a name with a capital), a call (a name right
// before its "("), a number, a string or character, a comment, punctuation, and anything else is
// code. src is len bytes of Rio code, compiling or not. Needs no vm. Returns how many tokens.
int rio_highlight(const char *src, uint32_t len, rio_HighlightFn fn, void *userData);
#endif
int rio_loadImage(rio_Vm *vm, const void *image, uint32_t len);
// Saving and loading an image a part at a time, for a host without room for a whole image beside
// the vm, such as one saving to a file and loading from it. rio_writeImage hands write the image's
// bytes in order; each write returns 0, or nonzero to stop. It returns the image's size, or 0.
// rio_readImage asks read for an image of len bytes in order, exactly n bytes each time; read
// returns 0, or nonzero if it can't. Each part goes straight into place. A failed rio_readImage
// leaves the vm with nothing loaded.
typedef int (*rio_WriteFn)(void *userData, const void *bytes, uint32_t n);
typedef int (*rio_ReadFn)(void *userData, void *bytes, uint32_t n);
#ifndef rio_NO_COMPILER
uint32_t rio_writeImage(rio_Vm *vm, rio_WriteFn write, void *userData);
#endif
int rio_readImage(rio_Vm *vm, rio_ReadFn read, void *userData, uint32_t len);

// ------------------------------------------------------------------ compiling

#ifndef rio_NO_COMPILER
// Like gcc's -D: overrides a top-level constant declared `NAME :: default`, or defines NAME if the
// script doesn't declare it. value is parsed as the declared constant's type: Int, Float, Bool or
// String. NULL means true. name and value must stay valid until rio_compile returns.
int rio_define(rio_Vm *vm, const char *name, const char *value);
#endif

// Modules and includes come from the host, through a loader. kind is a combination of
// rio_LoadKind flags:
//   package  the path is in the library paths; otherwise it is relative to the main file's folder
//   file     the path names an exact file, from `include "x.rio"`. Without it, the path names a
//            module: try "path.rio", then the folder's entry file "path/<last>.rio".
// `import .ui.button` asks for module "ui/button", `import tween` for package module "tween", and
// `include "parts/a.rio"` inside shapes/shapes.rio for file "shapes/parts/a.rio".
//
// The loader returns 0 and fills in *out, 1 if the source isn't found, or 2 if it is found in more
// than one place. src must stay valid until compiling ends. isDir: a module path named a folder,
// and its entry file was used. name: optional text for error messages. A source can be read a part
// at a time instead, with src NULL: through read, with readData, as for rio_compileStream.
// Whatever readData points to must stay valid until compiling ends.
enum { rio_LoadKind_package = 1, rio_LoadKind_file = 2 };
// Reads up to n bytes of a source, from byte at, into buf. Returns how many: fewer than n only at
// its end, and 0 past it; or -1 if it can't.
typedef int (*rio_SourceFn)(void *userData, char *buf, uint32_t at, uint32_t n);
typedef struct {
  const char *src;
  uint32_t len;
  int isDir;
  const char *name;
  rio_SourceFn read;
  void *readData;
  // For a check (rio_check): take only this file's declarations, skipping its procs' bodies. This
  // is for an editor, for the files other than the one being edited: errors inside their bodies
  // aren't reported, and they take far less of the check's room.
  int declsOnly;
  // For a check (rio_check): the check ends with this file. This is an editor's file being edited,
  // its text cut at the cursor's line. What comes after, in the files that included or imported
  // it, would use names from the rest of it.
  int endsCheck;
} rio_Source;
typedef int (*rio_LoadFn)(void *userData, const char *path, int kind, rio_Source *out);
void rio_setLoader(rio_Vm *vm, rio_LoadFn fn, void *userData);

// The compiler's capacities. consts is also how many words of mem are kept for constants, and
// slots, at most 65536 counting the constants, caps the part of mem instructions can address.
// code is the room for instructions while compiling, when the code lives in mem, to start with: it
// takes more from the string pool's free room as it needs it. A REPL keeps that much for good, and
// no more. native is the bytes for the native procs' bodies, held out of the code as each ends,
// and the room to make their machine code from them. It is for rio_jit's vm only; the survey
// counts it.
typedef struct {
  uint32_t symbols, nameBytes, types, fields, procs, params, consts, slots, blocks, exprDepth,
    modules, code, native;
} rio_Limits;

// How full compiling got, and where the program's memory goes (see rio_trackUsage), for showing
// how close a program is to its limits. In bytes, except for the limits. The compiler's tables are
// sized to fill its room, so what runs out first is whichever `used` comes nearest its `cap`.
typedef struct {
  rio_Limits cap, used; // the compiler's tables: their capacities, and the most of each used
  // The compiler's room: its tables and the string pool. In mem, it is above the constants and
  // below any source.
  uint32_t room;
  uint32_t source; // the source, when it sat in mem while compiling, else 0
  uint32_t window; // the room for reading sources a part at a time, from the string pool, else 0
  uint32_t strings, stringCap; // the string pool: strings, names for the host, the line table
  // Running, adding up to mem: the constants; globals, frames, the call stack and arrays; the code,
  // when it is in mem; strings and the runtime tables; and what is left over.
  uint32_t mem, consts, data, code, tables, free;
  // When compiling ran out of memory for a big value, an array or struct over 16 words: its bytes,
  // and the room there was for it. Else 0.
  uint32_t wanted, left;
  uint32_t droppedProcs, droppedCode; // procs nothing could call, and their instructions: left out
  uint32_t native; // the native procs' machine code (rio_jit), among the tables
  // reads: how many times compiling read the program through. A check reads it once, or twice if
  // it passed over a private proc that a module then used. again: a check's top-level statements
  // read again, its tables grown as they filled.
  uint32_t reads, again;
} rio_Usage;

// The survey: pass one of the compiler (see plans/two-pass-compiler.md). Every compile makes one of
// its own (rio_layoutProgram). With one set here too (rio_setSurvey), each compile, other than a
// check's or a REPL's, also reads the program through with a counting sink, just as it will write
// it, recording what each proc needs and which procs it calls. It then checks that it wrote just
// that: each proc as it ends, the tables, what it drops, and how it shares frames. A difference is
// a compile error, "survey: ...", which means a compiler bug. This is for tests and tools: rio
// -survey prints one, and a build with rio_SURVEY_CHECK checks every compile.
typedef struct {
  uint32_t at; // where its declaration's statement starts in its file, as a byte offset
  uint32_t strings; // the string bytes its declaration and body made
  // Its instructions, unpacked as they're written, and its frame, locals and temporaries, in words.
  uint16_t instrs, frame;
  uint16_t consts, lines; // the constant words it added, and its line entries
  uint16_t units; // its code packed as it ends (see plans/packed-procs.md), in 4-byte units
  // Its callees, each once: they are the survey's calls from index calls on, callees of them.
  uint16_t calls, callees;
  // The layout: where its frame goes in the shared area, and its longest chain of calls.
  uint16_t sharedAt, depth;
  // Its frame's words before its body: self, parameters and result. They are all that a body that
  // isn't written leaves.
  uint16_t head;
  // The most slots and constants one of its literals took for a while, above where they went back
  // to.
  uint16_t slotsOver, constsOver;
  uint8_t file; // its file: the compiler's module index
  uint8_t flags; // rio_SurveyFlag_
} rio_SurveyProc;
enum {
  rio_SurveyFlag_native = 1, // name :: native proc
  rio_SurveyFlag_value = 2, // a root: a callback, since it may be a proc value
  rio_SurveyFlag_host = 4, // a root: a name the host can look up (main, name*)
  rio_SurveyFlag_top = 8, // a root: top-level code calls it
  // Its own code calls through a proc value, so its frame goes above every callback's.
  rio_SurveyFlag_callsValue = 16,
  // It, or a proc it calls, calls through a proc value. These are laid out after the others.
  rio_SurveyFlag_callsValues = 32,
  rio_SurveyFlag_ownFrame = 64, // a slot of its frame has its address taken: no sharing the frame
  rio_SurveyFlag_reached = 128, // reached from the roots through the calls: what gets written
};
enum {
  rio_SurveyConst_withLast = 1, // made with the constant before it, in one run of them
  // Made whatever is reached: top-level code uses it, or a reached proc does, as the layout finds.
  rio_SurveyConst_kept = 2,
  // Its value is where another constant is, as in a print descriptor. Laid out differently, it
  // holds another value, so a number found in it may not be the same.
  rio_SurveyConst_layout = 4,
};
typedef struct {
  // The host's room for the survey's records: procCap procs, callCap callees, and makerCap
  // constants. makers records which proc made each constant, as the proc + 1, or 0 for top-level
  // code or a host's proc, and constMarks how (rio_SurveyConst_).
  rio_SurveyProc *procs;
  uint16_t *calls;
  uint32_t procCap, callCap;
  uint16_t *makers;
  uint8_t *constMarks;
  // And room for useCap uses, once for each proc. A use of a constant another proc made is
  // proc << 16 | constant. A run of constants it found (proc 0xFFFF for top-level code's) not all
  // made with the first, or not by it, is proc << 16 | 0x8000 | first, then how many.
  uint32_t *uses;
  uint32_t makerCap, useCap, useCount;
  // The words of runs found that there was no room to note. As far as the layout knows, they are
  // made again.
  uint32_t runWords;
  // Whether the last compile's survey was made. It isn't when the program has an error, a table
  // fills, or the arrays have no room.
  int made;
  uint32_t procCount, callCount;
  // The whole program's. data: the words of top-level variables' starting data.
  uint32_t instrs, consts, data, strings, lines;
  // The most instructions the counting sink held at once, which is a top-level statement's.
  uint32_t held;
  // What is reached from the roots: procs, the instructions written (top-level code's too), and
  // string bytes as lexed, which is a bound.
  uint32_t reached, reachedInstrs, reachedStrings;
  uint32_t sharedTop, depth; // the shared frames' area, in words, and the longest chain of calls
  uint32_t slots; // the slots when the source ended, numbered from cap.consts
  uint32_t topSlotsOver, topConstsOver; // top-level code's, as a proc's record has them
  // Pass one's own record of what is reached, a bit for each proc, at the top of its room (see
  // rio_Vm's written).
  uint8_t *reachedBits;
  // What the written code needs: constants, word 0 and the starting data included, and slots,
  // numbered from cap.consts, the most at once.
  uint32_t reachedConsts, reachedSlots;
  // The compiler's tables while surveying, and the most of each the program used at once:
  // constants with the starting data, slots numbered from cap.consts.
  rio_Limits cap, used;
  // The most bytes of the pool's free room that a literal run or a packed proc took at once.
  uint32_t scratchMost;
  // Where in the main source it stopped because a table filled; 0 if elsewhere.
  uint32_t stoppedAt;
  uint32_t checked; // how many numbers the compile after it compared with it
  char differs[96]; // the first that wasn't the same, which is the compile's error
  int differsProc; // and its proc, or -1 for the whole program
} rio_Survey;
#ifndef rio_NO_COMPILER
void rio_setSurvey(rio_Vm *vm, rio_Survey *survey); // NULL: none
#endif

#ifndef rio_NO_COMPILER
rio_Limits rio_limitsFor(uint32_t bytes); // limits whose tables fill about 60% of `bytes`
// The scratch bytes those tables take. The strings need more.
uint32_t rio_limitsSize(const rio_Limits *lim);
// Compiles with the compiler's working memory laid over the part of mem that stays zero until the
// program runs; the limits are scaled to mem. The source can be in mem too, at its top, where a
// host with no other room can read a file. The compiler's memory then ends below it, and compiling
// needs the source, the compiler's tables, the constants and the strings to fit in mem together.
// The source's memory is the program's once compiling is done.
int rio_compile(rio_Vm *vm, const char *src, uint32_t len);
// Each compile from now on fills in *usage. One that fails fills it in as far as it got, with the
// running part 0. rio_init forgets it.
void rio_trackUsage(rio_Vm *vm, rio_Usage *usage);
// Writes usage as lines of text for people into out (cap bytes, 0-terminated). Returns the length.
int rio_usageText(const rio_Usage *u, char *out, int cap);
// The same as rio_compile, with the compiler's working memory in a separate buffer that stays
// valid afterwards, as rio_aot needs. The limits are scaled to the buffer.
int rio_compileScratch(rio_Vm *vm, const char *src, uint32_t len, void *scratch, uint32_t size);
// Either of the above with explicit limits: scratch NULL lays the compiler over mem, and lim NULL
// scales them.
int rio_compileWith(
  rio_Vm *vm, const char *src, uint32_t len, void *scratch, uint32_t size, const rio_Limits *lim
);
// As rio_compile, with the main source read a part at a time, from a file say, through read. It
// needn't be in memory whole, nor need any source a loader gives this way (see rio_Source). The
// compiler reads through a window of its own of rio_setSourceWindow's bytes, 2048 by default, set
// before compiling. A name, a number, or one line of a type method's declaration has to fit in
// half of it. The window comes out of the string pool, only when compiling reads this way: with
// rio_compileStream, or with rio_setSourceWindow set for a loader's sources read so while the main
// one is in memory. For a REPL, set it before rio_replBegin, which sets the window aside as it
// starts.
int rio_compileStream(rio_Vm *vm, rio_SourceFn read, void *userData);
void rio_setSourceWindow(rio_Vm *vm, uint32_t bytes);
// A check compiles a source for what it says, not to run it: its first error, if any (see
// rio_error and rio_errorInfo), and what it declares, in scratch's tables, for rio_complete in an
// editor or a language server.
//
// The program gets no memory: mem holds only the constants, 4 bytes each, and a few KB is plenty.
// So a small vm checks a big program. The code is kept a top-level statement at a time, so scratch
// needs room for the biggest. The tables share scratch, each grown as it fills: the statement that
// filled it is read again, and the rest of the program is read once. So a check that fits in a room
// fits in any bigger one, and one that doesn't fails at once, out of compiler memory, as with too
// many constants for mem.
//
// The source is src (len bytes), or read a part at a time through read, with src NULL. Imports come
// through the loader, as for compiling. An editor checks its text up to the start of the cursor's
// line: the error there, such as a missing 'end', is expected, and the blocks open at that point,
// among them a proc's parameters and locals, stay in the tables. Then rio_complete takes the text
// from there, the cursor's line up to the cursor: the rest is in the tables, in scope or not, as it
// should be.
//
// Returns 0 for no error, or -1; or rio_CHECK_STOPPED if rio_setCheckStop's stop said so. Either
// way the vm isn't left ready to run.
int rio_check(
  rio_Vm *vm, const char *src, uint32_t len, rio_SourceFn read, void *readData, void *scratch,
  uint32_t size
);
// Stopping a check, for an editor whose user has pressed a key. The checks after this call ask
// stop(vm) every so often, every 256 tokens read, which is a few milliseconds on a microcontroller.
// Once it says 1, the check ends there, as an error would end it, and returns rio_CHECK_STOPPED:
// there is no error (rio_error says nothing), nothing is found, and there are no tables, so
// rio_complete offers only the text's own names. The vm and the scratch can be used again at once.
// Nothing is left of the check, so the same check, done again, finds what it would have. The
// editor checks again later, from the start, once its user pauses. stop: 0 for none.
#define rio_CHECK_STOPPED 1
void rio_setCheckStop(rio_Vm *vm, int (*stop)(rio_Vm *vm));
// With on set, the checks after this call take the main source as declarations only, as
// rio_Source's declsOnly does for a loaded file. This is for an editor whose file being edited is
// a part, not the main source. Its own private procs are kept, since its parts use them.
void rio_checkMainDeclsOnly(rio_Vm *vm, int on);
#endif

// ------------------------------------------------------------------ running

int rio_run(rio_Vm *vm); // runs the top-level code
int rio_findProc(rio_Vm *vm, const char *name); // -1 if missing
// The parameters: consecutive words, in the order they're declared. One over 16 words is its
// address (see docs/spec/host.md).
rio_Val *rio_procArgs(rio_Vm *vm, int proc);
// The result. For a result over 16 words, this is the word that says where it goes.
rio_Val *rio_procResult(rio_Vm *vm, int proc);
int rio_call(rio_Vm *vm, int proc);
// The instruction at pc, in the 8-byte form, with its operands as the interpreter runs them: a
// proc's slots counted from its frame. pcs count 4-byte units, from 0 to vm->codeLen. Returns how
// many units the instruction takes, its data word included, so pc + that is the next one; 0 past
// the end.
uint32_t rio_instrAt(const rio_Vm *vm, uint32_t pc, rio_Instr *out);
void *rio_findGlobal(rio_Vm *vm, const char *name); // address of a global variable, or NULL
// The bytes of a String, Blob or slice value.
void *rio_sliceBytes(rio_Vm *vm, const rio_Val *slice);
// A struct argument to a host proc, a sig's {...} with its layout, is 2 words: where it is, and
// its size. rio_getStruct copies it into out, a C struct of size bytes as rio_hostHeader writes
// them, with zeros past the struct it's given, which comes from an image made when the struct had
// fewer fields at its end. A String or Blob in it is a rio_View, and rio_viewBytes gives its
// bytes. A &T parameter (&i, &f, &{...}) is the same 2 words, for the caller's place:
// rio_putStruct writes it, no more of in than the place holds.
typedef struct { uint32_t at, len; } rio_View;
void rio_getStruct(rio_Vm *vm, const rio_Val *arg, void *out, uint32_t size);
void rio_putStruct(rio_Vm *vm, const rio_Val *arg, const void *in, uint32_t size);
void *rio_viewBytes(rio_Vm *vm, rio_View v);
void rio_trap(rio_Vm *vm, const char *message); // call from a host function to stop with an error
// Breaks into a running script. It is safe to call from a signal handler, an interrupt or another
// core. The script stops at its next loop iteration with the runtime error "interrupted".
void rio_interrupt(rio_Vm *vm);

// ------------------------------------------------------------------ REPL

#ifndef rio_NO_COMPILER
// Compiling and running code a piece at a time: globals, procs, types and methods carry over. The
// compiler keeps its state in scratch for the whole session. A bare expression prints its value.
enum { rio_ReplResult_error = -1, rio_ReplResult_ok = 0, rio_ReplResult_more = 1 };
int rio_replBegin(rio_Vm *vm, void *scratch, uint32_t size, const rio_Limits *lim);
// Returns ok if the piece ran, or error (see rio_error): a compile error leaves the session as it
// was. more: the input is unfinished, with a block or bracket still open, so call again with the
// same text plus more appended.
int rio_replEval(rio_Vm *vm, const char *src, uint32_t len);
// For typing an unfinished input. rio_replIndent: the steps to indent its next line, one for each
// block or bracket still open. rio_replOutdent: whether a line starting with this word belongs a
// step out, as end, else and case do.
int rio_replIndent(const char *src, uint32_t len);
int rio_replOutdent(const char *word, uint32_t len);
// The kinds of names completing offers, as a language server has them: keyword, variable,
// constant, struct, function, method, field, module and enum member.
enum {
  rio_Item_keyword, rio_Item_var, rio_Item_const, rio_Item_type, rio_Item_proc, rio_Item_method,
  rio_Item_field, rio_Item_module, rio_Item_value,
};
typedef void (*rio_CompleteFn)(
  void *userData, const char *name, int nameLen, int kind, const char *detail, int detailLen
);
// Passes the names that fit at the cursor to fn, each starting with the word before the cursor:
// its name, its kind (rio_Item_*), and its detail, which is its type, a proc's signature, or "".
// at is the cursor's place in text, which is the input so far or an editor's whole text.
//
// After x., Type. or module., the names are x's fields and methods (its kind's built-in ones too),
// an enum's values and a type's static procs, or a module's exported names. Elsewhere they are
// Rio's words that fit there (a statement's, an expression's, a type's, or after a value: and,
// or, is ...), the names in scope, and names the text declares that aren't compiled yet, such as
// an unfinished input's or a proc's parameters. Names and types come from what vm's compiler has,
// as in a REPL session. vm may be 0, for just the text and the words. Returns where the word being
// completed starts in text.
int rio_complete(rio_Vm *vm, const char *text, uint32_t at, rio_CompleteFn fn, void *userData);
// Looks up the name that ends at at in text, exactly, as for rio_complete, with a check's text
// from where it was cut. Passes what it is (rio_complete's kind and detail) and where it is
// declared to fn, for an editor's hover and go to definition. file: the file as the loader named
// it, or 0 for the main source or none, as for a builtin. line: from 1, or 0 when not known.
// textAt: where in text, for a name the text declares, or -1. More than one can come, as for a
// name that is two things, such as a type and a module; the first is the one in scope.
typedef void (*rio_LookupFn)(
  void *userData, const char *name, int nameLen, int kind, const char *detail, int detailLen,
  const char *file, int line, int textAt
);
int rio_lookupAt(rio_Vm *vm, const char *text, uint32_t at, rio_LookupFn fn, void *userData);
// References: every place that names one declaration, found by one check of the whole program,
// with no file taken as declarations only and none cut, for an editor's find references and
// rename. The host holds it all, in a rio_Refs; the compiler keeps no list. Each place goes to fn
// as the check resolves it, as names are in scope there: a local, a parameter, a field by its
// struct's type, an enum's value, a proc, type, constant or method, a module's name, or a name
// imported or given another with as.
//
// index counts the places in the check, from 0. A check read again, a table having grown, tells
// them again from 0, the same, and found is how many once it ends. file is as rio_lookupAt's (0:
// the main source), at the place in it as a byte offset, line and col (from 1) where it starts,
// and len its length. how: what renaming does there.
enum {
  rio_Ref_name, // a use of the name: renamed
  rio_Ref_declaration, // the declaration's own name: renamed
  // A module imported under its path's last name (import a.b): that's its file's name, not
  // renamed.
  rio_Ref_path,
  rio_Ref_newIs, // a field a value stands for ({x}, {a.x}): "new = " goes at at (len 0)
  rio_Ref_isNew, // a name standing for a field ({x}): " = new" goes at at, its end (len 0)
  rio_Ref_newAs, // a field destructured into a name of its own ({x} := p): "new as " goes at at
  rio_Ref_asNew, // a name declared from a field so ({x} := p): " as new" goes at at, its end
  // A field a path stands for, whose own last name is renamed ({a.x}): "old = " goes at at.
  rio_Ref_oldIs,
};
typedef void (*rio_RefFn)(
  void *userData, int index, const char *file, uint32_t at, int line, int col, int len, int how
);
// A place in a file: a byte offset, and its line and column.
typedef struct {
  uint32_t at;
  int32_t line, col;
} rio_RefPos;
typedef struct rio_Refs {
  // The declaration: its file, a rio_Module's index with 1 the main source, and its line.
  int file, line;
  int kind; // what it is: rio_Item_*, or -1 when not known
  int nameLen;
  char name[64];
  rio_RefFn fn;
  void *userData;
  int found; // how many places the last check found, or -1 if it didn't end
  // Whether an error's recovery skipped a token named as it is, or the declaration of one: then
  // some places aren't known, and found stays -1.
  int missed;
  // The check's own state as it reads, kept here in the host's memory so that the compiler's room
  // is as it was:
  //   pending: tokens named as the declaration is, on its line, not resolved yet; once it is
  //            declared, one of them is its own name
  //   held: the last place found, held back, since a value standing for its field may change what
  //         renaming does there; heldFile, heldLen and heldHow: its file, length and how; heldOn:
  //         whether one is held
  //   declHow: what a declaration being made does (rio_Ref_*, 0: as usual)
  //   count: how many places found
  //   lastName, punStart: where the last name read starts, and the value standing for a field
  rio_RefPos pending[4], held, lastName, punStart;
  int pendingCount, heldFile, heldLen, heldHow, heldOn, declHow, count;
} rio_Refs;
// Finds the declaration of the name ending at at in text, after a check cut at its line, and puts
// it in refs. text is as rio_lookupAt's, from where the open blocks start, and textLine is its line
// in the file the check was cut in. Returns 1; or 2 when it isn't one the check knows, so refs
// names whatever is declared on its line with that name, such as a field while its struct is being
// declared, the struct not compiled yet (a check cut further on may know it); or 0 for no name, or
// a builtin's.
int rio_refsTarget(rio_Vm *vm, const char *text, uint32_t at, int textLine, rio_Refs *refs);
// The declaration's file, as rio_lookupAt names it (0: the main source), from the same check.
const char *rio_refsFile(rio_Vm *vm, const rio_Refs *refs);
// The checks after this call find refs's places; refs 0 for none. The check stops as any check does
// (see rio_setCheckStop).
void rio_setReferences(rio_Vm *vm, rio_Refs *refs);
#endif

// ------------------------------------------------------------------ errors

const char *rio_error(rio_Vm *vm); // "line:col: message", or "line: runtime error: message"
// The error in parts, for editors. line and col count from 1, with 0 for unknown. len is the width
// of the offending token, 0 for unknown. msg is the message without the position. file is NULL for
// the main source.
enum { rio_ErrorKind_none, rio_ErrorKind_compile, rio_ErrorKind_runtime };
typedef struct {
  int kind, line, col, len;
  const char *msg, *file;
} rio_Error;
rio_Error rio_errorInfo(rio_Vm *vm);
// Every compile error, for a host that shows them all, such as rio lsp or the command line. With
// fn set, a compile goes on after an error in a top-level statement of the main source, from the
// next line that starts at column 1, and fn gets each error as it's found; e's text lasts only for
// the call. The compile still fails, with the first error as rio_error. An "undefined name" for
// something whose own declaration failed isn't reported.
typedef void (*rio_ErrorFn)(void *userData, rio_Error e);
void rio_setErrorFn(rio_Vm *vm, rio_ErrorFn fn, void *userData);
int rio_pcLine(rio_Vm *vm, uint32_t pc); // the source line of a bytecode position (0: unknown)

// ------------------------------------------------------------------ native code

// Native procs (name :: native proc) as machine code (jit.c), on ARM with Thumb-2, such as the
// RP2350's Cortex-M33 (see docs/guide/native.md). Called once after rio_init, rio_jit makes every
// compile from then on turn each native proc into machine code as part of compiling. Its body is
// never kept as bytecode: all that's left of it in the code is its entry, an instruction that runs
// the machine code. The machine code goes in mem, at the end of the program's tables, so mem must
// be memory the processor can run code from, such as SRAM on the RP2350. An image keeps it, for
// this build of Rio only. A native proc that can't be made machine code is a compile error, with
// its line. Returns 0, or -1 where there's no native code: on any other machine, native procs
// compile to bytecode, checked by the same rules. Not for a REPL's pieces, which stay bytecode.
typedef uint32_t (*rio_JitFn)(rio_Val *slots, rio_Vm *vm);
int rio_jit(rio_Vm *vm);
// As rio_jit, on any machine, to measure a program's room: every compile from then on makes its
// native procs' Thumb-2 machine code as the board's does, so its memory (rio_Usage, and whether it
// fits) is as it is there. Where there's no machine code to run, a program that has some can't
// run: rio_run and rio_call fail, and it isn't saved as an image. Compile it again, without this,
// to run it. On ARM with Thumb-2, this is rio_jit itself. Returns 0.
int rio_jitMeasure(rio_Vm *vm);
int rio_jitOp(rio_Val *slots, rio_Vm *vm, const rio_Instr *ip); // for native code: 1 if it failed
#ifdef rio_METER
// Metering, in a build with rio_METER, for a host that estimates another machine's speed, as Rinc
// does the board's. Each instruction the interpreter runs adds 1 to counts[op], or to
// counts[256 + op] in code the JIT would compile on Thumb-2. native, from rio_jitPlan, holds a byte
// for each of vm->codeLen code units, or is NULL for none. counts has 512 entries; it is the
// host's, and must stay valid until metering stops. NULL counts stops it.
void rio_meter(rio_Vm *vm, uint64_t *counts, const uint8_t *native);
// Which code units Thumb-2's JIT would compile: rio_jit's choice of loops and procs, made here on
// any machine. Sets native[unit] to 1 for those; native has room for vm->codeLen. Returns how many
// loops and procs, or -1 for no memory.
int rio_jitPlan(rio_Vm *vm, uint8_t *native);
#endif

// ------------------------------------------------------------------ private: the vm's layout

// Hosts allocate rio_Vm themselves, so its layout is here, but nothing in it is part of the API.
// Fields named ...At are byte offsets into mem.

// A proc at run time: its entry pc and the end of its code, its frame's slots [frameStart,
// frameEnd), its parameters in [frameStart, paramsEnd), and its result slots.
typedef struct {
  uint16_t entry, end, frameStart, frameEnd, paramsEnd, result;
  uint8_t resultWords;
  uint8_t native; // declared native (name :: native proc): the JIT makes it machine code
} rio_Proc;

// A registered host proc. argWords and resultWords come from its sig. declared: while compiling, a
// host declaration, or a host module made from the registrations, has bound it. pad: in a loaded
// image made when the proc had fewer parameters, how many more words it takes now, passed as
// zeros.
typedef struct {
  const char *name, *sig;
  rio_FfiFn fn;
  uint8_t argWords, resultWords, declared, pad;
} rio_Ffi;

typedef struct {
  const char *name, *value;
} rio_Define;

struct rio_Compiler;

struct rio_Vm {
  // Set by rio_interrupt. It, trapped, the bounds below and ffi come first because native code
  // reads and writes them in the vm, at the same places on every machine; jit.c relies on their
  // sizes too.
  volatile int interrupted;
  int trapped;
  // An index out of bounds in native code, and the length it was checked against, for its error.
  uint32_t boundsIndex, boundsLength;
  rio_Ffi ffi[rio_MAX_FFI];
  uint8_t *mem;
  uint32_t memSize;
  uint32_t top; // tables, strings and big arrays fill [top, memSize), growing down
  uint32_t constCount; // the constants used, in words from 0; word 0 is always 0
  uint32_t constCap; // the words kept for constants; the slots start here
  uint32_t callStackAt; // the return stack
  // Memory nothing uses runs from here to top, past the slots and the native code. 0: unknown, as
  // in a REPL.
  uint32_t freeAt;
  uint32_t exportsAt, exportCount; // the names the host can look up
  uint32_t linesAt, linesSize; // the packed pc-to-line table
  // Where the last line lookup stopped, so lookups in pc order take one pass.
  uint32_t lineCachePos, lineCachePc, lineCacheLine;
  int errorKind, errorLine, errorCol, errorLen, errorMsgAt; // errorMsgAt: in errorText
  const char *errorFile;
  rio_LoadFn loader;
  void *loaderData;
  uint32_t sourceWindow; // rio_setSourceWindow's bytes, 0 for the default
  // A table that fills up within the survey's numbers may be read again with more room. Then
  // that isn't reported, and it stops the survey.
  int retryAllowed, retryQuiet;
  // The check's references told so far: a statement read again, its tables grown, tells them
  // only once.
  uint32_t refsSaid;
  // rio_Usage's: this compile's or check's reads of the program, and statements read again.
  uint32_t reads, again;
  // The procs the survey reached, which the compile writes, a bit for each. They are at the top of
  // the compile's room, which ends below them (see rio_layoutProgram). 0: no survey.
  uint8_t *written;
  uint32_t unwritten; // and the instructions the rest would have had, for rio_Usage
  uint32_t modulesAt, moduleCount; // the code ranges of modules, for naming files in errors
  rio_Instr *code; // where the code is now: in mem, or the host's buffer
  uint32_t codeCap, codeLen;
  uint32_t framedAt; // the code before this, in units, is in the run form (see rio_codeFrames)
  int framedProcs; // and the procs before this
  rio_Instr *hostCode; // the host's code buffer, or NULL when the code lives in mem
  uint32_t hostCodeCap;
  rio_LogFn logFn;
  void *logData;
  rio_ErrorFn errorFn; // rio_setErrorFn's
  void *errorData;
  int logLen, ready, procCount, ffiCount, defineCount, inRepl, running;
  uint8_t checking; // compiling for rio_check, not to run
  // A check keeps imported modules' private procs: rio_compileText's, when one is used though
  // skipped.
  uint8_t keepPrivate;
  uint8_t mainDeclsOnly; // rio_checkMainDeclsOnly's
  uint8_t stopped; // this check was stopped (see rio_setCheckStop)
  int (*checkStop)(rio_Vm *vm); // rio_setCheckStop's
  struct rio_Refs *refs; // rio_setReferences's
  rio_Define defines[rio_MAX_DEFINES];
  const char *autoImports[rio_MAX_AUTO_IMPORTS];
  int autoImportCount;
  struct {
    const char *name, *src;
    uint32_t len, hash;
  } sources[rio_MAX_SOURCES]; // rio_addSource's
  int sourceCount;
  uint32_t sourcesUsed; // while compiling: which of them the program took, as bits
  // Compiling for rio_hostHeader: a host proc the host lacks is only recorded.
  int hostHeader;
  // Only while compiling, or after rio_compileScratch, and in a REPL.
  struct rio_Compiler *compiler;
  // Where that compile's room starts, with its tables in it. Its header is there too, unless it is
  // a 64-bit host's with rio_COMPILER_ROOM set: then it is in the vm. A host lending the room can
  // tell from this that the room is still the compile's.
  uint8_t *compilerRoom;
  rio_Usage *usage; // rio_trackUsage's
  rio_Survey *survey; // rio_setSurvey's
  rio_Proc *procs; // one for each proc, in mem next to the strings
#ifdef rio_METER
  // rio_meter's: each instruction run counted by op, plus 256 in code the JIT would compile.
  uint64_t *meter;
  // For each code unit, 1 if it is in code the JIT would compile (rio_jitPlan), or NULL.
  const uint8_t *meterNative;
#endif
  // This compile's procs are packed as they end (see plans/packed-procs.md), because its code ran
  // out of room without. It is here, beside native and measuring, so the three take one word: the
  // room of the refs pointer, which a board's RAM is short of.
  uint8_t packProcs;
  uint8_t native; // rio_jit: native procs are compiled to machine code
  uint8_t measuring; // rio_jitMeasure, where there's no machine code: made only to be measured
  // The native procs' machine code in mem (0: none), after the modules' table: a word for each
  // one's entry, counted from jitAt, then the code. rio_Op_jit's a says which.
  uint32_t jitAt, jitEnd;
  char logBuf[rio_LOG_BUF_SIZE];
  char errorText[rio_ERROR_BUF_SIZE];
#if rio_COMPILER_ROOM && UINTPTR_MAX > 0xFFFFFFFFu
  // A 64-bit host's compiler header, with rio_COMPILER_ROOM set. With its pointers it is bigger
  // than the room a compile keeps for it, at most twice that.
  uint64_t compilerHeader[rio_COMPILER_ROOM / 4];
#endif
};

#endif
