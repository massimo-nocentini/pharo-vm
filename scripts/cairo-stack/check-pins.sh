#!/bin/sh
# shellcheck disable=SC2015,SC2013,SC2018,SC2019,SC2016  # ok/err never fail; names are ASCII; awk programs
# Checks cmake/cairo-stack/pins.txt (docs/CairoStack.md, "The pins"):
#
#   1. its lines are well formed (SHA256s, HTTPS URLs ending with the file
#      name, or a GitHub tag archive of the version with a mirror line, or
#      whose comment says "No mirror line yet" (a warning); platforms, mingw
#      only for poppler, libssh2 and libgit2; the patch lines: a source pin's
#      name, a file under patches/ with that SHA256, an origin that is
#      "local" or an https URL, platforms among the pin's, and a local patch
#      says "Modified for the Pharo VM" in every file it touches; the msys2
#      section: the msys2-root lines, both environments, each with cairo and
#      freetype, a source package for every package, a package for every
#      msys2-dll line, whose features are core, pango, poppler, ffi, git,
#      sdl2, sdl3 or archive, and MSYS2's cairo is the pinned cairo);
#   1b. the Windows closure keeps its promises: in each environment a
#      msys2-root line (<feature> or <feature>@<env>) for core (cairo,
#      FreeType, libffi-8.dll), pango, poppler, sdl2, sdl3 and git, each root
#      a msys2-dll of that environment reached by its own feature; no MSYS2
#      package of poppler, curl, nss, nspr, lcms2, openjpeg2, libtiff or gpgme
#      (poppler is built from source, without them), nor of libgit2,
#      libgit2-winhttp, libssh2, http-parser or libarchive (built from source,
#      or not bundled on Windows); MSYS2's openssl only for git (its DLLs
#      reached by no core, pango or poppler root); the libffi package's only
#      DLL is libffi-8.dll (the VM's FFI is soname 8); a warning when MSYS2's
#      pango, glib2, fribidi, harfbuzz, libjpeg-turbo, libffi, pcre2, zlib or
#      sdl3 is not the version of the source pin;
#   2. one version per library across the VMs: cairo, pixman, FreeType,
#      libpng and zlib have the version and SHA256 of the wasm pins
#      (WASM_<NAME>_VERSION and the SHA256 of pharo_wasm_dep_fetch in
#      cmake/emscripten/deps/<name>.cmake), and WASM_CAIRO_FREETYPE_VERSION is
#      the FreeType pin.  A "native-ahead <name> <until YYYY-MM-DD> <reason>"
#      line turns a difference into a warning until that date, and fails after.
#      The wasm VM builds the libraries of Pango and Poppler from the pins
#      themselves, with the sources harvested from a build of each version
#      (cmake/emscripten/deps/<name>/sources.cmake names it);
#   3. every URL answers (HTTPS HEAD; the mirror when the URL does not): MSYS2
#      removes superseded packages after a while.  A patch origin that does
#      not answer is a warning (the patch itself is in the repository).
#      --no-probe skips this;
#   4. the keys (needs gpg; without it, a warning): every "# signed-by <fpr>"
#      pin has keys/<name>.asc whose primary key is <fpr>; a warning (never
#      an error) for every primary key or signing subkey of keys/*.asc that
#      expires within 90 days of --today (default: today), has expired, or is
#      revoked: a signature made before the expiry stays valid, but a bump
#      that checks a new signature needs a refreshed key;
#   5. with --signatures <dir>, the signature of every "# signed-by" pin, by
#      the rule of pins.txt's header (gpgv --status-fd 1: a VALIDSIG line
#      naming <fpr> as the primary key or the signing subkey; any BADSIG
#      fails; a NO_PUBKEY of another signer is reported, not an error; gpgv's
#      exit code is not used), then the archive's SHA256.  A signed checksum
#      (cairo's .sha256sum.asc, pixman's .sha512.asc) must list the archive's
#      digest.  The archive (<dir>/<file>) and the signature (<dir>/<the
#      signature URL's file name>) are downloaded when they are not there.
#
#   check-pins.sh [--repo <pharo-vm checkout>] [--pins <file>] [--no-probe]
#                 [--today YYYY-MM-DD] [--signatures <dir>]
#
# Exits 1 on any error.  POSIX sh; gpg and gpgv for 4 and 5, curl for 3 and 5.

set -u

here=$(cd "$(dirname "$0")" && pwd)
repo=$here/../..
pins=
probe=yes
today=$(date -u +%Y-%m-%d)
sigdir=

while [ $# -gt 0 ]; do
    case $1 in
        --repo) repo=$2; shift 2 ;;
        --pins) pins=$2; shift 2 ;;
        --no-probe) probe=no; shift ;;
        --today) today=$2; shift 2 ;;
        --signatures) sigdir=$2; shift 2 ;;
        -h|--help) sed -n '2,/^# Exits/p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "check-pins.sh: unknown argument $1" >&2; exit 2 ;;
    esac
done
[ -n "$pins" ] || pins=$repo/cmake/cairo-stack/pins.txt
[ -f "$pins" ] || { echo "check-pins.sh: no $pins" >&2; exit 2; }
deps=$repo/cmake/emscripten/deps
stack=$(dirname "$pins")
keys=$stack/keys
case $today in [0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]) ;; *) echo "check-pins.sh: --today YYYY-MM-DD" >&2; exit 2 ;; esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/check-pins.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
trap 'exit 2' INT TERM

errors=0
err() { echo "ERROR $*"; errors=$((errors + 1)); }
warn() { echo "WARNING $*"; }
ok() { echo "ok $*"; }
digest() {   # digest 256|512 <file>
    if command -v "sha$1sum" >/dev/null 2>&1; then "sha$1sum" "$2" | cut -d' ' -f1
    else shasum -a "$1" "$2" | cut -d' ' -f1; fi
}

# ---------------------------------------------------------------- 1. form
form=$(awk '
    function bad(why) { printf "ERROR pins.txt:%d: %s: %s\n", NR, why, $0 }
    function sha(s) { return s ~ /^[0-9a-f]+$/ && length(s) == 64 }
    function https(s) { return s ~ /^https:\/\/[^ ]+$/ }
    # a GitHub tag archive (.../archive/refs/tags/[v]<version><ext>) of the
    # file <name>-<version><ext>: its name is the tag, not the file
    function tag_archive(url, file, name, version,   pre, ext, base) {
        pre = name "-" version
        if (substr(file, 1, length(pre)) != pre) return 0
        ext = substr(file, length(pre) + 1)
        if (ext !~ /^\.(tar\.gz|tar\.xz|tar\.bz2|zip)$/) return 0
        if (url !~ /^https:\/\/github\.com\/[^\/]+\/[^\/]+\/archive\/refs\/tags\/[^\/]+$/) return 0
        base = url; sub(/.*\//, "", base)
        return base == (version ext) || base == ("v" version ext)
    }
    function platforms(s) { return s ~ /^(all|(linux|darwin|mingw)(,(linux|darwin|mingw))*)$/ }
    function feature(s) { return s ~ /^(core|pango|poppler|ffi|git|sdl2|sdl3|archive)$/ }
    # the comment before a pin: prev is its first line (# signed-by, #
    # unsigned), block all of it
    /^#/ {
        if ($0 ~ /^# (signed-by|unsigned)/ || prev !~ /^# (signed-by|unsigned)/) { prev = $0; block = $0 }
        else block = block " " $0
        next
    }
    NF == 0 { prev = ""; block = ""; next }
    $1 == "patch" {
        if (NF != 6) { bad("patch <name> <file> <sha256> <origin> <platforms>"); next }
        if ($3 !~ /^patches\/[^\/]+\/[^\/]+\.patch$/) bad("patch file: patches/<dir>/<file>.patch")
        if (!sha($4)) bad("patch SHA256")
        if ($5 != "local" && !https($5)) bad("patch origin: local or an https URL")
        if (!platforms($6)) bad("patch platforms (all, or a list of linux, darwin, mingw)")
        np++; pnr[np] = NR; pname[np] = $2; pplat[np] = $6; ptext[np] = $0
        next
    }
    $1 == "mirror" { if (NF != 3 || !https($3)) bad("mirror <name> <https url>"); mirrored[$2] = 1; next }
    $1 == "msys2-mirror" { if (NF != 2 || !https($2)) bad("msys2-mirror <https base url>"); next }
    $1 == "native-ahead" { if (NF < 4 || $3 !~ /^[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]$/) bad("native-ahead <name> <YYYY-MM-DD> <reason>"); next }
    $1 == "accepted-behind" { if (NF < 5 || $4 !~ /^[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]$/) bad("accepted-behind <name> <version> <YYYY-MM-DD> <reason>"); next }
    $1 == "msys2" {
        if (NF != 9) { bad("msys2 line: 9 fields"); next }
        if ($2 != "ucrt64" && $2 != "clangarm64") bad("msys2 environment " $2)
        if ($3 != "root" && $3 != "lib" && $3 != "runtime") bad("msys2 kind " $3)
        if (!sha($6)) bad("package SHA256")
        f = $7; sub(/.*\//, "", f)
        if (!https($7) || f != ($4 "-" $5 "-any.pkg.tar.zst")) bad("package URL (https, <package>-<version>-any.pkg.tar.zst)")
        if (!sha($8)) bad("source package SHA256 (fetch-msys2.sh --closure --sources)")
        if (!https($9) || $9 !~ /\.src\.tar\.zst$/) bad("source package URL")
        next
    }
    $1 == "msys2-root" {
        f = $2; e = ""
        if (index(f, "@")) { e = substr(f, index(f, "@") + 1); f = substr(f, 1, index(f, "@") - 1) }
        if (NF < 3 || !feature(f) || (e != "" && e != "ucrt64" && e != "clangarm64"))
            bad("msys2-root <feature>[@ucrt64|@clangarm64] <dll>... (core, pango, poppler, ffi, git, sdl2, sdl3, archive)")
        for (i = 3; i <= NF; i++) if ($i !~ /\.dll$/) bad("msys2-root: " $i " is not a DLL")
        next
    }
    $1 == "msys2-dll" {
        if ((NF != 4 && NF != 5) || $3 !~ /\.dll$/) { bad("msys2-dll <env> <dll> <package> [<features>]"); next }
        if (NF == 5) {
            n = split($5, fs, ",")
            for (i = 1; i <= n; i++) if (!feature(fs[i])) { bad("msys2-dll features (a comma list of core, pango, poppler, ffi, git, sdl2, sdl3, archive)"); break }
        }
        next
    }
    {
        if (NF < 7) { bad("<name> <version> <sha256> <file> <url> <platforms> <licences...>"); next }
        if ($2 !~ /^[0-9]+(\.[0-9]+)+$/) bad("version")
        if (!sha($3)) bad("SHA256")
        if (!https($5)) bad("URL (https only)")
        if (substr($5, length($5) - length($4) + 1) != $4) {
            if (!tag_archive($5, $4, $1, $2)) bad("the URL does not end with the file name (nor is it a GitHub tag archive of the version)")
            else { tagged[$1] = NR; tagline[$1] = $0; pending[$1] = (block ~ /No mirror line yet/) }   # GitHub regenerates those: a mirror is required
        }
        if (!platforms($6)) bad("platforms (all, or a list of linux, darwin, mingw)")
        else if ($6 ~ /mingw/ && $1 != "poppler" && $1 != "libssh2" && $1 != "libgit2")
            bad("only poppler, libssh2 and libgit2 are built from source on Windows (platform mingw: build.sh --platform mingw)")
        if (seen[$1]++) bad("two lines for " $1)
        plat[$1] = $6
        if (prev !~ /^# signed-by [0-9A-F]+ https:/ && prev !~ /^# unsigned: /) bad("no \"# signed-by <fingerprint> <url>\" or \"# unsigned: <how>\" comment before it")
        prev = ""
    }
    END {
        for (n in tagged) if (!(n in mirrored)) {
            if (pending[n]) printf "WARNING pins.txt:%d: %s is a GitHub tag archive without a mirror line (its comment says: No mirror line yet)\n", tagged[n], n
            else printf "ERROR pins.txt:%d: a GitHub tag archive needs a mirror line (GitHub may regenerate it): %s\n", tagged[n], tagline[n]
        }
        # a patch belongs to a source pin, on platforms of that pin
        for (i = 1; i <= np; i++) {
            n = pname[i]
            if (!(n in plat)) { printf "ERROR pins.txt:%d: a patch of %s, which has no source line: %s\n", pnr[i], n, ptext[i]; continue }
            if (plat[n] == "all") continue
            k = split(pplat[i], ps, ",")
            for (j = 1; j <= k; j++) if (("," plat[n] ",") !~ ("," ps[j] ","))
                printf "ERROR pins.txt:%d: platform %s of the patch is not one of %s (%s): %s\n", pnr[i], ps[j], n, plat[n], ptext[i]
        }
    }' "$pins")
if [ -n "$form" ]; then echo "$form"; fi
n=$(printf '%s\n' "$form" | grep -c '^ERROR')
if [ "$n" -gt 0 ]; then errors=$((errors + n)); else ok "pins.txt is well formed"; fi

# The patch files: their SHA256, and a local patch (written for the Pharo VM)
# says so in every file it touches (GPLv2 2a; build.sh checks the same in the
# patched tree)
awk '$1 == "patch" && NF == 6 { print $2, $3, $4, $5 }' "$pins" > "$tmp/patches"
while read -r name file sha origin; do
    f=$stack/$file
    if ! [ -f "$f" ]; then err "patch of $name: no $file"; continue; fi
    s=$(digest 256 "$f")
    if [ "$s" != "$sha" ]; then err "patch of $name: $file has SHA256 $s, pins.txt says $sha"; continue; fi
    if [ "$origin" = local ]; then
        unmarked=$(awk '/^diff --git / { if (f != "" && !m) print f; f = $4; sub(/^b\//, "", f); m = 0; next }
                        /^\+.*Modified for the Pharo VM/ { m = 1 }
                        END { if (f == "") print "(no diff --git header)"; else if (!m) print f }' "$f" | tr '\n' ' ')
        if [ -n "$unmarked" ]; then err "patch of $name: $file (local) does not add \"Modified for the Pharo VM\" to $unmarked"; continue; fi
    fi
    ok "patch of $name: $file ($origin)"
done < "$tmp/patches"

for e in ucrt64 clangarm64; do
    for r in cairo freetype; do
        n=$(awk -v e="$e" -v r="$r" '$1 == "msys2" && $2 == e && $3 == "root" && $4 ~ ("-" r "$")' "$pins" | wc -l | tr -d ' ')
        [ "$n" = 1 ] && ok "msys2 $e: $r pinned" || err "msys2 $e: $n root lines for $r"
    done
    for d in libcairo-2.dll libfreetype-6.dll; do
        awk -v e="$e" -v d="$d" '$1 == "msys2-dll" && $2 == e && $3 == d { f = 1 } END { exit !f }' "$pins" \
            && ok "msys2 $e: $d in the closure" || err "msys2 $e: no msys2-dll line for $d"
    done
    missing=$(awk -v e="$e" '$1 == "msys2" && $2 == e { p[$4] = 1 } $1 == "msys2-dll" && $2 == e && !($4 in p) { print $4 }' "$pins" | sort -u | tr '\n' ' ')
    [ -z "$missing" ] && ok "msys2 $e: every DLL's package is pinned" || err "msys2 $e: msys2-dll lines name unpinned packages: $missing"
    unused=$(awk -v e="$e" '$1 == "msys2-dll" && $2 == e { d[$4] = 1 } $1 == "msys2" && $2 == e { p[$4] = 1 } END { for (x in p) if (!(x in d)) print x }' "$pins" | tr '\n' ' ')
    [ -z "$unused" ] && ok "msys2 $e: every pinned package owns a DLL of the closure" || err "msys2 $e: pinned packages without a DLL: $unused"
done
cairo_pin=$(awk '$1 == "cairo" { print $2; exit }' "$pins")
ft_pin=$(awk '$1 == "freetype" { print $2; exit }' "$pins")
for e in ucrt64 clangarm64; do
    v=$(awk -v e="$e" '$1 == "msys2" && $2 == e && $4 ~ /-cairo$/ { print $5 }' "$pins")
    case $v in "$cairo_pin"-*) ok "msys2 $e: cairo $v is the pinned $cairo_pin (+ MSYS2's patches)" ;; *) err "msys2 $e: cairo $v is not the pinned $cairo_pin" ;; esac
    v=$(awk -v e="$e" '$1 == "msys2" && $2 == e && $4 ~ /-freetype$/ { print $5 }' "$pins")
    case $v in "$ft_pin"-*) ok "msys2 $e: freetype $v" ;; *) warn "msys2 $e: freetype $v, not the pinned $ft_pin (MSYS2's version; recorded in CAIRO-STACK.txt)" ;; esac
done

# ---------------------------------------------------------------- 1b. the Windows closure
# The msys2-root lines: one or more per feature and environment (a
# <feature>@<env> line is for that environment only); core holds cairo,
# FreeType and libffi-8.dll (the VM's FFI, whatever the features: there is no
# ffi root); each root is a DLL of its environments, and its features column
# names the root's feature.  libarchive is not bundled on Windows (no archive
# root).
# roots <env> <feature>: the DLLs of the msys2-root lines of <feature> for <env>
roots() {
    awk -v e="$1" -v f="$2" '$1 == "msys2-root" && ($2 == f || $2 == f "@" e) { for (i = 3; i <= NF; i++) printf "%s%s", (s++ ? " " : ""), $i }' "$pins"
}
for e in ucrt64 clangarm64; do
    for f in core pango poppler sdl2 sdl3 git; do
        r=$(roots "$e" "$f")
        [ -n "$r" ] && ok "msys2-root $f ($e): $r" || err "no msys2-root $f line for $e (fetch-msys2.sh --closure walks from it)"
    done
    for d in libcairo-2.dll libfreetype-6.dll libffi-8.dll; do
        case " $(roots "$e" core) " in *" $d "*) ;; *) err "msys2-root core does not name $d ($e)" ;; esac
    done
done
for e in ucrt64 clangarm64; do
    bad=$(awk -v e="$e" '
        $1 == "msys2-root" {
            f = $2; at = index(f, "@")
            if (at) { if (substr(f, at + 1) != e) next; f = substr(f, 1, at - 1) }
            for (i = 3; i <= NF; i++) root[$i] = root[$i] " " f
            next
        }
        $1 == "msys2-dll" && $2 == e { feat[$3] = (NF == 5 ? $5 : "core"); next }
        END {
            for (d in root) {
                if (!(d in feat)) { print "the root " d " has no msys2-dll line"; continue }
                n = split(root[d], fs, " ")
                for (i = 1; i <= n; i++) if (("," feat[d] ",") !~ ("," fs[i] ",")) print "the root " d " of " fs[i] " is marked " feat[d]
            }
        }' "$pins")
    [ -z "$bad" ] && ok "msys2 $e: every root is in the closure of its feature" || err "msys2 $e: $bad"
done

# Poppler is built from source on Windows (it needs none of these); MSYS2's
# poppler would bring curl, nss, nspr, lcms2, openjpeg2, libtiff (and more).
# libgit2 and libssh2 are built from source too (they carry the patches of
# pins.txt; MSYS2's libgit2-winhttp brings http-parser), and libarchive is
# not bundled on Windows.
denied=$(awk '$1 == "msys2" && $4 ~ /-(poppler|curl|nss|nspr|lcms2|openjpeg2|libtiff|gpgme|libgit2|libgit2-winhttp|libssh2|http-parser|libarchive)$/ { printf "%s%s", (s++ ? " " : ""), $2 ":" $4 }' "$pins")
[ -z "$denied" ] && ok "msys2: no poppler, curl, nss, nspr, lcms2, openjpeg2, libtiff, gpgme, libgit2, libssh2, http-parser or libarchive package" \
    || err "msys2: denied packages pinned (poppler, libssh2 and libgit2 are built from source without them; no libarchive on Windows): $denied"
# MSYS2's OpenSSL is libssh2's crypto (feature git) and nothing else's: the
# from-source Poppler is built without it, and cairo and Pango never need it
denied=$(awk '$1 == "msys2-dll" && $4 ~ /-openssl$/ {
                  f = (NF == 5 ? $5 : "core")
                  if (("," f ",") ~ /,(core|pango|poppler),/) printf "%s%s", (s++ ? " " : ""), $2 ":" $3 " (" f ")"
              }' "$pins")
[ -z "$denied" ] && ok "msys2: openssl only for git" \
    || err "msys2: OpenSSL reached by core, pango or poppler (only libssh2, feature git, may use it): $denied"

# The VM's FFI on Windows is libffi-8.dll, from the pinned libffi package (D4):
# a libffi with another soname would break the VM itself.
for e in ucrt64 clangarm64; do
    p=$(awk -v e="$e" '$1 == "msys2" && $2 == e && $4 ~ /-libffi$/ { print $4 }' "$pins")
    if [ -z "$p" ]; then err "msys2 $e: no libffi package (the VM's libffi-8.dll)"; continue; fi
    dlls=$(awk -v e="$e" -v p="$p" '$1 == "msys2-dll" && $2 == e && $4 == p { printf "%s%s", (s++ ? " " : ""), $3 }' "$pins")
    owner=$(awk -v e="$e" '$1 == "msys2-dll" && $2 == e && $3 == "libffi-8.dll" { print $4 }' "$pins")
    if [ "$dlls" = libffi-8.dll ] && [ "$owner" = "$p" ]; then
        ok "msys2 $e: $p provides libffi-8.dll"
    else
        err "msys2 $e: $p must provide exactly libffi-8.dll, the VM's FFI (its DLLs: ${dlls:-none}; libffi-8.dll's package: ${owner:-none})"
    fi
done

# The MSYS2 builds of what Linux and macOS build from source: a different
# upstream version is allowed (MSYS2 moves on its own) but reported, like
# FreeType above.
for e in ucrt64 clangarm64; do
    for n in pango glib2 fribidi harfbuzz libjpeg-turbo libffi pcre2 zlib sdl3; do
        v=$(awk -v e="$e" -v n="$n" '$1 == "msys2" && $2 == e && $4 ~ ("-" n "$") { print $5; exit }' "$pins")
        [ -n "$v" ] || continue
        case $n in glib2) native=glib ;; sdl3) native=SDL3 ;; *) native=$n ;; esac
        nv=$(awk -v n="$native" '$1 == n && NF >= 7 { print $2; exit }' "$pins")
        [ -n "$nv" ] || continue
        if [ "${v%-*}" = "$nv" ]; then ok "msys2 $e: $n $v (native $nv)"
        else warn "msys2 $e $n ${v%-*} vs native $nv (MSYS2's version; recorded in CAIRO-STACK.txt)"; fi
    done
done

# ---------------------------------------------------------------- 2. the wasm pins
# before <date> <date>: the first is earlier (YYYY-MM-DD)
before() { [ "$(echo "$1" | tr -d -)" -lt "$(echo "$2" | tr -d -)" ]; }
ahead_until() { awk -v n="$1" '$1 == "native-ahead" && $2 == n { print $3; exit }' "$pins"; }
for a in $(awk '$1 == "native-ahead" { print $2 "=" $3 }' "$pins"); do
    if before "${a#*=}" "$today"; then err "native-ahead ${a%%=*} expired on ${a#*=}"; fi
done

# drift <name> <what> <native> <wasm>
drift() {
    if [ "$3" = "$4" ]; then ok "$1 $2: $3 (native = wasm)"; return; fi
    until=$(ahead_until "$1")
    if [ -n "$until" ] && ! before "$until" "$today"; then
        warn "$1 $2: native $3, wasm $4 (native-ahead until $until)"
    else
        err "$1 $2: native $3, wasm $4 (cmake/emscripten/deps/$1.cmake; or a native-ahead line)"
    fi
}
# libgit2 and libffi: the wasm VM keeps older releases (native-ahead lines)
for name in cairo pixman freetype libpng zlib libgit2 libffi; do
    f=$deps/$name.cmake
    [ -f "$f" ] || { err "no $f"; continue; }
    var=WASM_$(echo "$name" | tr 'a-z' 'A-Z')_VERSION
    wv=$(sed -n "s/^set($var \"\\([^\"]*\\)\")/\\1/p" "$f" | head -n 1)
    ws=$(awk -v n="$name" '$0 ~ ("^pharo_wasm_dep_fetch\\(" n "([ \t]|$)") { on = 1 } on && $1 == "SHA256" { print $2; exit } on && /\)[ \t]*$/ { on = 0 }' "$f")
    pv=$(awk -v n="$name" '$1 == n { print $2; exit }' "$pins")
    ps=$(awk -v n="$name" '$1 == n { print $3; exit }' "$pins")
    [ -n "$wv" ] || err "$f: no set($var ...)"
    [ -n "$ws" ] || err "$f: no SHA256 in pharo_wasm_dep_fetch($name"
    drift "$name" version "$pv" "$wv"
    drift "$name" SHA256 "$ps" "$ws"
done
# The libraries of the pango and poppler features.  The wasm VM builds
# expat, fontconfig, GLib, FriBidi, HarfBuzz, Pango, libjpeg-turbo and
# Poppler (WASM_PANGO, WASM_POPPLER) from these very lines
# (cmake/emscripten/deps/pango.cmake reads pins.txt), with the sources that
# scripts/wasm-deps/regen-text-stack.sh harvested from a build of that
# version: the first line of cmake/emscripten/deps/<name>/sources.cmake must
# name it.  PCRE2 (no GRegex there), proxy-libintl and the libraries of the
# git, sdl2, sdl3 and archive features but libgit2 are native only.
for name in expat fontconfig glib fribidi harfbuzz pango libjpeg-turbo poppler; do
    v=$(awk -v n="$name" '$1 == n && NF >= 7 { print $2; exit }' "$pins")
    f=$deps/$name/sources.cmake
    if [ -z "$v" ]; then
        err "no source line for $name (the feature map of build.sh builds it)"
    elif ! [ -f "$f" ]; then
        err "no cmake/emscripten/deps/$name/sources.cmake (scripts/wasm-deps/regen-text-stack.sh)"
    else
        hv=$(sed -n '1s/^# The sources of [^ ]* \([0-9][0-9.]*\) for the Emscripten VM.*/\1/p' "$f")
        drift "$name" "version (deps/$name/sources.cmake)" "$v" "$hv"
    fi
done
for name in pcre2 proxy-libintl openssl libssh2 SDL2 SDL3 bzip2 xz zstd libarchive; do
    v=$(awk -v n="$name" '$1 == n && NF >= 7 { print $2; exit }' "$pins")
    [ -n "$v" ] && ok "$name $v: native only" || err "no source line for $name (the feature map of build.sh builds it)"
done
cfv=$(sed -n 's/^set(WASM_CAIRO_FREETYPE_VERSION "\([^"]*\)")/\1/p' "$deps/cairo.cmake" | head -n 1)
drift freetype "WASM_CAIRO_FREETYPE_VERSION (cairo's wasm configuration)" "$ft_pin" "$cfv"

# ---------------------------------------------------------------- 3. the URLs
if [ "$probe" = yes ]; then
    # --retry-all-errors: a release download of GitHub once failed in 6 s,
    # an error --retry alone does not retry (only timeouts, 408, 429, 5xx)
    head_ok() { curl -fsIL --proto '=https' --tlsv1.2 --retry 3 --retry-all-errors --retry-delay 5 \
        --connect-timeout 20 --max-time 60 -o /dev/null "$1" 2>/dev/null; }
    msys2_mirror=$(awk '$1 == "msys2-mirror" { print $2; exit }' "$pins")
    awk '
        /^#/ || NF == 0 { next }
        $1 == "msys2" { print "msys2", $7; print "msys2", $9; next }
        $1 == "patch" { if ($5 != "local") print "patch", $5; next }
        $1 == "mirror" || $1 == "msys2-mirror" || $1 == "msys2-dll" || $1 == "msys2-root" || $1 == "native-ahead" || $1 == "accepted-behind" { next }
        { print $1, $5 }' "$pins" | sort -u > "$tmp/urls"
    probed=0
    while read -r name url; do
        probed=$((probed + 1))
        if head_ok "$url"; then continue; fi
        if [ "$name" = patch ]; then warn "the origin of a patch, $url, does not answer (the patch is in cmake/cairo-stack/patches)"; continue; fi
        if [ "$name" = msys2 ]; then m=${msys2_mirror:+$msys2_mirror/${url##*/}}
        else m=$(awk -v n="$name" '$1 == "mirror" && $2 == n { print $3; exit }' "$pins"); fi
        if [ -n "$m" ] && head_ok "$m"; then
            warn "$url does not answer; its mirror $m does"
        else
            err "$url does not answer${m:+, nor its mirror $m} (docs/CairoStack.md: mirror it, or bump)"
        fi
    done < "$tmp/urls"
    ok "probed $probed URLs"
fi

# ---------------------------------------------------------------- 4. the keys
# "<name> <version> <sha256> <file> <url> <fingerprint> <signature url>" of
# every pin whose comment is "# signed-by <fingerprint> <signature url> ..."
awk '/^# signed-by / { fpr = $3; sig = $4; next }
     /^#/ { next }
     NF == 0 { fpr = ""; next }
     NF >= 7 && $1 != "mirror" && $1 != "native-ahead" && $1 != "accepted-behind" && $1 !~ /^msys2/ {
         if (fpr != "") print $1, $2, $3, $4, $5, fpr, sig
         fpr = ""
     }' "$pins" > "$tmp/signed"

# civil date <-> days since 1970-01-01 (no GNU date on macOS)
datecalc='
    function days(s,   y, m, d) {
        y = substr(s, 1, 4) + 0; m = substr(s, 6, 2) + 0; d = substr(s, 9, 2) + 0
        if (m <= 2) { y--; m += 12 }
        return 365 * y + int(y / 4) - int(y / 100) + int(y / 400) + int((153 * (m - 3) + 2) / 5) + d - 719469
    }
    function civil(n,   z, era, doe, yoe, y, doy, mp, d, m) {
        z = n + 719468; era = int(z / 146097); doe = z - era * 146097
        yoe = int((doe - int(doe / 1460) + int(doe / 36524) - int(doe / 146096)) / 365)
        y = yoe + era * 400; doy = doe - (365 * yoe + int(yoe / 4) - int(yoe / 100))
        mp = int((5 * doy + 2) / 153); d = doy - int((153 * mp + 2) / 5) + 1
        m = mp < 10 ? mp + 3 : mp - 9
        return sprintf("%04d-%02d-%02d", y + (m <= 2), m, d)
    }'

if ! command -v gpg >/dev/null 2>&1; then
    warn "no gpg: the keys of keys/ are not checked"
else
    gh=$tmp/gnupg; mkdir -p "$gh"; chmod 700 "$gh"
    # showkey <keys/x.asc>: "pub|sub <validity> <expiry epoch> <capabilities> <fingerprint>"
    showkey() {
        gpg --homedir "$gh" --batch --no-tty --show-keys --with-colons "$1" 2>/dev/null \
            | awk -F: '$1 == "pub" || $1 == "sub" { k = $1 " " ($2 == "" ? "-" : $2) " " ($7 == "" ? "-" : $7) " " ($12 == "" ? "-" : $12); next }
                       $1 == "fpr" && k != "" { print k, $10; k = "" }'
    }
    while read -r name version sha file url fpr sig; do
        k=$keys/$name.asc
        if ! [ -f "$k" ]; then err "$name: signed by $fpr, but there is no keys/$name.asc"; continue; fi
        p=$(showkey "$k" | awk '$1 == "pub" { print $5; exit }')
        if [ "$p" = "$fpr" ]; then ok "$name: keys/$name.asc is $fpr"
        else err "$name: signed by $fpr, but the primary key of keys/$name.asc is ${p:-unreadable}"; fi
    done < "$tmp/signed"
    t=$(awk -v d="$today" "$datecalc"' BEGIN { print days(d) }')
    for k in "$keys"/*.asc; do
        [ -f "$k" ] || continue
        n=$(basename "$k" .asc)
        grep -q "^$n " "$tmp/signed" || warn "keys/$n.asc: no pin names it (# signed-by)"
        # the primary key, and the subkeys that can sign (s): an expired or
        # revoked encryption subkey does not matter here
        showkey "$k" | awk -v t="$t" -v n="keys/$n.asc" "$datecalc"'
            $1 == "sub" && $4 !~ /s/ { next }
            {
                what = ($1 == "pub" ? "the key " : "the signing subkey ") $5
                if ($2 ~ /r/) { if ($1 == "pub") printf "WARNING %s: %s is revoked\n", n, what; next }   # a revoked subkey signs nothing new
                if ($3 == "-") next
                e = int($3 / 86400); left = e - t
                if (left < 0) printf "WARNING %s: %s expired on %s (a signature made before stays valid; a bump that checks a new one needs a refreshed key)\n", n, what, civil(e)
                else if (left <= 90) printf "WARNING %s: %s expires on %s, in %d days (refresh it from its owner before the next bump)\n", n, what, civil(e), left
            }'
    done
fi

# ---------------------------------------------------------------- 5. the signatures
# validsig <fingerprint> <gpgv status file>: the rule of pins.txt's header (a
# VALIDSIG line names it as the signing key, or as the primary key of the
# signing subkey)
validsig() {
    awk -v w="$1" '$1 == "[GNUPG:]" && $2 == "VALIDSIG" && ($3 == w || $12 == w) { f = 1 } END { exit !f }' "$2"
}
if [ -n "$sigdir" ]; then
    command -v gpgv >/dev/null 2>&1 && command -v gpg >/dev/null 2>&1 || { err "--signatures needs gpg and gpgv"; sigdir=; }
fi
if [ -n "$sigdir" ]; then
    mkdir -p "$sigdir" || exit 2
    fetch() {   # fetch <url> <file>: unless <file> is there
        [ -s "$2" ] && return 0
        curl -fsSL --proto '=https' --tlsv1.2 --retry 3 --retry-all-errors --retry-delay 5 \
            --connect-timeout 20 --max-time 900 -o "$2.part" "$1" && mv "$2.part" "$2"
    }
    checked=0
    while read -r name version sha file url fpr sig; do
        a=$sigdir/$file s=$sigdir/${sig##*/}
        if ! fetch "$url" "$a"; then err "$name: cannot download $url"; continue; fi
        if ! fetch "$sig" "$s"; then err "$name: cannot download $sig"; continue; fi
        kr=$tmp/$name.gpg
        if ! gpg --homedir "$gh" --batch --no-tty --yes --dearmor -o "$kr" < "$keys/$name.asc" 2>/dev/null; then
            err "$name: keys/$name.asc does not dearmor"; continue
        fi
        case $s in
            *.sha256sum.asc|*.sha512.asc)   # a signed checksum file
                gpgv --status-fd 1 --keyring "$kr" --output "$tmp/sums" "$s" > "$tmp/status" 2>/dev/null ;;
            *)  gpgv --status-fd 1 --keyring "$kr" "$s" "$a" > "$tmp/status" 2>/dev/null ;;
        esac
        others=$(awk '$1 == "[GNUPG:]" && $2 == "NO_PUBKEY" { printf " %s", $3 }' "$tmp/status")
        [ -z "$others" ] || echo "note $name: also signed by$others (NO_PUBKEY: not a key of keys/, ignored)"
        if grep -q '^\[GNUPG:\] BADSIG' "$tmp/status"; then
            err "$name: BADSIG for ${s##*/} ($(awk '$2 == "BADSIG" { $1 = $2 = ""; print; exit }' "$tmp/status" | sed 's/^ *//'))"
        elif validsig "$fpr" "$tmp/status"; then
            case $s in
                *.sha256sum.asc|*.sha512.asc)
                    case $s in *.sha512.asc) alg=512 ;; *) alg=256 ;; esac
                    d=$(digest "$alg" "$a")
                    if awk -v d="$d" '$1 == d { f = 1 } END { exit !f }' "$tmp/sums"; then
                        ok "$name $version: VALIDSIG by $fpr of ${s##*/}, which lists the archive's SHA$alg"
                    else err "$name $version: ${s##*/} (VALIDSIG) does not list the SHA$alg of $file"; fi ;;
                *) ok "$name $version: VALIDSIG by $fpr" ;;
            esac
        else
            err "$name: no VALIDSIG by $fpr for ${s##*/} ($(awk '$1 == "[GNUPG:]" && $2 != "NEWSIG" && $2 != "KEY_CONSIDERED" { printf "%s%s", (n++ ? ", " : ""), $2 }' "$tmp/status"))"
        fi
        d=$(digest 256 "$a")
        [ "$d" = "$sha" ] || err "$name: $file has SHA256 $d, pins.txt says $sha"
        checked=$((checked + 1))
    done < "$tmp/signed"
    ok "checked the signatures of $checked pins (D22's VALIDSIG rule)"
fi

if [ "$errors" -gt 0 ]; then
    echo "check-pins.sh: $errors error(s)"
    exit 1
fi
echo "check-pins.sh: all good"
