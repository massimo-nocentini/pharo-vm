/* PCRE2 10.49 settings for the PCRE2Plugin (plugins/PCRE2Plugin/pcre2-config/private/config.h)
 *
 * Written by hand in place of the config.h that PCRE2's CMake or configure would generate
 * (cmake/pcre2.cmake never runs them).  It is on the PRIVATE include path of the two library
 * targets pharo_pcre2_8 and pharo_pcre2_32 only, which compile with -DHAVE_CONFIG_H: the glue
 * and the engine of the plugin never see it (the VM's headers include their own "config.h").
 *
 * Never defined here: PCRE2_DEBUG, SLJIT_DEBUG (both make library paths call abort()),
 * SUPPORT_VALGRIND, EBCDIC, BSR_ANYCRLF, NEVER_BACKSLASH_C, SLJIT_PROT_EXECUTABLE_ALLOCATOR,
 * SLJIT_WX_EXECUTABLE_ALLOCATOR.  With these settings no library path calls abort() or exit()
 * (PCRE2_UNREACHABLE is __builtin_unreachable, src/pcre2_util.h), so the engine needs no
 * setjmp/longjmp guard.
 */

#define SUPPORT_PCRE2_8 1
#define SUPPORT_PCRE2_32 1
#define SUPPORT_UNICODE 1
/* the JIT natively (sljit's default executable allocator, never changed), the interpreter on
   Emscripten; cmake/pcre2.cmake defines PCRE2_PLUGIN_NO_JIT when PCRE2_PLUGIN_JIT is OFF */
#if !defined(__EMSCRIPTEN__) && !defined(PCRE2_PLUGIN_NO_JIT)
#define SUPPORT_JIT 1
#endif
/* empty: the libraries are static and built with hidden visibility (cmake/pcre2.cmake), so the
   plugin exports no pcre2_* symbol */
#define PCRE2_EXPORT
#define LINK_SIZE 4                 /* only the 8-bit library uses it (the 32-bit one always links in 1 unit) */
#define HEAP_LIMIT 20000000         /* build defaults; the plugin sets its own per call */
#define MATCH_LIMIT 10000000
#define MATCH_LIMIT_DEPTH MATCH_LIMIT
#define MAX_VARLOOKBEHIND 255
#define NEWLINE_DEFAULT 2           /* LF, as upstream; the image passes its own default per compile */
#define PARENS_NEST_LIMIT 250
#define MAX_NAME_SIZE 128
#define MAX_NAME_COUNT 10000
#define HAVE_ASSERT_H 1
#if defined(__GNUC__) || defined(__clang__)
#define HAVE_BUILTIN_MUL_OVERFLOW 1
#define HAVE_BUILTIN_UNREACHABLE 1
#endif
