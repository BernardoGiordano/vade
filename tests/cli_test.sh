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
unset VADE_SHELL VADE_AGENT VADE_SESSION VADE_DISABLE NO_COLOR ANTHROPIC_API_KEY \
    CLAUDE_PROJECT_DIR CLAUDE_CONFIG_DIR
trap 'rm -rf "$VADE_HOME"' EXIT

# A real Codex on this machine must not show up here.
CODEX_HOME=$VADE_HOME/no-codex
PI_CODING_AGENT_DIR=$VADE_HOME/no-pi
OPENCODE_CONFIG_DIR=$VADE_HOME/no-opencode
export CODEX_HOME PI_CODING_AGENT_DIR OPENCODE_CONFIG_DIR
unset XDG_CONFIG_HOME

# Nor a real reader, such as Cursor, whose home only HOME moves.
HOME=$VADE_HOME/home
mkdir -p "$HOME"
export HOME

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

# The README, kept out of git, shows every command the table offers.
README="$(dirname "$0")/../README.md"
if [ -f "$README" ]; then
    for cmd in $("$VADE" __complete commands); do
        grep -qF -- "\`vade $cmd" "$README" || fail "README never shows vade $cmd"
        ok
    done
fi
expect_has "$("$VADE" write --help)" "  --dry-run " "write --help lists its options"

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

echo '{"command": "echo hunter2 | sudo -S ls && echo plainvalue42"}' | "$VADE" capture
expect_has "$("$VADE" sig 'echo hunter2 | sudo -S ls')" "echo <redacted> | sudo -S ls" \
    "what feeds sudo -S is redacted"
out=$(printf 'plainvalue42\n' | "$VADE" redact --value)
expect_has "$out" "log.db     2 stored fields rewritten" "redact rewrites the log"
if grep -q plainvalue42 "$VADE_HOME"/log.db*; then fail "redacted value stayed on disk"; fi
ok

# vade-sh ---------------------------------------------------------------------

out=$(VADE_SHELL=/bin/sh "$SHIM" -c 'echo hi; id -g >/dev/null')
expect_eq "$out" "hi" "shim passes stdout through"
set +e; VADE_SHELL=/bin/sh "$SHIM" -c 'exit 7'; rc=$?; set -e
expect_eq "$rc" 7 "shim passes the exit code through"
wait_for "id::-g"

out=$(VADE_SHELL=/bin/bash "$SHIM" -ec 'printf "%s" "$0"' arg0)
expect_eq "$out" "arg0" "shim keeps positional parameters"

out=$(echo 'echo from-stdin' | VADE_SHELL=/bin/sh "$SHIM")
expect_eq "$out" "from-stdin" "shim without -c reads stdin"

VADE_DISABLE=1 VADE_SHELL=/bin/sh "$SHIM" -c 'id -gn >/dev/null'
VADE_AGENT=cli-test VADE_SHELL=/bin/sh "$SHIM" -c 'id -u >/dev/null'
wait_for "id::-u"
expect_not "$("$VADE" new --all)" "id::-g,-n" "VADE_DISABLE skips capture"

# The worker must come from the executable itself, not from what argv[0] claims.
/bin/bash -c 'exec -a not-a-shell "$1" -c "df -k >/dev/null"' _ "$SHIM"
wait_for "df::-k"

# A payload larger than a pipe holds still arrives whole.
padding=$(awk 'BEGIN { for (i = 0; i < 40000; i++) printf "padding " }')
printf '{"session_id": "big", "hook_event_name": "PostToolUse", "tool_name": "Bash", "tool_input": {"command": "du -k ."}, "tool_response": {"stdout": "%s"}}' "$padding" \
    | "$VADE" hook claude-code
wait_for "du::-k"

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

# A date on this commit, so vade list --recent has an order to show later on.
GIT_COMMITTER_DATE='2026-11-05T14:30:00Z' "$VADE" add >/dev/null <<'ENTRY'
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
- `git merge --abort` returns you to the pre-merge state.
ENTRY
expect_has "$("$VADE" git merge --no-ff topic)" '- `--no-ff` forces a merge commit.' \
    "lookup by command says what its flags do"
expect_not "$("$VADE" git merge --no-ff topic)" "id: git/merge-branch" "a lookup skips the frontmatter"
expect_has "$("$VADE" --full git/merge-branch)" "## Why these flags" "--full prints every section"
expect_has "$("$VADE" --raw git/merge-branch)" "id: git/merge-branch" "--raw prints the file"
expect_has "$("$VADE" combine branches)" "# git/merge-branch" "lookup by alias"
expect_has "$("$VADE" --json combine branches)" '"tier":"alias","several":false' "lookup as JSON"
expect_has "$("$VADE" list --json)" '{"entries":[{"id":"git/merge-branch","scope":"global"' \
    "list as JSON"
expect_has "$("$VADE" new --json)" '"queue":[' "the queue as JSON"
expect_has "$("$VADE" digest --json)" '"picks":[' "the digest as JSON"
expect_has "$(cat "$VADE_HOME/kb/index.tsv")" \
    "git/merge-branch	git	merge two branches|combine branches	git:merge|git:merge:--no-ff" \
    "index.tsv row"
expect_not "$("$VADE" new --all)" "git:merge:--no-ff" "documented signatures leave the queue"

# Correcting the base: list it, edit an entry, skip a queued signature.
expect_eq "$("$VADE" list)" "git/merge-branch  merge two branches; combine branches" "list"
expect_has "$(EDITOR='sed -i.bak s/forces/always\ makes/' "$VADE" edit git/merge-branch)" \
    "edited     git/merge-branch" "edit stores a change"
expect_has "$("$VADE" git merge --no-ff topic)" '- `--no-ff` always makes a merge commit.' \
    "the edit is what a lookup reads"
expect_eq "$(git -C "$VADE_HOME/kb" log -1 --format=%s)" "vade: edit git/merge-branch" "edit commits"
expect_eq "$("$VADE" skip curl::-H)" "skipped    curl::-H" "skip a queued signature"
expect_not "$("$VADE" new --all)" "curl::-H" "a skipped signature leaves the queue"
out=$(CLAUDE_CONFIG_DIR="$VADE_HOME/cc" "$VADE")
expect_has "$out" "base     1 entry" "vade alone shows the base"
expect_has "$out" "queue    " "vade alone shows the queue"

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
- `git rebase --abort` restores the branch.
ENTRY
printf 'model = "exec:cat > %s/prompt; cat %s/reply"\n' "$VADE_HOME" "$VADE_HOME" \
    > "$VADE_HOME/config.toml"
expect_eq "$("$VADE" write git:rebase:--autosquash,-i 2>"$VADE_HOME/write.err")" \
    "created    git/rebase-autosquash         git:rebase:--autosquash,-i" \
    "write a named signature"
expect_eq "$(cat "$VADE_HOME/write.err")" "vade: drafting 1 of 1  git rebase -i --autosquash main" \
    "write says what it drafts"
expect_has "$(cat "$VADE_HOME/prompt")" "Signature: git:rebase:--autosquash,-i" "prompt names it"
expect_has "$(git -C "$VADE_HOME/kb" log --format=%s)" "vade: add git/rebase-autosquash" \
    "write commits"
expect_has "$("$VADE" squash fixup commits)" "--autosquash" "the new entry is found"
expect_eq "$("$VADE" list --recent -n 1 | tail -n 1 | awk '{print $3}')" "git/rebase-autosquash" \
    "list --recent puts the newest entry first, and the edit above moved nothing"

# Drafting holds no lock, so another writer gets through while a model thinks.
cat > "$VADE_HOME/other.md" <<'ENTRY'
---
id: cal/show-year
tools: [cal]
signatures: ["cal::-y"]
---
## Goal
Show the whole year.

## Commands
cal -y

## Why these flags
`-y` prints twelve months.

## Gotchas
- The output is wide.
ENTRY
cat > "$VADE_HOME/draft-reply" <<'ENTRY'
---
id: date/utc-now
tools: [date]
---
## Goal
Print the time in UTC.

## Commands
date -u

## Why these flags
`-u` selects UTC.

## Gotchas
- `date` without `-u` prints local time.
ENTRY
cat > "$VADE_HOME/drafter" <<SCRIPT
#!/bin/sh
cat > /dev/null
"$VADE" add "$VADE_HOME/other.md" > "$VADE_HOME/other.out" 2>&1
cat "$VADE_HOME/draft-reply"
SCRIPT
chmod +x "$VADE_HOME/drafter"
printf 'model = "exec:%s/drafter"\nmodel_timeout = 5\n' "$VADE_HOME" > "$VADE_HOME/config.toml"
expect_has "$("$VADE" why 'date -u' 2>&1)" "created    date/utc-now" "a draft finishes beside a writer"
expect_has "$(cat "$VADE_HOME/other.out")" "added      cal/show-year" "the writer did not wait for it"
printf 'model = "exec:cat > %s/prompt; cat %s/reply"\n' "$VADE_HOME" "$VADE_HOME" \
    > "$VADE_HOME/config.toml"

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
- A stale branch waits in the queue.
ENTRY
expect_has "$(cd "$VADE_HOME/app/src" && "$VADE" git merge x)" "merge queue" \
    "project entry shadows global"
expect_has "$("$VADE" git merge x)" "branch's shape" "global entry outside the project"

# Integrations ------------------------------------------------------------------

# Waits up to 5 seconds for a file to contain a string.
wait_file() {
    i=0
    while [ $i -lt 50 ]; do
        if [ -f "$1" ] && grep -qF -- "$2" "$1"; then ok; return 0; fi
        sleep 0.1
        i=$((i + 1))
    done
    fail "'$2' never reached $1"
}

out=$(printf '%s\n' \
    '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-11-25","capabilities":{},"clientInfo":{"name":"cli-test","version":"1"}}}' \
    '{"jsonrpc":"2.0","method":"notifications/initialized"}' \
    '{"jsonrpc":"2.0","id":2,"method":"tools/list"}' \
    '{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"vade_lookup","arguments":{"query":"combine branches"}}}' \
    '{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"vade_list","arguments":{"tool":"git"},"_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28","io.modelcontextprotocol/clientCapabilities":{}}}}' \
    '{"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"vade_add","arguments":{}}}' \
    | "$VADE" mcp)
expect_eq "$(printf '%s\n' "$out" | wc -l | tr -d ' ')" 5 "mcp answers each request, no notification"
expect_has "$out" '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":"2025-11-25"' "mcp initialize"
expect_has "$out" '"id":2,"result":{"tools":[{"name":"vade_lookup"' "mcp tools/list"
expect_has "$out" '"id":3,"result":{"content":[{"type":"text","text":"# git/merge-branch' \
    "mcp vade_lookup"
expect_has "$out" "\"text\":\"2 entries involve 'git':" "mcp vade_list"
expect_has "$out" '"isError":false,"resultType":"complete"' "mcp stateless request"
expect_has "$out" '"id":5,"error":{"code":-32602,"message":"Unknown tool: vade_add"}' \
    "mcp is read-only"

# Claude Code hook payloads land through the capture path, detached.
printf '%s\n' '{"session_id":"cs1","cwd":"/src","hook_event_name":"PostToolUse","tool_name":"Bash","tool_input":{"command":"rsync -a --delete src/ dst/"},"tool_response":{"stdout":"","stderr":"","interrupted":false}}' \
    | "$VADE" hook claude-code
printf '%s\n' '{"session_id":"cs1","cwd":"/src","hook_event_name":"PostToolUseFailure","tool_name":"Bash","tool_input":{"command":"make -j4 test"},"error":"Exit code 2\nmake: *** Error 1"}' \
    | "$VADE" hook claude-code
printf '%s\n' '{"session_id":"cs1","hook_event_name":"PostToolUse","tool_name":"Read","tool_input":{"file_path":"/etc/hosts"}}' \
    | "$VADE" hook claude-code
wait_for "rsync::--delete,-a"
wait_for "make::-j"
set +e; echo 'not json' | "$VADE" hook claude-code 2>/dev/null; rc=$?; set -e
expect_eq "$rc" 0 "hook exits 0 on a bad payload"
wait_file "$VADE_HOME/errors.log" "vade hook claude-code: claude-code: the payload is not valid JSON"

# At session end a headless Claude Code run writes entries, and what it leaves out it declined.
cat > "$VADE_HOME/claude" <<'SCRIPT'
#!/bin/sh
printf '%s\n' "$@" > "$VADE_HOME/claude.argv"
cat <<'ENTRY'
---
id: make/parallel-test
tools: [make]
aliases: [run tests in parallel]
signatures: ["make::-j"]
---
## Goal
Run the test target on four cores.

## Commands
make -j4 test

## Why these flags
`-j4` runs four jobs at once.

## Gotchas
- Output from the jobs interleaves.
ENTRY
SCRIPT
chmod +x "$VADE_HOME/claude"
cat > "$VADE_HOME/reply" <<'ENTRY'
---
id: rsync/mirror-tree
tools: [rsync]
aliases: [mirror a directory]
---
## Goal
Make one tree an exact copy of another.

## Commands
rsync -a --delete <src>/ <dst>/

## Why these flags
`--delete` removes files the source no longer has.

## Gotchas
- Without the trailing slash, rsync copies the directory into the target.
ENTRY
printf 'model = "exec:cat > /dev/null; cat %s/reply"\nclaude = "%s/claude"\n' \
    "$VADE_HOME" "$VADE_HOME" > "$VADE_HOME/config.toml"
printf '%s\n' "{\"session_id\":\"cs1\",\"cwd\":\"$VADE_HOME\",\"hook_event_name\":\"SessionEnd\",\"reason\":\"prompt_input_exit\"}" \
    | "$VADE" hook claude-code
wait_file "$VADE_HOME/authoring.log" "declined   -                             rsync::--delete,-a"
expect_has "$(cat "$VADE_HOME/authoring.log")" "added      make/parallel-test" \
    "the agent's entry goes through the intake"
expect_not "$(cat "$VADE_HOME/authoring.log")" "created" "the model does not override the agent"
expect_has "$(cat "$VADE_HOME/claude.argv")" "--resume
cs1
--fork-session" "the agent resumes the session"
expect_has "$("$VADE" run tests in parallel)" "make -j4 test" "the agent's entry is found"
expect_not "$("$VADE" new --all)" "rsync::" "the session's queue is drained"

# An agent that fails has decided nothing, so the model drafts what the session left.
printf '{"command": "dig +short a", "session_id": "cs2"}' | "$VADE" capture
printf '#!/bin/sh\nexit 1\n' > "$VADE_HOME/claude"
printf '%s\n' "{\"session_id\":\"cs2\",\"cwd\":\"$VADE_HOME\",\"hook_event_name\":\"SessionEnd\",\"reason\":\"prompt_input_exit\"}" \
    | "$VADE" hook claude-code
wait_file "$VADE_HOME/authoring.log" "created    dig/mirror-tree"

# Codex hook payloads, shaped like a captured run, land through the row of their own.
printf '%s\n' '{"session_id":"cx1","turn_id":"t1","transcript_path":"/home/u/.codex/sessions/rollout.jsonl","cwd":"/src","hook_event_name":"PostToolUse","model":"m","permission_mode":"default","tool_name":"Bash","tool_input":{"command":"nmap -sV scanme.example"},"tool_response":"","tool_use_id":"c1"}' \
    | "$VADE" hook codex
printf '%s\n' '{"session_id":"cx1","cwd":"/src","hook_event_name":"PostToolUse","tool_name":"apply_patch","tool_input":{"command":"tcpdump -nn"},"tool_response":"ok"}' \
    | "$VADE" hook codex
wait_for "nmap::-sV"
expect_not "$("$VADE" new --all)" "tcpdump" "codex: another tool is ignored"
set +e; echo 'not json' | "$VADE" hook codex 2>/dev/null; rc=$?; set -e
expect_eq "$rc" 0 "codex: hook exits 0 on a bad payload"
wait_file "$VADE_HOME/errors.log" "vade hook codex: codex: the payload is not valid JSON"

# A Codex session has no resume recipe, so its end goes straight to the model.
printf '#!/bin/sh\necho ran > "$VADE_HOME/claude.ran"\n' > "$VADE_HOME/claude"
printf '%s\n' "{\"session_id\":\"cx1\",\"transcript_path\":\"/home/u/.codex/sessions/rollout.jsonl\",\"cwd\":\"$VADE_HOME\",\"hook_event_name\":\"SessionEnd\",\"reason\":\"other\"}" \
    | "$VADE" hook codex
wait_file "$VADE_HOME/authoring.log" "created    nmap/mirror-tree"
[ ! -e "$VADE_HOME/claude.ran" ] || fail "a Codex session end ran claude"
ok

# An integration with no row sends the capture contract itself, and ends its own
# session. No row describes it, so the drafting model writes.
printf '%s\n' '{"command":"tcpdump -nn -i any port 53","cwd":"/src","exit_code":0,"agent":"goose","session_id":"g1"}' \
    | "$VADE" hook contract
wait_for "tcpdump::"
set +e; printf '%s\n' '{"event":"tool.start"}' | "$VADE" hook contract 2>/dev/null; rc=$?; set -e
expect_eq "$rc" 0 "contract: hook exits 0 on an event it does not know"
wait_file "$VADE_HOME/errors.log" "vade hook contract: contract: unknown event 'tool.start'"
printf '%s\n' "{\"event\":\"session_end\",\"session_id\":\"g1\",\"cwd\":\"$VADE_HOME\"}" \
    | "$VADE" hook contract
wait_file "$VADE_HOME/authoring.log" "created    tcpdump/mirror-tree"
[ ! -e "$VADE_HOME/claude.ran" ] || fail "a contract session end ran claude"
ok

# vade wrap, with scripts that stand in for agents with no hooks. This one reads
# $SHELL, as OpenCode does, and waits to see its command land before it exits.
cat > "$VADE_HOME/goose" <<AGENT
#!/bin/sh
printf '%s %s %s %s\n' "\$VADE_AGENT" "\$VADE_SHELL" "\$(basename "\$SHELL")" "\$*" > "$VADE_HOME/goose.env"
"\$SHELL" -c 'pgrep -f vade-cli-no-such-process >/dev/null; exit 0'
i=0
while [ \$i -lt 50 ] && ! "$VADE" new --all | grep -q pgrep; do
    sleep 0.1
    i=\$((i + 1))
done
exit 5
AGENT
chmod +x "$VADE_HOME/goose"
set +e; err=$(SHELL=/bin/sh "$VADE" wrap "$VADE_HOME/goose" --flag word 2>&1); rc=$?; set -e
expect_eq "$rc" 5 "wrap exits with the agent's status"
expect_eq "$(cat "$VADE_HOME/goose.env")" "goose /bin/sh vade-sh --flag word" \
    "wrap sets the agent, the real shell and the shim, and passes the arguments on"
expect_eq "$err" "" "wrap says nothing when the agent's commands land"
wait_file "$VADE_HOME/authoring.log" "created    pgrep/mirror-tree"
expect_not "$("$VADE" new --all)" "pgrep" "the wrapped session's queue is drained"

# This one ignores $SHELL, as Codex or pi do, so its commands never reach the shim.
printf '#!/bin/sh\n/bin/sh -c "pgrep -x vade-cli-hermit >/dev/null"\nexit 0\n' \
    > "$VADE_HOME/hermit"
chmod +x "$VADE_HOME/hermit"
err=$("$VADE" wrap "$VADE_HOME/hermit" 2>&1)
expect_has "$err" "vade: captured nothing from hermit" "wrap says when nothing reached the shim"
expect_has "$("$VADE" doctor || true)" "vade wrap captured nothing from hermit" \
    "doctor says so later"

# SIGTERM to vade wrap reaches the agent, and vade outlives it to end the session.
printf '#!/bin/sh\n: > "%s/sleeper.up"\nexec sleep 30\n' "$VADE_HOME" > "$VADE_HOME/sleeper"
chmod +x "$VADE_HOME/sleeper"
"$VADE" wrap "$VADE_HOME/sleeper" 2>"$VADE_HOME/sleeper.err" &
pid=$!
i=0
while [ ! -e "$VADE_HOME/sleeper.up" ] && [ $i -lt 50 ]; do
    sleep 0.1
    i=$((i + 1))
done
kill -TERM "$pid"
set +e; wait "$pid"; rc=$?; set -e
expect_eq "$rc" 143 "wrap passes SIGTERM on and reports how the agent ended"
expect_has "$(cat "$VADE_HOME/sleeper.err")" "captured nothing from sleeper" \
    "wrap outlives SIGTERM and ends the session"

set +e; err=$("$VADE" wrap "$VADE_HOME/claude" 2>&1); rc=$?; set -e
expect_eq "$rc" 2 "wrap refuses a harness with a row"
expect_has "$err" "run 'vade setup claude-code'" "wrap points at the row's hooks"
expect_has "$("$VADE" wrap the tests in parallel 2>&1)" "make/parallel-test" \
    "wrap and words that name no program is a lookup"

# An unknown harness still exits 0, and says so only in the log.
set +e; err=$(echo '{}' | "$VADE" hook cursor 2>&1 >/dev/null); rc=$?; set -e
expect_eq "$rc" 0 "an unknown harness exits 0"
expect_has "$err" "usage: vade hook claude-code|codex" "usage names the harness rows"
wait_file "$VADE_HOME/errors.log" "vade hook: unknown adapter or argument"
expect_eq "$("$VADE" __complete harnesses | tr '\n' ' ')" "claude-code codex pi opencode " \
    "completion offers the harness rows"

# The user's own shell, through the bash snippet in an interactive shell.
expect_has "$("$VADE" shell-init zsh)" "add-zsh-hook preexec" "shell-init zsh"
if command -v bash >/dev/null 2>&1; then
    HISTFILE="$VADE_HOME/.bash_history" bash --norc -i >/dev/null 2>&1 <<SHELL
eval "\$("$VADE" shell-init bash)"
od -An -N1 /dev/zero >/dev/null
SHELL
    wait_for "od::-A,-N,-n"
fi
printf 'od -c /dev/null\n' | "$VADE" hook shell --exit-code 0 --cwd /tmp
wait_for "od::-c"
expect_has "$("$VADE" setup claude-code --print)" '"PostToolUseFailure": [' "setup --print"

# vade setup merges its hooks beside others and checks them, in a home of its own.
SET=$VADE_HOME/setup-home
mkdir -p "$SET/.claude" "$SET/vade"
printf '{"hooks": {"Stop": [{"hooks": [{"type": "command", "command": "true"}]}]}}\n' \
    >"$SET/.claude/settings.json"
printf '#!/bin/sh\necho "$@" >>"%s/claude.log"\n' "$SET" >"$SET/claude"
chmod +x "$SET/claude"
printf 'claude = "%s/claude"\n' "$SET" >"$SET/vade/config.toml"
out=$(cd "$SET" && HOME=$SET VADE_HOME=$SET/vade "$VADE" setup claude-code </dev/null 2>&1 || true)
expect_has "$out" "vade: setup changed nothing" "setup asks before it writes"
out=$(cd "$SET" && HOME=$SET VADE_HOME=$SET/vade "$VADE" setup claude-code --yes)
expect_has "$out" "runs this vade on PostToolUse, PostToolUseFailure, SessionEnd" \
    "setup checks what it wrote"
expect_has "$(cat "$SET/.claude/settings.json")" '"command": "true"' "setup keeps other hooks"
expect_has "$(cat "$SET/claude.log")" "mcp add --scope user vade -- " \
    "setup registers the MCP server"

# vade setup cursor merges its server beside others, and doctor reads it back.
CUR=$VADE_HOME/cursor-home
mkdir -p "$CUR/.cursor" "$CUR/vade"
printf '{"mcpServers": {"other": {"command": "true"}}}\n' >"$CUR/.cursor/mcp.json"
out=$(cd "$CUR" && HOME=$CUR VADE_HOME=$CUR/vade "$VADE" setup cursor --yes)
expect_has "$out" "Cursor runs this vade's MCP server" "setup checks Cursor's server"
expect_has "$(cat "$CUR/.cursor/mcp.json")" '"other": {' "setup keeps other servers"
out=$(cd "$CUR" && HOME=$CUR VADE_HOME=$CUR/vade "$VADE" doctor 2>&1 || true)
expect_has "$out" "Cursor runs this vade's MCP server" "doctor reads Cursor's server"
expect_has "$("$VADE" setup --print)" '"--project"' "setup --print for any MCP client"

# vade setup pi writes its own files and runs nothing, and doctor reads them back.
PIH=$VADE_HOME/pi-home
mkdir -p "$PIH/vade"
out=$(cd "$PIH" && HOME=$PIH VADE_HOME=$PIH/vade PI_CODING_AGENT_DIR= "$VADE" setup pi --yes)
expect_has "$out" "runs this vade on tool_result, session_shutdown" "setup checks pi's plugin"
expect_has "$(cat "$PIH/.pi/agent/skills/vade/SKILL.md")" "name: vade" "setup writes pi's skill"
expect_has "$(cat "$PIH/.pi/agent/extensions/vade.ts")" 'const vade = "' "the plugin names vade"

# A pi payload reaches the log through its row.
printf '{"type":"tool_result","toolName":"bash","input":{"command":"od -v /dev/null"},%s}' \
    '"content":[{"type":"text","text":""}],"isError":false,"cwd":"/tmp","session_id":"pi-1"' |
    "$VADE" hook pi
wait_for "od::-v"

# pi's session end runs its row's recipe through the binary config.toml names.
cat > "$VADE_HOME/fake-pi" <<'FAKE'
#!/bin/sh
printf '%s\n' "$@" > "$VADE_HOME/pi.argv"
echo NONE
FAKE
chmod +x "$VADE_HOME/fake-pi"
printf 'pi = "%s/fake-pi"\n' "$VADE_HOME" >> "$VADE_HOME/config.toml"
printf '{"type":"session_shutdown","reason":"quit","cwd":"%s","session_id":"pi-1"}' "$VADE_HOME" |
    "$VADE" hook pi
wait_file "$VADE_HOME/authoring.log" "declined   -                             od::-v"
expect_has "$(cat "$VADE_HOME/pi.argv")" "--fork
pi-1
--session-dir" "pi resumes through its recipe"
expect_has "$(cat "$VADE_HOME/pi.argv")" "--no-tools
--no-extensions" "pi's recipe keeps its promises"

# vade setup opencode writes its plugin, and registers its server with add alone.
OCH=$VADE_HOME/opencode-home
mkdir -p "$OCH/vade" "$OCH/bin"
cat >"$OCH/bin/opencode" <<SH
#!/bin/sh
echo "\$@" >>"$OCH/opencode.log"
SH
chmod +x "$OCH/bin/opencode"
out=$(cd "$OCH" && HOME=$OCH VADE_HOME=$OCH/vade OPENCODE_CONFIG_DIR= PATH="$OCH/bin:$PATH" \
    "$VADE" setup opencode --yes)
expect_has "$out" "runs this vade on tool.execute.after, dispose" "setup checks OpenCode's plugin"
expect_has "$(cat "$OCH/.config/opencode/plugins/vade.ts")" 'const vade = "' \
    "the OpenCode plugin names vade"
expect_has "$(cat "$OCH/opencode.log")" "mcp add vade -- " "setup registers OpenCode's server"
expect_not "$(cat "$OCH/opencode.log")" "mcp remove" "setup runs no remove OpenCode lacks"

# An OpenCode payload reaches the log through its row.
printf '{"type":"tool.execute.after","tool":"bash","sessionID":"ses_1","callID":"c1",%s}' \
    '"args":{"command":"od -c /dev/null"},"metadata":{"exit":0},"cwd":"/tmp"' |
    "$VADE" hook opencode
wait_for "od::-c"

# vade doctor reads back the hooks setup prints, in a home of its own.
DOC=$VADE_HOME/doctor-home
mkdir -p "$DOC/.claude"
"$VADE" setup claude-code --json >"$DOC/.claude/settings.json"
out=$(cd "$DOC" && HOME=$DOC "$VADE" doctor || true)
expect_has "$out" "runs this vade on PostToolUse, PostToolUseFailure, SessionEnd" \
    "doctor reads the hooks setup prints"
expect_has "$out" "ok    captures  user: " "doctor counts the shell's captures"
cut -c1-40 "$DOC/.claude/settings.json" >"$DOC/cut.json"
mv "$DOC/cut.json" "$DOC/.claude/settings.json"
set +e; out=$(cd "$DOC" && HOME=$DOC "$VADE" doctor); rc=$?; set -e
expect_eq "$rc" 1 "doctor fails a settings file copied with its lines cut"
expect_has "$out" "is not valid JSON at line 9, column 41" "doctor points at the cut line"

# vade doctor checks each harness it finds. This home has none, and Codex and pi have captured.
HAR=$VADE_HOME/harness-home
mkdir -p "$HAR/vade"
in_har() { (cd "$HAR" && HOME=$HAR VADE_HOME=$HAR/vade CODEX_HOME= PI_CODING_AGENT_DIR= "$@"); }
in_har "$VADE" init >/dev/null
printf '{"command": "git status", "agent": "codex"}' | in_har "$VADE" capture
printf '{"command": "ls -la", "agent": "pi"}' | in_har "$VADE" capture
set +e; out=$(in_har "$VADE" doctor); rc=$?; set -e
expect_eq "$rc" 0 "doctor passes captures from harnesses it does not find"
expect_not "$out" "settings  " "a harness not on the machine says nothing"
expect_not "$(in_har "$VADE")" "vade setup" "status names no setup for a harness not here"

# Codex found with no hooks: pi still captures, so doctor warns and names the setup to run.
mkdir -p "$HAR/.codex"
set +e; out=$(in_har "$VADE" doctor); rc=$?; set -e
expect_eq "$rc" 0 "a found harness with no hooks only warns while another captures"
expect_has "$out" "warn  settings  no settings file runs vade hook codex" "doctor names codex"
expect_has "$out" "setup codex' to add vade's hooks to" "doctor names the setup to run"

# With its hooks in hooks.json, doctor asks for the trust step until a command proves it.
cat >"$HAR/.codex/hooks.json" <<JSON
{"hooks": {
  "PostToolUse": [{"matcher": "Bash", "hooks": [{"type": "command", "command": "$VADE hook codex"}]}],
  "SessionEnd": [{"hooks": [{"type": "command", "command": "$VADE hook codex"}]}]
}}
JSON
printf '[mcp_servers.vade]\ncommand = "vade"\n' >"$HAR/.codex/config.toml"
out=$(in_har "$VADE" doctor)
expect_has "$out" "runs this vade on PostToolUse, SessionEnd" "doctor reads the Codex hooks"
expect_has "$out" "warn  settings  Codex skips new or changed hooks" "doctor warns about trust"
expect_has "$out" "run /hooks in Codex" "doctor points at the trust step"
sleep 1
printf '%s\n' '{"session_id":"t1","cwd":"/src","hook_event_name":"PostToolUse","tool_name":"Bash","tool_input":{"command":"uname -a"},"tool_response":"ok"}' \
    | in_har "$VADE" hook codex
i=0
until case "$(in_har "$VADE" doctor)" in *"a Codex command reached vade after"*) true ;; *) false ;; esac; do
    [ $i -lt 50 ] || fail "doctor never saw the Codex hook run"
    sleep 0.1
    i=$((i + 1))
done
ok

# Broken Codex config fails whoever else captures.
printf '{"hooks": {},}\n' >"$HAR/.codex/hooks.json"
set +e; out=$(in_har "$VADE" doctor); rc=$?; set -e
expect_eq "$rc" 1 "doctor fails a hooks.json that does not parse"
expect_has "$out" "so Codex ignores all of it" "doctor names the harness that ignores it"

# Digest, quiz, sync, completion ------------------------------------------------

# A home of their own: the sections above left a log full of other picks.
BASE=$VADE_HOME
trap 'rm -rf "$BASE"' EXIT
VADE_HOME=$BASE/surface
mkdir -p "$VADE_HOME"
"$VADE" init >/dev/null

# The digest picks what agents ran, and its first shell of the week prints it once.
"$VADE" add >/dev/null <<'ENTRY'
---
id: tar/extract-archive
tools: [tar]
aliases: [unpack an archive]
signatures: ["tar::-f,-x,-z"]
verified: 2020-01-01
---
## Goal
Unpack a gzipped archive.

## Commands
tar -xzf <archive>

## Why these flags
`-xzf` extracts, gunzips and names the file. The order of the letters matters for `-f`.

## Gotchas
- Without `-C` it unpacks into the current directory.
ENTRY
now=$(date +%s)
printf '{"command": "tar -xzf a.tgz", "agent": "claude-code", "exit_code": 0, "timestamp": %s}' \
    "$((now - 3600))" | "$VADE" capture
digest=$("$VADE" digest --once)
expect_has "$digest" "## tar/extract-archive" "digest picks what the agent ran"
expect_has "$digest" 'Flag: `-xzf`' "digest names the flag"
expect_eq "$("$VADE" digest --once)" "" "digest --once prints once a week"
expect_has "$("$VADE" digest)" "tar/extract-archive" "digest prints on request"

printf 'digest_shell = true\n' > "$VADE_HOME/config.toml"
expect_has "$("$VADE" shell-init zsh)" " digest --once 2>/dev/null; fi" "digest_shell adds the line"
printf 'digest_file = "%s/digest.md"\n' "$VADE_HOME" > "$VADE_HOME/config.toml"
"$VADE" digest >/dev/null
expect_has "$(cat "$VADE_HOME/digest.md")" "tar/extract-archive" "digest_file receives it"
rm -f "$VADE_HOME/config.toml"

# Reading the digest counts as reading the entry, so the quiz waits a week for it.
expect_not "$("$VADE" quiz </dev/null)" "tar/extract-archive" "a digest pick is not due"

# Sync pushes to a remote, through a second home that receives it.
git init -q --bare "$VADE_HOME/remote.git"
git -C "$VADE_HOME/kb" remote add origin "$VADE_HOME/remote.git"
expect_has "$("$VADE" sync)" "pushed " "sync pushes"
expect_has "$("$VADE" sync)" "up to date with origin/" "sync again has nothing to do"
HOME2="$VADE_HOME/second"
mkdir -p "$HOME2"
VADE_HOME="$HOME2" "$VADE" init "$VADE_HOME/remote.git" >/dev/null
expect_has "$(VADE_HOME="$HOME2" "$VADE" unpack an archive)" "tar -xzf" "a clone reads what was pushed"

# Completion, through the shells themselves.
if command -v bash >/dev/null 2>&1; then
    got=$(bash --norc -c '
        eval "$("$1" completion bash)"
        COMP_LINE="vade sy" COMP_POINT=7 COMP_CWORD=1 COMP_WORDS=(vade sy)
        _vade; printf "%s\n" "${COMPREPLY[@]}"
        COMP_LINE="vade tar/" COMP_POINT=9 COMP_CWORD=1 COMP_WORDS=(vade tar/)
        _vade; printf "%s\n" "${COMPREPLY[@]}"
        COMP_LINE="vade digest --" COMP_POINT=14 COMP_CWORD=2 COMP_WORDS=(vade digest --)
        _vade; printf "%s\n" "${COMPREPLY[@]}"
    ' sh "$VADE")
    expect_eq "$got" "sync
tar/extract-archive
--once
--json" "bash completes commands, ids and flags"

    # A queued signature with a colon, and one that tries to run a command.
    printf '{"command": "git rebase --autosquash main", "agent": "t"}' | "$VADE" capture
    printf '%s' '{"command": "tool --$(touch owned)", "agent": "t"}' | "$VADE" capture
    got=$(cd "$VADE_HOME" && bash --norc -c '
        eval "$("$1" completion bash)"
        COMP_LINE="vade write git:reb" COMP_POINT=18 COMP_CWORD=4 COMP_WORDS=(vade write git : reb)
        _vade; printf "%s\n" "${COMPREPLY[@]}"
        COMP_LINE="vade write " COMP_POINT=11 COMP_CWORD=2 COMP_WORDS=(vade write "")
        _vade >/dev/null
    ' sh "$VADE")
    expect_eq "$got" "rebase:--autosquash" "bash strips what it will not replace"
    [ ! -e "$VADE_HOME/owned" ] || fail "completion ran a command from the log"
    ok
fi
if command -v zsh >/dev/null 2>&1; then
    got=$(zsh -f -c '
        autoload -Uz compinit && compinit -D -u
        eval "$("$1" completion zsh)"
        whence -w _vade
        _vade_words digest
    ' sh "$VADE")
    expect_eq "$got" "_vade: function
--once
--json" "zsh loads the completion"
fi

# Lookup: English after a tool, a near miss, and words that name commands.
VADE_HOME=$BASE/lookup
mkdir -p "$VADE_HOME"
"$VADE" init >/dev/null
"$VADE" add >/dev/null <<'ENTRY'
---
id: find/large-files
tools: [find]
aliases: [find big files]
signatures: ["find::-size,-type"]
---
## Goal
List files above a size.

## Commands
find . -type f -size +100M

## Why these flags
`-size` compares against a threshold.

## Gotchas
- Sizes round up to the unit.
ENTRY
"$VADE" add >/dev/null <<'ENTRY'
---
id: find/delete-empty-dirs
tools: [find]
extends: find/large-files
aliases: [remove hollow folders]
signatures: ["find::-delete,-empty,-type"]
---
## Goal
Delete empty directories under a path.

## Commands
find . -type d -empty -delete

## Why these flags
`-delete` implies `-depth`.

## Gotchas
- Run it without `-delete` first.
ENTRY
commits=$(git -C "$VADE_HOME/kb" rev-list --count HEAD)
expect_eq "$("$VADE" find empty directories 2>&1 >/dev/null)" "" \
    "english after a tool finds its variation without a note"
expect_has "$("$VADE" find empty directories)" "find . -type d -empty -delete" \
    "english after a tool reaches the variation it describes"
expect_has "$("$VADE" find . -type d -name x 2>&1)" "this only matches on find" \
    "a near hit says what it matched"
expect_has "$("$VADE" how do I find big files)" "# find/large-files" "a phrase reaches its alias"
set +e; out=$("$VADE" fnid . -size +1G 2>&1); rc=$?; set -e
expect_eq "$rc" 1 "a typo of a tool is a miss"
expect_has "$out" "No entry matches 'fnid . -size +1G'. Did you mean find?" \
    "a miss suggests the tool it was one typo from"
set +e; out=$("$VADE" index a widget 2>&1); rc=$?; set -e
expect_eq "$rc" 1 "words that do not fit a command are a query"
expect_has "$out" "No entry matches 'index a widget'" "the query is reported whole"
expect_eq "$(git -C "$VADE_HOME/kb" rev-list --count HEAD)" "$commits" "short lookups commit nothing"

echo "cli_test: $passed checks passed"
