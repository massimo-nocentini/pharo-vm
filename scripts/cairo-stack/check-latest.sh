#!/bin/sh
# shellcheck disable=SC2013,SC2016  # one word per line; awk and python programs
# The security watch of the cairo stack (decision U9, docs/CairoStack.md,
# "Security bumps"): compares cmake/cairo-stack/pins.txt with the latest
# release of each upstream, and the msys2 section with MSYS2's repositories,
# and lists the published advisories of the pinned versions.
#
#   check-latest.sh [--pins <file>] [--no-msys2] [--no-advisories] [--only <name>[,<name>...]]
#
# Sources: the GitHub releases API (zlib, expat, libffi, pcre2, fribidi,
# harfbuzz, libjpeg-turbo: its pre-releases and x.y.9x betas skipped; libgit2,
# libssh2 (tags libssh2-<v>), SDL2 and SDL3 (tags release-2.* and release-3.*),
# libarchive, xz, zstd: their pre-releases skipped), the GitHub tags of
# openssl/openssl (the newest openssl-<x.y>.* of the pinned x.y, the LTS line;
# endoflife.date tells of a newer LTS line), the GitLab API (fontconfig), the
# cairographics.org listing (cairo and pixman, stable = even minor), the
# savannah listing (FreeType), the SourceForge listing (libpng), GNOME's
# cache.json (glib, pango: stable = even minor; pango 1.9x is the Pango 2
# preview), the poppler.freedesktop.org listing (Poppler), the sourceware
# listing (bzip2), and https://repo.msys2.org/mingw/<env>/<env>.db.
# proxy-libintl (macOS, inside libglib) follows GLib: it is current while it
# is the wrap that the pinned GLib release names
# (subprojects/proxy-libintl.wrap, its version and SHA256), whatever the
# newest tag of frida/proxy-libintl.  GITHUB_TOKEN, when set, is sent to the
# GitHub API (CI; 60 requests an hour without it).
#
# Prints "current", "accepted", "BEHIND" or "UNKNOWN" per library ("accepted": an
# accepted-behind line of pins.txt covers exactly that newer release, until its date).
# A new major release of libgit2 is BEHIND "(major: the bindings must be
# checked first)".  For a BEHIND pin with a "# signed-by" comment, the
# signature of the newer release (the pin's URLs with the new version) is
# checked with keys/<name>.asc: "WARN <name>: signer changed, the bump needs a
# key decision" when no VALIDSIG names the pinned fingerprint.  "patched
# <name> <n> patch(es)" for the patch lines.  For MSYS2: "BEHIND" when
# the upstream version of a package with a DLL in the bundle (kind root or
# lib) changed, "behind" (a warning) for a rebuild of the same version or a
# runtime package, "GONE" when the package is no longer in the repository.
# (Whether the pinned files still download is check-pins.sh's probe.)
#
# Advisories (decision D23; --no-advisories skips them; warnings only, a
# network error included): for every source pin, and every MSYS2 package
# whose version is not that of its source pin (openssl 4.1.0, ...):
#   - NVD: the CVEs whose configurations match the pinned version
#     (services.nvd.nist.gov, virtualMatchString=cpe:2.3:a:<vendor>:<product>:<version>,
#     the fixed table cpes() below), requests 6 s apart (NVD allows 5 in 30 s
#     without a key; NVD_API_KEY, when set, is sent and the requests are 1 s apart);
#   - GitHub's security advisories of libgit2/libgit2 and libarchive/libarchive
#     published after the pinned release, but those whose patched versions
#     include the pin or whose vulnerable range excludes it;
#   - OSV (api.osv.dev) as a cross-check: Debian's records of the same source
#     package (the table debian() below) at "<pin>-0", the upstream release
#     before any Debian patch; only the CVEs that NVD did not list are printed.
#   A CVE or GHSA named in the file name of a patch line of the pin prints as
#   "patched", not as a warning.
#
# Exits 1 when anything is BEHIND, GONE or UNKNOWN, so the weekly run is red;
# the advisories never change the exit status.  POSIX sh; needs curl, zstd and
# tar for MSYS2, python3 for the advisories, gpg and gpgv for the signer check.

set -u

here=$(cd "$(dirname "$0")" && pwd)
pins=$here/../../cmake/cairo-stack/pins.txt
msys2=yes
advisories=yes
only=
while [ $# -gt 0 ]; do
    case $1 in
        --pins) pins=$2; shift 2 ;;
        --no-msys2) msys2=no; shift ;;
        --no-advisories) advisories=no; shift ;;
        --only) only=,$2,; shift 2 ;;
        -h|--help) sed -n '2,/^# tar for MSYS2/p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "check-latest.sh: unknown argument $1" >&2; exit 2 ;;
    esac
done
[ -f "$pins" ] || { echo "check-latest.sh: no $pins" >&2; exit 2; }
keys=$(dirname "$pins")/keys
# wanted <name>: not excluded by --only
wanted() { [ -z "$only" ] || case $only in *",$1,"*) true ;; *) false ;; esac; }

t=$(mktemp -d "${TMPDIR:-/tmp}/cairo-latest.XXXXXX") || exit 2
trap 'rm -rf "$t"' EXIT
trap 'exit 2' INT TERM

status=0
get() { curl -fsSL --proto '=https' --tlsv1.2 --retry 3 --connect-timeout 20 --max-time 90 "$@"; }
# github_api <path>: https://api.github.com/<path>
github_api() {
    if [ -n "${GITHUB_TOKEN:-}" ]; then get -H "Authorization: Bearer $GITHUB_TOKEN" "https://api.github.com/$1"
    else get "https://api.github.com/$1"; fi
}
github() { github_api "repos/$1/releases/latest"; }
# github_stable <owner/repo>: the tag names of its releases that are not
# pre-releases (the last 100; one request per repository and run)
github_stable() {
    c=$t/releases-$(echo "$1" | tr / _)
    [ -s "$c" ] || github_api "repos/$1/releases?per_page=100" > "$c" || { rm -f "$c"; return 1; }
    tr ',' '\n' < "$c" \
        | awk '/"tag_name":/ { t = $0; sub(/.*"tag_name": *"/, "", t); sub(/".*/, "", t) }
               /"prerelease": *false/ { print t }'
}
# github_tags <owner/repo> <prefix>: the names of its tags starting with <prefix>
github_tags() {
    github_api "repos/$1/git/matching-refs/tags/$2" | tr ',' '\n' \
        | sed -n 's#.*"ref": *"refs/tags/\([^"]*\)".*#\1#p'
}
# gnome <name>: the versions in GNOME's download index
gnome() { get "https://download.gnome.org/sources/$1/cache.json" | grep -oE '"[0-9]+\.[0-9]+\.[0-9]+"' | tr -d '"'; }
# newest: the highest dotted version of stdin
newest() { grep -E '^[0-9]+(\.[0-9]+)+$' | sort -u -t. -k1,1n -k2,2n -k3,3n -k4,4n | tail -n 1; }
# even_minor: keeps the stable series (cairo, pixman: odd minor = development)
even_minor() { awk -F. '$2 % 2 == 0'; }
# pinned <name> <field>: a field of the source line of <name>
pinned() { awk -v n="$1" -v f="$2" '$1 == n && NF >= 7 && $1 != "mirror" && $1 != "native-ahead" && $1 != "accepted-behind" { print $f; exit }' "$pins"; }
# same_line <x.y>: stdin's versions of that major.minor
same_line() { awk -F. -v l="$1" '($1 "." $2) == l'; }

latest() {
    case $1 in
        zlib) github madler/zlib | sed -n 's/.*"tag_name": *"v\{0,1\}\([0-9.]*\)".*/\1/p' | newest ;;
        expat) github libexpat/libexpat | sed -n 's/.*"tag_name": *"R_\([0-9_]*\)".*/\1/p' | tr _ . | newest ;;
        fontconfig) get 'https://gitlab.freedesktop.org/api/v4/projects/890/releases?per_page=20' \
                        | grep -o '"tag_name":"[0-9.]*"' | sed 's/.*:"\(.*\)"/\1/' \
                        | awk -F. '$3 < 90' | newest ;;   # x.y.9x are development snapshots
        cairo) get https://www.cairographics.org/releases/ | grep -o 'cairo-[0-9]*\.[0-9]*\.[0-9]*\.tar\.xz' \
                        | sed 's/cairo-\(.*\)\.tar\.xz/\1/' | even_minor | newest ;;
        pixman) get https://www.cairographics.org/releases/ | grep -o 'pixman-[0-9]*\.[0-9]*\.[0-9]*\.tar\.gz' \
                        | sed 's/pixman-\(.*\)\.tar\.gz/\1/' | even_minor | newest ;;
        freetype) get https://download.savannah.gnu.org/releases/freetype/ | grep -o 'freetype-[0-9]*\.[0-9]*\.[0-9]*\.tar\.xz' \
                        | sed 's/freetype-\(.*\)\.tar\.xz/\1/' | newest ;;
        libpng) get 'https://sourceforge.net/projects/libpng/rss?path=/libpng16' | grep -o '/libpng16/[0-9.]*/' \
                        | sed 's#/libpng16/\(.*\)/#\1#' | newest ;;
        libffi) github libffi/libffi | sed -n 's/.*"tag_name": *"v\([0-9.]*\)".*/\1/p' | newest ;;
        pcre2) github PCRE2Project/pcre2 | sed -n 's/.*"tag_name": *"pcre2-\([0-9.]*\)".*/\1/p' | newest ;;
        fribidi) github fribidi/fribidi | sed -n 's/.*"tag_name": *"v\{0,1\}\([0-9.]*\)".*/\1/p' | newest ;;
        harfbuzz) github harfbuzz/harfbuzz | sed -n 's/.*"tag_name": *"\([0-9.]*\)".*/\1/p' | newest ;;
        libjpeg-turbo) github_stable libjpeg-turbo/libjpeg-turbo | awk -F. '$3 < 90' | newest ;;   # x.y.9x are betas
        glib) gnome glib | even_minor | newest ;;
        pango) gnome pango | even_minor | awk -F. '$2 < 90' | newest ;;   # 1.9x: the Pango 2 preview
        poppler) get https://poppler.freedesktop.org/releases.html | grep -o 'poppler-[0-9]*\.[0-9]*\.[0-9]*\.tar\.xz' \
                        | sed 's/poppler-\(.*\)\.tar\.xz/\1/' | newest ;;
        proxy-libintl) github_api repos/frida/proxy-libintl/tags | sed -n 's/.*"name": *"v\{0,1\}\([0-9.]*\)".*/\1/p' | newest ;;
        # the deps (features git, sdl2, sdl3, archive)
        libgit2) github_stable libgit2/libgit2 | sed 's/^v//' | newest ;;
        libssh2) github_stable libssh2/libssh2 | sed -n 's/^libssh2-//p' | newest ;;
        openssl) # the LTS line of the pin (3.5): its newest patch release
                 v=$(pinned openssl 2); github_tags openssl/openssl "openssl-${v%.*}." | sed 's/^openssl-//' | same_line "${v%.*}" | newest ;;
        SDL2) github_stable libsdl-org/SDL | sed -n 's/^release-\(2\.\)/\1/p' | newest ;;
        SDL3) github_stable libsdl-org/SDL | sed -n 's/^release-\(3\.\)/\1/p' | newest ;;
        libarchive) github_stable libarchive/libarchive | sed 's/^v//' | newest ;;
        bzip2) get https://sourceware.org/pub/bzip2/ | grep -o 'bzip2-[0-9]*\.[0-9]*\.[0-9]*\.tar\.gz' \
                        | sed 's/bzip2-\(.*\)\.tar\.gz/\1/' | newest ;;
        xz) github_stable tukaani-project/xz | sed 's/^v//' | newest ;;
        zstd) github_stable facebook/zstd | sed 's/^v//' | newest ;;
        *) echo "" ;;
    esac
}

# openssl_lts_note: a newer OpenSSL LTS line than the pin's (endoflife.date)
openssl_lts_note() {
    v=$(pinned openssl 2)
    l=$(get https://endoflife.date/api/openssl.json 2>/dev/null | sed 's/},{/}\n{/g' \
        | awk '/"lts": *(true|"[0-9])/ { c = $0; sub(/.*"cycle": *"/, "", c); sub(/".*/, "", c); print c }' | newest)
    if [ -z "$l" ]; then echo "  note    openssl: endoflife.date did not answer (the LTS lines)"
    elif [ "$(printf '%s\n%s\n' "${v%.*}" "$l" | newest)" != "${v%.*}" ]; then echo "  note    openssl: new LTS $l (the pin follows ${v%.*})"; fi
}

# glib_wrap: "<version> <sha256>" of the proxy-libintl wrap of the pinned GLib
# release (GNOME's GitLab, else its GitHub mirror)
wrap_at() {
    get "$1" 2>/dev/null | awk -F' *= *' '$1 == "directory" { v = $2; sub(/^proxy-libintl-/, "", v) }
                                         $1 == "source_hash" { h = $2 } END { if (v != "" && h != "") print v, h }'
}
glib_wrap() {
    gv=$(pinned glib 2)
    [ -n "$gv" ] || return 0
    w=$(wrap_at "https://gitlab.gnome.org/GNOME/glib/-/raw/$gv/subprojects/proxy-libintl.wrap")
    [ -n "$w" ] || w=$(wrap_at "https://raw.githubusercontent.com/GNOME/glib/$gv/subprojects/proxy-libintl.wrap")
    echo "$w"
}

# signer <name> <pinned> <latest>: the signature of the newer release, by the
# rule of pins.txt's header, with the committed key and the pinned fingerprint
signer() {
    sb=$(awk -v n="$1" '/^# signed-by / { s = $3 " " $4; next } /^#/ { next } NF == 0 { s = ""; next }
                        $1 == n && NF >= 7 { print s; exit } { s = "" }' "$pins")
    [ -n "$sb" ] || return 0
    fpr=${sb% *}
    us=$(echo "$2" | tr . _) ls=$(echo "$3" | tr . _)
    # the pin's URLs with the new version (also as x_y_z, expat's tags)
    nu=$(pinned "$1" 5 | sed "s/$2/$3/g; s/$us/$ls/g")
    ns=$(echo "${sb#* }" | sed "s/$2/$3/g; s/$us/$ls/g")
    if ! command -v gpgv >/dev/null 2>&1 || ! command -v gpg >/dev/null 2>&1; then
        echo "  note    $1 $3: signature not checked (no gpg or gpgv)"; return 0
    fi
    d=$t/signer-$1; mkdir -p "$d/gnupg"; chmod 700 "$d/gnupg"
    if ! gpg --homedir "$d/gnupg" --batch --no-tty --dearmor -o "$d/key.gpg" < "$keys/$1.asc" 2>/dev/null; then
        echo "  note    $1 $3: signature not checked (no keys/$1.asc)"; return 0
    fi
    if ! get --max-time 120 -o "$d/sig" "$ns" 2>/dev/null; then
        echo "  note    $1 $3: signature not checked ($ns does not download)"; return 0
    fi
    case $ns in
        *.sha256sum.asc|*.sha512.asc) gpgv --status-fd 1 --keyring "$d/key.gpg" --output "$d/sums" "$d/sig" > "$d/status" 2>/dev/null ;;
        *)  if ! get --max-time 900 -o "$d/archive" "$nu" 2>/dev/null; then
                echo "  note    $1 $3: signature not checked ($nu does not download)"; return 0
            fi
            gpgv --status-fd 1 --keyring "$d/key.gpg" "$d/sig" "$d/archive" > "$d/status" 2>/dev/null ;;
    esac
    if ! grep -q '^\[GNUPG:\] BADSIG' "$d/status" \
        && awk -v w="$fpr" '$1 == "[GNUPG:]" && $2 == "VALIDSIG" && ($3 == w || $12 == w) { f = 1 } END { exit !f }' "$d/status"; then
        o=$(awk '$1 == "[GNUPG:]" && $2 == "NO_PUBKEY" { printf " %s", $3 }' "$d/status")
        echo "  signed  $1 $3: VALIDSIG by $fpr, the key of keys/$1.asc${o:+ (also signed by$o: NO_PUBKEY, ignored)}"
    else
        echo "  WARN    $1: signer changed, the bump needs a key decision ($3: $(awk '$1 == "[GNUPG:]" && $2 ~ /^(BADSIG|NO_PUBKEY|ERRSIG|EXPKEYSIG|REVKEYSIG)$/ { printf "%s%s %s", (n++ ? ", " : ""), $2, $3 }' "$d/status"))"
    fi
}

echo "Source pins (Linux, macOS, wasm):"
for line in $(awk '/^#/ || NF < 7 || $1 == "mirror" || $1 == "native-ahead" || $1 == "accepted-behind" || $1 ~ /^msys2/ { next } { print $1 "=" $2 }' "$pins"); do
    name=${line%%=*} pinned=${line#*=}
    wanted "$name" || continue
    if [ "$name" = proxy-libintl ]; then
        # GLib's own pin, not frida's newest tag: a GLib bump that moves its wrap makes this BEHIND
        w=$(glib_wrap)
        sha=$(pinned proxy-libintl 3)
        if [ -z "$w" ]; then
            echo "  UNKNOWN $name $pinned (no proxy-libintl.wrap for the pinned GLib)"; status=1
        elif [ "$w" = "$pinned $sha" ]; then
            l=$(latest "$name" 2>/dev/null)
            [ "$l" = "$pinned" ] && l=
            echo "  current $name $pinned (glib's wrap${l:+; frida's newest tag: $l})"
        else
            echo "  BEHIND  $name $pinned, the pinned GLib's wrap is ${w% *} (SHA256 ${w#* })"; status=1
        fi
        continue
    fi
    l=$(latest "$name" 2>/dev/null)
    if [ -z "$l" ]; then
        echo "  UNKNOWN $name $pinned (no answer from upstream)"; status=1
    elif [ "$l" = "$pinned" ]; then
        echo "  current $name $pinned"
    elif [ "$(printf '%s\n%s\n' "$pinned" "$l" | newest)" = "$pinned" ]; then
        echo "  current $name $pinned (upstream's latest stable: $l)"
    else
        major=
        if [ "${l%%.*}" != "${pinned%%.*}" ]; then
            case $name in
                libgit2) major=" (major: the bindings must be checked first)" ;;
                *) major=" (a new major version)" ;;
            esac
        fi
        # an accepted-behind line: the user keeps this pin behind exactly that
        # release until a date (decision U4); any other release, or the date
        # passed, makes it BEHIND again
        acc=$(awk -v n="$name" '$1 == "accepted-behind" && $2 == n { print $3 " " $4; exit }' "$pins")
        if [ -n "$acc" ] && [ "${acc% *}" = "$l" ] && awk -v a="$(date -u +%Y-%m-%d)" -v b="${acc#* }" 'BEGIN { exit !(a < b) }'; then
            echo "  accepted $name $pinned, latest $l (accepted-behind until ${acc#* })"
        elif [ -n "$acc" ] && [ "${acc% *}" = "$l" ]; then
            echo "  BEHIND  $name $pinned, latest $l$major (accepted-behind expired on ${acc#* })"; status=1
        else
            echo "  BEHIND  $name $pinned, latest $l$major"; status=1
        fi
        signer "$name" "$pinned" "$l"
    fi
    [ "$name" != openssl ] || openssl_lts_note
done

# the patch lines: what each pin carries on top of its release (the bump
# procedure drops those that are upstream)
if awk '$1 == "patch" && NF == 6 { f = 1 } END { exit !f }' "$pins"; then
    echo "Patches:"
    for name in $(awk '$1 == "patch" && NF == 6 && !s[$2]++ { print $2 }' "$pins"); do
        wanted "$name" || continue
        n=$(awk -v n="$name" '$1 == "patch" && NF == 6 && $2 == n' "$pins" | wc -l | tr -d ' ')
        ids=$(awk -v n="$name" '$1 == "patch" && NF == 6 && $2 == n { print $3 }' "$pins" \
            | grep -oE 'CVE-[0-9]+-[0-9]+|GHSA(-[0-9a-z]{4}){3}' | tr '\n' ' ' | sed 's/ $//')
        [ "$n" = 1 ] && p=patch || p=patches
        echo "  patched $name $n $p${ids:+ ($ids)}"
    done
fi

if [ "$msys2" = yes ]; then
    command -v zstd >/dev/null 2>&1 || { echo "check-latest.sh: MSYS2 needs zstd (or --no-msys2)" >&2; exit 2; }
    for env in $(awk '$1 == "msys2" { print $2 }' "$pins" | sort -u); do
        echo "MSYS2 $env:"
        if ! get -o "$t/$env.db" "https://repo.msys2.org/mingw/$env/$env.db"; then
            echo "  UNKNOWN $env.db not downloadable"; status=1; continue
        fi
        mkdir -p "$t/$env"
        zstd -dc "$t/$env.db" | tar -xf - -C "$t/$env"
        for d in "$t/$env"/*/; do
            awk '/^%NAME%$/ { getline; n = $0 } /^%VERSION%$/ { getline; v = $0 } /^%FILENAME%$/ { getline; f = $0 } END { print n, v, f }' "$d/desc"
        done > "$t/$env.txt"
        awk -v e="$env" '$1 == "msys2" && $2 == e { print $3, $4, $5 }' "$pins" | while read -r kind name version; do
            cur=$(awk -v n="$name" '$1 == n { print $2 }' "$t/$env.txt")
            if [ -z "$cur" ]; then
                echo "  GONE    $name $version (no longer in $env)"; echo 1 >> "$t/fail"
            elif [ "$cur" = "$version" ]; then
                echo "  current $name $version"
            elif [ "${cur%-*}" != "${version%-*}" ] && [ "$kind" != runtime ]; then
                echo "  BEHIND  $name $version, repository $cur"; echo 1 >> "$t/fail"
            else
                echo "  behind  $name $version, repository $cur (a rebuild, or the toolchain's runtime: warning)"
            fi
        done
    done
    [ ! -f "$t/fail" ] || status=1
fi

# ---------------------------------------------------------------- advisories
# cpes <name>: the <vendor>:<product> of <name> in NVD's CPE dictionary
# (checked against https://services.nvd.nist.gov/rest/json/cpes/2.0 on
# 2026-11-30; libiconv, libthai, libdatrie, sdl2-compat and proxy-libintl
# have none)
cpes() {
    case $1 in
        zlib) echo zlib:zlib ;;                         libpng) echo libpng:libpng ;;
        freetype) echo freetype:freetype ;;             expat) echo libexpat_project:libexpat libexpat:expat ;;
        fontconfig) echo fontconfig_project:fontconfig ;; pixman) echo pixman:pixman ;;
        cairo) echo cairographics:cairo ;;              libffi) echo libffi_project:libffi ;;
        pcre2) echo pcre:pcre2 ;;                       glib) echo gnome:glib ;;
        fribidi) echo gnu:fribidi ;;                    harfbuzz) echo harfbuzz_project:harfbuzz ;;
        pango) echo gnome:pango ;;                      libjpeg-turbo) echo libjpeg-turbo:libjpeg-turbo ;;
        poppler) echo freedesktop:poppler ;;            openssl) echo openssl:openssl ;;
        libssh2) echo libssh2:libssh2 ;;                libgit2) echo libgit2:libgit2 ;;
        SDL2|SDL3) echo libsdl:simple_directmedia_layer ;; bzip2) echo bzip:bzip2 ;;
        xz) echo tukaani:xz ;;                          zstd) echo facebook:zstandard ;;
        libarchive) echo libarchive:libarchive ;;
        brotli) echo google:brotli ;;                   graphite2) echo sil:graphite2 ;;
        gettext-runtime) echo gnu:gettext ;;
        *) ;;
    esac
}
# debian <name>: its Debian source package, for OSV
debian() {
    case $1 in
        zlib) echo zlib ;;                 libpng) echo libpng1.6 ;;     freetype) echo freetype ;;
        expat) echo expat ;;               fontconfig) echo fontconfig ;; pixman) echo pixman ;;
        cairo) echo cairo ;;               libffi) echo libffi ;;        pcre2) echo pcre2 ;;
        glib) echo glib2.0 ;;              fribidi) echo fribidi ;;      harfbuzz) echo harfbuzz ;;
        pango) echo pango1.0 ;;            libjpeg-turbo) echo libjpeg-turbo ;; poppler) echo poppler ;;
        openssl) echo openssl ;;           libssh2) echo libssh2 ;;      libgit2) echo libgit2 ;;
        SDL2) echo libsdl2 ;;              SDL3) echo libsdl3 ;;         bzip2) echo bzip2 ;;
        xz) echo xz-utils ;;               zstd) echo libzstd ;;         libarchive) echo libarchive ;;
        brotli) echo brotli ;;             graphite2) echo graphite2 ;;  libiconv) ;;
        gettext-runtime) echo gettext ;;   libthai) echo libthai ;;      libdatrie) echo libdatrie ;;
        *) ;;
    esac
}
# ghsa_repo <name>: the GitHub repository whose security advisories apply
ghsa_repo() { case $1 in libgit2) echo libgit2/libgit2 ;; libarchive) echo libarchive/libarchive ;; *) ;; esac; }

# the JSON of NVD, OSV and GitHub, read by path (python3 -I)
py='
import json, re, sys
mode, path = sys.argv[1], sys.argv[2]
d = json.load(open(path, encoding="utf-8"))
def one(s): return " ".join(str(s or "").split())[:140]
def ver(s): return tuple(int(x) for x in s.split("."))
if mode == "nvd":
    # virtualMatchString also matches a configuration where the product is
    # only the platform (vulnerable: false, e.g. OpenSSL under Apache httpd):
    # keep a CVE when a vulnerable criterion names <vendor>:<product> at the
    # pinned version, or in a range holding it
    vp, pin = sys.argv[3], [int(x) for x in re.findall(r"\d+", sys.argv[4])]
    def num(s): return [int(x) for x in re.findall(r"\d+", s)]
    def cmp(a, b):
        n = max(len(a), len(b)); a = a + [0] * (n - len(a)); b = b + [0] * (n - len(b))
        return (a > b) - (a < b)
    def holds(m):
        if not m.get("vulnerable"): return False
        f = m.get("criteria", "").split(":")
        if len(f) < 6 or ":".join(f[3:5]) != vp: return False
        if f[5] not in ("*", "-"): return cmp(num(f[5]), pin) == 0 and not any(k.startswith("version") for k in m)
        for k, ok in (("versionStartIncluding", lambda c: c <= 0), ("versionStartExcluding", lambda c: c < 0),
                      ("versionEndIncluding", lambda c: c >= 0), ("versionEndExcluding", lambda c: c > 0)):
            if k in m and not ok(cmp(num(m[k]), pin)): return False
        return True
    def nodes(c):
        for g in c.get("configurations", []):
            for n in g.get("nodes", []):
                if not n.get("negate"): yield n
    for v in d.get("vulnerabilities", []):
        c = v.get("cve", {})
        if c.get("vulnStatus") == "Rejected": continue
        if not any(holds(m) for n in nodes(c) for m in n.get("cpeMatch", [])): continue
        sev = "-"
        for k in ("cvssMetricV40", "cvssMetricV31", "cvssMetricV30", "cvssMetricV2"):
            for m in c.get("metrics", {}).get(k, []):
                cd = m.get("cvssData", {})
                sev = "%s %s" % (cd.get("baseSeverity") or m.get("baseSeverity") or "?", cd.get("baseScore", "?"))
                break
            if sev != "-": break
        desc = next((x["value"] for x in c.get("descriptions", []) if x.get("lang") == "en"), "")
        print("\t".join([c.get("id", "?"), sev, c.get("vulnStatus", "?"), one(desc)]))
elif mode == "osvtoken":
    print(d.get("next_page_token") or "")
elif mode == "osv":
    # Debian'"'"'s records of the source package <pkg>: is the upstream release
    # <pin> affected?  By the upstream part of Debian'"'"'s fixed versions, on the
    # pin'"'"'s major.minor line: a first Debian revision (an upstream release)
    # at or before the pin means no; a later one, or a Debian patch of the
    # pin'"'"'s very release, means yes (a Debian patch of an older release is a
    # backport, and tells nothing).  Otherwise Debian'"'"'s newest release
    # decides: unfixed, or fixed in a later upstream release, means yes.  Records that Debian rates "unimportant" are left out.
    pkg, pin = sys.argv[-2], sys.argv[-1]
    def tup(s):
        m = re.match(r"\d+(?:\.\d+)*", s)
        return [int(x) for x in m.group(0).split(".")] if m else None
    def upstream(v):
        v = v.split(":", 1)[-1]
        if "-" in v: v = v.rsplit("-", 1)[0]
        if "really" in v: v = v.split("really")[-1]
        return tup(v)
    def first_revision(v):
        v = v.split(":", 1)[-1]
        # -1, or -1~deb13u1 (the same upstream release rebuilt for a stable
        # release); -1+deb13u1 is a security update, a patch
        return "-" not in v or re.match(r"^(0|1)([~.]|$)", v.rsplit("-", 1)[1]) is not None
    def cmp(a, b):
        n = max(len(a), len(b)); a = a + [0] * (n - len(a)); b = b + [0] * (n - len(b))
        return (a > b) - (a < b)
    p = tup(pin)
    out = {}
    for path in sys.argv[2:-2]:
        for v in json.load(open(path, encoding="utf-8")).get("vulns", []):
            i = v.get("id", "")
            if not i.startswith("DEBIAN-CVE-"): continue   # DSA/DLA: the same CVEs, as updates of a release
            rel = {}   # Debian release -> (fixed versions, urgency)
            for a in v.get("affected", []):
                pk = a.get("package", {})
                m = re.match(r"^Debian:(\d+)$", pk.get("ecosystem", ""))
                if not m or pk.get("name") != pkg: continue
                fx = [e["fixed"] for r in a.get("ranges", []) for e in r.get("events", []) if "fixed" in e]
                rel[int(m.group(1))] = (fx, (a.get("ecosystem_specific") or {}).get("urgency"))
            if not rel: continue
            newest = max(rel)
            if rel[newest][1] == "unimportant": continue
            fixes = [(f, upstream(f)) for n in rel for f in rel[n][0] if upstream(f)]
            line = [(f, u) for f, u in fixes if u[:2] == p[:2]]
            later = [(f, u) for f, u in line if cmp(u, p) > 0 or (cmp(u, p) == 0 and not first_revision(f))]
            why = None
            if any(first_revision(f) and cmp(u, p) <= 0 for f, u in line): pass
            elif later:
                f, u = min(later, key=lambda x: x[1])
                why = ("Debian patches %s in %s" % (pin, f)) if cmp(u, p) == 0 else ("fixed in Debian %s" % f)
            elif not rel[newest][0]:
                why = "unfixed in Debian %d" % newest
                if fixes: why += " (fixed only in %s, of another release line)" % ", ".join(sorted(set(f for f, u in fixes)))
            else:
                nf = [(f, upstream(f)) for f in rel[newest][0]]
                f, u = max(nf, key=lambda x: x[1] or [0])
                if u is None or cmp(u, p) > 0: why = "fixed in Debian %s" % f
            if why: out[i[len("DEBIAN-"):]] = why + ": " + one(v.get("summary") or v.get("details"))
    for x in sorted(out): print("\t".join([x, out[x]]))
elif mode == "release":
    print((d.get("published_at") or "")[:10])
elif mode == "ghsa":
    since, pin = sys.argv[3], ver(sys.argv[4])
    def holds(cond):
        cond = cond.strip().strip("`")
        m = re.match(r"^(<=|>=|<|>|=)?\s*v?(\d+(?:\.\d+)+)$", cond)
        if not m: return None
        op, x = m.group(1) or "=", ver(m.group(2))
        return {"<": pin < x, "<=": pin <= x, ">": pin > x, ">=": pin >= x, "=": pin == x}[op]
    for a in d:
        if (a.get("published_at") or "")[:10] < since: continue
        verdict = "open"
        vulns = a.get("vulnerabilities") or []
        fixed = [x for v in vulns for x in re.findall(r"\d+(?:\.\d+)+", v.get("patched_versions") or "")]
        if any(ver(x)[:2] == pin[:2] and ver(x) <= pin for x in fixed):
            verdict = "fixed in " + ",".join(x for x in fixed if ver(x)[:2] == pin[:2] and ver(x) <= pin)
        else:
            res = []
            for v in vulns:
                conds = [holds(c) for c in (v.get("vulnerable_version_range") or "").split(",")]
                res.append(None if None in conds else all(conds))
            if res and all(r is False for r in res): verdict = "outside " + "; ".join(v.get("vulnerable_version_range") or "" for v in vulns)
        print("\t".join([a.get("ghsa_id", "?"), a.get("cve_id") or "-", a.get("severity") or "?",
                         (a.get("published_at") or "")[:10], verdict, one(a.get("summary"))]))
'
pj() { python3 -I -c "$py" "$@"; }

nvd_last=0
# nvd <cpe> <version> <out>: the CVEs of NVD whose configurations match it
nvd() {
    gap=6; [ -z "${NVD_API_KEY:-}" ] || gap=1
    now=$(date +%s); w=$((nvd_last + gap - now)); [ "$w" -le 0 ] || sleep "$w"
    q="https://services.nvd.nist.gov/rest/json/cves/2.0?virtualMatchString=cpe:2.3:a:$1:$2&noRejected"
    if [ -n "${NVD_API_KEY:-}" ]; then get --max-time 120 -H "apiKey: $NVD_API_KEY" -o "$3" "$q"
    else get --max-time 120 -o "$3" "$q"; fi
    r=$?; nvd_last=$(date +%s); return $r
}

if [ "$advisories" = yes ] && ! command -v python3 >/dev/null 2>&1; then
    echo "Advisories: not checked (no python3)"
elif [ "$advisories" = yes ]; then
    echo "Advisories (NVD by CPE, GitHub's advisories of libgit2 and libarchive, OSV/Debian; warnings, never failing):"
    # "<name> <version> <origin>" of the source pins, then of the MSYS2
    # packages whose upstream version is not the source pin's
    awk '$1 == "msys2" && NF == 9 && $3 != "runtime" {
             n = $4; sub(/^mingw-w64-(ucrt-x86_64|clang-aarch64)-/, "", n)
             if (n == "glib2") n = "glib"; else if (n == "sdl3") n = "SDL3"
             x = $5; sub(/-[0-9]+$/, "", x)
             m[n " " x] = 1
             next
         }
         /^#/ || NF < 7 || $1 == "mirror" || $1 == "native-ahead" || $1 == "accepted-behind" || $1 ~ /^msys2/ { next }
         { print $1, $2, "pin"; v[$1] = $2 }
         END { for (k in m) { split(k, a, " "); if (v[a[1]] != a[2]) print a[1], a[2], "msys2" } }' "$pins" > "$t/targets"
    awk '$3 == "pin"' "$t/targets" > "$t/targets.sorted"
    awk '$3 == "msys2"' "$t/targets" | sort >> "$t/targets.sorted"
    i=0
    while read -r name version origin; do
        wanted "$name" || continue
        i=$((i + 1)); a=$t/adv-$i; mkdir -p "$a"
        label="$name $version"; [ "$origin" = pin ] || label="$name $version (MSYS2)"
        # the CVEs and GHSAs that the pin's patch lines name (D23)
        [ "$origin" = pin ] && awk -v n="$name" '$1 == "patch" && NF == 6 && $2 == n { print $3 }' "$pins" > "$a/patches" || : > "$a/patches"
        : > "$a/known"; any=no failed=no
        # patched <id>: the patch file that names it
        patched() { grep -E "(^|[^0-9A-Za-z])$1([^0-9]|\$)" "$a/patches" | head -n 1; }
        report() {   # report <id> <text>
            echo "$1" >> "$a/known"
            p=$(patched "$1")
            if [ -n "$p" ]; then echo "  patched $label $1 ($p)"; else echo "  WARN    $label $1 $2"; fi
        }
        for c in $(cpes "$name"); do
            if ! nvd "$c" "$version" "$a/nvd.json"; then echo "  WARN    $label: NVD did not answer (cpe:2.3:a:$c:$version)"; failed=yes; continue; fi
            any=yes
            pj nvd "$a/nvd.json" "$c" "$version" > "$a/nvd.txt" 2>/dev/null || { echo "  WARN    $label: NVD's answer does not parse"; failed=yes; continue; }
            while IFS='	' read -r id sev st desc; do
                grep -qx "$id" "$a/known" && continue
                report "$id" "($sev, NVD $st): $desc"
            done < "$a/nvd.txt"
        done
        r=$(ghsa_repo "$name")
        if [ -n "$r" ] && [ "$origin" = pin ]; then
            any=yes
            since=$(github_api "repos/$r/releases/tags/v$version" > "$a/rel.json" 2>/dev/null && pj release "$a/rel.json" 2>/dev/null)
            [ -n "$since" ] || { echo "  note    $label: GitHub gave no release date of v$version (all of $r's advisories are read)"; since=0000-00-00; }
            if github_api "repos/$r/security-advisories?state=published&per_page=100" > "$a/ghsa.json" 2>/dev/null \
                && pj ghsa "$a/ghsa.json" "$since" "$version" > "$a/ghsa.txt" 2>/dev/null; then
                while IFS='	' read -r id cve sev pub verdict summary; do
                    cv=; [ "$cve" = - ] || cv=" $cve"
                    case $verdict in
                        open) if [ "$cve" != - ] && grep -qx "$cve" "$a/known"; then continue; fi
                              echo "$id" >> "$a/known"; [ "$cve" = - ] || echo "$cve" >> "$a/known"
                              p=$(patched "$id"); [ -n "$p" ] || [ "$cve" = - ] || p=$(patched "$cve")
                              if [ -n "$p" ]; then echo "  patched $label $id${cv} ($p)"
                              else echo "  WARN    $label $id${cv} ($sev, GitHub $pub): $summary"; fi ;;
                        *) echo "  fixed   $label $id${cv}: $verdict (published $pub, after the release)" ;;
                    esac
                done < "$a/ghsa.txt"
            else
                echo "  WARN    $label: GitHub's advisories of $r did not answer"; failed=yes
            fi
        fi
        deb=$(debian "$name")
        if [ -n "$deb" ]; then
            # every record of the package (OSV pages them), judged by pj osv
            page=1 token= ok=yes
            while :; do
                q=$(printf '{"package":{"ecosystem":"Debian","name":"%s"}%s}' "$deb" "${token:+,\"page_token\":\"$token\"}")
                get --max-time 120 -X POST -H 'Content-Type: application/json' --data "$q" -o "$a/osv-$page.json" https://api.osv.dev/v1/query 2>/dev/null || { ok=no; break; }
                token=$(pj osvtoken "$a/osv-$page.json" 2>/dev/null) || { ok=no; break; }
                [ -n "$token" ] && [ "$page" -lt 20 ] || break
                page=$((page + 1))
            done
            # shellcheck disable=SC2046  # the pages, one word each
            if [ "$ok" = yes ] && pj osv $(ls "$a"/osv-*.json) "$deb" "$version" > "$a/osv.txt" 2>/dev/null; then
                any=yes
                while IFS='	' read -r id summary; do
                    grep -qx "$id" "$a/known" && continue
                    report "$id" "(OSV, Debian $deb, not in NVD's answer; $summary)"
                done < "$a/osv.txt"
            else
                echo "  WARN    $label: OSV did not answer (Debian $deb)"; failed=yes
            fi
        fi
        if [ "$any" = no ] && [ "$failed" = no ]; then echo "  note    $label: no CPE, GitHub advisories or Debian package to ask"
        elif ! [ -s "$a/known" ] && [ "$failed" = no ]; then echo "  none    $label"; fi
    done < "$t/targets.sorted"
fi

if [ "$status" != 0 ]; then
    echo "check-latest.sh: some pins are behind (docs/CairoStack.md, \"Security bumps\")"
fi
exit "$status"
