# Living with vade

Nothing here interrupts you. Every command below runs when you ask, on a schedule you set, or when you open a shell, and none of them calls a model.

## Where you stand

`vade` alone prints one line for each part, then the command to run next.

```
capture  20 commands, 2 of them yours, the last on 2026-11-07 14:02
base     13 entries
queue    11 to write, the first curl -fsSL https://example.com
digest   2026-W45 is ready
quiz     2 entries due
  vade digest  this week's picks
  vade help  lists every command
```

| Line | Read from |
| --- | --- |
| `capture` | `log.db`'s captures, and `vade doctor`'s verdict on the whole chain, which colours the line and is named when it warns or fails |
| `base` | The global base, and the project base here |
| `queue` | The write queue, as `vade new` ranks it |
| `digest` | This week's picks, as `vade digest` would choose them |
| `quiz` | The entries `vade quiz` would ask about |

- The next step is the first that applies: `vade init` with no base, `vade setup <harness>` with nothing captured and a harness found without hooks, `vade doctor` when it finds a failure, then `vade digest`, `vade quiz`, and `vade write` (or `vade new` without a model) while the queue holds anything.
- With no base and nothing captured, it prints the commands that start vade on this machine instead: `vade init`, then `vade setup <harness>` for the first harness without hooks, or `vade shell-init zsh|bash` when it finds no harness. When every harness it finds has its hooks, it prints `vade init` alone.
- It writes nothing. `log.db` opens read-only, and looking at the digest does not pin the week's picks.

## Digest

`vade digest` prints up to three operations, each with the flag that carries the meaning and two sentences of why, taken from the entry.

```markdown
# vade digest 2026-W45

One operation agents ran lately that vade has not seen you run.
`vade --full <id>` prints the whole entry.

## git/merge-branch

- Command: `git merge --no-ff dev`, run 2 times
- Flag: `--no-ff`
- Why: `--no-ff` forces a merge commit even when a fast-forward is possible, so the branch stays visible in `git log --graph`. Without it the feature looks like it was committed straight onto main.
```

| Rule | Effect |
| --- | --- |
| Window | Captures from the last 7 days that did not fail, from any agent but `user` |
| Needs an entry | The exact signature must be listed; the rest belongs to `vade new` |
| Skips what you know | A command and flags you ran yourself, without failing, at any time |
| Skips everyday commands | `git status`, `ls -la` and the like |
| Ranks by worth | New commands, then new flags, as in [What is worth knowing](authoring.md#what-is-worth-knowing); an entry's runs add up across its signatures |
| Never repeats | An entry appears in one digest only; `vade quiz` handles retention |
| Pinned per week | The first digest of an ISO week fixes its picks in `log.db` |

- The flag is the first one the Why these flags section names that the signature lists, else the section's first. An entry with no flag to name shows its Goal instead.
- A spelling counts for every flag it canonicalizes to, so `-xzf` counts for `tar::-f,-x,-z` and prints as `-xzf`.
- A flag inside a longer command, like the `--graph` in `` `git log --graph` ``, counts only when the signature lists it.
- A week with no picks stores nothing, so a later run that week can still find some.

The digest reaches you in the ways you configure. `digest_file` receives the text whenever it prints. Its strftime patterns take the current time, so `digest_file = "~/Notes/digests/%G-W%V.md"` keeps each week's digest as a note. The folder must exist, and a literal `%` is written `%%`. Keep that folder out of the base, which would read each digest as a broken entry. `digest_shell = true` adds a line to `vade shell-init` that runs `vade digest --once` in the first interactive shell of the week. A cron line works too.

```sh
0 9 * * 1  vade digest --once > /dev/null    # with digest_file set
```

## Quiz

`vade quiz` asks about up to three entries, with the answer folded until you press Enter. Then it asks whether you knew it, and your answer sets when the entry comes back. `q` stops.

| Your last answer | Asked again |
| --- | --- |
| None yet | 7 days after you last read the entry or, if you never have, after its `verified` date |
| No | 3 days after it |
| Yes, k times in a row | 7 days doubled k times after the last one: 14, 28, 56, and at most 180 |

- Reading an entry restarts its wait, so an entry you just looked up is not asked about. `vade <query>`, `vade why`, the digest and a quiz answer all count as reading. An agent reading over MCP does not.
- The most overdue come first. With nothing due, the quiz says when the next question comes.
- It asks what the first flag in Why these flags does. An entry with no flag asks how you would reach its Goal, and answers with its Commands.
- An answer other than y, n or q records nothing, but the entry still counts as read.
- Without a terminal the answers follow the questions at once.
- The schedule lives in `log.db`, so deleting the log starts it over.
