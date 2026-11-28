# Configuration

## Models

| `model` | Transport | Key |
| --- | --- | --- |
| `anthropic:<model>` | curl to the Messages API | `$ANTHROPIC_API_KEY` |
| `openai:<model>` | curl to chat completions; set `model_url` for Ollama, llama.cpp or LM Studio | `$OPENAI_API_KEY`, optional |
| `exec:<command>` | `sh -c <command>`, prompt on stdin, entry on stdout | none |

- curl reads the request, key included, from its stdin (`curl -K -`), so the key never appears in a process listing.
- `exec:claude -p` drafts with an existing Claude Code login.

## config.toml

| Key | Default | Purpose |
| --- | --- | --- |
| `model` | unset | Drafting model, as above |
| `model_url` | provider default | Endpoint override |
| `model_key_env` | `ANTHROPIC_API_KEY` or `OPENAI_API_KEY` | Variable that holds the key |
| `model_max_tokens` | `8192` | Reply limit for API models |
| `model_timeout` | `120` | Seconds per model call |
| `curl` | `curl` | curl binary |
| `claude`, `codex`, `pi`, `opencode` | The key's own name | The program vade runs for that agent, to resume a session when it ends and to register its MCP server |
| `resume` | `true` | Resume a session when it ends, for an agent [that can do so safely](authoring.md#resuming-a-session) |
| `kb` | `$VADE_HOME/kb` | Absolute or `~/` path of the global base, as in [A base in your notes](knowledge-base.md#a-base-in-your-notes) |
| `review` | `false` | Write global entries without committing them |
| `project_review` | `true` | Write project entries without committing them |
| `digest_file` | unset | Absolute or `~/` path that also receives the digest; strftime patterns such as `%G-W%V` name one file a week |
| `digest_shell` | `false` | Print the digest in the first interactive shell of the week |

`vade init` writes the file with every key commented out. Unknown keys and wrong types are errors.

## Environment variables

| Variable | Default | Purpose |
| --- | --- | --- |
| `VADE_HOME` | `~/.vade` | Data directory: `log.db`, `kb/`, `config.toml` |
| `VADE_SHELL` | `/bin/bash` | Shell that `vade-sh` execs; `vade wrap` sets it to your `$SHELL` when it is unset |
| `VADE_AGENT` | `shim` | Agent name recorded by `vade-sh`; `vade wrap` sets it |
| `VADE_SESSION` | unset | Session id recorded by `vade-sh`; `vade wrap` sets it |
| `VADE_DISABLE` | unset | `1` makes `vade-sh` and `vade hook` skip capture and authoring, and silences `vade digest --once` |
| `NO_COLOR` | unset | Print to a terminal without colour |
| `PAGER` | `less` | Pager for text longer than the terminal; empty prints it directly. `LESS` defaults to `FRX` |
| `CLAUDE_PROJECT_DIR` | unset | Project whose knowledge base `vade mcp` reads; Claude Code sets it |
