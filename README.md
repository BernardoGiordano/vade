<h1 align="center">vade <i>mecum</i></h1>

<p align="center">
  <strong>Your coding agent runs hundreds of shell commands a week.<br>vade writes down the ones you should know.</strong>
</p>

<p align="center">
  <a href="https://github.com/BernardoGiordano/vade/actions/workflows/ci.yml"><img src="https://github.com/BernardoGiordano/vade/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
  <img src="https://img.shields.io/badge/version-1.0.1-blue" alt="Version 1.0.1">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-green" alt="MIT license"></a>
  <img src="https://img.shields.io/badge/platform-macOS%20%7C%20Linux-lightgrey" alt="macOS and Linux">
  <img src="https://img.shields.io/badge/C11-one%20dependency%3A%20SQLite-555" alt="C11, one dependency: SQLite">
  <img src="https://img.shields.io/badge/MCP-read--only%20server-8A2BE2" alt="Read-only MCP server">
</p>

<p align="center">
  <a href="#quick-start">Quick start</a> ·
  <a href="#how-it-works">How it works</a> ·
  <a href="#supported-agents">Supported agents</a> ·
  <a href="#privacy">Privacy</a> ·
  <a href="docs/">Documentation</a>
</p>

<p align="center">
  <img src="docs/assets/demo.gif" width="800" alt="vade shows where you stand, looks up how to check a branch for merge conflicts, and prints this week's digest">
</p>

vade logs every shell command your coding agents run, and the ones you type. It removes secrets before anything reaches disk. When a session ends, the agent or a drafting model writes a short Markdown entry for each command you have never run yourself. You can look an entry up from the terminal, your agents read the same entries over MCP, and each week a digest picks three for you to learn.

The name comes from *vade mecum* ("go with me"), the Latin name for a handbook you carry.

## Why vade

An agent that fixes your build often runs a command you have never seen, with flags you would not have guessed. The command scrolls past and the session ends. A month later you need the same thing, and you or a new session have to work it out again. vade saves what the agent found the first time and gives it back when you ask.

- For example, `vade check merge conflicts` prints the entry for that task. It shows the goal, the exact commands, the flags worth knowing and the gotchas the agent ran into. A query can be a phrase, a command line, a signature or an entry id.
- `vade digest` picks three commands your agents ran this week that you have never run, and explains the flag that matters in each. `vade quiz` asks about them again later, at growing intervals.
- Your agents read the same entries. Claude Code, Codex, OpenCode, Cursor and Claude Desktop query them over MCP, and pi uses a skill, so a new session can look up what an old one learned.
- vade ranks commands by how new they are to you. It ignores everyday commands like `git status`, puts commands you have never run first, and puts new flags on familiar commands next.
- Each entry is a plain Markdown file in a git repository, so GitHub, Obsidian or any editor can open it. `vade sync` keeps the base the same on every machine.
- vade removes secrets before it logs a command, again before it saves an entry, and once more before `vade sync` pushes.
- Hooks return in milliseconds and do their work in a background process, so a vade failure never blocks or slows an agent.

## Quick start

Install vade with Homebrew.

```sh
brew install bernardogiordano/tap/vade
```

Or build it from source on macOS and Linux, with a C11 compiler, `make` and SQLite 3.37 or newer. vade needs `git` at run time either way.

```sh
git clone https://github.com/BernardoGiordano/vade.git
cd vade
make
make install PREFIX=~/.local          # installs vade and vade-sh into ~/.local/bin
```

Set it up once on each machine.

```sh
vade init                             # start the knowledge base in ~/.vade/kb, a git repository
vade setup claude-code                # or codex, pi, opencode, cursor, claude-desktop
eval "$(vade shell-init zsh)"         # add to ~/.zshrc (or bash, ~/.bashrc) so vade sees what you run
```

Then use your agent as usual. When a session ends, vade adds entries for the new commands it ran, and you can read them right away.

```sh
vade                                  # where you stand, and what to run next
vade check merge conflicts            # look up an entry by phrase, command or id
vade digest                           # this week's three picks
```

If no entries show up, run `vade doctor`. It checks every link from the agent's hooks to the base and names the one that broke.

### Choose who writes the entries

Claude Code and pi write their own entries. When a session ends, vade resumes it headless with no tools, no hooks, no MCP and nothing saved. The agent still has the whole conversation, so it knows why it ran each command and what failed first.

Codex, OpenCode and every other source need a drafting model, which writes from the redacted log. `vade init` writes `~/.vade/config.toml` with every key commented out, so uncomment one model there.

```toml
model = "exec:claude -p"              # reuse an existing Claude Code login
# model = "anthropic:<model>"         # Messages API, key from $ANTHROPIC_API_KEY
# model = "openai:llama3.2"           # any OpenAI-compatible endpoint, such as Ollama
# model_url = "http://localhost:11434/v1/chat/completions"
```

If no model is set, anything the agent leaves undocumented waits in the queue. `vade new` lists the queue, and `vade write` drafts from it once you set a model.

## How it works

```mermaid
flowchart TB
  H["Agent hooks and plugins"] -- command --> L
  S["Your shell"] -- command --> L
  W["vade wrap, hook contract"] -- command --> L
  L[("log.db<br>redacted and signed")] --> Q["Rank by what you don't know"]
  Q -- "session ends" --> A["The agent resumes,<br>or a model drafts"]
  A -- "validate, scrub, commit" --> K[("Knowledge base<br>Markdown in git")]
  K --> C["vade #lt;query#gt;"]
  K --> M["MCP server"]
  K --> D["Digest and quiz"]
```

| Step | What happens |
| --- | --- |
| Capture | A hook in your agent, a snippet in your shell or `vade wrap` sends each command to vade. vade removes secrets and reduces the command to a signature, so `tar -xzf a` and `tar xzf a` both become `tar::-f,-x,-z`. |
| Rank | vade compares what agents ran with what you run yourself. It skips everyday commands, puts commands you have never run first, and puts new flags on familiar commands next. |
| Write | When a session ends, the agent or the drafting model writes an entry for each new command. The agent writes from its own conversation. The model writes from the redacted log, which shows the commands run just before and after, other flag combinations and how often each failed. |
| Store | Every draft goes through one check that validates it, removes secrets again and commits it. A draft never overwrites an entry. It becomes a new entry or a variation of an existing one. |
| Read | `vade <query>` prints a card with the goal, the commands, the flags and the gotchas. Agents get the same card over MCP, and scripts get JSON. |

## Supported agents

| Agent | Capture | Entries written by | Reads entries through | Set up with |
| --- | --- | --- | --- | --- |
| Claude Code | Hooks | The agent, then the model | MCP | `vade setup claude-code` |
| pi | Plugin | The agent, then the model | A skill | `vade setup pi` |
| Codex | Hooks | The model | MCP | `vade setup codex` |
| OpenCode | Plugin | The model | MCP | `vade setup opencode` |
| Cursor, Claude Desktop | Not yet | Not yet | MCP | `vade setup cursor`, `vade setup claude-desktop` |
| Any agent that runs commands through `$SHELL` | `vade wrap <agent>` | The model | MCP | `vade setup --print` |
| Anything else | `vade hook contract` | The model | MCP | `vade setup --print` |
| You, in zsh or bash | `vade shell-init` | `vade write` | `vade <query>` | `eval "$(vade shell-init zsh)"` |

`vade setup` shows each change and asks before making it. It backs up any shared config file it edits, and leaves alone a file it cannot parse. `--print` shows the same change so you can make it by hand. [Integrations](docs/integrations.md) covers each agent in detail, including which parts a real run has confirmed.

## Entries

Each entry is one Markdown file, filed under the tool it is about. This one lives at `~/.vade/kb/git/check-merge-conflicts.md`.

````markdown
---
id: git/check-merge-conflicts
tools: [git]
aliases: [will this branch merge cleanly, dry run a merge]
signatures: ["git:merge-tree:--name-only,--write-tree", git:merge-base]
verified: 2026-11-07
scope: global
tags: [git]
---
## Goal
Find out whether a branch merges cleanly into the current one, and which files would conflict, without touching the work tree.

## Commands
```sh
git merge-base HEAD refs/heads/<branch>
git merge-tree --write-tree --name-only HEAD refs/heads/<branch>
```

## Why these flags
`--write-tree` runs a real three-way merge in memory. It exits 0 for a clean merge and 1 when files conflict.

## Gotchas
- A clean result only means no textual conflicts. Build and run the tests after the real merge.
````

- `vade edit <id>` opens an entry in `$EDITOR`. No draft ever overwrites your edit.
- `vade sync` commits, pulls and pushes the base, so every machine has the same entries.
- `kb = "~/Notes/vade"` in `config.toml` puts the base inside an Obsidian vault or any notes folder.
- `vade init --project` gives a repository its own base in `.vade/kb`, which you commit with the code.

[The knowledge base](docs/knowledge-base.md) documents the format and the rules for each section.

## Privacy

Shell commands often hold secrets, so vade redacts them before it writes anything.

```console
$ vade sig 'curl -u admin:hunter2 -H "X-Api-Key: 7f3a9c1e5b2d4086af91c3e7d5b0284f" https://api.example.com/orders'
curl -u admin:<redacted> -H 'X-Api-Key: <redacted>' https://api.example.com/orders
  curl::-H,-u  curl -u admin:<redacted> -H 'X-Api-Key: <redacted>' https://api.example.com/orders
```

- vade removes known token formats, values after flags like `--password`, passwords in URLs, auth headers and long random-looking strings. It never logs a command that runs a password manager or credential helper.
- Every entry passes the same check before vade saves it. `vade sync` scans every outgoing commit and refuses to push text that looks secret.
- vade never commits the command log, `~/.vade/log.db`. A drafting model you configure sees parts of it, already redacted.
- API keys never show up in a process listing, because curl reads them from stdin.
- `vade redact --value` removes a leaked value from the log, the log files and every entry. If the base's git history still holds the value, vade prints the `git filter-repo` command that clears it.

[Redaction](docs/redaction.md) lists every rule.

## Commands

| Command | What it does |
| --- | --- |
| `vade` | Shows where you stand, and the command to run next |
| `vade <query>` | Prints the entry for a phrase, command, signature or id |
| `vade --full <query>` | Prints every section of the entry |
| `vade list [<tool>]` | Lists the entries, or those that involve a tool |
| `vade why '<command>'` | Explains each flag of a command |
| `vade new` | Lists the write queue, most unfamiliar first |
| `vade write` | Drafts entries for the top of the queue |
| `vade edit <id>` | Opens an entry in `$EDITOR` |
| `vade digest` | Prints this week's three picks |
| `vade quiz` | Asks about the entries that are due |
| `vade sync` | Commits, pulls and pushes the base |
| `vade setup <agent>` | Connects an agent |
| `vade doctor` | Checks every link of the capture chain |

`vade help` lists every command, and `vade <command> --help` shows one command's options. `eval "$(vade completion zsh)"` completes commands, entry ids and queued signatures. [Commands](docs/commands.md) has the full reference.

## FAQ

<details>
<summary><strong>Do I need an API key?</strong></summary>
<br>

No. Claude Code and pi write their own entries. For other agents, `model = "exec:claude -p"` drafts with an existing Claude Code login, and `openai:` with `model_url` reaches a local model through Ollama, llama.cpp or LM Studio.
</details>

<details>
<summary><strong>Will it slow my agent down?</strong></summary>
<br>

No. `vade hook` reads its input, hands the work to a background process and exits 0 at once, even when something fails. Problems go to `~/.vade/errors.log`, and `vade doctor` reports them.
</details>

<details>
<summary><strong>My agent isn't in the table. Can it still use vade?</strong></summary>
<br>

Yes. If the agent runs commands through `$SHELL`, start it with `vade wrap <agent>` and vade captures them. Any other agent's hooks can send each command to `vade hook contract` as one JSON object, as [the capture contract](docs/integrations.md#capture-contract) describes. In both cases, `vade setup --print` shows the MCP server to add so the agent can read the base.
</details>

<details>
<summary><strong>Where does my data live?</strong></summary>
<br>

vade keeps everything under `~/.vade`, or wherever `$VADE_HOME` points. `kb/` is the knowledge base, a git repository you can push anywhere, unless `kb` in `config.toml` puts it elsewhere. `log.db` holds the redacted command log, and you can delete it at any time. `config.toml` holds settings, and `authoring.log` and `errors.log` record what background work did.
</details>

<details>
<summary><strong>How do I pause it?</strong></summary>
<br>

Set `VADE_DISABLE=1`. Hooks and `vade-sh` then capture nothing and write no entries.
</details>

## Documentation

| Guide | Covers |
| --- | --- |
| [Commands](docs/commands.md) | Every command and flag, output rules, completion |
| [Integrations](docs/integrations.md) | Each agent's setup and payloads, `vade wrap`, the capture contract, `vade doctor` |
| [Authoring](docs/authoring.md) | How entries get drafted, ranked and accepted, and how a session resumes |
| [The knowledge base](docs/knowledge-base.md) | Layout, entry format, a base in your notes, editing, sync |
| [Reading the base](docs/lookup.md) | How a query is matched, the MCP server, JSON for scripts |
| [Living with vade](docs/daily-use.md) | The status screen, the digest and the quiz |
| [Signatures](docs/signatures.md) | How every spelling of a command becomes one signature |
| [Redaction](docs/redaction.md) | Every secret rule, and `vade redact` |
| [Configuration](docs/configuration.md) | Models, `config.toml`, environment variables |
| [Development](docs/development.md) | Build modes, checks and the source layout |

## Status

These parts of vade 1.0.1 are still missing or unconfirmed.

- Shell capture covers zsh and bash, not fish.
- The Cursor and Claude Desktop setups follow those agents' docs, and no real run has confirmed them yet.
- The Homebrew formula is tested on macOS, not yet on Linux.

## Contributing

Issues and pull requests are welcome. Run the checks before you open one.

```sh
make test                  # unit, fuzz-corpus and CLI tests under ASan and UBSan
make coverage              # must stay at or above 90% line coverage
make analyze format-check  # clang static analyzer and clang-format
```

vade is C11 with POSIX.1-2008, and SQLite is its only library. Tests never touch the network. When you teach vade about a tool, such as its subcommands or a flag that carries a secret, add a row to the tables in `src/sig.c` or `src/redact.c` and a test case. [Development](docs/development.md) maps the source tree.

## License

vade is released under the [MIT License](LICENSE).
