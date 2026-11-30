#!/bin/sh
# Checks that the VM of a macOS bundle relies on nothing of the host but
# macOS itself (docs/CairoStack.md, "CI"): the DYLD_PRINT_LIBRARIES traces of
# its runs, in the VM's process and in the children it starts.
#
#   check-dyld.sh <app> <trace>...
#
# Every image that dyld mapped comes from
#
#   - the app: <app>/ (the VM, its plugins, the cairo stack);
#   - macOS: /usr/lib/ and /System/ (the dyld shared cache, the frameworks,
#     the cryptexes; not /System/Volumes/Data/, the data volume), /bin/ and
#     /usr/bin/ (the executables of the children, /bin/sh for system()).
#
# Nothing from Homebrew, MacPorts, /usr/local, /opt, /Library or the user's
# directories.  The only libcrypto and libssl are Apple's LibreSSL in
# /usr/lib, which macOS's own libraries map: /usr/lib/libcurl.4.dylib
# weak-links libcrypto.46 and libssl.48, and AppKit loads libcurl, so every
# AppKit process maps them (the two-level namespace keeps them apart from
# the OpenSSL static inside libssh2); on the macOS 15 runners the VM also
# maps libcrypto.42, and /bin/sh libcrypto.46 and libssl.48.  A libcrypto
# or libssl in the app is a failure too.
#
# Exit 0 when every trace passes, 1 otherwise, 2 on a usage error.

die() { echo "check-dyld.sh: $*" >&2; exit 2; }

[ $# -ge 2 ] || die "usage: check-dyld.sh <app> <trace>..."
app=${1%/}
shift
[ -d "$app" ] || die "$app: no such directory"
real=$(cd "$app" && pwd -P) || die "$app: cannot resolve"

status=0
for trace in "$@"; do
    [ -f "$trace" ] || die "$trace: no such file"
    awk -v app="$app" -v real="$real" -v trace="$trace" '
        /^dyld\[[0-9]+\]: <[^>]*> \// {
            pid = $1
            sub(/^dyld\[/, "", pid)
            sub(/\]:$/, "", pid)
            path = $0
            sub(/^dyld\[[0-9]+\]: <[^>]*> /, "", path)
            if (!(pid in pids)) { pids[pid] = 1; processes++ }
            images++
            if (index(path, app "/") == 1 || index(path, real "/") == 1) {
                where = "app"; fromApp++
            } else if (path ~ /^\/System\/Volumes\/Data\//) {
                where = "host"
            } else if (path ~ /^\/(usr\/lib|System|bin|usr\/bin)\//) {
                where = "macos"; fromMacos++
            } else {
                where = "host"
            }
            base = path
            sub(/.*\//, "", base)
            if (base ~ /^lib(crypto|ssl)[.0-9-]*\.dylib$/) {
                if (path ~ /^\/usr\/lib\/[^\/]+$/) {
                    if (!(path in libressl)) { libressl[path] = 1; apple = apple " " base }
                } else if (!(path in bad)) {
                    bad[path] = 1; failures++
                    print "FAIL " trace ": an OpenSSL dylib that is not Apple'\''s, in process " pid ": " path
                }
            }
            if (where == "host" && !(path in bad)) {
                bad[path] = 1; failures++
                print "FAIL " trace ": from the host, in process " pid ": " path
            }
        }
        END {
            if (images == 0) {
                print "FAIL " trace ": no image mapped (DYLD_PRINT_LIBRARIES unset, or not honoured)"
                exit 1
            }
            if (apple != "")
                print "note " trace ": Apple'\''s LibreSSL, from /usr/lib, which macOS'\''s own libraries map:" apple
            if (failures > 0) {
                print "FAIL " trace ": " failures " images from outside the app and macOS"
                exit 1
            }
            print "ok " trace ": " images " images in " processes " processes, " fromApp " from the app, " fromMacos " from macOS (/usr/lib, /System, /bin, /usr/bin), none from elsewhere"
        }' "$trace" || status=1
done
exit $status
