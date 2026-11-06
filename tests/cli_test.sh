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
unset VADE_SHELL VADE_AGENT VADE_SESSION VADE_DISABLE NO_COLOR ANTHROPIC_API_KEY
trap 'rm -rf "$VADE_HOME"' EXIT

# git must not read the developer's configuration, and needs an identity to commit.
GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1
GIT_AUTHOR_NAME='vade test' GIT_AUTHOR_EMAIL=test@vade.invalid
GIT_COMMITTER_NAME='vade test' GIT_COMMITTER_EMAIL=test@vade.invalid
export GIT_CONFIG_GLOBAL GIT_CONFIG_NOSYSTEM GIT_AUTHOR_NAME GIT_AUTHOR_EMAIL \
    GIT_COMMITTER_NAME GIT_COMMITTER_EMAIL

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
set +e; "$VADE" --frob 2>/dev/null; rc=$?; set -e
expect_eq "$rc" 2 "unknown option exits 2"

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

# Knowledge base ----------------------------------------------------------------

# Run where no project knowledge base can be found above the working directory.
cd "$VADE_HOME"
set +e; out=$("$VADE" merge branches 2>&1); rc=$?; set -e
expect_eq "$rc" 1 "lookup before init exits 1"
expect_has "$out" "vade init" "lookup before init points at init"

expect_has "$("$VADE" init)" "Knowledge base ready" "init"
[ -d "$VADE_HOME/kb/.git" ] || fail "init creates a git repository"
ok
expect_has "$(cat "$VADE_HOME/config.toml")" "# model = " "init writes a commented config"

"$VADE" add >/dev/null <<'ENTRY'
---
id: git/merge-branch
tools: [git]
aliases: [merge two branches, combine branches]
signatures: [git:merge, git:merge:--no-ff]
---
## Goal
Bring `main` into a feature branch without losing the branch's shape.

## Commands
git switch <feature> && git merge --no-ff main

## Why these flags
`--no-ff` forces a merge commit.

## Gotchas
`git merge --abort` returns you to the pre-merge state.
ENTRY
expect_has "$("$VADE" git merge --no-ff topic)" "## Why these flags" "lookup by command"
expect_has "$("$VADE" combine branches)" "id: git/merge-branch" "lookup by alias"
expect_has "$(cat "$VADE_HOME/kb/index.tsv")" \
    "git/merge-branch	git	merge two branches|combine branches	git:merge|git:merge:--no-ff" \
    "index.tsv row"
expect_not "$("$VADE" new --all)" "git:merge:--no-ff" "documented signatures leave the queue"

# A fake model: records the prompt, answers with a canned entry.
cat > "$VADE_HOME/reply" <<'ENTRY'
---
id: git/rebase-autosquash
tools: [git]
aliases: [squash fixup commits]
---
## Goal
Fold fixup commits into the commits they fix.

## Commands
git rebase -i --autosquash <base>

## Why these flags
`--autosquash` moves fixup! commits next to their targets.

## Gotchas
`git rebase --abort` restores the branch.
ENTRY
printf 'model = "exec:cat > %s/prompt; cat %s/reply"\n' "$VADE_HOME" "$VADE_HOME" \
    > "$VADE_HOME/config.toml"
expect_eq "$("$VADE" write git:rebase:--autosquash,-i)" \
    "created    git/rebase-autosquash  git:rebase:--autosquash,-i" "write a named signature"
expect_has "$(cat "$VADE_HOME/prompt")" "Signature: git:rebase:--autosquash,-i" "prompt names it"
expect_has "$(git -C "$VADE_HOME/kb" log --format=%s)" "vade: add git/rebase-autosquash" \
    "write commits"
expect_has "$("$VADE" squash fixup commits)" "--autosquash" "the new entry is found"

printf 'NO VARIATION\n' > "$VADE_HOME/reply"
expect_has "$("$VADE" why 'git merge --squash topic' 2>&1)" "noted      git/merge-branch" \
    "why folds a flag below the threshold into the entry"

# The API path: the key travels on curl's stdin, never in its arguments.
cat > "$VADE_HOME/curl" <<'SCRIPT'
#!/bin/sh
printf '%s\n' "$@" > "$VADE_HOME/curl.argv"
cat > "$VADE_HOME/curl.config"
printf '{"content":[{"type":"text","text":"NO VARIATION"}],"stop_reason":"end_turn"}\n200'
SCRIPT
chmod +x "$VADE_HOME/curl"
printf 'model = "anthropic:claude-haiku-5-5"\ncurl = "%s/curl"\n' "$VADE_HOME" \
    > "$VADE_HOME/config.toml"
ANTHROPIC_API_KEY=sk-ant-cli-test "$VADE" why 'git merge --ff-only topic' >/dev/null 2>&1
expect_not "$(cat "$VADE_HOME/curl.argv")" "sk-ant-cli-test" "the key is not in curl's argv"
expect_has "$(cat "$VADE_HOME/curl.config")" 'header = "x-api-key: sk-ant-cli-test"' \
    "the key is in curl's config"

# Project scope shadows global entries of the same id.
mkdir -p "$VADE_HOME/app/src"
(cd "$VADE_HOME/app" && "$VADE" init --project >/dev/null)
(cd "$VADE_HOME/app/src" && "$VADE" add --project >/dev/null) <<'ENTRY'
---
id: git/merge-branch
tools: [git]
signatures: [git:merge]
---
## Goal
This project merges with a merge queue instead.

## Commands
gh pr merge --auto

## Why these flags
`--auto` waits for checks.

## Gotchas
None.
ENTRY
expect_has "$(cd "$VADE_HOME/app/src" && "$VADE" git merge x)" "merge queue" \
    "project entry shadows global"
expect_has "$("$VADE" git merge x)" "branch's shape" "global entry outside the project"

echo "cli_test: $passed checks passed"
