# Redaction

`src/redact.c` holds the one secret check. Capture applies it before the log is written. Every entry passes it before it is stored, and `vade sync` checks every outgoing commit against it.

| Rule | What it removes |
| --- | --- |
| Denylist | The whole command, when it runs a password manager or credential helper |
| Names | Values of `*TOKEN*=`, `--password`, `--auth` and similar. `--author` and `--certificate-authority` are not secrets |
| Tools | `-pSECRET` on database clients, `curl -u user:pass`, `docker login -p`, `kubectl create secret --from-literal`, `aws configure set`, `npm config set`, `htpasswd -b` |
| Stdin | What `echo` or `printf` pipes into `sudo -S`, `docker login --password-stdin` and similar, and a here-string fed to one |
| Shapes | GitHub, GitLab, Slack, AWS, Stripe, OpenAI and Google tokens, JWTs, private keys |
| Structure | URL passwords, secret query parameters, `Authorization:`-style headers, `"key": "value"` pairs with a secret key |
| Entropy | Runs of 20 or more generated-looking characters with no path separator |
| Here-documents and comments | The whole body or comment |

A reference such as `$TOKEN`, `${TOKEN}` or `"$TOKEN"`, and a placeholder such as `<token>`, stays readable, because it names a secret without holding it.

In an entry, a Commands section, a fenced block or a backticked span is judged a command at a time, so the word after `--password` or `docker login` counts as a secret. Prose is judged a word at a time.

New tool knowledge goes in the `secret_args` and `stdin_secret` tables in `src/redact.c`, with a test case.

## vade redact

`vade redact` applies today's rules to every command in `log.db` and every entry file, which older rules may have let through. `vade redact --value` also removes literal values, read one a line on stdin, from `log.db`, `errors.log`, `authoring.log` and the entries. On a terminal it prompts and does not echo. A value given as an argument is refused, because shell history keeps arguments.

- `log.db` is rewritten in place, then vacuumed and its WAL truncated, so the old text leaves the files on disk. A value is removed from each command, and from the agent, session id and working directory each capture records. Signatures, entry ids and weeks hold no values and stay.
- Every text column of `log.db` is listed beside its schema in `src/logdb.c`. A log with a column that list lacks is refused whole, so a new column cannot keep a value unseen.
- Entry files are rewritten through `src/author.c`, valid or not, and committed unless review is on for that base.
- vade never rewrites git history. When a base's history still holds a value, `vade redact --value` says so and prints the `git filter-repo --replace-text` command to run. Rotate the secret either way.
