// repl.c - a REPL session: each piece of source compiles onto what is already there, then runs.
// The compiler's state stays in scratch for the whole session, and a piece that fails to compile
// is rolled back. The command line's REPL, with line editing, is in main.c.
#include "compiler.h"
#ifndef rio_NO_COMPILER

// After a piece compiles, its strings move into memory, below the arrays, and its procs get their
// runtime entries. firstConst and firstProc are the piece's first constant and proc.
static void rio_commit(rio_Vm *vm, uint32_t firstConst, int firstProc) {
  rio_Compiler *c = vm->compiler;
  rio_Val *slots = (rio_Val *)vm->mem;
  uint32_t i;
  int k;
  if (c->poolUsed) {
    uint32_t size = rio_align4(c->poolUsed), base;
    if (vm->top < size || vm->top - size < c->slotHigh * 4) rio_FAIL(, "out of memory");
    base = vm->top -= size;
    memcpy(vm->mem + base, c->pool, c->poolUsed);
    for (i = firstConst; i < vm->constCount; i++) {
      if (rio_bitGet(c->constIsString, i)) {
        slots[i].u = base + (slots[i].u & 0x7FFFFFFFu);
        rio_bitClear(c->constIsString, i);
      }
    }
    c->poolUsed = 0;
  }
  for (k = firstProc; k < vm->procCount; k++) rio_fillRuntimeProc(vm, &vm->procs[k], k);
}

int rio_replBegin(rio_Vm *vm, void *scratch, uint32_t size, const rio_Limits *lim) {
  rio_Compiler *c;
  uint32_t procsSize, stackSize;
  if (!scratch) {
    rio_setError(vm, rio_ErrorKind_compile, 0, 0, 0, "a REPL needs its own scratch buffer");
    return -1;
  }
  if (rio_startCompiler(vm, scratch, size, lim, rio_Start_repl, 0)) return -1;
  c = vm->compiler;
  // A loader's files are read a part at a time when the host asked for it (rio_setSourceWindow).
  // The window is carved now, while the pool's top is free, since the line table grows down from
  // there.
  if (vm->sourceWindow) rio_carveWindow(vm);
  memset(vm->mem, 0, vm->memSize);
  // Auto-imports with sources from the loader are compiled below, before any input.
  rio_setupCompiler(vm, 1);
  // Kept up front, since later pieces can add procs and code: the procs' runtime table, the
  // return stack, and, when the code lives in memory, room for the code.
  procsSize = rio_align4(c->limits.procs * (uint32_t)sizeof(rio_Proc));
  stackSize = (c->limits.procs + 1) * 4;
  if (!vm->hostCode) {
    uint32_t instrs = lim && lim->code ? lim->code : rio_limitsFor(vm->memSize).code;
    uint32_t codeSize = (instrs > 65535 ? 65535 : instrs) * (uint32_t)sizeof(rio_Instr);
    if (
      !rio_failed(vm) &&
      vm->top < codeSize + procsSize + stackSize + c->slotHigh * 4 + 64
    ) {
      rio_fail(vm, "out of memory");
    }
    if (!rio_failed(vm)) {
      vm->top -= codeSize;
      vm->code = (rio_Instr *)(void *)(vm->mem + vm->top);
      vm->codeCap = codeSize / (uint32_t)sizeof(rio_Instr);
    }
  }
  if (!rio_failed(vm) && vm->top < procsSize + stackSize + c->slotHigh * 4 + 64) {
    rio_fail(vm, "out of memory");
  }
  if (rio_failed(vm)) {
    vm->compiler = 0, vm->compilerRoom = 0;
    return -1;
  }
  vm->top -= procsSize;
  vm->procs = (rio_Proc *)(void *)(vm->mem + vm->top);
  vm->top -= stackSize;
  vm->callStackAt = vm->top;
  rio_commit(vm, 1, 0); // string values from -D defines
  if (rio_failed(vm)) {
    vm->compiler = 0, vm->compilerRoom = 0;
    return -1;
  }
  vm->inRepl = 1;
  vm->ready = 1;
  // The auto-imports' sources are compiled as a piece of their own.
  if (c->autoSourceCount && rio_replEval(vm, "", 0) != rio_ReplResult_ok) {
    vm->inRepl = 0;
    vm->ready = 0;
    vm->compiler = 0, vm->compilerRoom = 0;
    return -1;
  }
  return 0;
}

// Where a REPL piece started, so a failed one can be undone: all the tables only ever grow.
typedef struct {
  uint32_t codeLen, constCount, top, liveSlots, slotHigh, poolCap, lineCount, lastLine;
  int symCount, typeCount, fieldCount, paramCount, nameBytes, procCount, moduleCount;
} rio_ReplMark;

static void rio_replMark(rio_Vm *vm, rio_ReplMark *mark) {
  rio_Compiler *c = vm->compiler;
  mark->codeLen = vm->codeLen;
  mark->constCount = vm->constCount;
  mark->top = vm->top;
  mark->procCount = vm->procCount;
  mark->moduleCount = c->moduleCount;
  mark->liveSlots = c->liveSlots;
  mark->slotHigh = c->slotHigh;
  mark->poolCap = c->poolCap;
  mark->lineCount = c->lineCount;
  mark->lastLine = c->lastLine;
  mark->symCount = c->symCount;
  mark->typeCount = c->typeCount;
  mark->fieldCount = c->fieldCount;
  mark->paramCount = c->paramCount;
  mark->nameBytes = c->nameBytes;
}

// Undoes a piece that didn't compile. Returns rio_ReplResult_more if it was only unfinished.
static int rio_rollback(rio_Vm *vm, const rio_ReplMark *mark) {
  rio_Compiler *c = vm->compiler;
  uint32_t i;
  int more = c->cursor >= c->srcEnd && (
    c->failMessage == rio_msgMissingEnd || c->failMessage == rio_msgUnclosedBracket ||
    c->failMessage == rio_msgExpectedExpr
  );
  for (i = mark->constCount; i < vm->constCount; i++) rio_bitClear(c->constIsString, i);
  vm->codeLen = mark->codeLen;
  vm->constCount = mark->constCount;
  vm->top = mark->top;
  vm->procCount = mark->procCount;
  // The procs made for the piece's host procs go too.
  while (c->thunkCount && c->thunks[c->thunkCount - 1].proc >= mark->procCount) c->thunkCount--;
  if (c->thunksMade > c->thunkCount) c->thunksMade = c->thunkCount;
  c->liveSlots = c->freeSlot = mark->liveSlots;
  c->slotHigh = mark->slotHigh;
  c->poolCap = mark->poolCap;
  c->lineCount = mark->lineCount;
  c->lastLine = mark->lastLine;
  c->poolUsed = 0;
  c->symCount = mark->symCount;
  c->typeCount = mark->typeCount;
  c->fieldCount = mark->fieldCount;
  c->paramCount = mark->paramCount;
  c->nameBytes = mark->nameBytes;
  // Descriptors only grow, so the piece's are the last ones.
  for (i = 0; i < (uint32_t)c->descCount && c->descSlot[i] < mark->constCount; i++) {}
  c->descCount = (int)i;
  c->blockCount = c->valueCount = c->opCount = c->switchCount = c->valueBlockCount =
    c->unreachable = 0;
  c->afterOneLine = 0; // a one-line case's, from the unfinished piece
  c->curProc = -1;
  c->targetType = -1;
  c->lineOverride = 0;
  c->moduleCount = mark->moduleCount;
  c->resumeCount = 0;
  c->curModule = c->curFile = 1;
  c->exporting = 0;
  c->literalCount = 0; // a literal an error left open
  c->failed = 0;
  if (more) {
    vm->errorKind = rio_ErrorKind_none;
    vm->errorText[0] = 0;
    return rio_ReplResult_more;
  }
  return rio_ReplResult_error;
}

int rio_replEval(rio_Vm *vm, const char *src, uint32_t len) {
  rio_Compiler *c = vm->compiler;
  rio_ReplMark mark;
  if (!vm->inRepl || !c) {
    rio_setError(vm, rio_ErrorKind_compile, 0, 0, 0, "no REPL session");
    return rio_ReplResult_error;
  }
  vm->errorKind = rio_ErrorKind_none;
  vm->errorText[0] = 0;
  rio_replMark(vm, &mark);
  // The compiler counts instructions; the code is in the run form's units again afterwards (see
  // rio_codeFrames).
  vm->codeLen = rio_unitIndex(vm, vm->codeLen);
  c->text.src = src;
  c->text.len = len;
  rio_readFrom(vm, 0, 0, c->line);
  c->line = 1;
  c->prevLine = c->prevCol = c->prevWidth = 0;
  c->lastLine = c->lastLinePc = 0;
  if (c->autoSourceCount) {
    // The first piece: the auto-imports' sources, compiled first.
    rio_openAutoImports(vm);
    c->autoSourceCount = 0;
  } else {
    rio_lex(vm, &c->peek);
    rio_next(vm);
  }
  c->lastLabel = vm->codeLen; // nothing is fused with the previous piece's last instruction
  rio_compileAll(vm);
  if (!rio_failed(vm)) rio_emit(vm, rio_Op_halt, 0, 0, 0);
  if (!rio_failed(vm)) rio_commit(vm, mark.constCount, mark.procCount);
  if (rio_failed(vm)) return rio_rollback(vm, &mark);
  // This piece's slots now count from each proc's frame, and its calls name procs by number.
  rio_codeFrames(vm, 1);
  vm->interrupted = 0;
  return rio_start(vm, mark.codeLen, 0) ? rio_ReplResult_error : rio_ReplResult_ok;
}

// REPL lookups go to the live compiler tables. Returns the value of the newest name of this kind,
// or -1.
int rio_replLookup(rio_Vm *vm, const char *name, int kind) {
  int i = rio_lookup(vm, name, (int)strlen(name));
  return i >= 0 && vm->compiler->syms[i].kind == kind ? vm->compiler->syms[i].value : -1;
}

// The file of the module holding pc, the innermost one, from the compiler's table.
const char *rio_replFileOfPc(rio_Vm *vm, uint32_t pc) {
  rio_Compiler *c = vm->compiler;
  const char *file = 0;
  uint32_t smallest = 0x10000, k;
  for (k = 2; k < (uint32_t)c->moduleCount; k++) {
    rio_Module *module = &c->modules[k];
    if (
      pc >= module->codeStart && pc < module->codeEnd &&
      (uint32_t)(module->codeEnd - module->codeStart) < smallest
    ) {
      smallest = module->codeEnd - module->codeStart;
      file = c->names + module->file;
    }
  }
  return file;
}

// ------------------------------------------------------------------ typing help

static int rio_isWordChar(int c) { return rio_isAlpha(c) || rio_isDigit(c); }

// Whether [p, e) starts with the word w, followed by a character that isn't part of a word, or by
// the end.
static int rio_wordAt(const char *p, const char *e, const char *w) {
  size_t n = strlen(w);
  return (size_t)(e - p) >= n && !memcmp(p, w, n) && (p + n == e || !rio_isWordChar(p[n]));
}

static int rio_isSpaceOrTab(int c) { return c == ' ' || c == '\t'; }

// How far to indent the next line of an unfinished input: a step for each open block (proc,
// struct, enum, union, if, for and switch, less one for each end) and each open bracket. It reads
// only the text, without compiling: a guide for typing, with else and case a step out from their
// block's insides (see rio_replOutdent).
int rio_replIndent(const char *src, uint32_t len) {
  const char *cursor = src, *srcEnd = src + len;
  int depth = 0;
  // A line at a time. A string ends with its line, at the latest.
  while (cursor < srcEnd) {
    const char *q;
    // oneLine: a do after a block's header, so the block ends with the line.
    int inString = 0, opens = 0, oneLine = 0;
    while (cursor < srcEnd && rio_isSpaceOrTab(*cursor)) cursor++; // to its first word
    for (q = cursor; q < srcEnd && rio_isWordChar(*q); q++) {}
    if (q < srcEnd && *q == ':' && (q + 1 >= srcEnd || q[1] != ':') && q > cursor) {
      // A label: the loop after it is what counts.
      cursor = q + 1;
      while (cursor < srcEnd && rio_isSpaceOrTab(*cursor)) cursor++;
    }
    if (rio_wordAt(cursor, srcEnd, "end")) {
      depth--;
    } else if (
      rio_wordAt(cursor, srcEnd, "if") || rio_wordAt(cursor, srcEnd, "for") ||
        rio_wordAt(cursor, srcEnd, "switch") ||
      rio_wordAt(cursor, srcEnd, "do")
    ) {
      opens++;
    }
    if (rio_wordAt(cursor, srcEnd, "do")) cursor += 2;
    for (; cursor < srcEnd && *cursor != '\n'; cursor++) {
      if (inString) {
        if (*cursor == '\\' && cursor + 1 < srcEnd) {
          cursor++;
        } else if (*cursor == '"') {
          inString = 0;
        }
        continue;
      }
      if (*cursor == '"') {
        inString = 1;
      } else if (*cursor == '#') {
        while (cursor < srcEnd && *cursor != '\n') cursor++;
        break;
      } else if (rio_wordAt(cursor, srcEnd, "do") && !rio_isWordChar(cursor[-1])) {
        oneLine = 1;
      } else if (*cursor == '(' || *cursor == '[' || *cursor == '{') {
        depth++;
      } else if (*cursor == ')' || *cursor == ']' || *cursor == '}') {
        depth--;
      } else if (*cursor == ':' && cursor + 1 < srcEnd && cursor[1] == ':') {
        // name :: proc, struct, enum or union
        const char *w = cursor + 2;
        while (w < srcEnd && rio_isSpaceOrTab(*w)) w++;
        if (
          rio_wordAt(w, srcEnd, "proc") || rio_wordAt(w, srcEnd, "struct") ||
            rio_wordAt(w, srcEnd, "enum") ||
          rio_wordAt(w, srcEnd, "union")
        ) {
          opens++;
        } else if (rio_wordAt(w, srcEnd, "class")) {
          // class opens a block only when it ends its line, or comes before its [T].
          for (w += 5; w < srcEnd && rio_isSpaceOrTab(*w); w++) {}
          if (w == srcEnd || *w == '\n' || *w == '\r' || *w == '#' || *w == '[') opens++;
        }
        cursor++;
      }
    }
    if (!oneLine) depth += opens;
    if (cursor < srcEnd) cursor++; // past the line break
  }
  return depth < 0 ? 0 : depth;
}

// Whether a line that starts, after its indent, with these len characters, followed by a space or
// its end, goes a step out from where rio_replIndent put it: end, else and case do.
int rio_replOutdent(const char *word, uint32_t len) {
  return (len == 3 && !memcmp(word, "end", 3)) ||
    (len == 4 && (!memcmp(word, "else", 4) || !memcmp(word, "case", 4)));
}

#endif
