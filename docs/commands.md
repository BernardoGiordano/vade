# Commands

This page lists every command and flag, how vade reads a command line, and how it prints. `vade help <command>` prints the same usage from the binary.

| Command | What it does |
| --- | --- |
| `vade` | Where you stand: the capture chain, the base, the queue, this week's digest and the quiz, with the command to run next |
| `vade <query>` | Print what an entry says about a command, signature, id or phrase |
| `vade --full <query>`, `vade --raw <query>` | Print every section of the entry, or its file as it is |
| `vade --json <query>` | Print what the query finds as JSON, for a script |
| `vade list [<tool>]`, `vade list --recent [-n N]` | The entries and their aliases, or those that involve a tool; `--recent` puts the newest first, with when each one entered the base; `--json` prints them as JSON |
| `vade why '<command>'` | Print what each command's flags do; draft the missing entries when a model is set |
| `vade new [-n N \| --all] [--json]` | The write queue, which lists undocumented signatures worth an entry, unfamiliar first, with the reason each ranks where it does; `--json` prints it as JSON |
| `vade write [-n N \| --all] [--session ID] [--dry-run] [<signature>...]` | Draft entries for the queue, one agent session, or named signatures; `--dry-run` shows what the queue would draft and calls no model |
| `vade add [<file>]` | Take entries written elsewhere, such as by an agent; reads stdin by default; never replaces an entry |
| `vade edit <id>` | Open an entry in `$VISUAL` or `$EDITOR`, and store it once it validates; never renames |
| `vade skip <signature>...` | Take signatures off the write queue, as an agent's decline does |
| `vade index` | Rebuild `index.tsv` after editing entries by hand |
| `vade digest [--once] [--json]` | This week's picks; `--once` prints them only the first time they are asked for, and `--json` prints them as JSON |
| `vade quiz [-n N]` | Questions on the entries that are due, on a schedule your answers set |
| `vade sync` | Commit what changed in the global base, pull, and push to your remote |
| `vade redact [--value]` | Apply today's redaction rules to `log.db` and every entry; `--value` also removes values read on stdin |
| `vade init [<git-url>]` | Start the global knowledge base where `kb` in `config.toml` says, or clone yours |
| `vade init --project` | Start a project knowledge base in `./.vade/kb`, promoting the repository's shelf into it when it has one |
| `vade capture` | Log one capture, read as a JSON object on stdin |
| `vade sig '<command>'` | Show how vade redacts and signs a command line |
| `vade setup claude-code\|codex\|pi\|opencode\|claude-desktop\|cursor [--yes \| --print \| --json]` | Set up how that agent reads the knowledge base, and add vade's hooks where it has them, after showing what changes; `--print` shows how to do it by hand, `--json` prints what setup merges into a shared file, alone |
| `vade setup --print \| --json` | Show the MCP server for a client vade has no row for |
| `vade wrap [--agent NAME] <program> [<arg>...]` | Start an agent that has no hooks, capture what it runs through `$SHELL`, and write entries when it exits; exits with the agent's status |
| `vade doctor` | Check each link of the capture chain: each harness's hook files, captures, knowledge base, config, the last session end, recent errors |
| `vade hook claude-code\|codex\|pi\|opencode [--no-agent]` | Handle a hook payload from that agent on stdin; `--no-agent` skips the agent's own run at session end |
| `vade hook contract` | Handle one event an integration vade has no row for already wrote in the capture contract, read on stdin |
| `vade hook shell [--exit-code N] [--cwd DIR] [--session ID]` | Log a command line typed at a shell, read on stdin |
| `vade hook wrap --session ID [--cwd DIR]` | Author what a `vade wrap` session ran, in a detached process; `vade wrap` runs this itself |
| `vade shell-init zsh\|bash` | Print the snippet that logs the commands you type |
| `vade completion zsh\|bash` | Print the snippet that completes commands, entry ids and queued signatures |
| `vade mcp [--project DIR]` | Serve the knowledge base read-only over MCP on stdio |
| `vade help [<command>]` | List the commands, or one command's usage and options; `--all` adds the plumbing (`capture`, `hook`, `mcp`) |
| `vade version` | Print vade's version |

- `--project` on `why`, `write` and `add` targets the project knowledge base. That is the repository's own `.vade/kb` or, until `vade init --project` gives it one, the repository's shelf.
- A word that names a command claims the line only when the arguments fit it, so `vade index a file` and `vade new branch` are queries. `vade list` takes a word only when an entry involves that tool, `vade edit` a word shaped like an id, and `vade skip` signatures vade has captured or words with a colon, so `vade list files` and `vade skip lunch` are queries too. `vade wrap` starts a program only when its first word is one, on `PATH` or by path, so `vade wrap long lines` stays a query. `vade redact` claims every line, so a value typed after it is refused rather than looked up. An option right after the word keeps the command, so `vade new --bogus` is an error.
- `vade -- <query>` looks up a query a command would claim, such as `new`. `vade --full -- new` prints all of that entry.
- `--help` or `-h` right after a command prints its usage and options, the same as `vade help <command>`. Later on the line it belongs to the command line, so `vade sig git --help` signs `git --help`.
- Each command is one row of the table in `src/cli.c`. Dispatch, the check that arguments fit, `vade help`, `--help`, usage errors and shell completion all read that row.

## Output

Everything vade prints for a person goes through `src/term.c`, so every command follows the same rules.

| | Terminal | Pipe or file |
| --- | --- | --- |
| Colour | Unless `NO_COLOR` is set | Never |
| Markdown: entries, the digest, quiz answers | Styled, wrapped to the width but never past 80 columns, set apart by a blank line above and below, paged through `$PAGER` when longer than the screen | As written |
| Tables | The last column cut to the width | As laid out |
| Paths under `$HOME` | Shown as `~` | As given |
| Hints that name the next command | Printed | Left out |

- A line about vade itself, an error or a side effect, starts with `vade: `. A line that answers the question has no prefix.
- Several matches print numbered. On a terminal, vade asks which one to read.

## Completion

```sh
eval "$(vade completion zsh)"     # in ~/.zshrc
eval "$(vade completion bash)"    # in ~/.bashrc
```

`vade <TAB>` offers subcommands and entry ids, `vade edit <TAB>` entry ids, `vade list <TAB>` the tools entries involve, `vade write <TAB>` and `vade skip <TAB>` queued signatures, and other commands their flags and arguments. Anything else falls back to file names.
