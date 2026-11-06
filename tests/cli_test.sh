#!/bin/sh
# End-to-end checks of the built binaries.
# usage: tests/cli_test.sh <build-dir>

set -eu

BUILD=$(cd "${1:?usage: cli_test.sh <build-dir>}" && pwd)
VADE="$BUILD/vade"
SHIM="$BUILD/vade-sh"
VADE_HOME=$(mktemp -d "${TMPDIR:-/tmp}/vade-cli.XXXXXX")
TZ=UTC
export VADE_HOME TZ
unset VADE_SHELL VADE_AGENT VADE_SESSION VADE_DISABLE
trap 'rm -rf "$VADE_HOME"' EXIT

passed=0
fail() { echo "cli_test: FAIL: $*" >&2; exit 1; }
ok() { passed=$((passed + 1)); }
expect_eq() { [ "$1" = "$2" ] || fail "$3: got '$1', want '$2'"; ok; }
expect_has() { case "$1" in *"$2"*) ok ;; *) fail "$3: '$2' not in: $1" ;; esac; }
expect_not() { case "$1" in *"$2"*) fail "$3: unexpected '$2' in: $1" ;; *) ok ;; esac; }

# Detached captures land asynchronously; give one up to 5 seconds.
wait_for() {
    i=0
    while [ $i -lt 50 ]; do
        case "$("$VADE" new --all)" in *"$1"*) ok; return 0 ;; esac
        sleep 0.1
        i=$((i + 1))
    done
    fail "capture '$1' never arrived"
}

# vade ------------------------------------------------------------------------

expect_eq "$("$VADE" --version)" "vade 0.1.0" "version"
set +e; "$VADE" frob 2>/dev/null; rc=$?; set -e
expect_eq "$rc" 2 "unknown command exits 2"

expect_eq "$("$VADE" sig 'docker compose up -d --build' | tail -1 | awk '{print $1}')" \
    "docker:compose-up:--build,-d" "sig"

echo '{"command": "git rebase -i --autosquash main", "exit_code": 0, "agent": "test"}' \
    | "$VADE" capture
expect_has "$("$VADE" new)" "git:rebase:--autosquash,-i" "capture then new"

set +e; echo 'nope' | "$VADE" capture 2>/dev/null; rc=$?; set -e
expect_eq "$rc" 1 "invalid capture exits 1"

echo '{"command": "pass show github"}' | "$VADE" capture
expect_not "$("$VADE" new --all)" "pass" "denylisted command is not logged"

echo '{"command": "curl -H \"Authorization: Bearer s3cr3t\" https://api.example.com"}' \
    | "$VADE" capture
out=$("$VADE" new --all)
expect_has "$out" "Authorization: <redacted>" "example is redacted"
expect_not "$out" "s3cr3t" "secret stays out of the queue"
if grep -q s3cr3t "$VADE_HOME"/log.db*; then fail "secret reached disk"; fi
ok

# vade-sh ---------------------------------------------------------------------

out=$(VADE_SHELL=/bin/sh "$SHIM" -c 'echo hi; ls -a / >/dev/null')
expect_eq "$out" "hi" "shim passes stdout through"
set +e; VADE_SHELL=/bin/sh "$SHIM" -c 'exit 7'; rc=$?; set -e
expect_eq "$rc" 7 "shim passes the exit code through"
wait_for "ls::-a"

out=$(VADE_SHELL=/bin/bash "$SHIM" -ec 'printf "%s" "$0"' arg0)
expect_eq "$out" "arg0" "shim keeps positional parameters"

out=$(echo 'echo from-stdin' | VADE_SHELL=/bin/sh "$SHIM")
expect_eq "$out" "from-stdin" "shim without -c reads stdin"

VADE_DISABLE=1 VADE_SHELL=/bin/sh "$SHIM" -c 'uname -m >/dev/null'
VADE_AGENT=cli-test VADE_SHELL=/bin/sh "$SHIM" -c 'id -u >/dev/null'
wait_for "id::-u"
expect_not "$("$VADE" new --all)" "uname" "VADE_DISABLE skips capture"

echo "cli_test: $passed checks passed"
