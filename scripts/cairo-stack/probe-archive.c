/* probe-archive.c: libarchive of a cairo stack, for scripts/cairo-stack/check.sh
 * (docs/CairoStack.md).  It loads libarchive by its absolute path and links
 * nothing (the few declarations below are those of libarchive 3.8's headers).
 *
 *   probe-archive <libarchive>
 *       details <archive_version_details()>
 *       <filter> ok           for gzip, bzip2, xz and zstd: a tar written into
 *                             memory with the filter, read back (the filter
 *                             detected, the entry's name and bytes equal)
 *   or  <filter> FAIL <what>: <archive_error_string()>
 *
 * Linux and macOS (libarchive is not bundled on Windows).  Exit status: 0 ok,
 * 1 a failure, 2 a usage or loading error.  C99, POSIX dlopen. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

static void *lib;
static void *need(const char *name)
{
    void *p = dlsym(lib, name);
    if (!p) { printf("missing %s\n", name); exit(2); }
    return p;
}
#define NEED(var, name) (*(void **)&(var) = need(name))

struct archive;
struct archive_entry;
typedef long long la_int64_t;
typedef long long la_ssize_t;   /* ssize_t on LP64 */

static const char *(*version_details)(void);
static struct archive *(*write_new)(void);
static int (*set_format_pax_restricted)(struct archive *);
static int (*write_open_memory)(struct archive *, void *, size_t, size_t *);
static int (*write_header)(struct archive *, struct archive_entry *);
static la_ssize_t (*write_data)(struct archive *, const void *, size_t);
static int (*write_close)(struct archive *);
static int (*write_free)(struct archive *);
static struct archive_entry *(*entry_new)(void);
static void (*entry_free)(struct archive_entry *);
static void (*entry_set_pathname)(struct archive_entry *, const char *);
static void (*entry_set_size)(struct archive_entry *, la_int64_t);
static void (*entry_set_filetype)(struct archive_entry *, unsigned int);
static void (*entry_set_perm)(struct archive_entry *, unsigned int);
static const char *(*entry_pathname)(struct archive_entry *);
static struct archive *(*read_new)(void);
static int (*read_support_filter_all)(struct archive *);
static int (*read_support_format_all)(struct archive *);
static int (*read_open_memory)(struct archive *, const void *, size_t);
static int (*read_next_header)(struct archive *, struct archive_entry **);
static la_ssize_t (*read_data)(struct archive *, void *, size_t);
static int (*read_free)(struct archive *);
static int (*filter_code)(struct archive *, int);
static const char *(*error_string)(struct archive *);

static int round_trip(const char *name, const char *add, int code)
{
    static char buf[1 << 20];
    static char data[64 * 1024], back[64 * 1024];
    int (*add_filter)(struct archive *);
    struct archive *a;
    struct archive_entry *e;
    size_t used = 0, i;
    la_ssize_t n;
    const char *what = NULL;

    *(void **)&add_filter = need(add);
    for (i = 0; i < sizeof data; i++) data[i] = (char)("Pharo cairo stack "[i % 18] + (i / 977) % 7);
    a = write_new();
    e = entry_new();
    entry_set_pathname(e, "check/hello.txt");
    entry_set_size(e, (la_int64_t)sizeof data);
    entry_set_filetype(e, 0100000);   /* AE_IFREG */
    entry_set_perm(e, 0644);
    if (set_format_pax_restricted(a) != 0) what = "pax format";
    else if (add_filter(a) != 0) what = add;
    else if (write_open_memory(a, buf, sizeof buf, &used) != 0) what = "archive_write_open_memory";
    else if (write_header(a, e) != 0) what = "archive_write_header";
    else if (write_data(a, data, sizeof data) != (la_ssize_t)sizeof data) what = "archive_write_data";
    else if (write_close(a) != 0) what = "archive_write_close";
    if (what) {
        printf("%s FAIL %s: %s\n", name, what, error_string(a) ? error_string(a) : "");
        write_free(a);
        entry_free(e);
        return 1;
    }
    write_free(a);
    entry_free(e);

    a = read_new();
    read_support_filter_all(a);
    read_support_format_all(a);
    if (read_open_memory(a, buf, used) != 0) what = "archive_read_open_memory";
    else if (read_next_header(a, &e) != 0) what = "archive_read_next_header";
    else if (filter_code(a, 0) != code) what = "the filter read back";
    else if (strcmp(entry_pathname(e), "check/hello.txt") != 0) what = "the entry's name";
    else if ((n = read_data(a, back, sizeof back)) != (la_ssize_t)sizeof back || memcmp(back, data, sizeof data) != 0)
        what = "the entry's bytes";
    if (what) {
        printf("%s FAIL %s: %s\n", name, what, error_string(a) ? error_string(a) : "");
        read_free(a);
        return 1;
    }
    read_free(a);
    printf("%s ok %lu bytes\n", name, (unsigned long)used);
    return 0;
}

int main(int argc, char **argv)
{
    int bad = 0;
    if (argc != 2) { fprintf(stderr, "usage: probe-archive <libarchive>\n"); return 2; }
    lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!lib) { printf("load %s: %s\n", argv[1], dlerror()); return 2; }
    NEED(version_details, "archive_version_details");
    NEED(write_new, "archive_write_new");
    NEED(set_format_pax_restricted, "archive_write_set_format_pax_restricted");
    NEED(write_open_memory, "archive_write_open_memory");
    NEED(write_header, "archive_write_header");
    NEED(write_data, "archive_write_data");
    NEED(write_close, "archive_write_close");
    NEED(write_free, "archive_write_free");
    NEED(entry_new, "archive_entry_new");
    NEED(entry_free, "archive_entry_free");
    NEED(entry_set_pathname, "archive_entry_set_pathname");
    NEED(entry_set_size, "archive_entry_set_size");
    NEED(entry_set_filetype, "archive_entry_set_filetype");
    NEED(entry_set_perm, "archive_entry_set_perm");
    NEED(entry_pathname, "archive_entry_pathname");
    NEED(read_new, "archive_read_new");
    NEED(read_support_filter_all, "archive_read_support_filter_all");
    NEED(read_support_format_all, "archive_read_support_format_all");
    NEED(read_open_memory, "archive_read_open_memory");
    NEED(read_next_header, "archive_read_next_header");
    NEED(read_data, "archive_read_data");
    NEED(read_free, "archive_read_free");
    NEED(filter_code, "archive_filter_code");
    NEED(error_string, "archive_error_string");
    printf("details %s\n", version_details());
    /* ARCHIVE_FILTER_GZIP 1, BZIP2 2, XZ 6, ZSTD 14 */
    bad += round_trip("gzip", "archive_write_add_filter_gzip", 1);
    bad += round_trip("bzip2", "archive_write_add_filter_bzip2", 2);
    bad += round_trip("xz", "archive_write_add_filter_xz", 6);
    bad += round_trip("zstd", "archive_write_add_filter_zstd", 14);
    return bad ? 1 : 0;
}
