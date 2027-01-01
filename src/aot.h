// aot.h - the C backend (aot.c): a compiled program written out as a standalone C program.
#ifndef rio_AOT_H
#define rio_AOT_H
#include <stdio.h>
#include "rio.h"
// Writes a standalone C program for a compiled vm. The vm must have been compiled with
// rio_compileScratch, since this reads the compiler's tables. hostFfi holds C definitions of
// rio_ffi_<name>(rio_Val *a) for the host's functions; it may be NULL, and then the user links
// them. If it defines rio_HOST_START(argc, argv), main calls that first, with the program's
// arguments: that is how the rio command's os module gets them.
int rio_aot(rio_Vm *vm, FILE *out, const char *hostFfi);
// While on is 1, the code is in its compiled form, unpacked into a buffer of its own; with 0 it is
// back as it was. Returns -1 without memory.
int rio_unpacked(rio_Vm *vm, int on);
#endif
