# Authoring

A drafting model and an agent both produce drafts. One intake decides what becomes of a draft, whoever wrote it, then validates, scrubs secret-looking words, writes, rebuilds `index.tsv` and commits.

`vade write` and `vade why` draft one signature at a time, in five steps.

1. Dedup. A signature an entry lists is known, and vade stops.
2. Enrich. When an entry lists the same coarse signature, the model decides whether the new flags change behaviour. A reply of `NO VARIATION` adds the signature to the entry and writes no prose. Any other reply is appended as a titled variation, with its command in an `sh` fence.
3. Gather context from `log.db`: distinct invocations, sibling flag combinations, the commands run just before and after, working-directory names, failure counts. The log holds redacted commands only.
4. Draft against the entry schema with a fixed prompt. The model may answer `DUPLICATE <id>` when an existing entry already covers the operation.
5. Hand the draft to the intake.

The intake compares a draft's signatures with the base the draft belongs in.

| Draft | Result |
| --- | --- |
| Every signature is listed already | Nothing changes |
| It names an entry with `extends: <id>` | It joins that entry as a variation |
| Neither | A new entry, with a number on its id when the id is taken |

- Running the same program never joins two drafts. Only the drafter does, by naming the entry its draft varies.
- A draft whose Gotchas name none, so that it only explains flags, is refused, and so is one whose Gotchas are not a bullet list.
- A joined draft keeps all of its text. Its variation is titled by the first sentence of its Goal, and its commands follow in an `sh` fence, then the rest of its Goal, its reasons, its gotchas and its own variations. A section that says only `None.` is left out.
- Only signatures of programs its commands run join the entry, and those programs join `tools`. Its aliases stay behind.
- The entry it names must be in the base the draft belongs in.

| Outcome | Meaning |
| --- | --- |
| `created` | A new entry from the model |
| `added` | A new entry written elsewhere |
| `enriched` | A variation appended to an existing entry |
| `noted` | The signature joined that entry with no new prose; its flags fell below the threshold |
| `duplicate` | The model matched the operation to an existing entry |
| `known` | An entry already listed the signature |
| `edited` | A person changed the entry with `vade edit` |

`vade add` takes entries written elsewhere, by an agent or by hand. One stream may hold several entries back to back. Each starts at its `---` line, text before the first one is dropped, and a bad entry does not stop the rest. An entry with frontmatter and no body names an existing entry by `id` and adds its `signatures` there. An entry with `extends: <id>` joins that entry as a variation.

- An entry may leave `signatures` out. `vade add` then signs it from its commands. Each line of Commands that runs one of the entry's `tools` adds its coarse and fine signatures, and so does each variation's command. The report names every signature it added.
- `vade add` and `vade edit` refuse a signature typed by hand that no command signs as, and say what its command signs as instead. A signature need not come from the entry's own commands, so a project entry can list `git:merge` to answer `vade git merge` with its merge queue.
- A draft never replaces an existing entry. A person changes one with `vade edit`, or edits its file and runs `vade sync`.
- Drafting holds no lock. The write lock covers only the decision and the write, and the decision reads the base again first.
- `vade write` reports a draft it cannot use and moves on. That signature sinks to the bottom of the queue, and `-n` counts only what got stored. Three bad drafts in a row end the run, since the model is likely misconfigured by then, and a model that cannot answer at all ends it at once. Session end and cron runs go through the same walk, so the same bound holds for them.
- Each draft first prints `vade: drafting K of N` and the command it documents. K is the entry the draft would be, and N is the most entries the run can still end with, so N drops when a bad draft leaves fewer signatures to try.

## What is worth knowing

One rule in `src/worth.c` decides what the write queue holds, what a session end spends on and what the digest teaches.

| Rule | Effect |
| --- | --- |
| Everyday commands | Never queued or taught, such as `git status`, `ls -la` and `cp -r`. A row in `src/sig.c` covers a command with the flags that keep it everyday, so `git log --oneline` is out and `git log --follow` stays in |
| Local programs | Never queued or taught when run by path with no flags, as in `./build/app 3`. `./deploy.sh --prod` stays in |
| Unfileable tools | Never queued or taught when the tool cannot name a directory, since entries live in one per tool. A program name with spaces files in lower case with hyphens, so `Google Chrome` is `google-chrome` |
| Declined | An agent's decline, or `vade skip`, keeps a signature out of the queue while no entry lists it |
| What you run | Your own captures that did not fail, compared by command and by flag |
| Ranking | Commands you never ran, then flags you never ran on that command, then what you already run. Within a level, most used and then most recent. A signature whose drafts failed comes last |

| Reader | What you already run |
| --- | --- |
| `vade new`, `vade write` | Stays in, last |
| Session end, `vade write --session` | Stays out, so a session of familiar commands costs no resume and no draft |
| `vade digest` | Stays out |

- A command counts as yours per subcommand, so running `git status` says nothing about `git rebase`.
- Flags count one at a time, so `grep -P` and `grep -c` together cover `grep -Pc`.
- Without `vade shell-init`, vade sees no commands of yours, so everything that is not everyday ranks as new.
- `vade write <signature>` and `vade why` take any signature you name, everyday commands included.

## When authoring runs

| When | What starts it |
| --- | --- |
| At session end | The `SessionEnd` hook of Claude Code or Codex, or the plugin of pi or OpenCode, as [Integrations](integrations.md) describes. An agent without either can run `vade write --session <id>` itself |
| On demand | `vade write`, `vade write <signature>` or `vade why '<command>'` |
| On a schedule | `vade write -n 5` from cron or launchd. `vade write -n 5 --dry-run` lists the queue rows that run would draft, with the reason each ranks where it does |

## Resuming a session

An agent that resumes its session has the whole conversation, so it writes better entries than a model that sees only the commands. Each harness row holds a recipe for that headless run, and states which of four promises the recipe keeps. vade runs a recipe only when it keeps all four. Otherwise the drafting model alone writes the session's entries, when `model` is set.

| Agent | Recipe | No tools | No hooks | No MCP | Nothing saved |
| --- | --- | --- | --- | --- | --- |
| Claude Code | `claude -p <request> --resume <id> --fork-session --no-session-persistence --tools "" --strict-mcp-config --settings '{"disableAllHooks":true}'` | yes | yes | yes | yes |
| pi | `pi -p --fork <id> --session-dir <scratch> --no-tools --no-extensions <request>` | yes | yes | yes | yes |
| Codex | `codex exec resume --ephemeral --disable hooks --disable shell_tool --skip-git-repo-check <id> <request>` | no | yes | no | yes |
| OpenCode | `opencode run --pure -s <id> --fork <request>` | no | yes | no | no |

- `vade doctor` names what each hooked harness's recipe could still do, and warns when no model is set to draft in its place.
- The recipes of pi, Codex and OpenCode were run with a local provider in place of a model: pi 0.74.2 from its hook through to an entry, Codex 0.166 and OpenCode 1.19.5 by hand. The provider's requests show the conversation and the tools offered. Marker scripts show which hooks, plugins and MCP servers started, except that `--disable hooks` comes from Codex's feature list and no Codex hook was run against it.
- pi's `--no-session` starts with an empty conversation, so its fork goes to `<scratch>` instead, a private directory under `$TMPDIR` that vade removes after the run. A copy of the conversation sits there during the run, and stays if vade itself is killed.
- `--no-extensions` also stops a provider that an extension adds, and pi's source shows that `--fork` does not look in a `sessionDir` from pi's settings. Either makes pi exit with an error, which `authoring.log` reports before the model drafts.
- With `--disable shell_tool`, Codex still offers `web_search`, `view_image` and its MCP resource tools, and still starts the MCP servers in `config.toml`, even with `-c mcp_servers={}`. `--ignore-user-config` would stop the servers, but a session on a provider named in that file then cannot resume.
- OpenCode's `--pure` stops plugins alone, and its fork is a new session.

## Models

`model` in `config.toml` sets the drafting model. [Configuration](configuration.md#models) lists the transports.
