// image.c - a compiled program as bytes, and loading one into a vm, which needs no compiler.
//
// The layout, little-endian as memory is:
// - a header of 32-bit words (rio_ImageHeader below);
// - each ffi function's name and sig, each 0-terminated;
// - each registered host module source it was made with (see rio_addSource): its name, and its
//   hash as 8 hex digits, each 0-terminated;
// - padding to 4 bytes;
// - the code, unless it lives in memory;
// - the constants;
// - the finalized block [top, end): the code when it lives in memory (header word codeAt is its
//   address), strings, exports, lines, procs, modules, and the native procs' machine code (see
//   rio_jit: header word jitAt is its start, and jitStamp is the build of rio it's for, the only
//   one that loads it).
// All other memory starts as zero.
#include "internal.h"

typedef enum {
  rio_Image_magic, rio_Image_version, rio_Image_memSize, rio_Image_codeLen, rio_Image_constCount,
  rio_Image_constCap, rio_Image_callStackAt, rio_Image_top, rio_Image_end, rio_Image_exportsAt,
  rio_Image_exportCount, rio_Image_linesAt, rio_Image_linesSize, rio_Image_modulesAt,
  rio_Image_moduleCount, rio_Image_procCount, rio_Image_procsAt, rio_Image_ffiCount,
  rio_Image_codeAt, rio_Image_freeAt, rio_Image_sourceCount, rio_Image_jitAt, rio_Image_jitStamp,
  rio_Image_headerWords,
} rio_ImageHeader;
// The versions:
// 3: logv and pushv, numbered among the others. 4: freeAt. 5: pushf. 6: bpack, geti, seti.
// 7: bitfields in descriptors. 8: enums 0 to n - 1. 9: forby, ranges printed. 10: bchk, bitfields'
// value descriptors. 11: host module sources' hashes. 12: ushr. 13: pnum. 14: idxv, copyv, swapv.
// 15: scmp. 16: slots from each proc's frame, calls by proc number. 17: pcs in 4-byte units, short
// instructions. 18: short forms reading constants and globals, K and G. 19: native procs' machine
// code, jitAt to end, for one build (jitStamp). 20: sort.
#define rio_IMAGE_VERSION 20

#define rio_IMAGE_MAGIC 0x494F4952u // "RIOI"

// A hash as 8 hex digits, 0-terminated, into out, which holds 9 bytes.
static rio_NOINLINE void rio_hex8(char *out, uint32_t hash) {
  int k;
  for (k = 0; k < 8; k++) out[k] = "0123456789abcdef"[hash >> (28 - 4 * k) & 15];
  out[8] = 0;
}

static int rio_littleEndian(void) {
  uint32_t one = 1;
  return *(uint8_t *)&one == 1;
}

// ------------------------------------------------------------------ saving

#ifndef rio_NO_COMPILER
static uint32_t rio_blockEnd(rio_Vm *vm) {
  return vm->jitAt ?
    vm->jitEnd : vm->modulesAt + vm->moduleCount * (uint32_t)sizeof(rio_ModuleCode);
}

// Where the code is in memory, or 0 when it is in the host's buffer.
static uint32_t rio_codeAt(rio_Vm *vm) {
  uint8_t *p = (uint8_t *)vm->code;
  return p >= vm->mem && p < vm->mem + vm->memSize ? (uint32_t)(p - vm->mem) : 0;
}

// Fills in the header, and returns the image's whole size, or 0 if there's nothing to save.
static rio_NOINLINE uint32_t rio_imageHeader(rio_Vm *vm, uint32_t *header) {
  uint32_t size = rio_Image_headerWords * 4, i;
  // codeLen is that of code apart from the block.
  uint32_t end = rio_blockEnd(vm), codeAt = rio_codeAt(vm), codeLen = codeAt ? 0 : vm->codeLen;
  if (!vm->ready || vm->inRepl || vm->running || !rio_littleEndian()) return 0;
  for (i = vm->constCap * 4; i < vm->top; i++) {
    if (vm->mem[i]) return 0; // it has run, so memory isn't fresh
  }
  for (i = 0; i < (uint32_t)vm->ffiCount; i++) {
    size += (uint32_t)(strlen(vm->ffi[i].name) + strlen(vm->ffi[i].sig) + 2);
  }
  header[rio_Image_sourceCount] = 0;
  for (i = 0; i < (uint32_t)vm->sourceCount; i++) {
    if (vm->sourcesUsed >> i & 1) {
      size += (uint32_t)strlen(vm->sources[i].name) + 1 + 9;
      header[rio_Image_sourceCount]++;
    }
  }
  size = rio_align4(size);
  size += codeLen * 4u + vm->constCap * 4 + (end - vm->top); // the code is in 4-byte units
  header[rio_Image_magic] = rio_IMAGE_MAGIC;
  header[rio_Image_version] = rio_IMAGE_VERSION;
  header[rio_Image_codeAt] = codeAt;
  header[rio_Image_memSize] = vm->memSize;
  header[rio_Image_codeLen] = vm->codeLen;
  header[rio_Image_constCount] = vm->constCount;
  header[rio_Image_constCap] = vm->constCap;
  header[rio_Image_callStackAt] = vm->callStackAt;
  header[rio_Image_freeAt] = vm->freeAt;
  header[rio_Image_top] = vm->top;
  header[rio_Image_end] = end;
  header[rio_Image_exportsAt] = vm->exportsAt;
  header[rio_Image_exportCount] = vm->exportCount;
  header[rio_Image_linesAt] = vm->linesAt;
  header[rio_Image_linesSize] = vm->linesSize;
  header[rio_Image_modulesAt] = vm->modulesAt;
  header[rio_Image_moduleCount] = vm->moduleCount;
  header[rio_Image_procCount] = (uint32_t)vm->procCount;
  header[rio_Image_procsAt] = (uint32_t)((uint8_t *)vm->procs - vm->mem);
  header[rio_Image_ffiCount] = (uint32_t)vm->ffiCount;
  header[rio_Image_jitAt] = vm->jitAt;
  header[rio_Image_jitStamp] = vm->jitAt ? rio_jitStamp() : 0;
  return size;
}

// Writes the image in its parts, straight from the vm, with no copy of it all at once. It is kept
// apart, since rio_saveImage calls it.
rio_NOINLINE uint32_t rio_writeImage(rio_Vm *vm, rio_WriteFn write, void *userData) {
  uint32_t header[rio_Image_headerWords], size = rio_imageHeader(vm, header), at = sizeof header;
  uint32_t i;
  static const uint8_t zeros[4] = {0};
  if (!size || write(userData, header, sizeof header)) return 0;
  for (i = 0; i < (uint32_t)vm->ffiCount; i++) {
    uint32_t nameSize = (uint32_t)strlen(vm->ffi[i].name) + 1,
      sigSize = (uint32_t)strlen(vm->ffi[i].sig) + 1;
    if (write(userData, vm->ffi[i].name, nameSize) || write(userData, vm->ffi[i].sig, sigSize)) {
      return 0;
    }
    at += nameSize + sigSize;
  }
  // The sources it was made with: name and hash.
  for (i = 0; i < (uint32_t)vm->sourceCount; i++) {
    char hex[9];
    uint32_t nameSize = (uint32_t)strlen(vm->sources[i].name) + 1;
    if (!(vm->sourcesUsed >> i & 1)) continue;
    rio_hex8(hex, vm->sources[i].hash);
    if (write(userData, vm->sources[i].name, nameSize) || write(userData, hex, 9)) return 0;
    at += nameSize + 9;
  }
  if ((at & 3) && write(userData, zeros, 4 - (at & 3))) return 0;
  // The code is in units.
  if (!header[rio_Image_codeAt] && write(userData, vm->code, vm->codeLen * 4u)) return 0;
  if (
    write(userData, vm->mem, vm->constCap * 4) ||
    write(userData, vm->mem + vm->top, header[rio_Image_end] - vm->top)
  ) {
    return 0;
  }
  return size;
}

typedef struct {
  uint8_t *at;
} rio_ImageOut;
static int rio_toMemory(void *userData, const void *bytes, uint32_t n) {
  rio_ImageOut *out = (rio_ImageOut *)userData;
  memcpy(out->at, bytes, n);
  out->at += n;
  return 0;
}

uint32_t rio_saveImage(rio_Vm *vm, void *out, uint32_t cap) {
  uint32_t header[rio_Image_headerWords], size = rio_imageHeader(vm, header);
  rio_ImageOut imageOut;
  if (!out || !size) return size;
  if (cap < size) return 0;
  imageOut.at = (uint8_t *)out;
  return rio_writeImage(vm, rio_toMemory, &imageOut);
}
#endif

// ------------------------------------------------------------------ loading

static int rio_imageError(rio_Vm *vm, const char *message) {
  char text[rio_ERROR_BUF_SIZE];
  int textLen = rio_appendText(text, 0, "image: ");
  textLen = rio_appendText(text, textLen, message);
  text[textLen] = 0;
  rio_setError(vm, rio_ErrorKind_compile, 0, 0, 0, text);
  return -1;
}

// Whether the header's sizes and addresses fit together, and in the memory it asks for.
static int rio_headerOk(const uint32_t *header) {
  uint32_t mem = header[rio_Image_memSize], top = header[rio_Image_top],
    end = header[rio_Image_end];
  uint32_t procs = header[rio_Image_procsAt], modules = header[rio_Image_modulesAt],
    exports = header[rio_Image_exportsAt];
  uint32_t lines = header[rio_Image_linesAt], code = header[rio_Image_codeAt];
  return !(
    header[rio_Image_constCap] > mem / 4 ||
    header[rio_Image_constCount] > header[rio_Image_constCap] ||
    top < header[rio_Image_constCap] * 4 || end < top || end > mem ||
    header[rio_Image_callStackAt] > top || header[rio_Image_freeAt] > top ||
    header[rio_Image_procCount] > 65535 || header[rio_Image_moduleCount] > 65535 ||
    header[rio_Image_exportCount] > mem / sizeof(rio_Export) ||
    procs < top || procs + header[rio_Image_procCount] * sizeof(rio_Proc) > end ||
    modules < top ||
    (header[rio_Image_jitAt] ?
      modules + header[rio_Image_moduleCount] * sizeof(rio_ModuleCode) > header[rio_Image_jitAt] ||
        header[rio_Image_jitAt] >= end || (header[rio_Image_jitAt] & 3) :
      modules + header[rio_Image_moduleCount] * sizeof(rio_ModuleCode) != end) ||
    exports < top || exports + header[rio_Image_exportCount] * sizeof(rio_Export) > end ||
    lines < top || lines + header[rio_Image_linesSize] > end || (procs & 1) ||
    (code && (code < top || (code & 7) || code + header[rio_Image_codeLen] * 4u > end))
  );
}

// The start of a load, the same either way. Returns 0, or -1 with the error set.
static int rio_loadStart(rio_Vm *vm, uint32_t len) {
  vm->ready = 0;
  vm->inRepl = 0;
  vm->compiler = 0, vm->compilerRoom = 0;
  vm->errorKind = rio_ErrorKind_none;
  vm->errorText[0] = 0;
  vm->jitAt = vm->jitEnd = 0;
  if (vm->running) return rio_imageError(vm, "rio is running");
  if (!rio_littleEndian()) return rio_imageError(vm, "needs a little-endian host");
  if (len < rio_Image_headerWords * 4) return rio_imageError(vm, "too short");
  return 0;
}
static int rio_headerChecks(rio_Vm *vm, const uint32_t *header) {
  if (header[rio_Image_magic] != rio_IMAGE_MAGIC) return rio_imageError(vm, "not a rio image");
  if (header[rio_Image_version] != rio_IMAGE_VERSION) {
    return rio_imageError(vm, "unsupported version");
  }
  if (header[rio_Image_memSize] > vm->memSize) return rio_imageError(vm, "needs more memory");
  if (
    !header[rio_Image_codeAt] &&
    header[rio_Image_codeLen] * 4u > vm->hostCodeCap * (uint32_t)sizeof(rio_Instr)
  ) {
    return rio_imageError(
      vm,
      vm->hostCode ? "code too large" : "its code goes in a separate buffer, and this vm has none"
    );
  }
  if (header[rio_Image_ffiCount] > rio_MAX_FFI) return rio_imageError(vm, "too many ffi functions");
  if (header[rio_Image_sourceCount] > 16) return rio_imageError(vm, "bad header");
  // While measuring, no machine code runs.
  if (
    header[rio_Image_jitAt] &&
    (header[rio_Image_jitStamp] != rio_jitStamp() || !vm->native || vm->measuring)
  ) {
    return rio_imageError(
      vm,
      vm->native && !vm->measuring ?
        "its native procs' machine code is for another build of rio (compile it again)" :
        "its native procs are machine code, and this vm runs none (rio_jit)"
    );
  }
  if (!rio_headerOk(header)) return rio_imageError(vm, "bad header");
  return 0;
}
// Past the sig's part at s: a letter, a slice's [x], or a struct's {...}.
static const char *rio_sigPart(const char *s) {
  int depth = 0;
  if (*s == '[') {
    // [x], or [ii]: to its ].
    const char *e = s + 1;
    while (*e && *e != ']') e++;
    return *e ? e + 1 : s + 1;
  }
  if (*s == '&') s++; // &i, &f, &{...}
  if (*s == 'E') {
    // Enum{...}
    while (*s && *s != '{') s++;
  }
  if (*s != '{') return s + 1;
  do {
    depth += *s == '{';
    depth -= *s == '}';
    s++;
  } while (*s && depth);
  return s;
}

// The words a sig's parameters take. *result gets its result, or "" if none.
static int rio_sigWords(const char *sig, const char **result) {
  int words = 0;
  for (; *sig && *sig != '>'; sig = rio_sigPart(sig)) {
    words += *sig == 's' || *sig == 'b' || *sig == '{' || *sig == '&' || *sig == '[' ? 2 : 1;
  }
  *result = *sig ? sig + 1 : sig;
  return words;
}

// Whether an image's sig part [image, imageEnd) fits the host's [host, hostEnd). It does if it is
// the same, or a struct with more fields at its end on the host (which the host reads as zeros:
// see rio_getStruct), or an enum parameter with more values at its end (which the image never
// passes).
static int rio_partFits(
  const char *image, const char *imageEnd, const char *host, const char *hostEnd
) {
  size_t imageLen = (size_t)(imageEnd - image), hostLen = (size_t)(hostEnd - host);
  if (imageLen == hostLen && !memcmp(image, host, imageLen)) return 1;
  // A place's struct may grow too: the host writes as much as it's given.
  if (*image == '&' && *host == '&') return rio_partFits(image + 1, imageEnd, host + 1, hostEnd);
  return (*image == '{' || *image == 'E') && hostLen > imageLen && imageLen > 2 &&
    !memcmp(image, host, imageLen - 1) && host[imageLen - 1] == ',';
}

// Whether host proc j does for an image's, of sig sig. If so, it goes into *f, with pad set. The
// host's sig may have more parameters at its end, for which the image passes zeros, and a
// struct's layout may have more fields at its end.
static int rio_ffiFits(rio_Vm *vm, int j, const char *sig, rio_Ffi *f) {
  const char *host = vm->ffi[j].sig, *hostResult, *result, *imageAt = sig, *hostAt = host;
  int hostWords = rio_sigWords(host, &hostResult), words = rio_sigWords(sig, &result);
  // A struct or union result: where it goes is passed first, in 2 words.
  int placed = *result == '{' || *result == 'U';
  // Each of the image's parameters must fit the host's.
  for (
    ;
    *imageAt && *imageAt != '>';
    imageAt = rio_sigPart(imageAt), hostAt = rio_sigPart(hostAt)
  ) {
    if (
      !*hostAt || *hostAt == '>' ||
      !rio_partFits(imageAt, rio_sigPart(imageAt), hostAt, rio_sigPart(hostAt))
    ) {
      return 0;
    }
  }
  // A struct result may have more fields on the host, which writes what fits.
  if (
    placed ?
      !(
        *hostResult == *result &&
        rio_partFits(result, result + strlen(result), hostResult, hostResult + strlen(hostResult))
      ) :
      strcmp(hostResult, result) != 0
  ) {
    return 0;
  }
  hostWords += placed * 2;
  words += placed * 2;
  if (*hostAt && *hostAt != '>' && hostWords > rio_FFI_PAD_WORDS) return 0;
  *f = vm->ffi[j];
  f->argWords = (uint8_t)hostWords;
  // A >ii result takes 2.
  f->resultWords =
    (uint8_t)(placed ? 0 : *result == 's' || *result == 'b' ? 2 : strlen(result));
  f->pad = (uint8_t)(hostWords - words);
  return 1;
}

// The host module sources an image was made with: names and hashes (8 hex digits), in its table.
typedef struct {
  const char *name[16], *hash[16];
  int n;
} rio_ImageSources;

// Binds the ffi table, [q, e) with its padding at the end: each function by name, in the image's
// order, into ffi. One the host doesn't have, or whose sig doesn't fit, is fine unless the code
// calls it: its fn is 0, its name the image's (for rio_callsOk to name it), and its sig "" if it's
// missing. Then the sources it was made with go into *src. Returns 0, or -1.
static rio_NOINLINE int rio_bindFfi(
  rio_Vm *vm, const uint32_t *header, const uint8_t *q, const uint8_t *e, rio_Ffi *ffi,
  rio_ImageSources *src
) {
  uint32_t i, j;
  if ((e - q) & 3) return rio_imageError(vm, "wrong size"); // it is padded to whole words
  for (i = 0; i < header[rio_Image_ffiCount]; i++) {
    const char *name = (const char *)q, *sig;
    size_t n;
    for (n = 0; q + n < e && q[n]; n++) {}
    if (q + n + 1 >= e) return rio_imageError(vm, "bad ffi table");
    sig = name + n + 1;
    q += n + 1;
    for (n = 0; q + n < e && q[n]; n++) {}
    if (q + n >= e) return rio_imageError(vm, "bad ffi table");
    q += n + 1;
    for (j = 0; j < (uint32_t)vm->ffiCount && strcmp(vm->ffi[j].name, name); j++) {}
    if (j >= (uint32_t)vm->ffiCount || !rio_ffiFits(vm, (int)j, sig, &ffi[i])) {
      // Fine, unless the code calls it.
      ffi[i].name = name;
      ffi[i].sig = j < (uint32_t)vm->ffiCount ? "x" : "";
      ffi[i].fn = 0;
      ffi[i].argWords = ffi[i].resultWords = ffi[i].declared = ffi[i].pad = 0;
    }
  }
  for (src->n = 0; src->n < (int)header[rio_Image_sourceCount]; src->n++) {
    size_t n;
    src->name[src->n] = (const char *)q;
    for (n = 0; q + n < e && q[n]; n++) {}
    if (q + n + 10 > e || q[n + 9]) return rio_imageError(vm, "bad ffi table");
    src->hash[src->n] = (const char *)q + n + 1;
    q += n + 10;
  }
  if (e - q > 3) return rio_imageError(vm, "wrong size");
  return 0;
}
// Appends to text, textLen long, which source proc's module was made from, when its source was
// registered, and this host's: " (made with pc 1a2b3c4d, this host's is 5e6f7a8b)".
static rio_NOINLINE int rio_sourceNote(
  rio_Vm *vm, char *text, int textLen, const char *proc, const rio_ImageSources *src
) {
  const char *dot = strchr(proc, '.');
  size_t len = dot ? (size_t)(dot - proc) : 0;
  char hex[9];
  int k, j;
  for (k = 0; dot && k < src->n; k++) {
    if (strlen(src->name[k]) != len || memcmp(src->name[k], proc, len)) continue;
    textLen = rio_appendText(text, textLen, " (made with ");
    textLen = rio_appendText(text, textLen, src->name[k]);
    textLen = rio_appendText(text, textLen, " ");
    textLen = rio_appendText(text, textLen, src->hash[k]);
    for (j = 0; j < vm->sourceCount && strcmp(vm->sources[j].name, src->name[k]); j++) {}
    if (j < vm->sourceCount) {
      rio_hex8(hex, vm->sources[j].hash);
      textLen = rio_appendText(text, textLen, ", this host's is ");
      textLen = rio_appendText(text, textLen, hex);
    }
    textLen = rio_appendText(text, textLen, ")");
  }
  return textLen;
}

// Whether the code calls only ffi functions the host registered, with sigs that fit. The ones it
// doesn't call lose the image's names, which don't outlive the load.
static rio_NOINLINE int rio_callsOk(
  rio_Vm *vm, const uint32_t *header, const rio_Instr *code, rio_Ffi *ffi,
  const rio_ImageSources *src
) {
  uint32_t i;
  // Each instruction.
  for (
    i = 0;
    i < header[rio_Image_codeLen];
    i += rio_unitsAt((const uint32_t *)(const void *)code, i, header[rio_Image_codeLen])
  ) {
    rio_Instr instr;
    if ((((const uint32_t *)(const void *)code)[i] & 255) >= 128) {
      // A short one: its op, and an ffi's c.
      rio_Short shortInstr;
      memcpy(&shortInstr, (const uint32_t *)(const void *)code + i, sizeof shortInstr);
      instr.op = rio_wideOf[shortInstr.op - 128];
      instr.c = shortInstr.c;
    } else {
      memcpy(&instr, (const uint32_t *)(const void *)code + i, sizeof instr);
    }
    if (instr.op == rio_Op_ffi && (instr.c >= header[rio_Image_ffiCount] || !ffi[instr.c].fn)) {
      char text[rio_ERROR_BUF_SIZE];
      int textLen = rio_appendText(text, 0, "the program calls ");
      if (instr.c >= header[rio_Image_ffiCount]) {
        return rio_imageError(vm, "the program calls an ffi function it doesn't list");
      }
      textLen = rio_appendText(text, textLen, ffi[instr.c].name);
      textLen = rio_appendText(
        text, textLen,
        *ffi[instr.c].sig ? ", whose sig on this host doesn't fit the image's" :
          ", which the host didn't register"
      );
      textLen = rio_sourceNote(vm, text, textLen, ffi[instr.c].name, src);
      text[textLen] = 0;
      return rio_imageError(vm, text);
    }
  }
  for (i = 0; i < header[rio_Image_ffiCount]; i++) {
    if (!ffi[i].fn) ffi[i].name = ffi[i].sig = "";
  }
  return 0;
}
// The end of a load, with memory in place: the vm set up to run it.
static int rio_loadEnd(rio_Vm *vm, const uint32_t *header, const rio_Ffi *ffi) {
  memset(vm->mem + header[rio_Image_end], 0, vm->memSize - header[rio_Image_end]);
  memcpy(vm->ffi, ffi, header[rio_Image_ffiCount] * sizeof *ffi);
  vm->ffiCount = (int)header[rio_Image_ffiCount];
  vm->memSize = header[rio_Image_memSize];
  // Its slots count from each proc's frame already.
  vm->codeLen = vm->framedAt = header[rio_Image_codeLen];
  vm->constCount = header[rio_Image_constCount];
  vm->constCap = header[rio_Image_constCap];
  vm->callStackAt = header[rio_Image_callStackAt];
  vm->freeAt = header[rio_Image_freeAt];
  vm->top = header[rio_Image_top];
  vm->exportsAt = header[rio_Image_exportsAt];
  vm->exportCount = header[rio_Image_exportCount];
  vm->linesAt = header[rio_Image_linesAt];
  vm->linesSize = header[rio_Image_linesSize];
  vm->code = header[rio_Image_codeAt] ?
    (rio_Instr *)(void *)(vm->mem + header[rio_Image_codeAt]) : vm->hostCode;
  vm->codeCap = header[rio_Image_codeLen];
  vm->modulesAt = header[rio_Image_modulesAt];
  vm->moduleCount = header[rio_Image_moduleCount];
  vm->procCount = vm->framedProcs = (int)header[rio_Image_procCount];
  vm->procs = (rio_Proc *)(void *)(vm->mem + header[rio_Image_procsAt]);
  vm->lineCachePos = vm->lineCachePc = vm->lineCacheLine = 0;
  vm->logLen = 0;
  vm->trapped = 0;
  vm->jitAt = header[rio_Image_jitAt];
  vm->jitEnd = vm->jitAt ? header[rio_Image_end] : 0;
  if (vm->native && !vm->measuring && !vm->jitAt) {
    // It was made where there's no machine code, so its native procs are bytecode. That is fine
    // where they're only measured (see rio_jitMeasure), since bytecode is what runs there.
    int k;
    for (k = 0; k < vm->procCount; k++) {
      if (vm->procs[k].native && vm->procs[k].end > vm->procs[k].entry) {
        return rio_imageError(
          vm, "its native procs are bytecode, made where there's no machine code (compile it here)"
        );
      }
    }
  }
  rio_jitReady(vm);
  vm->ready = 1;
  return 0;
}
// The bytes after the header and the ffi table: the code apart, the constants, the block.
static uint32_t rio_restSize(const uint32_t *header) {
  return (header[rio_Image_codeAt] ? 0 : header[rio_Image_codeLen] * 4u) +
    header[rio_Image_constCap] * 4 + (header[rio_Image_end] - header[rio_Image_top]);
}

int rio_loadImage(rio_Vm *vm, const void *image, uint32_t len) {
  const uint8_t *p = (const uint8_t *)image, *q;
  uint32_t header[rio_Image_headerWords], blockSize, codeLen;
  const rio_Instr *code;
  rio_Ffi ffi[rio_MAX_FFI];
  rio_ImageSources src;
  if (rio_loadStart(vm, len)) return -1;
  memcpy(header, p, sizeof header);
  if (rio_headerChecks(vm, header)) return -1;
  if (rio_restSize(header) > len - sizeof header) return rio_imageError(vm, "wrong size");
  q = p + len - rio_restSize(header);
  if (rio_bindFfi(vm, header, p + sizeof header, q, ffi, &src)) return -1;
  blockSize = header[rio_Image_end] - header[rio_Image_top];
  // The code apart from the block.
  codeLen = header[rio_Image_codeAt] ? 0 : header[rio_Image_codeLen];
  if (header[rio_Image_codeAt]) {
    code = (const rio_Instr *)(const void *)(
      q + header[rio_Image_constCap] * 4 + (header[rio_Image_codeAt] - header[rio_Image_top])
    );
  } else {
    code = (const rio_Instr *)(const void *)q;
  }
  // This comes before anything is copied, so a failed load leaves the vm as it was.
  if (rio_callsOk(vm, header, code, ffi, &src)) return -1;
  if (codeLen) {
    memcpy(vm->hostCode, q, codeLen * 4u);
    q += codeLen * 4u;
  }
  memcpy(vm->mem, q, header[rio_Image_constCap] * 4);
  q += header[rio_Image_constCap] * 4;
  memset(
    vm->mem + header[rio_Image_constCap] * 4, 0,
    header[rio_Image_top] - header[rio_Image_constCap] * 4
  );
  memcpy(vm->mem + header[rio_Image_top], q, blockSize);
  return rio_loadEnd(vm, header, ffi);
}

// Reads the image, len bytes, in its parts, straight into place, with no copy of it all at once.
// Its ffi table waits, while it's bound, in memory that's zero once it's loaded: between the
// constants and the program's tables, else above them.
int rio_readImage(rio_Vm *vm, rio_ReadFn read, void *userData, uint32_t len) {
  uint32_t header[rio_Image_headerWords], codeLen, table;
  uint8_t *at;
  rio_Ffi ffi[rio_MAX_FFI];
  rio_ImageSources src;
  if (rio_loadStart(vm, len)) return -1;
  if (read(userData, header, sizeof header)) return rio_imageError(vm, "can't read it");
  if (rio_headerChecks(vm, header)) return -1;
  if (rio_restSize(header) > len - sizeof header) return rio_imageError(vm, "wrong size");
  table = len - (uint32_t)sizeof header - rio_restSize(header);
  if (table <= header[rio_Image_top] - header[rio_Image_constCap] * 4) {
    at = vm->mem + header[rio_Image_constCap] * 4;
  } else if (table <= vm->memSize - header[rio_Image_end]) {
    at = vm->mem + header[rio_Image_end];
  } else {
    return rio_imageError(vm, "needs more memory");
  }
  if (read(userData, at, table)) return rio_imageError(vm, "can't read it");
  if (rio_bindFfi(vm, header, at, at + table, ffi, &src)) return -1;
  codeLen = header[rio_Image_codeAt] ? 0 : header[rio_Image_codeLen];
  if (codeLen && read(userData, vm->hostCode, codeLen * 4u)) {
    return rio_imageError(vm, "can't read it");
  }
  if (read(userData, vm->mem, header[rio_Image_constCap] * 4)) {
    return rio_imageError(vm, "can't read it");
  }
  memset(
    vm->mem + header[rio_Image_constCap] * 4, 0,
    header[rio_Image_top] - header[rio_Image_constCap] * 4
  );
  if (
    read(
      userData, vm->mem + header[rio_Image_top], header[rio_Image_end] - header[rio_Image_top]
    )
  ) {
    return rio_imageError(vm, "can't read it");
  }
  if (
    rio_callsOk(
      vm, header,
      header[rio_Image_codeAt] ?
        (const rio_Instr *)(const void *)(vm->mem + header[rio_Image_codeAt]) : vm->hostCode,
      ffi, &src
    )
  ) {
    return -1;
  }
  return rio_loadEnd(vm, header, ffi);
}
