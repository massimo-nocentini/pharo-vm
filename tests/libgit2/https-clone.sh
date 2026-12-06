#!/bin/sh
# https-clone.sh <pharo> <image> [<file to file in and save first>]
#
# Clones through Iceberg over HTTPS without the network (Linux: libgit2
# uses the system's OpenSSL, which reads SSL_CERT_FILE), three cases, each a
# new start of a copy of <image> on the VM <pharo> (the pharo launcher of a
# zip, or of a build tree):
#   1. closed-port: https://127.0.0.1:9/x/y.git, where nothing listens: a
#      libgit2 error ("failed to connect"), not an abort;
#   2. local-https-trusted: a local smart-HTTP server over TLS
#      (git-https-server.py: git http-backend on 127.0.0.1) whose certificate
#      a test CA made here signed, with SSL_CERT_FILE naming that CA: the HEAD
#      of the clone is the commit of the served repository;
#   3. local-https-untrusted: the same server without SSL_CERT_FILE: a
#      certificate error (libgit2 patch P1 of the cairo stack).  Only a
#      libgit2 with P1 (the 1.9.7 of this repository's VMs) passes it: an
#      unpatched one (the 1.4.4 of the files.pharo.org VMs) accepts the
#      certificate, the clone succeeds and this case fails.
# An image whose layouts of the LGit structures are those of another libgit2
# (a 408-byte LGitCloneOptions, computed under libgit2 1.4 to 1.8, under
# the 1.9 of this VM) aborts in free() in some of them: git_clone_options_init
# writes 416 bytes into the 408 the image allocated (docs/CairoStack.md,
# "Images that ran an older libgit2"; the fix is the package
# VM-Plugins-Primitives-Overrides-LibGit of vm-plugins-primitives.st).
#
# With a third argument the copy is first started once to file in that file
# (st), then saved, so that the cases run through the startup of the image
# saved.  It needs python3, git (with git-http-backend) and openssl.  It
# works in a new directory under TMPDIR (it holds a copy of the image), which
# it names at the end and removes when every case passed, unless KEEP=1; and
# prints one line per case (ok or FAIL, with the line of the image), after
# a line that compares the size of LGitCloneOptions in the image with the
# size the loaded libgit2 writes (FAIL when they differ, crash or not); the
# exit status is 0 when the four pass.  SSL_CERT_FILE and SSL_CERT_DIR of the
# environment are not used: each case sets or unsets them.
set -u
if test $# -lt 2 || test $# -gt 3; then
    echo "usage: $0 <pharo> <image> [<file to file in and save first>]" >&2
    exit 2
fi
VM=$1 IMAGE=$2 FILEIN=${3:-}
HERE=$(cd "$(dirname "$0")" && pwd) || exit 2
test -f "$IMAGE" || { echo "FAIL: no $IMAGE" >&2; exit 2; }
# The cases run in the work directory: the three paths become absolute
# (a VM without a slash stays a command of PATH)
absolute() { case $1 in /*) echo "$1" ;; *) echo "$PWD/$1" ;; esac; }
case $VM in */*) VM=$(absolute "$VM") ;; esac
IMAGE=$(absolute "$IMAGE")
test -z "$FILEIN" || FILEIN=$(absolute "$FILEIN")
W=$(mktemp -d "${TMPDIR:-/tmp}/https-clone.XXXXXX") || exit 2
fail=0
cp "$IMAGE" "$W/test.image" && cp "${IMAGE%.image}.changes" "$W/test.changes" || exit 2
for s in "$(dirname "$IMAGE")"/*.sources; do test -f "$s" && ln -s "$s" "$W/"; done
test -d "$(dirname "$IMAGE")/pharo-local" && cp -R "$(dirname "$IMAGE")/pharo-local" "$W/"
mkdir -p "$W/home" "$W/clones" "$W/srv"
echo "https-clone: $("$VM" --version 2>/dev/null | head -n 1), $(basename "$IMAGE")"
# (no certificate of the environment: the trusted case names only the test CA)
unset SSL_CERT_FILE SSL_CERT_DIR
run() { (cd "$W" && HOME=$W/home CLONE_DIR=$W/clones timeout 300 "$VM" --headless test.image --no-default-preferences "$@" 2>&1); }
if test -n "$FILEIN"; then
    printf "Stdio stdout nextPutAll: 'HttpsClone saving'; lf; flush.\nSmalltalk snapshot: true andQuit: true.\n" > "$W/save.st"
    run st "$FILEIN" "$W/save.st" > "$W/filein.log"
    grep -q '^HttpsClone saving' "$W/filein.log" || {
        echo "FAIL: $FILEIN was not filed in ($W/filein.log)"; tail -n 20 "$W/filein.log"; exit 1; }
fi

# The served repository (git without the user's configuration), a test CA and
# the server's certificate, for 127.0.0.1
git() { GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null command git "$@"; }
git init -q --bare "$W/srv/repo.git" &&
    git init -q "$W/src" &&
    echo hello > "$W/src/README" &&
    git -C "$W/src" add README &&
    git -C "$W/src" -c user.name=test -c user.email=test@example.invalid commit -q -m first &&
    git -C "$W/src" push -q "$W/srv/repo.git" HEAD:refs/heads/master &&
    git -C "$W/srv/repo.git" symbolic-ref HEAD refs/heads/master || { echo "FAIL: git"; exit 1; }
head=$(git -C "$W/src" rev-parse HEAD)
openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj /CN=https-clone-test-ca \
    -keyout "$W/ca.key" -out "$W/ca.pem" 2>/dev/null &&
    openssl req -newkey rsa:2048 -nodes -subj /CN=127.0.0.1 -keyout "$W/srv.key" -out "$W/srv.csr" 2>/dev/null &&
    printf 'subjectAltName=IP:127.0.0.1\nextendedKeyUsage=serverAuth\n' > "$W/ext" &&
    openssl x509 -req -in "$W/srv.csr" -CA "$W/ca.pem" -CAkey "$W/ca.key" -CAcreateserial -days 2 \
        -extfile "$W/ext" -out "$W/srv.pem" 2>/dev/null || { echo "FAIL: openssl"; exit 1; }
python3 -I "$HERE/git-https-server.py" "$W/srv" "$W/srv.pem" "$W/srv.key" "$W/port" 2> "$W/server.log" &
server=$!
# the server goes with the script, also when it is interrupted
trap 'kill $server 2>/dev/null' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP
i=0
while ! test -f "$W/port" && test $i -lt 100; do i=$((i + 1)); sleep 0.1; done
port=$(cat "$W/port" 2>/dev/null) || { echo "FAIL: the server did not start ($W/server.log)"; exit 1; }

check() { # <case> <pattern of the expected line> <log>
    if grep -q '^HttpsClone survived' "$3" && grep -q "$2" "$3"; then
        echo "ok   $1: $(grep '^HttpsClone \(cloned\|error\)' "$3")"
    else
        echo "FAIL $1 ($3):"
        grep -v '^[[:space:]]*0x' "$3" | grep -i 'HttpsClone\|abort\|free()\|malloc\|segmentation\|error' | head -n 5
        fail=1
    fi
}
run st "$HERE/https-clone.st" > "$W/closed.log"
layout=$(grep '^HttpsClone layout' "$W/closed.log")
set -- $layout
if test $# -ge 6 && test "$4" = "$6"; then
    echo "ok   layout: $layout"
else
    echo "FAIL layout: ${layout:-none} (the image's LGitCloneOptions is not the size of the loaded libgit2's)"
    fail=1
fi
check closed-port '^HttpsClone error .*127\.0\.0\.1' "$W/closed.log"
(SSL_CERT_FILE=$W/ca.pem CLONE_URL=https://127.0.0.1:$port/repo.git; export SSL_CERT_FILE CLONE_URL
    run st "$HERE/https-clone.st") > "$W/trusted.log"
check local-https-trusted "^HttpsClone cloned $head" "$W/trusted.log"
(unset SSL_CERT_FILE; CLONE_URL=https://127.0.0.1:$port/repo.git; export CLONE_URL
    run st "$HERE/https-clone.st") > "$W/untrusted.log"
check local-https-untrusted '^HttpsClone error .*[Cc]ertificate' "$W/untrusted.log"
if test $fail = 0; then
    if test "${KEEP:-0}" = 1; then echo "https-clone: all ok ($W)"; else
        kill $server 2>/dev/null; wait $server 2>/dev/null
        rm -rf "$W"; echo "https-clone: all ok (KEEP=1 keeps the work directory)"; fi
else
    echo "https-clone: FAILED ($W)"
fi
exit $fail
