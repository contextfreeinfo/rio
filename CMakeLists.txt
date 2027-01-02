cmake_minimum_required(VERSION 3.10)

# On Windows with Visual Studio, prefer the ClangCL toolset when it's installed: clang supports
# computed-goto dispatch (MSVC only gets the slower switch loop). -T <toolset> still wins.
option(RIO_PREFER_CLANGCL "Use the ClangCL toolset with Visual Studio generators if installed" ON)
set(RIO_CLANGCL_COMPONENT "Microsoft.VisualStudio.Component.VC.Llvm.Clang;Microsoft.VisualStudio.Component.VC.Llvm.ClangToolset"
    CACHE STRING "VS components that provide the ClangCL toolset (all required)")
mark_as_advanced(RIO_CLANGCL_COMPONENT)
if(RIO_PREFER_CLANGCL AND CMAKE_GENERATOR MATCHES "^Visual Studio" AND NOT CMAKE_GENERATOR_TOOLSET)
  set(_rio_pf86 "ProgramFiles(x86)")
  set(_rio_vswhere "$ENV{${_rio_pf86}}/Microsoft Visual Studio/Installer/vswhere.exe")
  set(_rio_clangcl "")
  if(EXISTS "${_rio_vswhere}")
    execute_process(COMMAND "${_rio_vswhere}" -latest -products * -requires ${RIO_CLANGCL_COMPONENT}
                    -property installationPath OUTPUT_VARIABLE _rio_clangcl OUTPUT_STRIP_TRAILING_WHITESPACE)
  endif()
  if(_rio_clangcl)
    set(CMAKE_GENERATOR_TOOLSET ClangCL)
    message(STATUS "rio: using ClangCL toolset (computed-goto dispatch)")
  else()
    message(STATUS "rio: ClangCL not installed; using MSVC (switch dispatch)")
  endif()
endif()

project(rio C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(RIO_EXPORTS_ALL "The host can look up every top-level proc and global, not just main and name*" OFF)
option(RIO_SANITIZE "Build everything with AddressSanitizer and UndefinedBehaviorSanitizer (GCC/clang)" OFF)
if(RIO_SANITIZE AND NOT MSVC)
  # any finding aborts the test that hit it, so ctest fails
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all -g)
  add_link_options(-fsanitize=address,undefined)
endif()

option(RIO_SURVEY_CHECK "Every compile surveyed first and checked against the survey (plans/two-pass-compiler.md): for testing" OFF)
if(RIO_SURVEY_CHECK)
  add_compile_definitions(rio_SURVEY_CHECK)
endif()

# the embeddable core: compiler + vm, no allocation, no stdio
include(${CMAKE_CURRENT_SOURCE_DIR}/library.cmake) # (also how other projects use rio)
if(RIO_EXPORTS_ALL)
  target_compile_definitions(riocore PUBLIC rio_EXPORTS_ALL)
endif()
if(MSVC)
  target_compile_options(riocore PRIVATE /W4 /O2 /wd4324)
else()
  target_compile_options(riocore PRIVATE -Wall -Wextra -O2)
endif()

# cli: run scripts, or translate them to C with -c
add_executable(rio src/main.c src/aot.c src/header.c)
target_link_libraries(rio PRIVATE riocore)

enable_testing()
add_test(NAME rio_tests COMMAND rio ${CMAKE_SOURCE_DIR}/tests/test.rio)
set_tests_properties(rio_tests PROPERTIES FAIL_REGULAR_EXPRESSION "FAIL")
add_test(NAME rio_tests_streamed COMMAND rio -window 128 ${CMAKE_SOURCE_DIR}/tests/test.rio) # (read through a tiny window)
set_tests_properties(rio_tests_streamed PROPERTIES FAIL_REGULAR_EXPRESSION "FAIL")

# a hash map in plain Rio, as user code would write one
add_test(NAME rio_map COMMAND rio ${CMAKE_SOURCE_DIR}/tests/map.rio)
add_test(NAME rio_high_statics COMMAND rio -M 256K ${CMAKE_SOURCE_DIR}/tests/highstatic.rio) # (statics past the slots a frame's operands name)
set_tests_properties(rio_high_statics PROPERTIES PASS_REGULAR_EXPRESSION "high statics came through")
set_tests_properties(rio_map PROPERTIES FAIL_REGULAR_EXPRESSION "FAIL" PASS_REGULAR_EXPRESSION "all map tests passed")

# -D overrides of top-level constants
add_test(NAME rio_defines_default COMMAND rio ${CMAKE_SOURCE_DIR}/tests/defines.rio)
set_tests_properties(rio_defines_default PROPERTIES
  PASS_REGULAR_EXPRESSION "^N 10 len 10 total 45 SCALE 3.0 NAME default")
add_test(NAME rio_defines_override COMMAND rio -D N=20 -DSCALE=3 -D NAME=custom -D VERBOSE ${CMAKE_SOURCE_DIR}/tests/defines.rio)
set_tests_properties(rio_defines_override PROPERTIES
  PASS_REGULAR_EXPRESSION "verbose on[\r\n]+N 20 len 20 total 190 SCALE 6.0 NAME custom")

# errors: kind, position and message through the API, and as the CLI prints them
add_executable(rio_errors tests/errors.c)
target_link_libraries(rio_errors PRIVATE riocore)
add_test(NAME rio_error_info COMMAND rio_errors)
set_tests_properties(rio_error_info PROPERTIES PASS_REGULAR_EXPRESSION "all [0-9]+ error tests passed")
add_test(NAME rio_cli_compile_error COMMAND rio ${CMAKE_SOURCE_DIR}/tests/bad.rio)
set_tests_properties(rio_cli_compile_error PROPERTIES PASS_REGULAR_EXPRESSION "bad\\.rio:3:10: undefined name near 'nope'")
add_test(NAME rio_cli_runtime_error COMMAND rio ${CMAKE_SOURCE_DIR}/tests/runtime_error.rio)
set_tests_properties(rio_cli_runtime_error PROPERTIES PASS_REGULAR_EXPRESSION "runtime_error\\.rio:4: runtime error: index 5 out of bounds \\(length 3\\)")

# REPL sessions and break, through the API
# rio fmt: its cases and random token soups (tests/fmt.c), and rio's own Rio files, already laid out its way
add_executable(rio_fmt_test tests/fmt.c)
target_link_libraries(rio_fmt_test PRIVATE riocore)
add_test(NAME rio_fmt COMMAND rio_fmt_test)
set_tests_properties(rio_fmt PROPERTIES PASS_REGULAR_EXPRESSION "all [0-9]+ fmt tests passed")
file(GLOB RIO_FMT_FILES ${CMAKE_SOURCE_DIR}/bench/*.rio ${CMAKE_SOURCE_DIR}/src/core.rio ${CMAKE_SOURCE_DIR}/tests/*.rio ${CMAKE_SOURCE_DIR}/tests/modules/*.rio
  ${CMAKE_SOURCE_DIR}/tests/modules/*/*.rio ${CMAKE_SOURCE_DIR}/tests/modules/lib/*/*.rio)
add_test(NAME rio_fmt_clean COMMAND rio fmt -l ${RIO_FMT_FILES})

# Random (random.h): its numbers as the reference code's, its methods; in the VM and as C (the same numbers)
add_test(NAME rio_random COMMAND rio ${CMAKE_SOURCE_DIR}/tests/random.rio)
set_tests_properties(rio_random PROPERTIES PASS_REGULAR_EXPRESSION "random came through" FAIL_REGULAR_EXPRESSION "FAIL")
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/random_aot.c
  COMMAND rio -c ${CMAKE_BINARY_DIR}/random_aot.c ${CMAKE_SOURCE_DIR}/tests/random.rio
  DEPENDS rio ${CMAKE_SOURCE_DIR}/tests/random.rio)
add_executable(random_aot ${CMAKE_BINARY_DIR}/random_aot.c)
if(NOT MSVC)
  target_link_libraries(random_aot PRIVATE m)
endif()
add_test(NAME rio_random_aot COMMAND random_aot)
set_tests_properties(rio_random_aot PROPERTIES PASS_REGULAR_EXPRESSION "random came through" FAIL_REGULAR_EXPRESSION "FAIL")
# Sorting (sort.h): stable, by keys, argSort; in the VM and as C
add_test(NAME rio_sort COMMAND rio ${CMAKE_SOURCE_DIR}/tests/sort.rio)
set_tests_properties(rio_sort PROPERTIES PASS_REGULAR_EXPRESSION "sorting came through" FAIL_REGULAR_EXPRESSION "FAIL")
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/sort_aot.c
  COMMAND rio -c ${CMAKE_BINARY_DIR}/sort_aot.c ${CMAKE_SOURCE_DIR}/tests/sort.rio
  DEPENDS rio ${CMAKE_SOURCE_DIR}/tests/sort.rio)
add_executable(sort_aot ${CMAKE_BINARY_DIR}/sort_aot.c)
if(NOT MSVC)
  target_link_libraries(sort_aot PRIVATE m)
endif()
add_test(NAME rio_sort_aot COMMAND sort_aot)
set_tests_properties(rio_sort_aot PROPERTIES PASS_REGULAR_EXPRESSION "sorting came through" FAIL_REGULAR_EXPRESSION "FAIL")

# module os (the rio command's): its procs, in the VM and as C (tests/os.rio, with a folder for files),
# its line editor (tests/line.c), and os_host.h and os_text.h, made from os.rio and os.h, up to date
file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/os-test ${CMAKE_BINARY_DIR}/os-test-aot) # (one each: they may run at once)
add_test(NAME rio_os COMMAND rio ${CMAKE_SOURCE_DIR}/tests/os.rio $<TARGET_FILE:rio> ${CMAKE_BINARY_DIR}/os-test)
set_tests_properties(rio_os PROPERTIES PASS_REGULAR_EXPRESSION "all os tests passed" FAIL_REGULAR_EXPRESSION "FAIL")
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/os_aot.c
  COMMAND rio -c ${CMAKE_BINARY_DIR}/os_aot.c ${CMAKE_SOURCE_DIR}/tests/os.rio
  DEPENDS rio ${CMAKE_SOURCE_DIR}/tests/os.rio)
add_executable(os_aot ${CMAKE_BINARY_DIR}/os_aot.c)
if(NOT MSVC)
  target_link_libraries(os_aot PRIVATE m)
endif()
add_test(NAME rio_os_aot COMMAND os_aot $<TARGET_FILE:rio> ${CMAKE_BINARY_DIR}/os-test-aot)
set_tests_properties(rio_os_aot PROPERTIES PASS_REGULAR_EXPRESSION "all os tests passed" FAIL_REGULAR_EXPRESSION "FAIL")
add_executable(rio_line_test tests/line.c)
target_link_libraries(rio_line_test PRIVATE riocore)
add_test(NAME rio_line COMMAND rio_line_test)
set_tests_properties(rio_line PROPERTIES PASS_REGULAR_EXPRESSION "all [0-9]+ line tests passed")
add_test(NAME rio_os_header_make COMMAND rio -H ${CMAKE_BINARY_DIR}/os_host_now.h ${CMAKE_SOURCE_DIR}/src/os/os.rio)
add_test(NAME rio_os_header COMMAND ${CMAKE_COMMAND} -E compare_files ${CMAKE_BINARY_DIR}/os_host_now.h ${CMAKE_SOURCE_DIR}/src/os/os_host.h)
set_tests_properties(rio_os_header PROPERTIES DEPENDS rio_os_header_make)
add_test(NAME rio_os_text_make COMMAND rio ${CMAKE_SOURCE_DIR}/tools/ctext.rio ${CMAKE_SOURCE_DIR}/src/os/os.h ${CMAKE_BINARY_DIR}/os_text_now.h rio_osCode)
add_test(NAME rio_os_text COMMAND ${CMAKE_COMMAND} -E compare_files ${CMAKE_BINARY_DIR}/os_text_now.h ${CMAKE_SOURCE_DIR}/src/os/os_text.h)
set_tests_properties(rio_os_text PROPERTIES DEPENDS rio_os_text_make)
# core_host.h: core.rio's source, for rio lsp's hover and definition of a builtin, up to date
add_test(NAME rio_core_header_make COMMAND rio -H ${CMAKE_BINARY_DIR}/core_host_now.h ${CMAKE_SOURCE_DIR}/src/core.rio)
add_test(NAME rio_core_header COMMAND ${CMAKE_COMMAND} -E compare_files ${CMAKE_BINARY_DIR}/core_host_now.h ${CMAKE_SOURCE_DIR}/src/core_host.h)
set_tests_properties(rio_core_header PROPERTIES DEPENDS rio_core_header_make)

add_executable(rio_repl_test tests/repl.c)
target_link_libraries(rio_repl_test PRIVATE riocore)
add_test(NAME rio_repl COMMAND rio_repl_test)
set_tests_properties(rio_repl PROPERTIES PASS_REGULAR_EXPRESSION "all [0-9]+ repl tests passed")
add_executable(rio_complete_test tests/complete.c) # what Tab offers (rio_complete)
target_link_libraries(rio_complete_test PRIVATE riocore)
add_test(NAME rio_complete COMMAND rio_complete_test)
set_tests_properties(rio_complete PROPERTIES PASS_REGULAR_EXPRESSION "all [0-9]+ completion tests passed")
add_executable(rio_refs_test tests/refs.c) # every place a declaration is named (rio_setReferences), renamed
target_link_libraries(rio_refs_test PRIVATE riocore)
add_test(NAME rio_refs COMMAND rio_refs_test)
set_tests_properties(rio_refs PROPERTIES PASS_REGULAR_EXPRESSION "all [0-9]+ references tests passed")
add_executable(rio_checkgrow_test tests/checkgrow.c) # a check's tables grown as they fill: the program read once
target_link_libraries(rio_checkgrow_test PRIVATE riocore)
add_test(NAME rio_checkgrow COMMAND rio_checkgrow_test)
set_tests_properties(rio_checkgrow PROPERTIES PASS_REGULAR_EXPRESSION "all [0-9]+ check room tests passed")

# modules: real files through the CLI loader, and edge cases through the API
add_test(NAME rio_modules COMMAND rio -L ${CMAKE_SOURCE_DIR}/tests/modules/lib ${CMAKE_SOURCE_DIR}/tests/modules/main.rio)
set_tests_properties(rio_modules PROPERTIES PASS_REGULAR_EXPRESSION "all module tests passed" FAIL_REGULAR_EXPRESSION "FAIL")
add_test(NAME rio_modules_streamed COMMAND rio -window 128 -L ${CMAKE_SOURCE_DIR}/tests/modules/lib ${CMAKE_SOURCE_DIR}/tests/modules/main.rio)
set_tests_properties(rio_modules_streamed PROPERTIES PASS_REGULAR_EXPRESSION "all module tests passed" FAIL_REGULAR_EXPRESSION "FAIL")
add_executable(rio_modules_test tests/modules.c)
target_link_libraries(rio_modules_test PRIVATE riocore)
add_test(NAME rio_modules_api COMMAND rio_modules_test)
set_tests_properties(rio_modules_api PROPERTIES PASS_REGULAR_EXPRESSION "all [0-9]+ module tests passed")

# every example in the docs (docs/spec, docs/tutorial, README.md) runs as a test: tests/docs.rio, Rio
# (tests/docs.py, the same in Python, is rinc's, until it moves to docs.rio)
file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/docs-test ${CMAKE_BINARY_DIR}/docs-test-streamed)
add_test(NAME rio_docs COMMAND rio ${CMAKE_SOURCE_DIR}/tests/docs.rio $<TARGET_FILE:rio> ${CMAKE_BINARY_DIR}/docs-test
  ${CMAKE_SOURCE_DIR}/docs ${CMAKE_SOURCE_DIR}/README.md)
set_tests_properties(rio_docs PROPERTIES PASS_REGULAR_EXPRESSION "all [0-9]+ doc examples passed")
# and again, each read through a tiny window (as a host reading files a part at a time would), so the
# text moves under the lexer all the time
add_test(NAME rio_docs_streamed COMMAND rio ${CMAKE_SOURCE_DIR}/tests/docs.rio $<TARGET_FILE:rio> ${CMAKE_BINARY_DIR}/docs-test-streamed
  ${CMAKE_SOURCE_DIR}/docs ${CMAKE_SOURCE_DIR}/README.md -- -window 128)
set_tests_properties(rio_docs_streamed PROPERTIES PASS_REGULAR_EXPRESSION "all [0-9]+ doc examples passed")
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
  # rio lsp through the protocol (tests/lsp.py, its project tests/lsp/), and the VS Code extension's JSON
  add_test(NAME rio_lsp COMMAND Python3::Interpreter ${CMAKE_SOURCE_DIR}/tests/lsp.py $<TARGET_FILE:rio>)
  set_tests_properties(rio_lsp PROPERTIES PASS_REGULAR_EXPRESSION "all lsp tests passed" FAIL_REGULAR_EXPRESSION "FAIL")
  # the docs' Rio colored on the web (docs/rio-highlight.js, in node) as rio_highlight colors it (rio fmt -k)
  add_test(NAME rio_doc_highlight COMMAND Python3::Interpreter ${CMAKE_SOURCE_DIR}/tests/dochighlight.py $<TARGET_FILE:rio>)
  set_tests_properties(rio_doc_highlight PROPERTIES SKIP_RETURN_CODE 77 PASS_REGULAR_EXPRESSION "colored as Rio colors them")
  if(NOT WIN32) # the REPL at a terminal (a pseudo-terminal): the line editor in raw mode, history, Ctrl+C and D
    add_test(NAME rio_tty COMMAND Python3::Interpreter ${CMAKE_SOURCE_DIR}/tests/terminal.py $<TARGET_FILE:rio>)
    set_tests_properties(rio_tty PROPERTIES PASS_REGULAR_EXPRESSION "the REPL came through")
  endif()
  # random programs passing views of local and global memory around: none rio accepts keeps a view of a
  # proc's own memory past the call, and every one that keeps to the rules compiles
  add_test(NAME rio_views COMMAND Python3::Interpreter ${CMAKE_SOURCE_DIR}/tests/viewtest.py $<TARGET_FILE:rio> 400)
  # the short forms reading constants and globals: each chosen by the packer (read from the image), and run
  add_test(NAME rio_short_forms COMMAND Python3::Interpreter ${CMAKE_SOURCE_DIR}/tests/shortforms.py $<TARGET_FILE:rio> ${CMAKE_BINARY_DIR}/shortforms.img)
  set_tests_properties(rio_short_forms PROPERTIES PASS_REGULAR_EXPRESSION "short forms came through")
endif()

# host: host procs in modules, auto-imports, declarations checked; core.rio declares every builtin
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/hst.h # (the C header for tests/hst.rio's host procs, which it uses)
  COMMAND rio -H ${CMAKE_BINARY_DIR}/hst.h ${CMAKE_SOURCE_DIR}/tests/hst.rio
  DEPENDS rio ${CMAKE_SOURCE_DIR}/tests/hst.rio)
add_executable(rio_host_test tests/host.c src/header.c ${CMAKE_BINARY_DIR}/hst.h)
target_include_directories(rio_host_test PRIVATE ${CMAKE_BINARY_DIR})
target_link_libraries(rio_host_test PRIVATE riocore)
add_test(NAME rio_host COMMAND rio_host_test ${CMAKE_SOURCE_DIR}/src/core.rio)
set_tests_properties(rio_host PROPERTIES PASS_REGULAR_EXPRESSION "all [0-9]+ host tests passed")

# host lookups by name: main and name* by default, every top-level name with rio_EXPORTS_ALL
add_executable(rio_exports_test tests/exports.c)
target_link_libraries(rio_exports_test PRIVATE riocore)
add_test(NAME rio_exports COMMAND rio_exports_test)
set_tests_properties(rio_exports PROPERTIES PASS_REGULAR_EXPRESSION "all export tests passed")
add_executable(rio_exports_all_test tests/exports.c ${RIO_VM_SOURCES} ${RIO_COMPILER_SOURCES})
target_include_directories(rio_exports_all_test PRIVATE src)
target_compile_definitions(rio_exports_all_test PRIVATE rio_EXPORTS_ALL)
if(NOT MSVC)
  target_link_libraries(rio_exports_all_test PRIVATE m)
endif()
add_test(NAME rio_exports_all COMMAND rio_exports_all_test)
set_tests_properties(rio_exports_all PROPERTIES PASS_REGULAR_EXPRESSION "all export tests passed .every name.")

# images: through the API, and test.rio run by a vm built without the compiler
add_executable(rio_image_test tests/image.c)
target_link_libraries(rio_image_test PRIVATE riocore)
add_test(NAME rio_image COMMAND rio_image_test)
set_tests_properties(rio_image PROPERTIES PASS_REGULAR_EXPRESSION "all [0-9]+ image tests passed")
add_executable(rio_vm tests/vm.c ${RIO_VM_SOURCES} ${RIO_COMPILER_SOURCES}) # (the compiler's files too: without it, each is nothing, as library.cmake says)
target_include_directories(rio_vm PRIVATE src)
target_compile_definitions(rio_vm PRIVATE rio_NO_COMPILER)
if(NOT MSVC)
  target_link_libraries(rio_vm PRIVATE m)
endif()
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/test.img
  COMMAND rio -i ${CMAKE_BINARY_DIR}/test.img ${CMAKE_SOURCE_DIR}/tests/test.rio
  DEPENDS rio ${CMAKE_SOURCE_DIR}/tests/test.rio)
add_custom_target(test_img ALL DEPENDS ${CMAKE_BINARY_DIR}/test.img)
add_test(NAME rio_vm_image COMMAND rio_vm ${CMAKE_BINARY_DIR}/test.img)
set_tests_properties(rio_vm_image PROPERTIES FAIL_REGULAR_EXPRESSION "FAIL" PASS_REGULAR_EXPRESSION "all tests passed")

# loops the JIT compiles on ARM (rio -j); here, the same program in the VM, and a runtime error's line
add_test(NAME rio_jit_loops COMMAND rio ${CMAKE_SOURCE_DIR}/tests/jit.rio)
set_tests_properties(rio_jit_loops PROPERTIES FAIL_REGULAR_EXPRESSION "FAIL"
  PASS_REGULAR_EXPRESSION "all jit tests passed[\r\n]+.*jit\\.rio:267: runtime error: division by zero")
add_test(NAME rio_jit_bounds COMMAND rio ${CMAKE_SOURCE_DIR}/tests/jit_bounds.rio)
set_tests_properties(rio_jit_bounds PROPERTIES PASS_REGULAR_EXPRESSION "jit_bounds\\.rio:40: runtime error: index 8 out of bounds \\(length 8\\)")
add_test(NAME rio_jit_whole_fail COMMAND rio ${CMAKE_SOURCE_DIR}/tests/jit_whole_fail.rio)
set_tests_properties(rio_jit_whole_fail PROPERTIES PASS_REGULAR_EXPRESSION "3[\r\n]+.*jit_whole_fail\\.rio:8: runtime error: division by zero")
add_test(NAME rio_jit_whole_fail_swap COMMAND rio -D SWAP=true ${CMAKE_SOURCE_DIR}/tests/jit_whole_fail.rio)
set_tests_properties(rio_jit_whole_fail_swap PROPERTIES PASS_REGULAR_EXPRESSION "swapped[\r\n]+.*jit_whole_fail\\.rio:12: runtime error: index 4 out of bounds \\(length 4\\)")
add_test(NAME rio_jit_procs COMMAND rio ${CMAKE_SOURCE_DIR}/tests/jit_procs.rio)
set_tests_properties(rio_jit_procs PROPERTIES FAIL_REGULAR_EXPRESSION "FAIL" PASS_REGULAR_EXPRESSION "show 3 1\\.5 true[\r\n]+all jit proc tests passed")

# memory report
add_test(NAME rio_memory_report COMMAND rio -m ${CMAKE_SOURCE_DIR}/tests/test.rio)
set_tests_properties(rio_memory_report PROPERTIES PASS_REGULAR_EXPRESSION "heaviest call chain: [0-9]+ bytes")
# a big value that doesn't fit: the report says how big, and what room there was
add_test(NAME rio_memory_report_too_big COMMAND rio -M 256K -m ${CMAKE_SOURCE_DIR}/tests/too_big.rio)
set_tests_properties(rio_memory_report_too_big PROPERTIES PASS_REGULAR_EXPRESSION "big value +300004 bytes[\r\n]+  room for it +[0-9]+ bytes")

# the survey (plans/two-pass-compiler.md): the program read with the counting sink, then compiled in place
# checked against it (each proc, the tables, what's dropped, the shared frames); built with
# -DRIO_SURVEY_CHECK=ON, every compile is checked so (the whole suite, the doc examples, a host's apps)
add_test(NAME rio_survey COMMAND rio -survey ${CMAKE_SOURCE_DIR}/tests/test.rio)
set_tests_properties(rio_survey PROPERTIES PASS_REGULAR_EXPRESSION "compiled: the same")
add_test(NAME rio_survey_unused COMMAND rio -survey ${CMAKE_SOURCE_DIR}/tests/unused/main.rio)
set_tests_properties(rio_survey_unused PROPERTIES PASS_REGULAR_EXPRESSION "procs +20, 12 reached[^$]*compiled: the same")
add_test(NAME rio_survey_layout COMMAND rio ${CMAKE_SOURCE_DIR}/tests/survey_layout.rio)
set_tests_properties(rio_survey_layout PROPERTIES PASS_REGULAR_EXPRESSION "Bits\{k = 0, s = 0\}" FAIL_REGULAR_EXPRESSION "layout:")
add_test(NAME rio_survey_modules COMMAND rio -survey -L ${CMAKE_SOURCE_DIR}/tests/modules/lib ${CMAKE_SOURCE_DIR}/tests/modules/main.rio)
set_tests_properties(rio_survey_modules PROPERTIES PASS_REGULAR_EXPRESSION "compiled: the same")

# the same suite compiled ahead of time to C
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/test_aot.c
  COMMAND rio -c ${CMAKE_BINARY_DIR}/test_aot.c ${CMAKE_SOURCE_DIR}/tests/test.rio
  DEPENDS rio ${CMAKE_SOURCE_DIR}/tests/test.rio)
add_executable(test_aot ${CMAKE_BINARY_DIR}/test_aot.c)
if(NOT MSVC)
  target_link_libraries(test_aot PRIVATE m)
endif()
add_test(NAME rio_aot_tests COMMAND test_aot)
set_tests_properties(rio_aot_tests PROPERTIES FAIL_REGULAR_EXPRESSION "FAIL" PASS_REGULAR_EXPRESSION "all tests passed")
set_tests_properties(rio_tests PROPERTIES PASS_REGULAR_EXPRESSION "all tests passed")

# generated C reports the same line for a runtime error
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/runtime_error_aot.c
  COMMAND rio -c ${CMAKE_BINARY_DIR}/runtime_error_aot.c ${CMAKE_SOURCE_DIR}/tests/runtime_error.rio
  DEPENDS rio ${CMAKE_SOURCE_DIR}/tests/runtime_error.rio)
add_executable(runtime_error_aot ${CMAKE_BINARY_DIR}/runtime_error_aot.c)
if(NOT MSVC)
  target_link_libraries(runtime_error_aot PRIVATE m)
endif()
add_test(NAME rio_aot_runtime_error COMMAND runtime_error_aot)
# procs nothing calls are dropped (docs/spec/host.md#unused-procs): what's kept runs as before (the VM,
# and generated C); -m says how many went; a runtime error after dropped code names its own line
add_test(NAME rio_unused COMMAND rio ${CMAKE_SOURCE_DIR}/tests/unused/main.rio)
set_tests_properties(rio_unused PROPERTIES PASS_REGULAR_EXPRESSION "unused: all ok")
add_test(NAME rio_unused_report COMMAND rio -m ${CMAKE_SOURCE_DIR}/tests/unused/main.rio)
set_tests_properties(rio_unused_report PROPERTIES PASS_REGULAR_EXPRESSION "unused procs +8 dropped")
add_test(NAME rio_unused_error_main COMMAND rio ${CMAKE_SOURCE_DIR}/tests/unused/error_main.rio)
set_tests_properties(rio_unused_error_main PROPERTIES PASS_REGULAR_EXPRESSION "error_main\\.rio:14: runtime error: index 5 out of bounds \\(length 3\\)")
add_test(NAME rio_unused_error_module COMMAND rio ${CMAKE_SOURCE_DIR}/tests/unused/error_module.rio)
set_tests_properties(rio_unused_error_module PROPERTIES PASS_REGULAR_EXPRESSION "tools\\.rio:44: runtime error: index 5 out of bounds \\(length 3\\)")
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/unused_aot.c
  COMMAND rio -c ${CMAKE_BINARY_DIR}/unused_aot.c ${CMAKE_SOURCE_DIR}/tests/unused/main.rio
  DEPENDS rio ${CMAKE_SOURCE_DIR}/tests/unused/main.rio ${CMAKE_SOURCE_DIR}/tests/unused/tools.rio)
add_executable(unused_aot ${CMAKE_BINARY_DIR}/unused_aot.c)
if(NOT MSVC)
  target_link_libraries(unused_aot PRIVATE m)
endif()
add_test(NAME rio_aot_unused COMMAND unused_aot)
set_tests_properties(rio_aot_unused PROPERTIES PASS_REGULAR_EXPRESSION "unused: all ok")
# an error late in a line that becomes many statements still reports that line
add_test(NAME rio_cli_native_error COMMAND rio ${CMAKE_SOURCE_DIR}/tests/native_error.rio)
set_tests_properties(rio_cli_native_error PROPERTIES PASS_REGULAR_EXPRESSION "native_error\\.rio:5: runtime error: index 4 out of bounds \\(length 4\\)")
add_test(NAME rio_cli_runtime_error_late COMMAND rio ${CMAKE_SOURCE_DIR}/tests/runtime_error_late.rio)
set_tests_properties(rio_cli_runtime_error_late PROPERTIES PASS_REGULAR_EXPRESSION "runtime_error_late\\.rio:6: runtime error: index 5 out of bounds \\(length 3\\)")
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/runtime_error_late_aot.c
  COMMAND rio -c ${CMAKE_BINARY_DIR}/runtime_error_late_aot.c ${CMAKE_SOURCE_DIR}/tests/runtime_error_late.rio
  DEPENDS rio ${CMAKE_SOURCE_DIR}/tests/runtime_error_late.rio)
add_executable(runtime_error_late_aot ${CMAKE_BINARY_DIR}/runtime_error_late_aot.c)
if(NOT MSVC)
  target_link_libraries(runtime_error_late_aot PRIVATE m)
endif()
add_test(NAME rio_aot_runtime_error_late COMMAND runtime_error_late_aot)
set_tests_properties(rio_aot_runtime_error_late PROPERTIES PASS_REGULAR_EXPRESSION "^6: runtime error: index 5 out of bounds \\(length 3\\)")
set_tests_properties(rio_aot_runtime_error PROPERTIES PASS_REGULAR_EXPRESSION "^4: runtime error: index 5 out of bounds \\(length 3\\)")
