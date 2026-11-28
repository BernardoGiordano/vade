# Signatures

One operation has one signature, however it is spelled. `vade sig '<command>'` prints what a capture produces.

## Coarse and fine

| Command | Coarse | Fine |
| --- | --- | --- |
| `git merge --no-ff main` | `git:merge` | `git:merge:--no-ff` |
| `tshark -r cap.pcap -Y 'http.host'` | `tshark` | `tshark::-Y,-r` |
| `docker compose up -d --build` | `docker:compose-up` | `docker:compose-up:--build,-d` |
| `sudo -u bob git pull --rebase` | `git:pull` | `git:pull:--rebase` |
| `bash -lc 'npm test'` | `npm:test` | `npm:test` |

- Wrappers (`sudo`, `env`, `nohup`, `time`) are transparent.
- Runners (`xargs`, `timeout`, `uv run`) record themselves and the command they run.
- Scripts in `sh -c`, `eval`, `ssh host '...'` and `watch` are analyzed recursively.
- Subcommand knowledge lives in the `specs` table in `src/sig.c`, and everyday commands in its `everyday` table.

## Spellings

| Spellings | Signature | Rule |
| --- | --- | --- |
| `ls -la`, `ls -al`, `ls -l -a` | `ls::-a,-l` | Bundled letters split, and flags sort |
| `tar -xzf a`, `tar xzf a` | `tar::-f,-x,-z` | `tar` and `ps` bundles work without the dash |
| `find . -name x`, `go test -run x` | `find::-name`, `go:test:-run` | Tools with single-dash names keep them whole |
| `head -5`, `head -n 20` | `head::-n` | A count folds into the flag that also spells it |
| `git -C /x --no-pager status` | `git:status` | Global options before the subcommand do not count |
| `kubectl get pods -n prod` | `kubectl:get` | Neither do `aws`, `az`, `gcloud`, `gh`, `helm` and `kubectl` global options after it |
| `rtk git status`, `sudo git status` | `git:status` | A runner signs the command it runs |
| `find . -exec grep -l x {} \;` | `find::-exec`, `grep::-l` | A command run through `-exec` gets its own signature |

- The tables at the top of `src/sig.c` hold this knowledge per tool.
- A signature an entry lists must match this form exactly. `tar::-xzf` spells `tar -xzf`, which signs as `tar::-f,-x,-z`, so `vade add` refuses it and names the right form.
- A single-dash name that only its value keeps whole, as in `foo -std=c11`, spells as a bundle, so it cannot be typed by hand. Leave `signatures` out and `vade add` reads it from the command.
- Long and short names of one option stay separate, so `ls --all` signs as `ls::--all`.
- Letters glued to a flag read as a bundle unless punctuation follows, so `git commit -mfoo` signs as `git:commit:-f,-m,-o`.
