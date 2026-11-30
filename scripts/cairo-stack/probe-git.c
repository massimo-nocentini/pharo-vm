/* probe-git.c: libgit2 and libssh2 of a cairo stack, for scripts/cairo-stack/check.sh
 * (docs/CairoStack.md).  It loads libgit2 by its absolute path and links nothing:
 * the declarations below are those of libgit2 1.9's headers (64-bit: LP64 and
 * LLP64 lay them out alike), and "local" checks the layout of git_clone_options
 * against what git_clone_options_init writes before any clone uses it.
 *
 *   probe-git info <libgit2> [<libssh2>]
 *       libgit2 <major>.<minor>.<revision>
 *       https <backend>           (git_libgit2_feature_backend, or "none")
 *       ssh <backend>
 *       libssh2 <version>         (libssh2_version(0) through the libgit2
 *                                  handle; on Windows, which does not resolve
 *                                  a dependency's symbols through a module,
 *                                  through <libssh2>)
 *   probe-git local <libgit2> <dir>
 *       In <dir> (empty): init src, commit hello.txt, clone file://<dir>/src
 *       into clone and (bare) into bare.git; "local ok <oid>" when the HEAD of
 *       both clones is the commit.
 *   probe-git clone <libgit2> <url> <cb> <dir> [<public key> <private key>]
 *       Clone <url> into <dir>; <cb> is none (no certificate callback), 0 or 1
 *       (what the callback answers, as Iceberg answers 1).  With the keys, an
 *       SSH key credential for the URL's user.  One line:
 *         ok
 *         cert: error <code> class <class> <message>       (a certificate error)
 *         past-tls: error <code> class <class> <message>   (an HTTP-level error:
 *                   the TLS handshake and the certificate check passed)
 *         other: error <code> class <class> <message>
 *
 * Exit status: 0 ok, 1 a failure of the probe, 2 a usage or loading error.
 * C99; POSIX dlopen, or LoadLibraryExW on Windows. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <ctype.h>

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

/* ---------------------------------------------------------------- libgit2 1.9 */
typedef struct git_repository git_repository;
typedef struct git_index git_index;
typedef struct git_tree git_tree;
typedef struct git_commit git_commit;
typedef struct git_credential git_credential;
typedef struct git_cert git_cert;
typedef long long git_time_t;
typedef struct { unsigned char id[20]; } git_oid;
typedef struct { char **strings; size_t count; } git_strarray;
typedef struct { char *message; int klass; } git_error;
typedef struct { git_time_t time; int offset; char sign; } git_time;
typedef struct { char *name; char *email; git_time when; } git_signature;
typedef int (*cert_cb_t)(git_cert *cert, int valid, const char *host, void *payload);
typedef int (*cred_cb_t)(git_credential **out, const char *url, const char *username_from_url,
                         unsigned int allowed_types, void *payload);
typedef void (*fn_t)(void);

typedef struct {
    unsigned int version;
    unsigned int checkout_strategy;
    int disable_filters;
    unsigned int dir_mode;
    unsigned int file_mode;
    int file_open_flags;
    unsigned int notify_flags;
    fn_t notify_cb;
    void *notify_payload;
    fn_t progress_cb;
    void *progress_payload;
    git_strarray paths;
    git_tree *baseline;
    git_index *baseline_index;
    const char *target_directory;
    const char *ancestor_label;
    const char *our_label;
    const char *their_label;
    fn_t perfdata_cb;
    void *perfdata_payload;
} git_checkout_options;

typedef struct {
    unsigned int version;
    fn_t sideband_progress;
    fn_t completion;
    cred_cb_t credentials;
    cert_cb_t certificate_check;
    fn_t transfer_progress;
    fn_t update_tips;
    fn_t pack_progress;
    fn_t push_transfer_progress;
    fn_t push_update_reference;
    fn_t push_negotiation;
    fn_t transport;
    fn_t remote_ready;
    void *payload;
    fn_t resolve_url;
    fn_t update_refs;
} git_remote_callbacks;

typedef struct {
    unsigned int version;
    int type;
    const char *url;
    cred_cb_t credentials;
    cert_cb_t certificate_check;
    void *payload;
} git_proxy_options;

typedef struct {
    int version;
    git_remote_callbacks callbacks;
    int prune;
    unsigned int update_fetchhead;
    int download_tags;
    git_proxy_options proxy_opts;
    int depth;
    int follow_redirects;
    git_strarray custom_headers;
} git_fetch_options;

typedef struct {
    unsigned int version;
    git_checkout_options checkout_opts;
    git_fetch_options fetch_opts;
    int bare;
    int local;
    const char *checkout_branch;
    fn_t repository_cb;
    void *repository_cb_payload;
    fn_t remote_cb;
    void *remote_cb_payload;
} git_clone_options;

enum { GIT_ERROR_OS = 2, GIT_ERROR_NET = 12, GIT_ERROR_SSL = 16, GIT_ERROR_SSH = 23, GIT_ERROR_HTTP = 34 };
enum { GIT_ECERTIFICATE = -17, GIT_PASSTHROUGH = -30 };
enum { GIT_FEATURE_HTTPS = 1 << 1, GIT_FEATURE_SSH = 1 << 2 };
#define GIT_CREDENTIAL_SSH_KEY (1u << 1)

static void *lib;
static int (*p_init)(void);
static int (*p_version)(int *, int *, int *);
static const char *(*p_backend)(int);
static const git_error *(*p_last)(void);
static int (*p_clone_opts)(git_clone_options *, unsigned int);
static int (*p_clone)(git_repository **, const char *, const char *, const git_clone_options *);
static void (*p_repo_free)(git_repository *);
static int (*p_ssh_key)(git_credential **, const char *, const char *, const char *, const char *);

static void *need(const char *name)
{
    void *p = lib_sym(lib, name);
    if (!p) { printf("missing %s\n", name); exit(2); }
    return p;
}
#define NEED(var, name) (*(void **)&(var) = need(name))

static int lc_contains(const char *hay, const char *needle)
{
    size_t n = strlen(needle), i, j;
    for (i = 0; hay[i]; i++) {
        for (j = 0; j < n && hay[i + j] && tolower((unsigned char)hay[i + j]) == tolower((unsigned char)needle[j]); j++)
            ;
        if (j == n) return 1;
    }
    return 0;
}

/* the last error: "<kind>: error <code> class <class> <message>" */
static int report(const char *what, int e)
{
    const git_error *ge = p_last();
    const char *m = ge && ge->message ? ge->message : "";
    int k = ge ? ge->klass : -1;
    const char *kind = "other";
    if (e == GIT_ECERTIFICATE ||
        ((k == GIT_ERROR_SSL || k == GIT_ERROR_HTTP || k == GIT_ERROR_OS || k == GIT_ERROR_NET || k == GIT_ERROR_SSH) &&
         (lc_contains(m, "certificate") || lc_contains(m, "known_hosts") || lc_contains(m, "untrusted"))))
        kind = "cert";
    else if (k == GIT_ERROR_HTTP || strstr(m, "404") || lc_contains(m, "content-type"))
        kind = "past-tls";
    printf("%s%s%s: error %d class %d %s\n", what, *what ? " " : "", kind, e, k, m);
    return 1;
}

static int cb_answer;
static int cert_calls;
static int cert_cb(git_cert *cert, int valid, const char *host, void *payload)
{
    (void)cert; (void)payload;
    cert_calls++;
    fprintf(stderr, "probe-git: certificate callback: host %s valid %d, answers %d\n", host ? host : "?", valid, cb_answer);
    return cb_answer;
}

static const char *pub_key, *priv_key;
static int cred_calls;
static int cred_cb(git_credential **out, const char *url, const char *user, unsigned int allowed, void *payload)
{
    (void)url; (void)payload;
    if (++cred_calls > 3 || !(allowed & GIT_CREDENTIAL_SSH_KEY) || !pub_key) return -1;
    return p_ssh_key(out, user ? user : "git", pub_key, priv_key, NULL);
}

/* git_clone_options as git_clone_options_init writes it, checked against the
 * declarations above (the versions and update_fetchhead, which it sets to 1) */
static int clone_options(git_clone_options *o)
{
    memset(o, 0, sizeof *o);
    if (p_clone_opts(o, 1) != 0) { report("git_clone_options_init", -1); return -1; }
    if (o->version != 1 || o->checkout_opts.version != 1 || o->fetch_opts.version != 1 ||
        o->fetch_opts.callbacks.version != 1 || o->fetch_opts.update_fetchhead != 1 ||
        o->fetch_opts.proxy_opts.version != 1) {
        printf("layout: git_clone_options of this libgit2 is not the 1.9 one the probe declares\n");
        return -1;
    }
    return 0;
}

static void file_url(char *out, size_t n, const char *path)
{
    snprintf(out, n, "file://%s%s", path[0] == '/' ? "" : "/", path);
}

static int cmd_info(int argc, char **argv)
{
    int major = 0, minor = 0, rev = 0;
    const char *(*ssh2_version)(int);
    p_version(&major, &minor, &rev);
    printf("libgit2 %d.%d.%d\n", major, minor, rev);
    printf("https %s\n", p_backend(GIT_FEATURE_HTTPS) ? p_backend(GIT_FEATURE_HTTPS) : "none");
    printf("ssh %s\n", p_backend(GIT_FEATURE_SSH) ? p_backend(GIT_FEATURE_SSH) : "none");
    *(void **)&ssh2_version = lib_sym(lib, "libssh2_version");
    if (!ssh2_version && argc > 3) {
        void *h2 = lib_open(argv[3]);
        if (h2) *(void **)&ssh2_version = lib_sym(h2, "libssh2_version");
        if (ssh2_version) printf("libssh2-through %s\n", argv[3]);
    }
    printf("libssh2 %s\n", ssh2_version ? ssh2_version(0) : "missing");
    return 0;
}

static int cmd_local(const char *dir)
{
    int (*repo_init)(git_repository **, const char *, unsigned int);
    int (*repo_index)(git_index **, git_repository *);
    int (*add_bypath)(git_index *, const char *);
    int (*index_write)(git_index *);
    int (*write_tree)(git_oid *, git_index *);
    void (*index_free)(git_index *);
    int (*tree_lookup)(git_tree **, git_repository *, const git_oid *);
    void (*tree_free)(git_tree *);
    int (*sig_new)(git_signature **, const char *, const char *, git_time_t, int);
    void (*sig_free)(git_signature *);
    int (*commit_create)(git_oid *, git_repository *, const char *, const git_signature *, const git_signature *,
                         const char *, const char *, const git_tree *, size_t, const git_commit **);
    int (*name_to_id)(git_oid *, git_repository *, const char *);
    char *(*oid_tostr)(char *, size_t, const git_oid *);
    char src[4096], clone[4096], bare[4096], url[4200], hex[41];
    git_repository *r = NULL, *c = NULL;
    git_index *idx = NULL;
    git_tree *tree = NULL;
    git_signature *sig = NULL;
    git_oid tree_id, commit_id, head;
    git_clone_options o;
    FILE *f;
    int e;

    NEED(repo_init, "git_repository_init");
    NEED(repo_index, "git_repository_index");
    NEED(add_bypath, "git_index_add_bypath");
    NEED(index_write, "git_index_write");
    NEED(write_tree, "git_index_write_tree");
    NEED(index_free, "git_index_free");
    NEED(tree_lookup, "git_tree_lookup");
    NEED(tree_free, "git_tree_free");
    NEED(sig_new, "git_signature_new");
    NEED(sig_free, "git_signature_free");
    NEED(commit_create, "git_commit_create");
    NEED(name_to_id, "git_reference_name_to_id");
    NEED(oid_tostr, "git_oid_tostr");

    snprintf(src, sizeof src, "%s/src", dir);
    snprintf(clone, sizeof clone, "%s/clone", dir);
    snprintf(bare, sizeof bare, "%s/bare.git", dir);
    if ((e = repo_init(&r, src, 0)) != 0) return report("init", e);
    {
        char path[4200];
        snprintf(path, sizeof path, "%s/hello.txt", src);
        if (!(f = fopen(path, "wb"))) { printf("init: cannot write %s\n", path); return 1; }
        fputs("Hello from the cairo stack's check.sh\n", f);
        fclose(f);
    }
    if ((e = repo_index(&idx, r)) != 0) return report("index", e);
    if ((e = add_bypath(idx, "hello.txt")) != 0) return report("add", e);
    if ((e = index_write(idx)) != 0) return report("index write", e);
    if ((e = write_tree(&tree_id, idx)) != 0) return report("write tree", e);
    if ((e = tree_lookup(&tree, r, &tree_id)) != 0) return report("tree lookup", e);
    if ((e = sig_new(&sig, "check.sh", "check@localhost", (git_time_t)1700000000, 0)) != 0) return report("signature", e);
    if ((e = commit_create(&commit_id, r, "HEAD", sig, sig, NULL, "check.sh: a commit\n", tree, 0, NULL)) != 0)
        return report("commit", e);
    sig_free(sig);
    tree_free(tree);
    index_free(idx);
    p_repo_free(r);
    oid_tostr(hex, sizeof hex, &commit_id);

    file_url(url, sizeof url, src);
    if (clone_options(&o) != 0) return 1;
    if ((e = p_clone(&c, url, clone, &o)) != 0) return report("file clone", e);
    if ((e = name_to_id(&head, c, "HEAD")) != 0) return report("file clone HEAD", e);
    p_repo_free(c);
    if (memcmp(head.id, commit_id.id, 20) != 0) { printf("file clone: HEAD is not the commit %s\n", hex); return 1; }
    {
        char path[4200];
        snprintf(path, sizeof path, "%s/hello.txt", clone);
        if (!(f = fopen(path, "rb"))) { printf("file clone: no checkout of hello.txt\n"); return 1; }
        fclose(f);
    }
    if (clone_options(&o) != 0) return 1;
    o.bare = 1;
    if ((e = p_clone(&c, url, bare, &o)) != 0) return report("bare clone", e);
    if ((e = name_to_id(&head, c, "HEAD")) != 0) return report("bare clone HEAD", e);
    p_repo_free(c);
    if (memcmp(head.id, commit_id.id, 20) != 0) { printf("bare clone: HEAD is not the commit %s\n", hex); return 1; }
    printf("local ok %s\n", hex);
    return 0;
}

static int cmd_clone(int argc, char **argv)
{
    git_clone_options o;
    git_repository *r = NULL;
    int e;
    if (clone_options(&o) != 0) return 1;
    if (strcmp(argv[4], "none") != 0) {
        cb_answer = atoi(argv[4]);
        o.fetch_opts.callbacks.certificate_check = cert_cb;
    }
    if (argc >= 8) {
        pub_key = argv[6];
        priv_key = argv[7];
        NEED(p_ssh_key, "git_credential_ssh_key_new");
        o.fetch_opts.callbacks.credentials = cred_cb;
    }
    e = p_clone(&r, argv[3], argv[5], &o);
    if (e == 0) {
        p_repo_free(r);
        printf("ok\n");
        return 0;
    }
    return report("", e);
}

int main(int argc, char **argv)
{
    int e;
    if (argc < 3 || (strcmp(argv[1], "info") && strcmp(argv[1], "local") && strcmp(argv[1], "clone")) ||
        (!strcmp(argv[1], "local") && argc != 4) || (!strcmp(argv[1], "clone") && argc != 6 && argc != 8)) {
        fprintf(stderr, "usage: probe-git info <libgit2> [<libssh2>] | local <libgit2> <dir> |"
                        " clone <libgit2> <url> none|0|1 <dir> [<public key> <private key>]\n");
        return 2;
    }
    lib = lib_open(argv[2]);
    if (!lib) { printf("load %s: %s\n", argv[2], lib_error()); return 2; }
    NEED(p_init, "git_libgit2_init");
    NEED(p_version, "git_libgit2_version");
    NEED(p_backend, "git_libgit2_feature_backend");
    NEED(p_last, "git_error_last");
    NEED(p_clone_opts, "git_clone_options_init");
    NEED(p_clone, "git_clone");
    NEED(p_repo_free, "git_repository_free");
    if ((e = p_init()) < 1) { printf("git_libgit2_init: %d\n", e); return 2; }
    if (!strcmp(argv[1], "info")) return cmd_info(argc, argv);
    if (!strcmp(argv[1], "local")) return cmd_local(argv[3]);
    return cmd_clone(argc, argv);
}
