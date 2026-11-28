# The knowledge base

## Layout

```
~/.vade/
  kb/                          # a git repository; kb in config.toml moves it
    git/merge-branch.md        # one entry per operation, filed under its primary tool
    index.tsv                  # generated, committed
  log.db                       # never committed
  config.toml
  authoring.log                # what session-end authoring did
  errors.log                   # what detached captures could not do
  shelf/<repo key>/kb/         # a repository's project base until it gets its own
<project>/.vade/kb/            # optional; committed with the project
```

Project facts need no setup. Until `vade init --project` gives a repository its own
`.vade/kb`, they go on the repository's shelf, keyed by its git remote or, without one, its
path. `vade init --project` moves the shelf's entries into the `.vade/kb` it creates.
A shelf is never committed or synced, and nothing outside the repository can read it.

## A base in your notes

`kb` in `config.toml` puts the global base somewhere else, such as a folder in the vault you
already open. Set it before `vade init`.

```toml
kb = "~/Notes/vade"
```

Give the base a folder of its own, because vade reads every `<folder>/<name>.md` in it as an
entry. `vade init` accepts an empty folder. It runs `git init` there and writes a `.gitignore`
for `.obsidian/` and editor files, unless a larger repository already holds the folder.
Where the base sits decides who commits it.

| Where the base sits | Commits | `vade sync` |
| --- | --- | --- |
| Its own repository, as `vade init` makes it | vade commits each write, unless `review` is on | Pulls and pushes |
| Inside a larger repository, such as a vault under git | vade commits nothing; commit with the vault | Refused |
| Outside git, once you remove its `.git` | vade commits nothing | Refused |

`vade doctor` says which of these holds. A base older than its `.gitignore` gets one by hand,
or `vade sync` lists `.obsidian/` as a file that is not an entry.

## Entry format

An entry is plain Markdown, so Obsidian, GitHub, VS Code and any other Markdown tool show it as vade does.

````markdown
---
id: git/merge-branch
tools: [git]
aliases: [merge two branches, combine branches]
signatures: [git:merge, git:merge:--no-ff]
verified: 2026-11-06
scope: global
tags: [git]
---
## Goal
## Commands
```sh
git merge --no-ff <branch>
```
## Why these flags
## Gotchas
## Variations
### Squash the branch into one commit

```sh
git merge --squash <branch>
```
## See also
- [git/rebase-onto](../git/rebase-onto.md)
````

- `id` mirrors the path, and the first tool names the directory.
- `tags` holds every tool, for tools that browse by tag. A character a tag cannot hold becomes `-`, as in `http-server`, and a tag a person adds stays.
- Quote a signature that contains commas, as in `["tshark::-Y,-r"]`.
- `Gotchas` is a bullet list, one `- ` item per gotcha, and names at least one. `Why these flags` explains only a flag whose effect would surprise someone who knows the tool, and may say `None.`
- `See also` and `Variations` are optional sections. Enrichment appends to `Variations`.
- Commands sit in an `sh` fence. A variation has a `### <title>` heading, then an `sh` fence right under it that holds its commands, then its prose.
- `See also` lists entries in the same base, one `- ` item each, as links relative to the entry's directory. A bare id or a `[[wikilink]]` becomes such a link, and a link to an entry the base does not hold is refused.
- Every write stores this form. Reads still accept bare command lines and a variation headed by its command, which takes the first sentence of its prose as its title when stored.
- Frontmatter keys vade does not know survive every rewrite.
- `index.tsv` holds one line per entry: id, tools, aliases, signatures, tab-separated, with list items joined by `|`.

## Correcting the base

Entries get corrected as you learn more than the agent told you.

| Command | What it does |
| --- | --- |
| `vade list [<tool>]`, `vade list --recent [-n N]` | Every visible entry and its aliases, or those that involve a tool. With a project base, its entries come first under a title of their own |
| `vade edit <id>` | Opens a copy in `$VISUAL`, else `$EDITOR`, else `vi`. Saving hands it to the authoring intake |
| `vade skip <signature>...` | Takes queued signatures out of the queue, as an agent's decline at session end does |

- `vade list --recent` orders the entries by when each entered the base, newest first, and shows the newest ten. `-n N` shows N. An entry is dated by the commit that added its file, so editing or re-verifying it does not move it, and a clone keeps the dates it had. An entry no commit holds yet, as `review` leaves it, is dated by its file and comes first. Both bases share one order, with no titles.
- `vade edit` holds an edit to the rules a new entry meets: the four sections, valid frontmatter, secrets scrubbed, and no signature another entry lists. It sets `verified` to today, and commits unless `review` is on.
- An edit keeps the id. To rename an entry, add it under the new id and delete the old file, then run `vade sync`.
- A version that does not validate opens again when you answer `y`. Otherwise the copy stays where vade says, and the entry is unchanged.
- An entry that another writer changed while you edited it is left as they made it, and your copy stays.
- `vade skip` takes only signatures the queue holds. `vade write <signature>` still drafts one you skipped. Declines live in `log.db`, which is disposable.

## Sync

`vade sync` works on the global knowledge base. A project base travels with its project's repository. A shelf holds one repository's facts, is committed nowhere and is never synced.

1. Sweep. Every changed entry file is validated, scrubbed and rewritten in the stored form, `index.tsv` is rebuilt, and they are committed.
2. Fetch the branch's remote: its upstream, else `origin`, else the only remote.
3. Rebase onto it, with the write lock held. `index.tsv` merges by union, and vade rebuilds it afterwards, so two machines adding entries never conflict.
4. Scan every outgoing commit, each file it adds to and its message, for text that looks secret.
5. Push, setting the upstream on the first run.

| Situation | What happens |
| --- | --- |
| No remote | Commits stay local, and sync exits 0 |
| An invalid changed entry | Nothing is committed; the error names the file |
| A changed file that is not an entry | Left uncommitted and listed; commit it yourself |
| `review = true` | Changes stay uncommitted and listed; pull and push still run |
| The same entry changed on both sides | The rebase is aborted and nothing is pushed; resolve with `git pull --rebase` |
| Secret-looking text in an outgoing commit | Nothing is pushed; rewrite the commit, or `git push` yourself after a false alarm |
| The base sits inside a larger repository | Refused, so a push never carries your whole home directory; commit and push that repository yourself |

The outgoing scan judges each added line alone, with the rules entries pass. It catches token shapes, high-entropy words, `NAME=value` and `"key": "value"` pairs. It cannot see that a word follows `--password` in a Commands section, which only the sweep can, because the sweep reads the whole entry. Text the sweep already redacted, and references such as `$TOKEN`, never stop a push.

The union merge is set in the clone's `.git/info/attributes`, so it adds nothing to the repository.
