// lexer.c - turning source text into tokens, and reporting compile errors. The rules for tokens:
// docs/spec/lexical.md.
#include "compiler.h"
#include <stddef.h>
#ifndef rio_NO_COMPILER

const char rio_msgMissingEnd[] = "missing 'end'";
const char rio_msgOptionalLast[] =
  "after an optional parameter (name?: T), the rest are optional too";
const char rio_msgUnclosedBracket[] = "unclosed bracket";
const char rio_msgExpectedExpr[] = "expected expression";

// ------------------------------------------------------------------ errors

// After an error, every token is the end of the source.
static void rio_stopReading(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  c->failed = 1;
  c->failTok = c->tok; // for going on after it: rio_setErrorFn
  c->failPeek = c->peek;
  c->tok.kind = c->peek.kind = rio_Tok_eof;
  c->tok.len = c->peek.len = 0;
}

// names the file being read, when it isn't the main source.
static void rio_setErrorFile(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  if (c->curFile >= 2) vm->errorFile = c->names + c->modules[c->curFile].file;
}

// An error with a position of its own (line 0: none).
void rio_failAt(rio_Vm *vm, int line, int col, int width, const char *message) {
  rio_Compiler *c = vm->compiler;
  if (c->failed) return;
  c->failMessage = message;
  rio_setError(vm, rio_ErrorKind_compile, line, col, width, message);
  rio_setErrorFile(vm);
  rio_stopReading(vm);
}

// The value just read (see rio_Compiler's item) starts at line and col, with width the width of
// its first token: it runs to the token before the current one, which comes after it.
void rio_itemDone(rio_Vm *vm, int line, int col, int width) {
  rio_Compiler *c = vm->compiler;
  c->item.line = line;
  c->item.col = col;
  c->item.width = c->prevLine == line && c->prevCol + c->prevWidth > col ?
    c->prevCol + c->prevWidth - col : width;
  c->item.afterLine = c->tok.line;
  c->item.afterCol = c->tok.col;
}

// An error at the current token; or, when the current token just ends a value (the line's end, a
// comma, a closing bracket or an assignment right after it), at that value, since the error is
// about it: a missing &, a type mismatch, an argument too many, a place that can't be assigned.
// aboutToken: it's the token's, as a syntax error is.
static void rio_failHere(rio_Vm *vm, const char *message, int aboutToken) {
  rio_Compiler *c = vm->compiler;
  rio_Token *t = &c->tok;
  int atPrev = t->newline || t->kind == rio_Tok_eof, n, i;
  if (c->failed) return; // only the first error counts
  c->failMessage = message;
  if (
    !aboutToken && c->item.line && c->item.afterLine == t->line && c->item.afterCol == t->col &&
    (atPrev || t->kind == ',' || t->kind == ')' || t->kind == ']' || t->kind == '}' ||
      t->kind == '=' || t->kind == rio_Tok_opAssign)
  ) {
    rio_setError(vm, rio_ErrorKind_compile, c->item.line, c->item.col, c->item.width, message);
    rio_setErrorFile(vm);
    rio_stopReading(vm);
    return;
  }
  if (atPrev) {
    n = rio_setError(vm, rio_ErrorKind_compile, c->prevLine, c->prevCol, c->prevWidth, message);
  } else {
    n = rio_setError(vm, rio_ErrorKind_compile, t->line, t->col, t->width, message);
  }
  if (!atPrev && t->len > 0) { // quote the token
    char *out = vm->errorText;
    n = rio_appendText(out, n, " near '");
    for (i = 0; i < t->len && i < 24 && n < rio_ERROR_BUF_SIZE - 2; i++) out[n++] = t->text[i];
    n = rio_appendText(out, n, "'");
    out[n] = 0;
  }
  rio_setErrorFile(vm);
  rio_stopReading(vm);
}

void rio_fail(rio_Vm *vm, const char *message) { rio_failHere(vm, message, 0); }

// An error about the current token itself, even when it starts a new line.
void rio_failAtToken(rio_Vm *vm, const char *message) {
  vm->compiler->tok.newline = 0;
  rio_failHere(vm, message, 1);
}

// ------------------------------------------------------------------ tokens

// In the order of rio_Tok_proc on.
#define rio_KEYWORD(w) {w, sizeof w - 1}
static const struct {
  const char *word;
  int len;
} rio_keywords[] = {
  rio_KEYWORD("proc"), rio_KEYWORD("struct"), rio_KEYWORD("if"), rio_KEYWORD("else"),
  rio_KEYWORD("for"), rio_KEYWORD("in"), rio_KEYWORD("end"), rio_KEYWORD("return"),
  rio_KEYWORD("break"), rio_KEYWORD("continue"), rio_KEYWORD("import"), rio_KEYWORD("include"),
  rio_KEYWORD("enum"), rio_KEYWORD("union"), rio_KEYWORD("switch"), rio_KEYWORD("case"),
  rio_KEYWORD("is"), rio_KEYWORD("nil"), rio_KEYWORD("and"), rio_KEYWORD("or"), rio_KEYWORD("not"),
  rio_KEYWORD("do"),
};
#undef rio_KEYWORD
#define rio_KEYWORD_MOST 8 // the longest: continue
// The keywords of each length, so a name is compared with only those: each one's place in
// rio_keywords, + 1 (a keyword added goes in both).
static const char rio_keywordsOfLength[rio_KEYWORD_MOST + 1][6] = {
  {0}, {0}, {3, 6, 17, 20, 22}, {5, 7, 18, 19, 21}, {1, 4, 13, 16}, {9, 14}, {2, 8, 11, 15}, {12},
  { 10 },
};
// A character of a name after its first: a letter, a digit, or _
static int rio_isNameChar(int c) {
  return (unsigned)((c | 32) - 'a') < 26u || (unsigned)(c - '0') < 10u || c == '_';
}

// Two-character operators: the pairs, and their tokens (negative: c= assignment for operator c); a
// pair's second character is one of rio_PAIR_SECOND's.
static const char rio_operatorPairs[] =
  "::" ":=" "==" "!=" "<=" ">=" "&&" "||" "<<" ">>" "->" "+=" "-=" "*=" "/=" "%=" "&=" "|=" "^=";
static const short rio_operatorTokens[] = {
  rio_Tok_colonColon, rio_Tok_colonEq, rio_Tok_eqEq, rio_Tok_notEq, rio_Tok_lessEq,
  rio_Tok_greaterEq, rio_Tok_and, rio_Tok_or, rio_Tok_shiftLeft, rio_Tok_shiftRight, rio_Tok_arrow,
  -'+', -'-', -'*', -'/', -'%', -'&', -'|', -'^',
};
#define rio_PAIR_SECOND(ch) \
  ((ch) == '=' || (ch) == ':' || (ch) == '&' || (ch) == '|' || (ch) == '<' || (ch) == '>')

static int rio_digitValue(int c, int base) { // -1: not a digit of this base
  int v = rio_isDigit(c) ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
  return v < base ? v : -1;
}

// The escapes (docs/spec/lexical.md): \n \t \r \0, \\ \" \' for the character itself, \xHH, a byte
// by its two hex digits, and \u{1F600}, a code point by its hex digits (in a string, as UTF-8).
static const char rio_msgUnknownEscape[] =
  "unknown escape (these work: \\n \\t \\r \\0 \\\\ \\\" \\' \\xHH \\u{HHHH})";
static const char rio_msgHexEscape[] = "\\x takes two hex digits: \\x1b";
static const char rio_msgUnicodeEscape[] =
  "\\u{...} takes 1 to 6 hex digits, a code point up to 10FFFF and not a surrogate "
  "(D800 to DFFF): \\u{1F600}";
// The message for a bad escape at p.
static const char *rio_escapeMessage(const char *p) {
  return *p == 'x' ? rio_msgHexEscape : *p == 'u' ? rio_msgUnicodeEscape : rio_msgUnknownEscape;
}
// The escape after a backslash, at p (before e): its byte (or \u{...}'s code point, which may be
// more than 255), and in *used how many characters it took; or -1 if it's none.
int rio_escapeAt(const char *p, const char *e, int *used) {
  int hi, lo;
  *used = 1;
  if (p >= e) return -1;
  if (*p == 'x') {
    if (e - p < 3 || (hi = rio_digitValue(p[1], 16)) < 0 || (lo = rio_digitValue(p[2], 16)) < 0) {
      return -1;
    }
    *used = 3;
    return hi << 4 | lo;
  }
  if (*p == 'u') { // \u{1F600}
    int32_t cp = 0;
    int n = 0, d;
    if (e - p < 4 || p[1] != '{') return -1;
    for (; n < 7 && p + 2 + n < e && (d = rio_digitValue(p[2 + n], 16)) >= 0; n++) cp = cp << 4 | d;
    if (
      !n || n > 6 || p + 2 + n >= e || p[2 + n] != '}' || cp > 0x10FFFF ||
      (cp >= 0xD800 && cp <= 0xDFFF)
    ) {
      return -1;
    }
    *used = 3 + n;
    return cp;
  }
  if (!*p || !strchr("ntr0\\\"'", *p)) return -1;
  return *p == 'n' ? '\n' : *p == 't' ? '\t' : *p == 'r' ? '\r' : *p == '0' ? 0 : (uint8_t)*p;
}

// Code point cp (up to 10FFFF) as UTF-8, into out: how many bytes, 1 to 4.
int rio_utf8(uint8_t *out, int32_t cp) {
  if (cp < 0x80) {
    out[0] = (uint8_t)cp;
    return 1;
  }
  if (cp < 0x800) {
    out[0] = (uint8_t)(0xC0 | cp >> 6);
    out[1] = (uint8_t)(0x80 | (cp & 63));
    return 2;
  }
  if (cp < 0x10000) {
    out[0] = (uint8_t)(0xE0 | cp >> 12);
    out[1] = (uint8_t)(0x80 | (cp >> 6 & 63));
    out[2] = (uint8_t)(0x80 | (cp & 63));
    return 3;
  }
  out[0] = (uint8_t)(0xF0 | cp >> 18);
  out[1] = (uint8_t)(0x80 | (cp >> 12 & 63));
  out[2] = (uint8_t)(0x80 | (cp >> 6 & 63));
  out[3] = (uint8_t)(0x80 | (cp & 63));
  return 4;
}

// An error in the token being lexed: there, and the token reads as the end.
#define rio_LEX_FAIL(message)       \
  do {                              \
    rio_fail(vm, message);          \
    t->kind = rio_Tok_eof;          \
    t->len = 0;                     \
    return;                         \
  } while (0)
#define rio_TOKEN_FAIL(message)                                      \
  do {                                                               \
    rio_failAt(vm, t->line, t->col, (int)(cursor - start), message); \
    t->kind = rio_Tok_eof;                                           \
    t->len = 0;                                                      \
    return;                                                          \
  } while (0)

// 123, 1_000, 0xFF, 0b1010, 1.5, 2e-3: an _ may go between any two digits. cursor is at the
// first digit.
static void rio_lexNumberAt(rio_Vm *vm, rio_Token *t, const char *cursor, const char *start) {
  rio_Compiler *c = vm->compiler;
  const char *srcEnd = c->srcEnd;
  uint32_t v = 0;
  double d = 0, scale = 1;
  int isFloat = 0, base = 10, digits = 0, tooBig = 0, k;
  // One spelling, as Rust's and Odin's.
  if (*cursor == '0' && cursor + 1 < srcEnd && (cursor[1] == 'X' || cursor[1] == 'B')) {
    rio_TOKEN_FAIL("0x and 0b are written in lowercase");
  }
  if (*cursor == '0' && cursor + 1 < srcEnd && (cursor[1] == 'x' || cursor[1] == 'b')) {
    base = cursor[1] == 'x' ? 16 : 2;
    cursor += 2;
  }
  while (cursor < srcEnd && (k = rio_digitValue(*cursor, base)) >= 0) {
    if ((uint64_t)v * (uint32_t)base + (uint32_t)k > 0xFFFFFFFFu) tooBig = 1;
    v = v * (uint32_t)base + (uint32_t)k;
    d = d * 10 + k;
    digits++;
    cursor++;
    if (cursor + 1 < srcEnd && *cursor == '_' && rio_digitValue(cursor[1], base) >= 0) cursor++;
  }
  if (!digits) {
    rio_TOKEN_FAIL(base == 16 ? "hex digits expected after 0x" : "binary digits expected after 0b");
  }
  if (base == 10) {
    if (cursor + 1 < srcEnd && *cursor == '.' && rio_isDigit(cursor[1])) {
      for (isFloat = 1, cursor++; cursor < srcEnd && rio_isDigit(*cursor); cursor++) {
        d += (*cursor - '0') * (scale /= 10);
        if (cursor + 2 < srcEnd && cursor[1] == '_' && rio_isDigit(cursor[2])) cursor++;
      }
    }
    if (cursor < srcEnd && (*cursor == 'e' || *cursor == 'E')) {
      int negative = 0, x = 0;
      cursor++;
      if (cursor < srcEnd && (*cursor == '-' || *cursor == '+')) negative = *cursor++ == '-';
      if (cursor >= srcEnd || !rio_isDigit(*cursor)) rio_TOKEN_FAIL("exponent digits expected");
      while (cursor < srcEnd && rio_isDigit(*cursor)) { // past 1000 it's inf or 0 anyway
        if (x < 1000) x = x * 10 + (*cursor - '0');
        cursor++;
        if (cursor + 1 < srcEnd && *cursor == '_' && rio_isDigit(cursor[1])) cursor++;
      }
      while (x--) d = negative ? d / 10 : d * 10;
      isFloat = 1;
    }
  }
  // 1__0, 1_, 0b102, 0xFG, 12px
  if (cursor < srcEnd && (rio_isAlpha(*cursor) || rio_isDigit(*cursor))) {
    const char *bad = cursor;
    int underscore = 0;
    while (cursor < srcEnd && (rio_isAlpha(*cursor) || rio_isDigit(*cursor))) {
      underscore |= *cursor++ == '_';
    }
    rio_TOKEN_FAIL(
      underscore ? "_ goes between digits" : base == 2 &&
        rio_isDigit(*bad) ? "binary digits are 0 and 1" : "bad number"
    );
  }
  if ((cursor >= srcEnd && c->text.read && !c->textDone) || cursor - start >= rio_TOKEN_MOST) {
    rio_TOKEN_FAIL("number too long");
  }
  if (tooBig && !isFloat) rio_TOKEN_FAIL("number too big for Int (32 bits)");
  // 2147483648 fits only after a minus sign (in a -D value, or right after a '-' token).
  if (
    base == 10 && !isFloat && v > 0x7FFFFFFFu &&
    !(v == 0x80000000u && (c->lexingNegative || (t == &c->peek && c->tok.kind == '-')))
  ) {
    rio_TOKEN_FAIL(
      "number too big for Int (the most is 2147483647; hex and binary can give any 32 bits)"
    );
  }
  t->kind = isFloat ? rio_Tok_float : rio_Tok_int;
  if (isFloat) {
    t->val.f = (float)d;
  } else {
    t->val.u = v;
  }
  t->len = t->width = (int)(cursor - start);
  c->cursor = cursor;
}

// ------------------------------------------------------------------ reading a part at a time

// Whether p is in the window (where a text read a part at a time is).
static int rio_inWindow(const rio_Compiler *c, const char *p) {
  return c->text.read && p && p >= c->window && p <= c->window + c->windowSize;
}

// Bytes a token needs to have ahead of it: half the window (a name, a number, an operator).
static uint32_t rio_aheadBytes(const rio_Compiler *c) {
  return c->windowSize / 2 < 256 ? c->windowSize / 2 : 256;
}

// More of a text read a part at a time, into its window: what's from keep on stays (and the tokens
// read, from where they start: they may still be wanted), moved down to the window's start, and
// more is read after it. How far it moved (each pointer into the window moves down by that), or -1
// if no more can come (its end, or no room for it).
static ptrdiff_t rio_refill(rio_Vm *vm, const char *keep) {
  rio_Compiler *c = vm->compiler;
  char *w = c->window;
  ptrdiff_t shift;
  uint32_t have;
  int n;
  if (!c->text.read || c->textDone || c->failed) return -1;
  if (rio_inWindow(c, c->tok.text) && c->tok.text < keep) keep = c->tok.text;
  if (rio_inWindow(c, c->peek.text) && c->peek.text < keep) keep = c->peek.text;
  shift = keep - w;
  have = (uint32_t)(c->srcEnd - keep);
  if (shift) {
    memmove(w, keep, have);
    c->srcAt += (uint32_t)shift;
    c->srcEnd -= shift;
    if (rio_inWindow(c, c->cursor)) c->cursor -= shift;
    if (rio_inWindow(c, c->tok.text)) c->tok.text -= shift;
    if (rio_inWindow(c, c->peek.text)) c->peek.text -= shift;
  }
  if (have >= c->windowSize) { // all of it wanted still: no room
    rio_failAt(vm, c->line, 0, 0, "source window too small (rio_setSourceWindow)");
    return -1;
  }
  n = c->text.read(c->text.readData, w + have, c->srcAt + have, c->windowSize - have);
  if (n < 0) {
    rio_failAt(vm, c->line, 0, 0, "can't read the source");
    c->textDone = 1;
    return -1;
  }
  if ((uint32_t)n < c->windowSize - have) c->textDone = 1; // fewer than asked: its end, read
  c->srcEnd = w + have + n;
  return shift;
}

// A token's text, out of the window (which moves on), into a copy of its own: one the other token
// isn't using.
static void rio_rescue(rio_Compiler *c, rio_Token *t, const rio_Token *other) {
  char *to = other->text == c->tokenCopy[0] ? c->tokenCopy[1] : c->tokenCopy[0];
  if (!rio_inWindow(c, t->text) || t->kind == rio_Tok_string) return;
  memcpy(to, t->text, (size_t)(t->len < rio_TOKEN_MOST ? t->len : rio_TOKEN_MOST));
  t->text = to;
}

// More after cursor, moving cursor, s, start and srcEnd with the text: whether there's any.
static int rio_more(
  rio_Vm *vm, const char **cursor, const char **s, const char **start, const char **srcEnd,
  const char *keep
) {
  ptrdiff_t d = rio_refill(vm, keep);
  if (d < 0) return 0;
  *cursor -= d;
  *s -= d;
  *start -= d;
  *srcEnd = vm->compiler->srcEnd;
  return *cursor < *srcEnd;
}

// Whether more of the text could come (it's read a part at a time, and its end hasn't been).
static int rio_moreToCome(const rio_Compiler *c) { return c->text.read && !c->textDone; }

// The window, read again from at, the cursor at cursorAt (at or after at).
static void rio_reread(rio_Vm *vm, uint32_t at, uint32_t cursorAt) {
  rio_Compiler *c = vm->compiler;
  int n;
  // The tokens read: copied out first, the window's text changing.
  rio_rescue(c, &c->tok, &c->peek);
  rio_rescue(c, &c->peek, &c->tok);
  n = c->text.read(c->text.readData, c->window, at, c->windowSize);
  if (n < 0) {
    rio_failAt(vm, c->line, 0, 0, "can't read the source");
    n = 0;
  }
  c->src = c->window;
  c->srcAt = at;
  c->srcEnd = c->window + n;
  c->textDone = (uint32_t)n < c->windowSize; // fewer than asked: its end, read
  c->cursor = c->src + (cursorAt - at < (uint32_t)n ? cursorAt - at : (uint32_t)n);
}

const char *rio_lookAhead(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  uint32_t at = c->tok.at;
  if (!c->text.read) return c->src + (at - c->srcAt);
  if (
    at >= c->srcAt && at <= rio_at(c, c->srcEnd) &&
    (c->textDone || (uint32_t)(rio_at(c, c->srcEnd) - at) >= rio_aheadBytes(c))
  ) {
    return c->src + (at - c->srcAt); // there, and enough after it
  }
  // Else read again from there: the cursor's near after it.
  rio_reread(vm, at, rio_at(c, c->cursor));
  return c->src;
}

// The token at the cursor, into t.
void rio_lex(rio_Vm *vm, rio_Token *t) {
  rio_Compiler *c = vm->compiler;
  const char *cursor = c->cursor, *srcEnd = c->srcEnd, *s = cursor, *start = cursor;
  int newline = 0, i;
#define rio_MORE() (cursor < srcEnd || rio_more(vm, &cursor, &s, &start, &srcEnd, cursor))
  if (c->failed) {
    t->kind = rio_Tok_eof;
    t->len = 0;
    t->newline = 0;
    return;
  }
  if (c->text.read) { // the tokens read: copied out, so the window can move on
    rio_rescue(c, &c->tok, &c->peek);
    if (t != &c->peek) rio_rescue(c, &c->peek, &c->tok);
    t->text = ""; // what t was: done with, the token before, rio_next's to keep
    t->len = 0;
  }
  for (;;) { // space and comments
    while (rio_MORE() && rio_isSpace(*cursor)) {
      if (*cursor == '\n') {
        newline = 1;
        c->line++;
        c->lineAt = rio_at(c, cursor + 1);
      }
      cursor++;
    }
    if (cursor < srcEnd && *cursor == '#') { // comments run to the end of the line
      while (rio_MORE() && *cursor != '\n') cursor++;
      continue;
    }
    // A token's worth ahead.
    if (rio_moreToCome(c) && (uint32_t)(srcEnd - cursor) < rio_aheadBytes(c)) {
      rio_more(vm, &cursor, &s, &start, &srcEnd, cursor);
    }
    // A habit from other languages.
    if (cursor + 1 < srcEnd && cursor[0] == '/' && (cursor[1] == '/' || cursor[1] == '*')) {
      rio_failAt(vm, c->line, (int)(rio_at(c, cursor) - c->lineAt) + 1, 2, "comments start with #");
      t->kind = rio_Tok_eof;
      t->len = 0;
      return;
    }
    if (cursor < srcEnd && (*cursor == '#' || rio_isSpace(*cursor))) {
      continue; // more of them, read now
    }
    break;
  }
  t->newline = (uint8_t)newline;
  t->line = c->line;
  t->col = (int)(rio_at(c, cursor) - c->lineAt) + 1;
  t->at = rio_at(c, cursor);
  t->text = s = start = cursor;
  t->op = 0;
  t->val.i = 0;
  if (cursor >= srcEnd) {
    t->kind = rio_Tok_eof;
    t->len = t->width = 0;
    c->cursor = srcEnd;
    return;
  }
  if (rio_isAlpha(*cursor)) { // a name or keyword
    while (cursor < srcEnd && rio_isNameChar(*cursor)) cursor++;
    if ((cursor >= srcEnd && rio_moreToCome(c)) || cursor - s >= rio_TOKEN_MOST) {
      rio_TOKEN_FAIL("name too long (255 characters at most)");
    }
    t->kind = rio_Tok_id;
    // Rio's words start with a small letter: those of its length, a first letter, then the rest.
    if (*s >= 'a' && *s <= 'z' && cursor - s <= rio_KEYWORD_MOST) {
      const char *k = rio_keywordsOfLength[cursor - s];
      for (; *k; k++) {
        if (
          rio_keywords[*k - 1].word[0] == *s &&
          !memcmp(rio_keywords[*k - 1].word, s, (size_t)(cursor - s))
        ) {
          t->kind = rio_Tok_proc + *k - 1;
          break;
        }
      }
    }
  } else if (rio_isDigit(*cursor)) {
    rio_lexNumberAt(vm, t, cursor, start);
    return;
  } else if (*cursor == '"') {
    // The bytes between the quotes, escapes done, straight into the pool (as they're read). A line
    // with no closing quote ends the string with a line break (the spaces and tabs before it left
    // out), and the string goes on if the next line starts with a quote, after its indent.
    uint8_t *out = c->pool + c->poolUsed;
    uint32_t room = c->poolCap - c->poolUsed, n = 0, kept = 0;
    int width = -1;
    t->text = ""; // its bytes: in the pool, so the window needn't keep it
    t->len = 0;
    for (;;) { // a line's part
      const char *q;
      for (cursor++; rio_MORE() && *cursor != '"' && *cursor != '\n'; cursor++) {
        int ch = (uint8_t)*cursor, escaped = ch == '\\';
        if (escaped) {
          int used;
          cursor++;
          if (!rio_MORE()) break;
          // Its digits too.
          if ((*cursor == 'x' && srcEnd - cursor < 3) || (*cursor == 'u' && srcEnd - cursor < 10)) {
            rio_more(vm, &cursor, &s, &start, &srcEnd, cursor);
          }
          if ((ch = rio_escapeAt(cursor, srcEnd, &used)) < 0) {
            rio_failAt(
              vm, c->line, (int)(rio_at(c, cursor - 1) - c->lineAt) + 1, *cursor == 'x' ? 4 : 2,
              rio_escapeMessage(cursor)
            );
            t->kind = rio_Tok_eof;
            t->len = 0;
            return;
          }
          if (*cursor == 'u') { // a code point: its UTF-8 bytes
            cursor += used - 1;
            if (n + 4 > room) {
              n = room;
              break;
            }
            n += (uint32_t)rio_utf8(out + n, ch);
            kept = n;
            continue;
          }
          cursor += used - 1;
        }
        if (n >= room) break;
        out[n++] = (uint8_t)ch;
        // What an open line keeps.
        if (escaped || (ch != ' ' && ch != '\t' && ch != '\r')) kept = n;
      }
      // The room full: compiled again, the code packed, the tables as they were used.
      if (n >= room) {
        if (vm->compiler && !vm->compiler->full && vm->errorKind == rio_ErrorKind_none) {
          vm->compiler->full = rio_Table_room;
        }
        rio_failAt(vm, t->line, t->col, 1, "out of compiler memory");
        t->kind = rio_Tok_eof;
        t->len = 0;
        return;
      }
      if (cursor < srcEnd && *cursor == '"') { // closed
        cursor++;
        if (width < 0) width = (int)(rio_at(c, cursor) - t->at);
        break;
      }
      if (width < 0) width = (int)(rio_at(c, cursor) - t->at);
      n = kept; // open: its line break, and the next line's part, if it starts with a quote
      out[n++] = '\n';
      kept = n;
      if (cursor >= srcEnd) break;
      q = cursor + 1;
      while (
        (q < srcEnd || rio_more(vm, &q, &cursor, &start, &srcEnd, cursor)) &&
        (*q == ' ' || *q == '\t')
      ) {
        q++;
      }
      if (q >= srcEnd || *q != '"') break; // else the line break stays, ending the statement
      c->line++;
      c->lineAt = rio_at(c, cursor + 1);
      cursor = q;
    }
    t->kind = rio_Tok_string;
    t->text = (const char *)out;
    t->len = (int)n;
    t->val.u = rio_keepString(vm, n);
    t->width = width;
    c->cursor = cursor;
    return;
  } else if (*cursor == '\'') { // a character: its code, as an Int
    int ch = cursor + 1 < srcEnd ? cursor[1] : 0;
    cursor += 2;
    if (ch == '\\' && cursor < srcEnd) {
      int used;
      // \u{...}: its code point.
      if ((ch = rio_escapeAt(cursor, srcEnd, &used)) < 0) rio_TOKEN_FAIL(rio_escapeMessage(cursor));
      cursor += used;
    }
    if (cursor >= srcEnd || *cursor != '\'') rio_LEX_FAIL("bad char literal");
    cursor++;
    t->kind = rio_Tok_int;
    t->val.i = ch;
  } else if (
    cursor + 2 < srcEnd && cursor[0] == '.' && cursor[1] == '.' &&
    (cursor[2] == '<' || cursor[2] == '=')
  ) {
    t->kind = cursor[2] == '<' ? rio_Tok_rangeExcl : rio_Tok_rangeIncl;
    cursor += 3;
  } else if (cursor + 2 < srcEnd && cursor[0] == '>' && cursor[1] == '>' && cursor[2] == '>') {
    // >>> or >>>=
    if (cursor + 3 < srcEnd && cursor[3] == '=') {
      t->kind = rio_Tok_opAssign;
      t->op = rio_Tok_shiftRightU;
      cursor += 4;
    } else {
      t->kind = rio_Tok_shiftRightU;
      cursor += 3;
    }
  } else if (
    cursor + 2 < srcEnd && (cursor[0] == '<' || cursor[0] == '>') && cursor[1] == cursor[0] &&
    cursor[2] == '='
  ) { // <<= >>=
    t->kind = rio_Tok_opAssign;
    t->op = cursor[0] == '<' ? rio_Tok_shiftLeft : rio_Tok_shiftRight;
    cursor += 3;
  } else { // one character, or a pair
    t->kind = *cursor++;
    for (
      i = 0;
      cursor < srcEnd && rio_PAIR_SECOND(*cursor) &&
        i < (int)(sizeof rio_operatorTokens / sizeof rio_operatorTokens[0]);
      i++
    ) {
      if (rio_operatorPairs[i * 2] == cursor[-1] && rio_operatorPairs[i * 2 + 1] == *cursor) {
        cursor++;
        if (rio_operatorTokens[i] < 0) {
          t->kind = rio_Tok_opAssign;
          t->op = -rio_operatorTokens[i];
        } else {
          t->kind = rio_operatorTokens[i];
        }
        break;
      }
    }
    if (t->kind == rio_Tok_and || t->kind == rio_Tok_or) {
      rio_TOKEN_FAIL(t->kind == rio_Tok_and ? "write and instead of &&" : "write or instead of ||");
    }
    if (t->kind == '!') rio_TOKEN_FAIL("write not instead of !");
  }
  t->len = t->width = (int)(cursor - s);
  c->cursor = cursor;
  // References: maybe the declaration's own name.
  if (vm->refs && t->kind == rio_Tok_id && rio_refNamed(vm, t->text, t->len)) rio_refToken(vm, t);
#undef rio_MORE
}

// Move on a token (noting, for a value standing for its field, the last name read: rio_punField).
void rio_next(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  if (c->tok.kind == rio_Tok_id) {
    c->lastNameLen = c->tok.len < (int)sizeof c->lastName ? c->tok.len : -1;
    if (c->lastNameLen > 0) memcpy(c->lastName, c->tok.text, (size_t)c->lastNameLen);
    if (vm->refs) vm->refs->lastName = rio_tokPos(&c->tok);
  } else if (c->tok.kind != '.') {
    c->pathBreaks++;
  }
  c->prevLine = c->tok.line;
  c->prevCol = c->tok.col;
  c->prevWidth = c->tok.width;
  c->tok = c->peek;
  rio_lex(vm, &c->peek);
  // A check, stopped: ended as an error ends it.
  if (vm->checkStop && vm->checking && !++c->stopPoll && !vm->stopped && vm->checkStop(vm)) {
    vm->stopped = 1;
    c->failed = 0; // the message the check says: this, whatever came first; it's not reported
    rio_failAt(vm, 0, 0, 0, "stopped");
  }
}

void rio_expect(rio_Vm *vm, int kind, const char *message) {
  if (vm->compiler->tok.kind != kind) {
    rio_failHere(vm, message, 1); // the token's: what should be there isn't
    return;
  }
  rio_next(vm);
}

// The token after the lookahead, without consuming anything.
int rio_peekAfterNext(rio_Vm *vm) {
  rio_Compiler *c = vm->compiler;
  uint32_t cursorAt = rio_at(c, c->cursor), lineAt = c->lineAt, poolUsed = c->poolUsed;
  int line = c->line;
  rio_Token t;
  rio_lex(vm, &t);
  // Where it was: the text may have moved in its window.
  if (cursorAt >= c->srcAt) {
    c->cursor = c->src + (cursorAt - c->srcAt);
  } else { // or moved on past it: read again from there
    rio_reread(vm, cursorAt, cursorAt);
  }
  c->lineAt = lineAt;
  c->line = line;
  c->poolUsed = poolUsed; // a string's bytes: lexed again, when it's read
  return t.kind;
}

// Reading the current text from at.
void rio_readFrom(rio_Vm *vm, uint32_t at, uint32_t lineAt, int line) {
  rio_Compiler *c = vm->compiler;
  c->lineAt = lineAt;
  c->line = line;
  if (c->text.read) { // a part at a time: the window, from there
    if (!c->window) { // the room full: read again with tables that leave room for it
      if (!c->full) c->full = rio_Table_room;
      rio_failAt(vm, 0, 0, 0, "no room for a window to read the source through");
      return;
    }
    // What's in the window now is the text before: done with.
    if (rio_inWindow(c, c->tok.text)) c->tok.text = "";
    if (rio_inWindow(c, c->peek.text)) c->peek.text = "";
    c->src = c->cursor = c->srcEnd = c->window;
    c->srcAt = at;
    c->textDone = 0;
    rio_refill(vm, c->window);
    return;
  }
  c->src = c->text.src;
  c->srcEnd = c->src + c->text.len;
  c->srcAt = 0;
  c->cursor = c->src + (at < c->text.len ? at : c->text.len);
}

const char *rio_keep(rio_Vm *vm, const char *s, int n) {
  rio_Compiler *c = vm->compiler;
  char *at;
  // text that stays where it is: no copy.
  if (
    !c->window || s < c->tokenCopy[0] || (s >= c->keep && s < c->window) ||
    s > c->window + c->windowSize
  ) {
    return s;
  }
  at = c->keep + c->keepUsed;
  if (n < 0 || n > (int)(rio_KEEP_BYTES - c->keepUsed)) {
    rio_fail(vm, "too many names in one statement");
    return c->keep;
  }
  memcpy(at, s, (size_t)n);
  c->keepUsed += (uint32_t)n;
  return at;
}

// Lexes text (a -D value, after any minus sign) as a number, into t. Returns whether all of it is
// one number; when it isn't, any error that made is undone, and nothing else changes.
int rio_lexNumber(rio_Vm *vm, const char *text, rio_Token *t) {
  rio_Compiler *c = vm->compiler;
  const char *src = c->src, *cursor = c->cursor, *srcEnd = c->srcEnd, *failMessage = c->failMessage;
  uint32_t srcAt = c->srcAt, lineAt = c->lineAt;
  const char *errorFile = vm->errorFile;
  int line = c->line, negative = *text == '-', errorKind = vm->errorKind, ok;
  rio_Token tok = c->tok, peek = c->peek;
  rio_SourceFn read = c->text.read;
  char errorText[rio_ERROR_BUF_SIZE];
  if (c->failed) return 0;
  c->text.read = 0; // text in memory, whatever the file's read as
  memcpy(errorText, vm->errorText, sizeof errorText);
  c->src = c->cursor = text + negative;
  c->srcAt = 0;
  c->srcEnd = text + strlen(text);
  c->lexingNegative = negative;
  rio_lex(vm, t);
  c->lexingNegative = 0;
  ok = !c->failed && (t->kind == rio_Tok_int || t->kind == rio_Tok_float) && c->cursor == c->srcEnd;
  if (c->failed) { // not a number after all (12px, 1_): undo the error
    c->failed = 0;
    c->tok = tok;
    c->peek = peek;
    vm->errorKind = errorKind;
    memcpy(vm->errorText, errorText, sizeof errorText);
    c->failMessage = failMessage;
    vm->errorFile = errorFile;
  }
  c->text.read = read;
  c->src = src;
  c->cursor = cursor;
  c->srcEnd = srcEnd;
  c->srcAt = srcAt;
  c->line = line;
  c->lineAt = lineAt;
  if (ok && negative) {
    if (t->kind == rio_Tok_int) {
      t->val.u = 0u - t->val.u;
    } else {
      t->val.f = -t->val.f;
    }
  }
  return ok;
}

#endif
