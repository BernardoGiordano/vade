# Development

## Build

Building vade needs a C11 compiler, make and SQLite 3.37 or newer. At run time it needs git for the knowledge base and curl for API models.

```sh
make                          # build/release/vade and build/release/vade-sh
make STATIC_SQLITE=1          # link SQLite statically (Homebrew sqlite on macOS)
make install PREFIX=~/.local
```

## Checks

| Target | What it does |
| --- | --- |
| `make test` | Unit tests, fuzz corpus replay and CLI tests under ASan + UBSan |
| `make coverage` | LLVM source-based coverage; fails below `COV_MIN` (90%) line coverage |
| `make fuzz` | libFuzzer run of the analyzer; needs LLVM clang with libFuzzer |
| `make analyze` | Clang static analyzer, warnings as errors |
| `make tidy` | clang-tidy |
| `make format` | clang-format in place; `format-check` only checks |

`MODE=release|debug|san|cov|fuzz` picks a build directory under `build/`. `WERROR=1` turns warnings into errors. Tests need git but no network, because their models are `exec:` scripts or a fake curl.

## Layout

| Path | Contents |
| --- | --- |
| `src/lex.c` | Shell tokenizer with byte spans |
| `src/sig.c` | Signatures, subcommand tables, wrapper unwrapping, everyday commands |
| `src/redact.c` | The one secret check, with its tool tables and rules for capture, entries and sync |
| `src/analyze.c` | Parse, redact, sign and render one command line |
| `src/logdb.c` | `log.db` schema, inserts, write queue and what authoring learned about it, drafting context, digest picks, what you read, rewriting stored text |
| `src/capture.c` | JSON contract and the capture entry point |
| `src/shim.c` | `vade-sh` argument handling and detached capture, and what `vade wrap` sets for it |
| `src/harness.c` | The harness table with each row's resume recipe, and the one mapping from a row and a payload to a capture or a session end |
| `src/hook.c` | The shell adapter, the contract adapter and session-end authoring |
| `src/mcp.c` | The MCP server |
| `src/worth.c` | What is worth knowing, for the queue, session end and the digest |
| `src/digest.c` | Weekly picks, what the digest says of each, and their text |
| `src/quiz.c` | The schedule your answers set, which entries are due, and their questions |
| `src/sync.c` | Fetch, rebase, the outgoing secret scan of files and messages, push |
| `src/complete.c` | Shell completion scripts |
| `src/toml.c`, `src/config.c` | The TOML subset and `config.toml` |
| `src/entry.c` | Entry parsing, validation, editing, scrubbing, flag notes, variations |
| `src/card.c` | What a reader sees of an entry: the card for a query, the flag notes for `why`, every section |
| `src/data.c` | What a script reads: lookup, the entry list, the queue and the digest as JSON |
| `src/term.c` | How vade talks to a person: terminal or pipe, colour, Markdown, tables, hints, the pager |
| `src/kb.c` | Entry files, `index.tsv`, git, project discovery, shelves, the write lock |
| `src/lookup.c` | What a query is, and three-tier lookup |
| `src/proc.c` | Child processes with input, output capture and a timeout; detached work |
| `src/draft.c` | The model transports, exec and curl |
| `src/author.c` | The authoring pipeline, prompts, the one intake for every draft, the sync sweep, redacting entries |
| `src/cli.c` | `vade` subcommands |
| `tests/` | Unit suites, CLI script, fuzz target and corpus |
