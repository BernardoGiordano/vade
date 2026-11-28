# Reading the base

A person reads with `vade <query>`, an agent over MCP, and a script as JSON. All three ask `lookup_query` what a query finds.

## Lookup

Lookup decides what a query is before it matches anything.

| Query | Reads as | Example |
| --- | --- | --- |
| Shell syntax or a flag, an id, a signature | A command or a name | `tar -xzf a`, `git/rebase-onto`, `git:merge` |
| Plain words a tool's grammar claims, such as a subcommand or bare flags an entry lists | A command | `git merge topic`, `tar czf a` |
| Any other plain words | A phrase | `find empty directories` |

A command starts at tier 1. A phrase starts at tier 2 and reaches tier 1 last, on the tool's coarse signature alone.

| Tier | Test | Cost |
| --- | --- | --- |
| 1 | The query is a command, signature or id an entry lists | Free |
| 2 | The query and an alias contain one another as whole words | One index scan |
| 3 | The query's words appear in an entry's id, aliases, Goal, Commands or Variations | Reads the entries |

- A tier-1 command matches its fine signature first, then its coarse one.
- Flags on a tool the base knows stop at tier 1, because loose text would mislead.
- A hit prints a card, not the file. It opens with the entry's id, the goal, the commands that fit the query and what Why these flags says about their flags. Then come the gotchas, and a quoted note giving the entry's scope and the date it was last verified closes it. Gotchas that say only `None.` are left out. A variation that fits the query's flags better than Commands, or holds more of a phrase's words, stands in for the goal and the commands. `vade why` prints the commands and their flag notes alone.
- A hit that covers only part of the query opens with a line saying so, such as `No entry covers 'tar -xzf a' exactly; this only matches on tar.`
- A miss whose first word is one typo from a tool the base knows suggests it, when the corrected query finds something, as in `No entry matches 'tshrak -r x'. Did you mean tshark?`
- One word in an alias or a query answers only for itself. Containment at tier 2 needs two content words on the shorter side.
- Naming the tool is no evidence at tier 3 while the query says more. A query that opens with a known tool reads that tool's entries first, and a command reads only those.
- A tier-3 hit that holds every query word in exactly one entry, with three or more words beyond the entry's tools, appends the query to that entry's aliases, so the phrasing matches at tier 2 next time.
- Project entries shadow global entries with the same id.

## MCP server

`vade mcp` serves the knowledge base read-only over stdio, one JSON-RPC message per line.

| Tool | Arguments | Returns |
| --- | --- | --- |
| `vade_lookup` | `query`: a command, signature, id or phrase; `full`, optional | The card the CLI prints for each hit, every section with `full`, or the ids of several matches |
| `vade_list` | `tool`, optional | Ids and aliases of the entries that involve the tool, or of all entries |

- It speaks the stateless `2026-07-28` revision, with `server/discover` and `_meta` on every request, and the `initialize` handshake of `2025-11-25`, `2025-06-18`, `2025-03-26` and `2024-11-05`.
- It reads the project base named by `--project DIR`, else `$CLAUDE_PROJECT_DIR`, else the working directory. An agent that starts servers outside the project needs `--project` in its server's `args`.
- Every call reloads the index, so edits show up without a restart. Lookups never add aliases.
- A hit that covers only part of the query opens with a line saying what it matched on.

## Scripts

A launcher, a picker or an editor extension reads vade as JSON, so it needs no row and no change to vade. Each of these prints one object on one line.

| Command | Prints |
| --- | --- |
| `vade --json <query>` | `query`, `tier` (`signature`, `alias`, `text` or `none`), `several`, `note`, `suggest` and `hits` |
| `vade list --json [<tool>]` | `entries`; with `--recent`, newest first, each with `added_ms` |
| `vade new --json` | `total` and `queue`, each row with `signature`, `tool`, `example`, `count`, `last_ms`, `failed` and `reason` |
| `vade digest --json` | `week` and `picks`, each with `signature`, `example`, `runs`, `flag`, `why` and `goal` |

An entry is the same object in every read, and a hit or a pick adds its own keys to it.

```json
{"id": "git/merge-branch", "scope": "global", "project": false,
 "path": "/home/you/.vade/kb/git/merge-branch.md", "tools": ["git"],
 "aliases": ["merge two branches"], "signatures": ["git:merge", "git:merge:--no-ff"]}
```

- A hit adds `exact`, `fine` and `card`, the Markdown the CLI prints for it. When `several` is true the hits are alternatives and `card` is null, so look one up by its `id`.
- `path` is the entry's Markdown file, for a script that wants every section.
- A miss exits 1 and still prints the object, with `hits` empty and `suggest` holding the query one typo away, when there is one.
- Times are milliseconds since the epoch, and a value a read does not have is null.
- A JSON read counts as a lookup, as an agent's does. It never moves `vade quiz`, never adds an alias and never writes `digest_file`.
- `vade digest --once --json` prints nothing after the first time, as `--once` does without it.

A picker over every entry takes one line.

```sh
vade list --json | jq -r '.entries[] | "\(.id)\t\(.aliases | join("; "))"' | fzf | cut -f1 | xargs vade
```
