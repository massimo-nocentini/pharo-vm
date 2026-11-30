/* probe-ffi.c: the shared libffi of a cairo stack (Linux libffi.so.8, macOS
 * libffi.8.dylib, Windows libffi-8.dll), for scripts/cairo-stack/check.sh
 * (docs/CairoStack.md).  It
 * loads libffi by its absolute path and links nothing: the declarations below
 * are those of libffi 3.8's ffi.h and ffitarget.h for x86_64 and aarch64 (the
 * cif and the closure get room enough for any of them).
 *
 *   probe-ffi <libffi>
 *       version <ffi_get_version()>    (or "version skipped": not exported)
 *       snprintf ok "<text>"           ffi_call of the variadic snprintf
 *                                      (ffi_prep_cif_var: 3 fixed arguments,
 *                                      an int and a double)
 *       closure qsort ok <n>           a closure (ffi_closure_alloc,
 *                                      ffi_prep_closure_loc) as qsort's
 *                                      comparator over <n> ints
 *   or  <what> FAIL <why>
 *
 * Exit status: 0 ok, 1 a failure, 2 a usage or loading error.  C99; POSIX
 * dlopen, or LoadLibraryExW on Windows. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#ifdef _WIN32
#include <windows.h>
static void *lib_open(const char *path)
{
    wchar_t w[4096];
    int i;
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 4096)) return NULL;
    for (i = 0; w[i]; i++) if (w[i] == L'/') w[i] = L'\\';
    return (void *)LoadLibraryExW(w, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
}
static void *lib_sym(void *h, const char *name) { return (void *)GetProcAddress((HMODULE)h, name); }
static const char *lib_error(void) { static char b[64]; snprintf(b, sizeof b, "Windows error %lu", (unsigned long)GetLastError()); return b; }
#else
#include <dlfcn.h>
static void *lib_open(const char *path) { return dlopen(path, RTLD_NOW | RTLD_LOCAL); }
static void *lib_sym(void *h, const char *name) { return dlsym(h, name); }
static const char *lib_error(void) { const char *e = dlerror(); return e ? e : "?"; }
#endif

/* FFI_DEFAULT_ABI (ffitarget.h): x86_64 Unix FFI_UNIX64 = 2, x86_64 Windows
 * with a GNU compiler FFI_GNUW64 = 2, aarch64 FFI_SYSV = 1, aarch64 Windows
 * FFI_WIN64 = 2 */
#if defined(__x86_64__) || defined(_M_X64)
#define DEFAULT_ABI 2
#elif (defined(__aarch64__) || defined(_M_ARM64)) && defined(_WIN32)
#define DEFAULT_ABI 2
#elif defined(__aarch64__)
#define DEFAULT_ABI 1
#else
#error "probe-ffi: x86_64 or aarch64 only"
#endif

typedef struct ffi_type {
    size_t size;
    unsigned short alignment;
    unsigned short type;
    struct ffi_type **elements;
} ffi_type;
typedef uint64_t ffi_arg;          /* unsigned long or unsigned long long: 64 bits here */
typedef union { void *align_p; double align_d; long long align_l; char bytes[256]; } ffi_cif;   /* larger than any */
typedef void (*closure_fun)(ffi_cif *, void *, void **, void *);

static void *lib;
static void *need(const char *name)
{
    void *p = lib_sym(lib, name);
    if (!p) { printf("missing %s\n", name); exit(2); }
    return p;
}
#define NEED(var, name) (*(void **)&(var) = need(name))

static int calls;
static void compare(ffi_cif *cif, void *ret, void **args, void *user)
{
    int a = **(const int **)args[0], b = **(const int **)args[1];
    (void)cif; (void)user;
    calls++;
    *(ffi_arg *)ret = (ffi_arg)(int64_t)(a < b ? -1 : a > b);
}

int main(int argc, char **argv)
{
    const char *(*get_version)(void);
    int (*prep_cif)(ffi_cif *, int, unsigned int, ffi_type *, ffi_type **);
    int (*prep_cif_var)(ffi_cif *, int, unsigned int, unsigned int, ffi_type *, ffi_type **);
    void (*call)(ffi_cif *, void (*)(void), void *, void **);
    void *(*closure_alloc)(size_t, void **);
    void (*closure_free)(void *);
    int (*prep_closure_loc)(void *, ffi_cif *, closure_fun, void *, void *);
    ffi_type *t_pointer, *t_sint32, *t_uint64, *t_double;
    ffi_cif cif, ccif;
    ffi_type *types[5], *ctypes[2];
    char out[64];
    char *p_out = out;
    uint64_t size = sizeof out;
    const char *format = "%d and %.2f";
    int i_arg = 42;
    double d_arg = 3.25;
    void *values[5];
    ffi_arg rc = 0;
    int (*fn_snprintf)(char *, size_t, const char *, ...) = snprintf;
    int bad = 0, i, sorted;
    static int ints[1000];
    void *closure, *code = NULL;

    if (argc != 2) { fprintf(stderr, "usage: probe-ffi <libffi>\n"); return 2; }
    lib = lib_open(argv[1]);
    if (!lib) { printf("load %s: %s\n", argv[1], lib_error()); return 2; }
    NEED(prep_cif, "ffi_prep_cif");
    NEED(prep_cif_var, "ffi_prep_cif_var");
    NEED(call, "ffi_call");
    NEED(closure_alloc, "ffi_closure_alloc");
    NEED(closure_free, "ffi_closure_free");
    NEED(prep_closure_loc, "ffi_prep_closure_loc");
    NEED(t_pointer, "ffi_type_pointer");
    NEED(t_sint32, "ffi_type_sint32");
    NEED(t_uint64, "ffi_type_uint64");
    NEED(t_double, "ffi_type_double");
    *(void **)&get_version = lib_sym(lib, "ffi_get_version");
    if (get_version) printf("version %s\n", get_version());
    else printf("version skipped (no ffi_get_version)\n");

    /* snprintf(char *, size_t, const char *, ...) with an int and a double */
    types[0] = t_pointer; types[1] = t_uint64; types[2] = t_pointer; types[3] = t_sint32; types[4] = t_double;
    values[0] = &p_out; values[1] = &size; values[2] = &format; values[3] = &i_arg; values[4] = &d_arg;
    memset(out, 0, sizeof out);
    if (prep_cif_var(&cif, DEFAULT_ABI, 3, 5, t_sint32, types) != 0) { printf("snprintf FAIL ffi_prep_cif_var\n"); bad++; }
    else {
        call(&cif, (void (*)(void))fn_snprintf, &rc, values);
        if ((int)rc != 11 || strcmp(out, "42 and 3.25") != 0) { printf("snprintf FAIL \"%s\" (%d)\n", out, (int)rc); bad++; }
        else printf("snprintf ok \"%s\"\n", out);
    }

    /* a closure as qsort's comparator */
    ctypes[0] = t_pointer; ctypes[1] = t_pointer;
    for (i = 0; i < 1000; i++) ints[i] = (int)((i * 7919u + 13u) % 1000u) - 500;
    if (prep_cif(&ccif, DEFAULT_ABI, 2, t_sint32, ctypes) != 0) { printf("closure FAIL ffi_prep_cif\n"); bad++; }
    else if (!(closure = closure_alloc(1024, &code)) || !code) { printf("closure FAIL ffi_closure_alloc\n"); bad++; }
    else if (prep_closure_loc(closure, &ccif, compare, NULL, code) != 0) { printf("closure FAIL ffi_prep_closure_loc\n"); bad++; closure_free(closure); }
    else {
        qsort(ints, 1000, sizeof ints[0], (int (*)(const void *, const void *))code);
        for (sorted = 1, i = 1; i < 1000; i++) if (ints[i - 1] > ints[i]) sorted = 0;
        if (!sorted || calls == 0) { printf("closure FAIL not sorted (%d calls)\n", calls); bad++; }
        else printf("closure qsort ok 1000 ints, %d calls\n", calls);
        closure_free(closure);
    }
    return bad ? 1 : 0;
}
