// compiler.h - the compiler's state, and the functions its files share.
//
// The compiler reads the source once, without recursion: expressions go through explicit stacks
// of values and operators (shunting-yard), blocks through a block stack, and imported files
// through a stack of places to resume. All of its state lives in one scratch buffer, rio_Compiler
// followed by the tables it points into. By default that buffer is laid over the part of script
// memory that stays zero until the program runs.
//
// Errors don't jump. rio_fail records the first one and makes the rest of the source read as its
// end, so every loop that reads tokens finishes. rio_FAIL returns from the function at once with a
// harmless value. Callers carry on with it, and anything they still do is thrown away.
#ifndef rio_COMPILER_H
#define rio_COMPILER_H
#include "internal.h"
#ifndef rio_NO_COMPILER

// ------------------------------------------------------------------ tokens

typedef enum {
  rio_Tok_eof = 256, rio_Tok_id, rio_Tok_int, rio_Tok_float, rio_Tok_string,
  // Keywords, in the order of the lexer's table.
  rio_Tok_proc, rio_Tok_struct, rio_Tok_if, rio_Tok_else, rio_Tok_for, rio_Tok_in, rio_Tok_end,
  rio_Tok_return, rio_Tok_break, rio_Tok_continue, rio_Tok_import, rio_Tok_include, rio_Tok_enum,
  rio_Tok_union, rio_Tok_switch, rio_Tok_case, rio_Tok_is, rio_Tok_nil, rio_Tok_and, rio_Tok_or,
  rio_Tok_not, rio_Tok_do,
  // Operators of more than one character. A one-character operator's kind is the character itself.
  rio_Tok_colonColon,  // ::
  rio_Tok_colonEq,     // :=
  rio_Tok_eqEq,        // ==
  rio_Tok_notEq,       // !=
  rio_Tok_lessEq,      // <=
  rio_Tok_greaterEq,   // >=
  rio_Tok_shiftLeft,   // <<
  rio_Tok_shiftRight,  // >>
  rio_Tok_shiftRightU, // >>>, unsigned
  rio_Tok_arrow,       // ->
  rio_Tok_rangeExcl,   // ..<
  rio_Tok_rangeIncl,   // ..=
  rio_Tok_opAssign,    // +=, -= and so on: op is the operator
} rio_TokKind;

typedef struct {
  int kind; // a rio_TokKind, or a single character
  int line, col;
  int width; // in the source, quotes included
  int len; // of text
  int op; // for rio_Tok_opAssign: the operator ('+', rio_Tok_shiftLeft, ...)
  uint32_t at; // where it starts in its file, as a byte offset
  const char *text; // a string's: its bytes, escapes done, in the pool at val.u
  rio_Val val; // a number's value
  uint8_t newline; // the first token on its line
} rio_Token;

// The messages that mean "unfinished" to the REPL when the source ends.
extern const char rio_msgMissingEnd[], rio_msgUnclosedBracket[], rio_msgExpectedExpr[],
  rio_msgOptionalLast[];

// ------------------------------------------------------------------ tables

// A type. Some fields mean more than their names say, by kind:
//   array   an [Enum]T array keeps its enum in firstField.
//   struct  a class's count is 1 + the module that declared it; 0 for a plain struct. elem is a
//           generic struct's template.
//   enum    its values are fields (see rio_enumValue: 0, 1, 2 ... as listed). elem is the first
//           constant of their names' (address, length) string pairs, for log and print.
//   union   each type it lists is a field, with type rio_TypeId_void and offset 4 for nil. A
//           maybe, ?T, is a union of nil and T, with T in elem; elem is 0 for other unions.
//   proc    the parameter types are fields, offset 1 marking a &T parameter, which only a host
//           proc's declaration has. elem is the result, rio_TypeId_void for none. count is how
//           many of the last parameters are optional (name?: T).
typedef struct {
  uint8_t kind; // rio_TypeKind
  uint8_t hasRefs; // holds slices or strings somewhere, so it must be global
  uint16_t elem, firstField, fieldCount;
  uint32_t count; // for arrays and builders: the number of elements
  uint32_t size; // in bytes
} rio_Type;

typedef struct {
  uint16_t name, nameLen; // name: an offset in the compiler's names
  uint16_t type, offset; // an enum value's 32 bits are split over these: high, low
  // A bitfield, when bits isn't 0: Int(bits), from bit bitAt of the word at offset.
  uint8_t bitAt;
  int8_t bits;
  // Where it's declared, in its struct's or enum's file, for an editor. 0: not known.
  uint16_t line;
} rio_Field;

typedef struct {
  uint16_t name, nameLen;
  uint16_t type;
  uint16_t module; // where it's defined; 0 for built in, visible everywhere
  uint8_t kind : 7; // rio_SymKind
  uint8_t exported : 1; // name*
  // Where it's declared, for an editor: its file, a rio_Module's index, 255 for past them,
  uint8_t file;
  uint16_t line; // and its line, 0 when not known
  int32_t value; // by kind: see rio_SymKind
} rio_Symbol;

// A source file: a module, or a part included into one. Index 0 stands for the built-in names and
// 1 for the main source; files start at 2. key, dir and file are offsets in the names.
enum { rio_ModuleState_compiling = 1, rio_ModuleState_done = 2 };
typedef struct {
  uint16_t key, keyLen; // the path the loader was asked for
  uint16_t dir, dirLen; // where its own local imports and includes start
  uint16_t file; // a 0-terminated name for error messages
  uint16_t codeStart, codeEnd;
  // The procs it declared. Packed procs: their code's range, at the end.
  uint16_t procFrom, procTo;
  uint8_t isPackage, state, isInclude;
  uint8_t declsOnly; // a check takes only its declarations (rio_Source's declsOnly)
  uint8_t endsCheck; // a check ends with it (rio_Source's endsCheck)
} rio_Module;

// A file's text, to read: all of it in memory (src), or a part at a time (read, into the window).
typedef struct {
  const char *src;
  uint32_t len;
  rio_SourceFn read;
  void *readData;
} rio_Text;

// Where to resume the file that imported or included another. For an import, its import
// statement runs again, and this time just binds names. For an include, compiling continues after
// it.
typedef struct {
  rio_Text text;
  uint32_t at, lineAt; // where in it, and where that line starts, as byte offsets
  int line, module, file, isInclude;
  // 1 + which of vm->autoImports this file is, from the loader's source; else 0.
  int autoImport;
} rio_Resume;

// A proc while compiling. Its frame's slots are [frameStart, frameEnd). shared: the frame lives in
// the area that procs which never run at the same time share, at [sharedStart, sharedEnd), past the
// frames of everything it calls. depth: its longest chain of calls (see compile.c).
typedef struct {
  uint16_t entry, end, resultType, firstParam, paramCount, frameStart, frameEnd, sharedStart,
    sharedEnd, depth;
  uint32_t resultAt;
  uint32_t bigBytes; // the bytes of its locals stored apart, those over 16 words
  uint32_t bigTop; // its big locals are below this
  // 1 when its end has been compiled, so a call to it isn't recursion. 2 once compiling is done,
  // if nothing can call it: then its code is dropped (rio_dropUnused).
  uint8_t defined;
  uint8_t selfByRef; // a method on a struct: self is the receiver's address
  uint8_t isStatic; // T.name :: static proc: on its type, with no self, called as T.name()
  uint8_t shared;
  // It calls through a proc value, itself or through procs it calls, so it can't be a proc value:
  // that could recurse.
  uint8_t callsValues : 1;
  // It may change a by-address parameter (see rio_noteChange), so its callers copy what they pass
  // it.
  uint8_t changesParams : 1;
  // name :: native proc: it must be native code (rio_nativeWhyNot checks it as it ends).
  uint8_t wantsNative : 1;
  // Packed as it ended, its code in the store (see plans/packed-procs.md). Until the end lays it
  // out, entry is where its record's top is, in 8s down from the store's top.
  uint8_t packed : 1;
  // A native proc whose body is held out of the code (rio_holdNative): its code is its entry.
  uint8_t heldNative : 1;
  // Bit 1: it is used as a proc value. Bit 2: it is declared a callback (name :: callback proc),
  // so it may be.
  uint8_t usedAsValue;
  // How many of its last parameters are optional (name?: T). Left out, they're zero.
  uint16_t optional;
  // A generic proc, proc[T, U](...): its type parameters, types firstTypeParam on. Each is a hidden
  // last parameter, the address of a constant holding T's size, its descriptor or 0, and T's size
  // is loaded into a slot from sizeSlots on at the proc's start.
  uint8_t typeParams;
  // The type parameters it copies into memory it was given, bit j for each: a T holding views
  // can't go there.
  uint8_t viewTypes;
  uint16_t firstTypeParam, sizeSlots;
  // A generic struct's method: self's type, the struct filled in with the first Ts.
  uint16_t selfType;
} rio_ProcDef;

// A native proc's body, held in compiler.nativeBodies. After this record come its instrs
// instructions, with jumps counted from its start, and its lines line entries, (pc from its start,
// line), the last first.
typedef struct {
  uint16_t proc, native, instrs, lines, firstLine, pad;
} rio_NativeBody;

typedef struct {
  uint16_t type;
  // A &T parameter's T, type then being the address word. A host proc's &{...} before it's
  // declared: rio_REF_LAYOUT.
  uint16_t refType;
  uint32_t addr;
} rio_Param;
#define rio_REF_LAYOUT 0xFFFFu

typedef struct {
  // optional: how many of the last parameters are optional, as declared (name?: T).
  uint16_t resultType, firstParam, paramCount, optional;
  // A struct or union result, a sig's >{...} or >Union{...}: where its layout starts in the sig,
  // + 1; 0 for none. The call passes where the result goes first, in 2 words.
  uint16_t resultLayout;
} rio_FfiDef;

// ------------------------------------------------------------------ expressions

// The kinds of expression values. The order matters: values first, then things that aren't.
typedef enum {
  rio_ExprKind_const, // a constant: value is the value
  // Stored at a fixed address, value. Slots too: a slot's address is 4 times its number.
  rio_ExprKind_static,
  rio_ExprKind_indirect, // stored at the address held in slot value, plus offset
  rio_ExprKind_void, // no value
  rio_ExprKind_proc, // a proc; value says which
  rio_ExprKind_ffi,
  rio_ExprKind_builtin,
  rio_ExprKind_type,
  rio_ExprKind_sliceEnd, // the left-out end of xs[a..], and of xs[]
  rio_ExprKind_module,
} rio_ExprKind;

// rio_Expr's access: why a value can't be assigned. 0: it can.
enum {
  rio_Access_readOnly = 1,
  rio_Access_boundMethod = 2, // a method, with its receiver just below on the value stack
  rio_Access_ref = 4, // &place, not yet given to a & parameter or to name := &place
  rio_Access_narrowed = 8, // a narrowed union's copy
  // A literal of constants, kept with them, together with readOnly: a computed value, not a place.
  rio_Access_literal = 16,
};

typedef struct {
  uint8_t kind; // rio_ExprKind
  uint8_t access;
  uint16_t type;
  // The first free slot before its temporaries: freeing them goes back there.
  uint16_t tempStart;
  // A view of the current proc's own memory. Read through a reference, its place is that memory,
  // or may hold such views.
  uint16_t localView : 1;
  // A view that came in through a parameter of the current proc, from its caller. Read through a
  // reference, its place came in so.
  uint16_t fromParam : 1;
  // A static field's place (x.name, with name: static String): what is stored there lasts.
  uint16_t staticField : 1;
  // A bitfield, when bits isn't 0: bits wide, from bit bitAt of the word here.
  uint16_t bitAt : 5;
  uint16_t bits : 5;
  uint16_t bitSigned : 1;
  // A place in a by-address parameter's memory, the current proc's, read through its slot. Views
  // of it are local, as views of a copy are, and changing it marks the proc (see
  // plans/big-values.md).
  uint16_t byAddr : 1;
  int32_t value; // by kind: see rio_ExprKind
  // For indirect: the bytes past the address. A const 0 with offset 1 is xs[..<b]'s left-out
  // start.
  int32_t offset;
} rio_Expr;

// A type before a literal that sizes it by its values, as rio_ExprKind_type's value: [_]T{...},
// []T{...}, and [N]{...}, whose type comes from its first value and whose N is in the type's
// offset.
enum { rio_Infer_count = 1, rio_Infer_slice, rio_Infer_type };

// The operator stack: operators waiting for their right side, and open brackets.
typedef enum {
  rio_Pending_binary, rio_Pending_unary, rio_Pending_and, rio_Pending_or, // operators
  rio_Pending_paren, rio_Pending_call, rio_Pending_index, rio_Pending_literal, // brackets
} rio_PendingKind;

// An entry on the operator stack. a, b and c by kind:
//   and, or   a: the jump over the right side. b: the result's slot. For and, c and argCount: the
//             symbols and name bytes before the left side's `x is T` tests narrowed x for the
//             right side.
//   index     a: 1 once a ':' made it a slice.
//   call      a: the callee's rio_ExprKind: proc, static for a proc value, ffi or builtin.
//             b: which: the proc, the slot holding the proc value, the host function, or the
//             rio_Builtin.
//             c: a proc value's type. For a host function: the argument words placed so far, with
//             punAt past the slots kept when there is a struct argument (see rio_ffiRoom). For
//             fromInt and has: the enum. For format: the byte builder's slots. For offsetOf and
//             bitOffsetOf: the field path's bit offset + 1.
//   literal   a: the field being filled in; -1 when punned, decided by its value, and -2 for ...x,
//             all of them. b: the struct type. c: the struct's address.
//             op 1: an array or builder literal instead. b is its type, and its values go in
//             order, argCount of them so far, or by name, with punAt 2 and a the element named.
//             op 2, [_]T{...}, and op 3, []T{...}: a literal sized by its values, growing as they
//             come. b is the element type, -1 until the first value gives it.
typedef struct {
  uint8_t kind, prec;
  int16_t op; // for binary and unary: the operator token
  // For a literal: it started as a copy, {...x, ...}, so fields left out aren't zeroed.
  uint8_t spread;
  int32_t a, b, c;
  int32_t argCount; // for call and literal: the arguments done so far
  // For a literal: where a value standing for its field starts in the source, as in {x}. For an
  // array's: 1 when its values are in order, 2 when they are named (.name = value).
  int32_t punAt;
  // For a call, literal or bracket: where its current item (an argument, a field's value) starts,
  // line 0 until its first token; see rio_Compiler's item.
  int32_t itemLine;
  uint16_t itemCol, itemWidth;
  // The value stack's height when this was pushed: a call's arguments start there.
  uint16_t valueBase;
  uint16_t freeAtStart; // the first free slot when this was pushed
  // For a literal: which of its first 64 fields have values. For format and print: the slot of
  // the byte builder's old length, with the ok flag after it, and for format, shifted up 32, the
  // slot holding its settings' address.
  uint64_t fieldsSet;
} rio_PendingOp;

// ------------------------------------------------------------------ blocks

// Loops come last: break and continue look for a kind >= rio_Block_loop.
typedef enum {
  rio_Block_proc, rio_Block_if, rio_Block_else, rio_Block_switch, rio_Block_do, rio_Block_loop,
  rio_Block_for, rio_Block_each, rio_Block_next,
} rio_BlockKind;

// What a block knows about reaching its end, for missing returns (see
// docs/spec/declarations.md#procs).
enum {
  rio_Flow_startUnreachable = 1, // the code before the block couldn't run
  rio_Flow_branchesEnd = 2, // every branch so far ended where the code can't run
  // For an if: it has an else. For a switch: one of its branches always runs.
  rio_Flow_complete = 4,
  rio_Flow_broken = 8, // for a loop: something breaks out of it
};
// An open block. a and b by kind:
//   proc     a: the jump over its body. b: the proc.
//   if/else  a: the jump to the next branch, when the condition is false. b: the jumps to the end.
//   loops    a: the pc of the top. For each and next with an index, b is the index's slot, else
//            rio_NONE.
//   switch   a: the slot of the union variable that cases narrow, or rio_NONE. b: 1 once a case
//            is seen, 2 once the else is.
typedef struct {
  uint8_t kind, flow;
  uint16_t symCount, nameBytes, liveSlots; // the scope to return to at its end
  uint16_t a, b;
  uint16_t breaks, continues; // jump lists, to the end and to the next iteration
  // For while: the condition's jump out. For switch: the last case's jump to the next one.
  uint16_t condJump;
  // For for: the slots. For each: the element pointer and the end. For switch: the subject's slot
  // and type.
  uint16_t counter, limit;
  // For switch: the scope each case starts from.
  uint16_t caseSymCount, caseNameBytes, caseLiveSlots;
  uint16_t switchIndex; // for switch: its row in switchCases
  uint16_t labelLen; // a loop's label (outer: for ...): its length, 0 for none
  // An if or switch as a value (x := if ...): its row in valueBlocks + 1, 0 for none.
  uint8_t value;
  // For an if: what its conditions being false say of union variables (if not x, if x == nil).
  // They are narrowed so in the branches after, and after the if, the first knownAfter of them,
  // 255 meaning not yet known. knownAt is as isTests' varAt. knownBefore is knownCount before the
  // current branch's condition.
  uint8_t knownCount;
  uint8_t knownBefore, knownAfter;
  uint8_t knownMember[3];
  int32_t knownAt[3];
  char label[24];
} rio_Block;

// An if or switch as a value (x := if ..., x = switch ..., return if ...): where each branch's
// value, its last line, goes, and what is known of the branches so far. dst: where it goes. For a
// declaration, the type is the first value's, if not written: dst.type is rio_TypeId_void until
// then.
typedef struct {
  rio_Expr dst;
  // A declaration's symbol, hidden with its nameLen 0 until the end, and its name's length.
  int sym, nameLen;
  uint8_t how; // rio_Value_*
  uint8_t given; // the branch being compiled has its value
  uint8_t local, fromParam; // for a view: what any value viewed
} rio_ValueBlock;
enum { rio_Value_place = 1, rio_Value_declare, rio_Value_return };

// Where compiling was when a literal opened, so what it did can be undone when its values all turn
// out to be constants (see rio_constLiteral).
typedef struct {
  uint32_t codeLen, constCount, freeSlot, slotHigh, poolCap, lineCount, lastLine, lastLinePc,
    exposedCount;
  // The most slots a literal in it took, undone or not: its undo, if it has one, counts them.
  uint32_t peak;
} rio_LiteralMark;

// ------------------------------------------------------------------ the compiler

typedef struct rio_Compiler {
  int failed; // a compile error happened: the rest of the source reads as its end
  // For going on after errors (rio_setErrorFn): the tokens an error stopped at, how many errors so
  // far, the first one, which is rio_error's at the end, and the names whose declarations failed.
  rio_Token failTok, failPeek;
  int errorsKept, firstErrorAt[5], failedNameCount;
  char firstError[rio_ERROR_BUF_SIZE], failedNames[8][32];
  int lexingNegative; // lexing a -D value that had a minus sign
  // Reading: the current file's text, src to srcEnd, which starts at srcAt in the file; where the
  // next token is read from, cursor; and where its line starts, lineAt. Then the token and the one
  // after it, and where the token before ended.
  rio_Text text;
  const char *src, *cursor, *srcEnd;
  uint32_t srcAt, lineAt;
  // For a text read a part at a time: it is read into the window, and the tokens read, tok and
  // peek after it, are copied out of it when it moves on, as are names kept through a statement
  // (rio_keep). All three are at the top of the pool, only when compiling reads a text this way
  // (see rio_carveWindow).
  char *window, *tokenCopy[2], *keep;
  uint32_t windowSize, carved;
  int textDone; // the text's end has been read
  int line, prevLine, prevCol, prevWidth;
  rio_Token tok, peek;
  // The value just read, an argument, a field's or a whole expression (rio_itemDone): where it
  // starts and how wide it is on that line, and the token after it. An error there about the value,
  // not the token, goes on the value (see rio_fail).
  struct {
    int line, col, width, afterLine, afterCol;
  } item;
  // Names kept through a statement (rio_keep makes copies, from a window, since its text moves
  // on). And for a value standing for its field, as in {a.x}: the last name read, and how many of
  // the tokens read weren't a path's.
  uint32_t keepUsed;
  char lastName[48];
  int lastNameLen, pathBreaks;
  // The pc-to-line table: (pc, line) entries growing down from lineTableTop, at the top of the
  // pool.
  uint32_t lineTableTop, lineCount, lastLine, lastLinePc, lineOverride;
  const char *failMessage; // the last compile error, to tell "unfinished" from "wrong"
  // Files: curFile is the one being read, and curModule the module whose names are in scope. An
  // included part shares its module's.
  rio_Module *modules;
  int moduleCount, curModule, curFile, resumeCount, exporting;
  // The statement before was a one-line case or else, so case, else or end comes next.
  int afterOneLine;
  int stmtLine; // the line the statement being compiled starts on: where its names are declared
  int stmtCol; // and its column
  uint32_t stmtAt; // and where it starts in its file, as a byte offset
  int autoSources[rio_MAX_AUTO_IMPORTS], autoSourceCount; // auto-imports the loader has sources for
  rio_Resume resume[rio_MAX_IMPORT_DEPTH];
  // Slots: liveSlots hold variables, temporaries start at freeSlot, and slotHigh is the most used.
  uint32_t freeSlot, liveSlots, slotHigh;
  // The pc of the last jump target: instructions aren't fused across it.
  uint32_t lastLabel;
  uint32_t poolUsed, poolCap; // the string pool
  uint32_t bigBytes; // the bytes of all big values
  // A big value that didn't fit: its bytes, and the room there was, for rio_Usage.
  uint32_t bigWanted, bigLeft;
  int curProc; // the proc being compiled, or -1
  int firstDefine; // the symbol of the first -D define
  int targetType; // the type the next rio_parseExpr should produce, or -1
  int symCount, typeCount, fieldCount, paramCount, nameBytes, blockCount, valueCount, opCount;
  rio_Limits limits; // the capacities of the tables below, all carved from scratch
  // The most of the shrinking tables used, for rio_Usage: symbols, nameBytes, blocks and
  // exprDepth.
  rio_Limits high;
  // The table that filled, if one did (rio_Table_...): the survey is read again with more room for
  // it.
  uint8_t full;
  // Tokens read since a check last asked whether to stop (see rio_setCheckStop). It wraps at 256.
  uint8_t stopPoll;
  // A check's: the names of the private procs it skipped, hashed to a bit each, of 256.
  uint32_t skipped[8];
  // The compiler's room, and the source's bytes when it is in mem, for rio_Usage.
  uint32_t room, source;
  rio_Symbol *syms;
  // Each symbol's name, hashed to a byte (rio_nameHash): a lookup passes most symbols by it alone.
  uint8_t *symHashes;
  rio_Type *types;
  rio_Field *fields;
  rio_ProcDef *procDefs;
  rio_Param *params;
  char *names;
  rio_Block *blocks;
  rio_Expr *values; // the expression parser's stacks
  rio_PendingOp *ops;
  // The slots whose address is taken: they can't be C locals in the AOT backend, or shared.
  uint8_t *exposed;
  uint8_t *constIsString; // constants holding string pool offsets, relocated at the end
  uint8_t *constIsAddr; // constants holding slot addresses, renumbered when frames are shared
  uint8_t *localViews; // local slots that hold a view of their proc's own memory
  // Static views (see docs/spec/types.md#static-views): the parameters, fields, procs' results and
  // methods' selves claimed static, a bit each by index. What they view lasts the whole program.
  uint8_t *staticParams, *staticFields, *staticResults, *staticSelves;
  // A class's fields marked *, a bit each by index: they can be reached from other modules.
  uint8_t *exportedFields;
  uint8_t *paramViews; // local slots that hold a view that came in through a parameter
  int storingArgs; // storing a call's arguments: views may go to a callee
  // References into a by-address parameter's memory, such as a for-each's element over it.
  uint16_t byAddrRefs[8];
  int byAddrRefCount;
  // Big rooms, in high memory, for copies and results, reused from statement to statement at the
  // proc's own level (see rio_bigRoom).
  struct {
    uint32_t at, size;
    uint8_t busy;
  } rooms[16];
  int roomCount;
  int namingType; // parsing Name :: ...: a generic proc type may be named, proc[T](...)
  // Parsing a struct field's type: ?&T may be written, a view of 0 or 1 T (only a field holds one).
  int fieldType;
  // In if name := value: 1 while it's declared; then, if the value was a ?&T, 2 + the slot its
  // address went to (name is its T's place), which the condition tests.
  int refTest;
  // Parsing a host proc's type: a & parameter may be optional. Left out, the host gets zeros.
  int hostType;
  // And its parameters marked static, by place (name: static T): the host keeps them.
  uint32_t hostStatics;
  int hostStatic; // in Type.name :: static host proc: a static host proc, the host's Type_name
  // In ([..]T).push :: host proc[T](...): its Ts already stand for types, so [T] is skipped.
  int hostTypeParams;
  // Host procs used as proc values, and the proc that calls each (see rio_makeThunks).
  struct {
    uint16_t proc, ffi;
  } thunks[16];
  // thunksMade: how many have their code. The rest get it at the end of compiling.
  int thunkCount, thunksMade;
  int coreSymCount; // the builtins' symbols: module core's, module 0's first ones
  // A for header's range: ..< and ..= end its first expression, and the loop reads them.
  int rangeStops;
  // For each open switch: which enum values, or union types, have a case.
  uint64_t switchCases[16][4];
  int switchCount;
  rio_ValueBlock valueBlocks[8]; // the open ifs and switches that are values, innermost last
  int valueBlockCount;
  // The open literals, innermost last. Past 8, they are built as they are.
  rio_LiteralMark literals[8];
  int literalCount;
  // Slots an open literal marked address-taken, to unmark if the literal is undone.
  uint16_t exposedLog[128];
  uint32_t exposedCount; // past 128, the literals open then aren't undone
  // The constant a literal's words were just added at, 0 for none. A top-level declaration can
  // take it as its variable's starting value.
  int32_t freshLiteral;
  // Types printed by descriptor (see print.h), and where their descriptors are.
  uint16_t descType[32], descSlot[32];
  int descCount;
  // The `x is T` tests in an if's condition.
  struct {
    int32_t resultAt; // the slot carrying its result, -1 once used by anything but and
    int32_t varAt; // for x is T: x's address
    // The type x holds, as its index in the union, when the result is true, and when it's false.
    // -1: not known.
    int16_t onTrue, onFalse;
  } isTests[8];
  int16_t isTestCount;
  // The code here can't run: it comes after a return, break or continue (see rio_Flow).
  int16_t unreachable;
  // Old slot to new slot, while sharing frames; before that, the dropped procs' code.
  uint16_t *slotMap;
  uint32_t codeHigh; // the instructions compiling made, before unused procs were dropped
  // Procs are packed as they end (see plans/packed-procs.md): a compile in mem, not a REPL's or a
  // check.
  uint8_t packing;
  // Their store, at the top of the code's room below the pool, growing down.
  uint32_t storeBytes;
  uint32_t packedInstrs; // the instructions they had
  rio_Instr *scratchCode; // the code while compiling, when it ends up in mem
  // The sink (codegen.c). counting: the sink is a survey's counting one, which keeps the code of a
  // top-level statement at a time and lets go of the code before it. codeBase: how many
  // instructions it let go of. held: the most it held.
  uint8_t counting;
  uint32_t codeBase, held;
  // For the proc being compiled: where these stood as it began,
  uint32_t procConsts, procStrings, procLines, procUses;
  uint8_t procCallsValue; // whether its code calls through a proc value,
  // and whether its body would be passed over, not reached. A host's proc's is compiled whatever.
  uint8_t procPassable;
  // The real sink, with a survey just made: what it writes is checked against the survey.
  uint8_t surveyed;
  // The most of these at once, a literal undone giving back what it took: constants and starting
  // data, slots, and the pool's free room that a literal run or a packed proc borrowed.
  uint32_t constsMost, slotsMost, scratchMost;
  // Native procs' bodies, held out of the code as each ends (see rio_holdNative), in a compile for
  // vm->native. In nativeBodies, limits.native bytes, each is a rio_NativeBody followed by its
  // instructions and line entries. Then what they take, their number, and the scratch that making
  // the biggest one's machine code takes, at the room's top.
  uint8_t *nativeBodies;
  uint32_t nativeUsed, nativeScratch, nativeCount;
  rio_FfiDef ffi[rio_MAX_FFI];
  uint8_t *pool; // the string pool: the rest of scratch
} rio_Compiler;

// ------------------------------------------------------------------ small helpers

static inline rio_Type *rio_type(rio_Vm *vm, int t) { return &vm->compiler->types[t]; }
static inline rio_Field *rio_field(rio_Vm *vm, int f) { return &vm->compiler->fields[f]; }
// The type of a value read from storage of type t: a byte is read as an Int.
static inline int rio_valueType(int t) { return t == rio_TypeId_byte ? rio_TypeId_int : t; }
static inline int rio_typeWords(rio_Vm *vm, int t) {
  return (int)((rio_type(vm, t)->size + 3) / 4);
}
static inline int32_t rio_enumValue(const rio_Field *f) {
  return (int32_t)((uint32_t)f->type << 16 | f->offset);
}
static inline int rio_isAlpha(int c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
static inline int rio_isDigit(int c) { return c >= '0' && c <= '9'; }
static inline int rio_isSpace(int c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
// Whether the current token is the name `word`.
static inline int rio_tokIs(rio_Vm *vm, const char *word, int len) {
  const rio_Token *t = &vm->compiler->tok;
  return t->kind == rio_Tok_id && t->len == len && !memcmp(t->text, word, (size_t)len);
}
// Whether we're at `host proc` or `host struct`, after a declaration's ::. Anywhere else, host is
// a name.
static inline int rio_atHost(rio_Vm *vm) {
  int next = vm->compiler->peek.kind;
  return rio_tokIs(vm, "host", 4) && (next == rio_Tok_proc || next == rio_Tok_struct);
}
// Whether we're at `class` after a declaration's ::, ending its line or before its [K, V].
// Anywhere else, class is a name.
static inline int rio_atClass(rio_Vm *vm) {
  const rio_Token *next = &vm->compiler->peek;
  return rio_tokIs(vm, "class", 5) &&
    (next->newline || next->kind == rio_Tok_eof || (next->kind == '[' && !next->newline));
}
static inline int rio_nameIs(rio_Vm *vm, uint16_t name, uint16_t nameLen, const char *s, int len) {
  return nameLen == len && !memcmp(vm->compiler->names + name, s, (size_t)len);
}

static inline rio_Expr rio_exprOf(int kind, int type, int32_t value) {
  rio_Expr e;
  e.kind = (uint8_t)kind;
  e.access = 0;
  e.localView = 0;
  e.fromParam = 0;
  e.staticField = 0;
  e.bitAt = 0;
  e.bits = 0;
  e.bitSigned = 0;
  e.byAddr = 0;
  e.type = (uint16_t)type;
  e.tempStart = 0;
  e.value = value;
  e.offset = 0;
  return e;
}
static inline rio_Expr rio_voidExpr(void) {
  return rio_exprOf(rio_ExprKind_void, rio_TypeId_void, 0);
}
// Moves a place n bytes on, to a field or element.
static inline void rio_offsetPlace(rio_Expr *e, int32_t n) {
  if (e->kind == rio_ExprKind_static) {
    e->value += n;
  } else {
    e->offset += n;
  }
}
// Operands are signed 16 bits, counted from the running proc's frame less rio_FRAME_BIAS, so they
// name only the slots below this byte address. Frames are low, from base 0, with slot 32639 at
// most. Slots above are reached by address.
#define rio_SLOTS_END 0x1FE00

// ------------------------------------------------------------------ errors (lexer.c)

static inline int rio_failed(rio_Vm *vm) { return vm->compiler->failed; }
void rio_fail(rio_Vm *vm, const char *message);
void rio_failAtToken(rio_Vm *vm, const char *message);
void rio_itemDone(rio_Vm *vm, int line, int col, int width);
void rio_failAt(rio_Vm *vm, int line, int col, int width, const char *message);
#define rio_FAIL(result, message) \
  do {                            \
    rio_fail(vm, message);        \
    return result;                \
  } while (0)
// A table is full, or the room the code and strings share is. The first time, the table is kept,
// for compiling again with room for more (see rio_compileText); then it fails as rio_FAIL does.
enum {
  rio_Table_none, rio_Table_symbols, rio_Table_names, rio_Table_types, rio_Table_fields,
  rio_Table_procs, rio_Table_params, rio_Table_consts, rio_Table_slots, rio_Table_blocks,
  rio_Table_expr, rio_Table_modules, rio_Table_room,
  // Not a table: a check skipped a private proc it then needed, so it checks again, keeping them.
  rio_Table_private,
};
#define rio_FAIL_FULL(result, table, message)                                             \
  do {                                                                                    \
    if (vm->compiler && !vm->compiler->full && vm->errorKind == rio_ErrorKind_none) {     \
      vm->compiler->full = (uint8_t)(table);                                              \
    }                                                                                     \
    rio_fail(vm, message);                                                                \
    return result;                                                                        \
  } while (0)
#define rio_FAIL_AT_TOKEN(result, message) \
  do {                                     \
    rio_failAtToken(vm, message);          \
    return result;                         \
  } while (0)

// ------------------------------------------------------------------ lexer.c

void rio_lex(rio_Vm *vm, rio_Token *t);
void rio_next(rio_Vm *vm);
// Starts reading the text from at, which is on line line, whose start is at lineAt.
void rio_readFrom(rio_Vm *vm, uint32_t at, uint32_t lineAt, int line);
// The text from the current token's start, with enough after it to look ahead by hand: half the
// window, when the text is read a part at a time. It ends at c->srcEnd.
const char *rio_lookAhead(rio_Vm *vm);
// Where p, in the text being read, is in its file.
static inline uint32_t rio_at(const rio_Compiler *c, const char *p) {
  return c->srcAt + (uint32_t)(p - c->src);
}
// A name from a token, kept through the rest of the statement, since the token's own text moves
// on.
const char *rio_keep(rio_Vm *vm, const char *s, int n);
// The longest a token's text can be, a name's or a number's, the same everywhere; and the room
// for names kept.
#define rio_TOKEN_MOST 256
#define rio_KEEP_BYTES 1024
// Makes room for reading a text a part at a time, the window and what goes with it, at the top of
// the pool, before anything is in it.
void rio_carveWindow(rio_Vm *vm);
void rio_expect(rio_Vm *vm, int kind, const char *message);
int rio_peekAfterNext(rio_Vm *vm);
int rio_escapeAt(const char *p, const char *e, int *used);
int rio_utf8(uint8_t *out, int32_t cp);
int rio_lexNumber(rio_Vm *vm, const char *text, rio_Token *t);

// ------------------------------------------------------------------ tables.c

int rio_addName(rio_Vm *vm, const char *s, int n);
void rio_addSymbol(rio_Vm *vm, const char *s, int n, int kind, int type, int32_t value);
int rio_lookup(rio_Vm *vm, const char *s, int n);
int rio_lookupExport(rio_Vm *vm, int module, const char *s, int n);
int rio_lookupMethod(rio_Vm *vm, int type, const char *s, int n);
int rio_newField(rio_Vm *vm);
int rio_newType(rio_Vm *vm, int kind, int elem, uint32_t count, uint32_t size);
int rio_sliceOf(rio_Vm *vm, int elem);
int rio_refOf(rio_Vm *vm, int elem);
int rio_ownSlice(rio_Vm *vm, int type);
void rio_refValue(rio_Vm *vm, rio_Expr *e, int type);
int rio_arrayOf(rio_Vm *vm, int elem, uint32_t count);
int rio_enumArrayOf(rio_Vm *vm, int elem, int enumType);
int rio_procTypeOf(rio_Vm *vm, const int *params, int n, int result, int optional, int refs);
int rio_builderOf(rio_Vm *vm, int elem, uint32_t count);
int rio_maybeOf(rio_Vm *vm, int t);
int rio_builderViewOf(rio_Vm *vm, int elem);
int rio_findField(rio_Vm *vm, const rio_Type *type, const char *s, int n);
int rio_fieldHidden(rio_Vm *vm, const rio_Type *type, int i);
// References (vm->refs):
//   rio_refNamed     whether s is the name looked for
//   rio_refToken     a token read, which may be the declaration's own name
//   rio_refPlace     place p resolved to symbol sym, or to field (-1 when it isn't a field); how
//                    says what renaming does there (rio_Ref_*)
//   rio_refDeclared  a declaration made, of symbol sym or field
//   rio_refPun       a value standing for field (see rio_punField)
//   rio_refsEnd      the end of a check: the place held back is told
int rio_refNamed(rio_Vm *vm, const char *s, int n);
void rio_refToken(rio_Vm *vm, const rio_Token *t);
void rio_refPlace(rio_Vm *vm, const rio_RefPos *p, int sym, int field, int how);
void rio_refDeclared(rio_Vm *vm, int sym, int field);
void rio_refPun(rio_Vm *vm, int field);
void rio_refsEnd(rio_Vm *vm);
static inline rio_RefPos rio_tokPos(const rio_Token *t) {
  rio_RefPos p;
  p.at = t->at;
  p.line = t->line;
  p.col = t->col;
  return p;
}
extern const char rio_msgHiddenField[];
int rio_load(rio_Vm *vm, const char *key, int kind, rio_Source *s);
// Text written out, into out up to cap bytes, or compared with want, cap bytes long.
typedef struct {
  char *out;
  const char *want;
  uint32_t n, cap;
  int differs;
} rio_HostText;
void rio_hostPut(rio_HostText *o, const char *s, int len);
void rio_hostPutInt(rio_HostText *o, int32_t v);
void rio_layoutOf(rio_Vm *vm, int type, int bits, rio_HostText *o);
int rio_findEnumValue(rio_Vm *vm, int type, const char *s, int n, int32_t *value);
int rio_enumIndex(rio_Vm *vm, int type, int32_t value);
int rio_isBig(const rio_Type *type);
int rio_byAddress(const rio_Type *type);
int rio_isAggregate(int kind);
int rio_isViewKind(int kind);

// ------------------------------------------------------------------ codegen.c

// The emitter. What compiling writes of the program goes through these, to one of two sinks. The
// real sink writes it where it goes. The counting sink, a survey's (see
// plans/two-pass-compiler.md), keeps the code and line entries of the top-level statement being
// compiled, and lets go of them as the next one starts (rio_sinkStatement). The code just written
// is changed in place (fused, patched, its x set) and read back (a loop's condition copied, a
// literal of constants undone, a native proc checked), always within its statement. Both sinks
// keep the constants and strings, since the front end reads them back to share constants and join
// strings.
int rio_emit(rio_Vm *vm, int op, int a, int b, int c); // an instruction and its line entry: its pc
void rio_emitX(rio_Vm *vm, int op, int x, int a);
void rio_emitData(rio_Vm *vm, int a, uint32_t size);
// Room for n constants, at the table's end. Returns the first, or 0 if there is no room.
int rio_newConsts(rio_Vm *vm, int n);
// Keeps the n bytes just written at the pool's end. Returns their offset.
uint32_t rio_keepString(rio_Vm *vm, uint32_t n);
void rio_sinkStatement(rio_Vm *vm); // a top-level statement starts
// The instructions written so far, those the counting sink let go of included.
static inline uint32_t rio_codeAt(const rio_Vm *vm) {
  return vm->compiler->codeBase + vm->codeLen;
}
uint32_t rio_compiledLine(rio_Vm *vm, uint32_t pc);
void rio_repointToken(rio_Compiler *c, rio_Token *t);
int rio_label(rio_Vm *vm);
int rio_jumpListAdd(rio_Vm *vm, int list, int jump);
void rio_patchJumps(rio_Vm *vm, int list, int to);
void rio_packProc(rio_Vm *vm, int k, int skip); // in compile.c: packs a proc as it ends
// More room for code, from the pool's free middle. Returns 0 if there is none.
int rio_moreCode(rio_Vm *vm);
int rio_allocSlots(rio_Vm *vm, int n);
uint32_t rio_allocHigh(rio_Vm *vm, uint32_t bytes);
int rio_findConsts(rio_Vm *vm, const uint32_t *values, int n, int addrBits);
int rio_constSlot(rio_Vm *vm, uint32_t value);
uint32_t rio_expose(rio_Vm *vm, uint32_t addr, uint32_t bytes);
int rio_addrConst(rio_Vm *vm, uint32_t addr, uint32_t bytes);
int rio_retarget(rio_Vm *vm, int from, int to);
int rio_isTemp(rio_Vm *vm, const rio_Expr *e);
extern const char rio_msgOpaque[];
int rio_typeSizeSlot(rio_Vm *vm, int t);
void rio_callsValues(rio_Vm *vm);
void rio_emitElemSize(rio_Vm *vm, int elem);
int rio_mentions(rio_Vm *vm, int t, int type);
int rio_bindType(rio_Vm *vm, int p, int t, const int *bound);
int rio_paramPattern(rio_Vm *vm, int proc, int i);
#define rio_msgUnderscore \
  "_ isn't a name: it means what's left out (_ = f(), for _ in xs, [_]T{...})"
int rio_genericOf(rio_Vm *vm, int tmpl);
void rio_openLiteral(rio_Vm *vm);
void rio_constLiteral(rio_Vm *vm, rio_Expr *e);
int rio_literalData(rio_Vm *vm, rio_Expr *e);
int rio_isLocalView(rio_Vm *vm, const rio_Expr *e);
void rio_slotMarks(rio_Vm *vm, rio_Expr *e);
void rio_partMarks(rio_Vm *vm, rio_Expr *e);
void rio_markHeld(rio_Vm *vm, int type, uint32_t addr, int local, int param);
void rio_placeMarks(rio_Vm *vm, const rio_Expr *place, int *local, int *from);
void rio_resultMarks(rio_Vm *vm, rio_Expr *r, int local, int from);
void rio_checkReturned(rio_Vm *vm, const rio_Expr *e, int resultType);
int rio_isLocalMemory(rio_Vm *vm, const rio_Expr *e);
void rio_markLocalView(rio_Vm *vm, uint32_t addr, int words, int on);
void rio_markParamView(rio_Vm *vm, uint32_t addr, int words, int fromParam);
void rio_needValue(rio_Vm *vm, rio_Expr *e);
void rio_noteChange(rio_Vm *vm, const rio_Expr *e);
int rio_isByAddrSlot(rio_Vm *vm, int slot);
void rio_byAddrRef(rio_Vm *vm, int slot, int on);
int rio_byAddressParam(rio_Vm *vm, const rio_Param *p);
int rio_paramWords(rio_Vm *vm, const rio_Param *p);
uint32_t rio_bigRoom(rio_Vm *vm, uint32_t bytes);
rio_Expr rio_room(rio_Vm *vm, int type);
int rio_takeRoom(rio_Vm *vm, const rio_Expr *e);
int rio_descriptor(rio_Vm *vm, int type);
int rio_printOperand(rio_Vm *vm, rio_Expr *e);
void rio_toProcValue(rio_Vm *vm, rio_Expr *e, int type);
void rio_coerce(rio_Vm *vm, rio_Expr *e, int type);
int rio_toSlot(rio_Vm *vm, rio_Expr *e, int reuse);
int rio_toSlot2(rio_Vm *vm, rio_Expr *e);
int rio_toSlot3(rio_Vm *vm, rio_Expr *e);
int rio_toViewSlots(rio_Vm *vm, rio_Expr *e);
void rio_sliceWhole(rio_Vm *vm, rio_Expr *o);
int rio_toAddrSlot(rio_Vm *vm, rio_Expr *e);
void rio_store(rio_Vm *vm, rio_Expr *dst, rio_Expr *src);
int rio_invertJump(rio_Instr *in);
int rio_jumpIfFalse(rio_Vm *vm, rio_Expr *e);

// ------------------------------------------------------------------ operators.c

void rio_binaryOp(rio_Vm *vm, int op, rio_Expr *l, rio_Expr *r);
void rio_unaryOp(rio_Vm *vm, int op, rio_Expr *e);
void rio_elementwiseOp(rio_Vm *vm, int op, rio_Expr *l, rio_Expr *r, rio_Expr *into);
int rio_numberArrayInfo(rio_Vm *vm, int type, int *count);
int rio_unionMember(rio_Vm *vm, int unionType, const rio_Expr *e);
int rio_storeIntoUnion(rio_Vm *vm, rio_Expr *dst, rio_Expr *src);
void rio_isTestUsed(rio_Vm *vm, const rio_Expr *e, int carry);
void rio_isTestCarry(rio_Vm *vm, const rio_Expr *e, int to, int how);
void rio_narrowIsTests(rio_Vm *vm, const rio_Expr *cond, rio_Block *b);
void rio_narrow(rio_Vm *vm, int32_t varAt, int member, int temp);
void rio_narrowRight(rio_Vm *vm, int resultAt, int whenFalse);
int rio_isMaybe(rio_Vm *vm, int type);
void rio_maybeTest(rio_Vm *vm, rio_Expr *e, int narrow);
// In a varAt: a reference's slot, such as a loop's element, not a variable's address.
#define rio_REF_AT 0x40000000
int32_t rio_narrowableAt(rio_Vm *vm, const rio_Expr *e);
int rio_narrowedSymbol(rio_Vm *vm, const rio_Expr *e);

// ------------------------------------------------------------------ expr.c

rio_Expr *rio_valueTop(rio_Vm *vm);
rio_Expr rio_popValue(rio_Vm *vm);
void rio_pushResult(rio_Vm *vm, rio_Expr e, int tempStart);
rio_Expr rio_symbolExpr(rio_Vm *vm, int sym);
rio_Expr rio_stringConst(rio_Vm *vm, const char *s, int n);
rio_Expr rio_stringInPool(rio_Vm *vm, uint32_t at, int n);
rio_Expr rio_defineValue(rio_Vm *vm, int define, int type);
rio_Expr rio_parseExpr(rio_Vm *vm);
int32_t rio_parsePositiveConst(rio_Vm *vm);

// ------------------------------------------------------------------ builtins.c

// The builtins, in the order of rio_builtinNames.
typedef enum {
  rio_Builtin_log, rio_Builtin_len, rio_Builtin_min, rio_Builtin_max, rio_Builtin_clamp,
  rio_Builtin_abs, rio_Builtin_sqrt, rio_Builtin_sin, rio_Builtin_cos, rio_Builtin_tan,
  rio_Builtin_asin, rio_Builtin_acos, rio_Builtin_atan, rio_Builtin_exp, rio_Builtin_ln,
  rio_Builtin_floor, rio_Builtin_ceil, rio_Builtin_round,
  // From here on, two arguments.
  rio_Builtin_atan2, rio_Builtin_pow, rio_Builtin_fmod,
  rio_Builtin_assert, rio_Builtin_dbg,
  // Builder methods.
  rio_Builtin_push, rio_Builtin_pop, rio_Builtin_clear, rio_Builtin_cap, rio_Builtin_remove,
  rio_Builtin_swapRemove, rio_Builtin_pushAll, rio_Builtin_swap, rio_Builtin_format,
  rio_Builtin_print,
  // Byte methods, for Blobs and byte builders.
  rio_Builtin_pack, rio_Builtin_unpack, rio_Builtin_getInt, rio_Builtin_setInt,
  // Conversion methods.
  rio_Builtin_toInt, rio_Builtin_toFloat, rio_Builtin_toBool, rio_Builtin_asString,
  // Enum.fromInt and Enum.has.
  rio_Builtin_fromInt, rio_Builtin_has,
  rio_Builtin_hexBlob,
  // A type's layout: sizeOf(T), offsetOf(S, .f) and bitOffsetOf(S, .f).
  rio_Builtin_sizeOf, rio_Builtin_offsetOf, rio_Builtin_bitOffsetOf,
  // A Range's methods.
  rio_Builtin_rangeLen, rio_Builtin_rangeHas,
  // Random's methods, in the order of rio_Rnd_.
  rio_Builtin_rndNext, rio_Builtin_rndWithin, rio_Builtin_rndFloat, rio_Builtin_rndChance,
  rio_Builtin_rndNormal, rio_Builtin_rndWeighted, rio_Builtin_rndShuffle, rio_Builtin_rndMix,
  rio_Builtin_rndSeeded,
  // xs.sort(keys) and xs.argSort(indices, keys), on slices and arrays.
  rio_Builtin_sort, rio_Builtin_argSort,
  rio_Builtin_count,
} rio_Builtin;
extern const char *const rio_builtinNames[rio_Builtin_count];
// The built-in struct Format, b.format's settings: the first type after the built-in kinds.
#define rio_TypeId_format rio_TypeId_builtinCount
#define rio_TypeId_range (rio_TypeId_builtinCount + 1) // Range{first, last}: a..<b, a..=b
// Random{s0, s1, s2, s3}: xoshiro128**'s state (see random.h).
#define rio_TypeId_random (rio_TypeId_builtinCount + 2)

int rio_builtinNamed(const char *s, int n, int first, int last);
void rio_logEnumName(rio_Vm *vm, rio_Expr *e, int space);
void rio_logArg(rio_Vm *vm, rio_PendingOp *call);
void rio_formatArg(rio_Vm *vm, rio_PendingOp *call);
void rio_finishBuiltinCall(rio_Vm *vm, rio_PendingOp *call);
#define rio_SORT_MOST_KEYS 8
const char *rio_sortKeyWord(rio_Vm *vm, int type, int32_t bit, int bits, uint32_t *word);

// ------------------------------------------------------------------ decls.c

int rio_parseType(rio_Vm *vm);
void rio_procDef(rio_Vm *vm, const char *name, int nameLen, int receiver, int isStatic);
int rio_beginProc(rio_Vm *vm, const char *name, int nameLen, int receiver);
void rio_procParam(rio_Vm *vm, int proc, const char *name, int nameLen, int type, int how);
int rio_beginProcAt(rio_Vm *vm, int at, const char *name, int nameLen, int receiver, int isStatic);
void rio_ffiProcValue(rio_Vm *vm, rio_Expr *e, int type);
void rio_makeThunks(rio_Vm *vm);
void rio_setProcResult(rio_Vm *vm, int proc, int type);
rio_Expr rio_resultPlace(rio_Vm *vm, int proc);
void rio_beginBody(rio_Vm *vm, int proc);
void rio_methodDef(rio_Vm *vm, int receiver);
void rio_structDef(rio_Vm *vm, const char *name, int nameLen, int isClass);
void rio_unionDef(rio_Vm *vm, const char *name, int nameLen);
void rio_enumDef(rio_Vm *vm, const char *name, int nameLen);
void rio_declareVar(rio_Vm *vm);
void rio_valueBlock(
  rio_Vm *vm, int how, const rio_Expr *dst, int type, const char *name, int nameLen
);
int rio_parseNames(rio_Vm *vm, const char **names, int *lens, int mark, int *marked);
void rio_destructure(rio_Vm *vm);

// ------------------------------------------------------------------ statements.c

rio_Block *rio_pushBlock(rio_Vm *vm, int kind);
void rio_endScope(rio_Vm *vm, const rio_Block *b);
void rio_statement(rio_Vm *vm);
void rio_finishProc(rio_Vm *vm);
// A name not found: if a check skipped it, the check runs again.
void rio_skippedName(rio_Vm *vm, const char *name, int len);

// ------------------------------------------------------------------ modules.c

void rio_importStatement(rio_Vm *vm);
void rio_includeStatement(rio_Vm *vm);
void rio_endFile(rio_Vm *vm);

// ------------------------------------------------------------------ host.c

void rio_hostDecl(rio_Vm *vm, const char *name, int nameLen, int receiver, int line, int col);
int rio_atTypeMethod(rio_Vm *vm);
int rio_atMethodDef(rio_Vm *vm);
void rio_typeMethodDecl(rio_Vm *vm);
int rio_hasHostProcs(rio_Vm *vm, const char *key, int keyLen);
int rio_hostModule(rio_Vm *vm, const char *key, int keyLen);
void rio_checkHostModule(rio_Vm *vm, int module);

// ------------------------------------------------------------------ compile.c and repl.c

// What the compiler is started for.
enum { rio_Start_compile, rio_Start_repl, rio_Start_survey };
int rio_startCompiler(
  rio_Vm *vm, void *scratch, uint32_t size, const rio_Limits *lim, int how, uint32_t below
);
void rio_setupCompiler(rio_Vm *vm, int sources);
void rio_openAutoImports(rio_Vm *vm);
void rio_compileAll(rio_Vm *vm);
void rio_fillRuntimeProc(rio_Vm *vm, rio_Proc *out, int proc);
// The survey (compile.c):
//   rio_surveyBegin, rio_surveyEnd  proc k begins and ends. Both sinks call these: the counting
//                                   one records the proc, the real one checks it against the
//                                   record.
//   rio_surveyUnits                 proc k's code is packed: the counting sink's, to know its size
//   rio_surveyCall                  the proc being compiled calls k
//   rio_surveyConsts                constants made or found, n of them from first
//   rio_surveyUndo                  a literal undone, with what it took for a while
//   rio_surveyHead                  proc k's head is declared; its body comes next
void rio_surveyBegin(rio_Vm *vm, int k);
void rio_surveyEnd(rio_Vm *vm, int k);
void rio_surveyUnits(rio_Vm *vm, int k);
void rio_surveyCall(rio_Vm *vm, int k);
void rio_surveyConsts(rio_Vm *vm, uint32_t first, uint32_t n, int found);
void rio_surveyLayoutWords(rio_Vm *vm, uint32_t first, uint32_t n);
void rio_surveyUndo(rio_Vm *vm, uint32_t consts, uint32_t slots);
void rio_surveyHead(rio_Vm *vm, int k);
int rio_replLookup(rio_Vm *vm, const char *name, int kind);
const char *rio_replFileOfPc(rio_Vm *vm, uint32_t pc);

#endif // rio_NO_COMPILER
#endif
