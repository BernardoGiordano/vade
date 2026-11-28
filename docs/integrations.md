# Integrations

Capture adapts to whatever an agent offers, and so does reading. Most agents read over MCP. pi refuses MCP by design, so it reads through a skill that calls `vade`.

| Source | Capture | Authoring | Reading |
| --- | --- | --- | --- |
| Claude Code | `PostToolUse` and `PostToolUseFailure` hooks on `Bash` | `SessionEnd` hook | `vade mcp` |
| Codex | `PostToolUse` hook on `Bash` | `SessionEnd` hook, drafting model only | `vade mcp` |
| pi | Plugin on `tool_result` for `bash` | Plugin on `session_shutdown` | A skill that calls `vade` |
| OpenCode | Plugin on `tool.execute.after` for `bash` | Plugin on `dispose`, drafting model only | `vade mcp` |
| Claude Desktop, Cursor | None yet | None yet | `vade mcp`, merged into their MCP file |
| Agents without hooks | `vade wrap`, if they read `$SHELL` | When `vade wrap` sees them exit, drafting model only | `vade mcp` |
| Anything else | `vade hook contract`, which the integration calls itself | `vade hook contract` on a `session_end` event, drafting model only | `vade mcp` |
| Your shell | `vade shell-init zsh\|bash` | `vade write` | `vade <query>` |

Each agent with hooks is one row of the table in `src/harness.c`. A row holds the agent's event names, its shell tool, where a payload keeps the command, working directory and session id, its exit rule, and where its hook files live. `vade hook`, `vade setup`, their usage and completion, `vade doctor` and bare `vade` all read the table, so a new harness is one row and any text it installs.

A reader is a row with no hooks. It names only the file where its agent keeps MCP servers, the JSON path to vade's server there, and any `type` the server needs, so a new client that speaks MCP is one row. `vade hook` and its completion leave readers out, `vade wrap` starts them, and bare `vade` does not suggest them.

`src/install.c` owns what vade puts in an agent's configuration. A row either merges vade's hooks into a JSON file it shares, or keeps a plugin in a file vade owns. It registers an MCP server with the agent's own command, gets a skill file, or has vade's server merged into a JSON file it shares. `vade setup` plans and writes through that module and `vade doctor` reads through it, so the two agree on what a file holds.

`vade hook` always exits 0 and returns at once. It reads its input, hands the work to a detached process and leaves problems in `errors.log`, so a vade failure never blocks, slows or confuses the agent. [`vade doctor`](#checking-the-chain) reads those problems back.

## Claude Code

`vade setup claude-code` adds vade's hooks to `~/.claude/settings.json`, or to `$CLAUDE_CONFIG_DIR/settings.json`, with the absolute path of the running vade. It shows what it will change and asks first. `--yes` skips the question.

- It adds a hook to each event that has none and points a hook that runs another vade at this one. Everything else in the file stays, including a hook that names vade through a variable such as `$HOME`.
- It leaves alone a file that is not a JSON object, or whose `hooks` are not shaped the way Claude Code reads them, and says why.
- Before writing, it keeps the old file as `settings.json.vade-backup`. A symlinked file stays a symlink, and the file keeps its permissions.
- It then runs `claude mcp remove --scope user vade` and `claude mcp add --scope user vade -- <vade> mcp`, using the `claude` set in `config.toml`.
- Last, it runs the settings check of [`vade doctor`](#checking-the-chain) and exits 1 if the check fails.

Running it again changes nothing in a file that already runs this vade. `--print` shows the same hooks to merge by hand, one key a line. Packed tighter, they look like this.

```json
{
  "hooks": {
    "PostToolUse": [
      {"matcher": "Bash", "hooks": [{"type": "command", "command": "/usr/local/bin/vade hook claude-code"}]}
    ],
    "PostToolUseFailure": [
      {"matcher": "Bash", "hooks": [{"type": "command", "command": "/usr/local/bin/vade hook claude-code"}]}
    ],
    "SessionEnd": [
      {"hooks": [{"type": "command", "command": "/usr/local/bin/vade hook claude-code"}]}
    ]
  }
}
```

The MCP registration by hand is one command.

```sh
claude mcp add --scope user vade -- /usr/local/bin/vade mcp
```

A terminal can cut long lines as you copy them. A cut line leaves `settings.json` unparsable, and Claude Code then ignores the whole file. `vade setup claude-code --json > vade-hooks.json` writes the hooks to a file to merge from instead. Run `vade doctor` after merging by hand.

| Payload | Capture field |
| --- | --- |
| `tool_input.command` | `command` |
| `cwd` | `cwd` |
| `session_id` | `session_id` |
| `PostToolUse` | `exit_code` 0, omitted for `run_in_background` or an interrupted command |
| `PostToolUseFailure` `error` | `exit_code` from its `Exit code N` first line; omitted when interrupted or absent |

- `PostToolUse` fires only for commands that succeeded, and a nonzero exit fires `PostToolUseFailure`. Neither payload carries the exit code as a field.
- Other tools and events are ignored.

When a session ends, the `SessionEnd` hook authors what the session left undocumented, in four steps.

1. Collect the session's undocumented signatures that are [worth knowing](authoring.md#what-is-worth-knowing). With none left, vade stops here and resumes nothing.
2. Resume the session headless through its [recipe](authoring.md#resuming-a-session), with `VADE_DISABLE=1`. Claude has the whole conversation, so it knows the goal and what failed first. The request lists the entries that exist for the same tools, and a draft that varies one of them names it with `extends:`. Claude replies with entries, or `NONE`, and has no tools to run.
3. Hand each entry in the reply to the intake. An entry may claim only signatures from the request.
4. Draft what is left with the model, when `model` is set.

- `--no-agent` on the hook's command skips step 2, and `resume = false` in `config.toml` skips it for every agent.
- When the reply is `NONE` or every entry in it is usable, the signatures it left out count as declined. They leave the queue, so they cost no further resume and the model does not draft them. `vade write <signature>` still drafts one, and deleting `log.db` forgets them all.
- Inside a repository, each draft's `scope:` line picks the base. `scope: global` files it in the global base. Anything else files it in the project base, its own `.vade/kb` or, lacking one, its shelf, where `project_review` holds the commit, and it never joins a global entry. `vade write --session` routes the same way.
- The fork is never saved, so it does not appear among your sessions.
- The run sees up to 20 signatures and stops after 10 minutes.
- Each step reports to `authoring.log`. Text that came from the model is scrubbed first.
- Claude Code gives `SessionEnd` hooks 1.5 seconds. vade returns in milliseconds and authors in the background.

## Codex

`vade setup codex` adds vade's hooks to `$CODEX_HOME/hooks.json` or `~/.codex/hooks.json`, with the absolute path of the running vade, then runs `codex mcp remove vade` and `codex mcp add vade -- <vade> mcp`. It asks first and keeps the old file, as for [Claude Code](#claude-code). `--print` shows the same hooks to merge by hand, one key a line. Packed tighter, they look like this.

```json
{
  "hooks": {
    "PostToolUse": [
      {"matcher": "Bash", "hooks": [{"type": "command", "command": "/usr/local/bin/vade hook codex"}]}
    ],
    "SessionEnd": [
      {"hooks": [{"type": "command", "command": "/usr/local/bin/vade hook codex"}]}
    ]
  }
}
```

Codex skips a new or changed hook until you trust it, and ties that trust to the hook's hash. Run `/hooks` in Codex and trust both. Moving vade changes the command, so trust them again after that.

The MCP registration alone is one command.

```sh
codex mcp add vade -- /usr/local/bin/vade mcp
```

| Payload | Capture field |
| --- | --- |
| `tool_input.command` | `command` |
| `cwd` | `cwd` |
| `session_id` | `session_id` |

- `exit_code` is omitted. `PostToolUse` fires on a nonzero exit too, and `tool_response` holds only the command's output, so a success and a failure look the same.
- Other tools and events are ignored.
- A resumed Codex session [could still run tools and start MCP servers](authoring.md#resuming-a-session), so at session end vade goes straight to the drafting model, when `model` is set. `--no-agent` changes nothing here.
- Codex also fires `SessionEnd` after 30 idle minutes. A later end of the same session authors what it ran since.
- Codex gives `SessionEnd` hooks 1 second by default. vade returns in milliseconds and authors in the background.
- This mapping was checked against one real `codex exec` run of Codex 0.166, whose payloads are fixtures in `tests/test_harness.c`. That run bypassed hook trust, so the `/hooks` step and a session end from the interactive CLI have not been exercised.

## pi

`vade setup pi` writes two files under `$PI_CODING_AGENT_DIR` or `~/.pi/agent`, and runs nothing.

- `extensions/vade.ts`, a plugin that hands each `bash` result and session shutdown to `vade hook pi`.
- `skills/vade/SKILL.md`, a skill that tells pi to call `vade -- <query>`, because pi refuses MCP by design.

Both files are vade's own. Setup rewrites them with no backup, and leaves alone a file it did not write, saying so. `--print` shows both to save by hand, and `--json` refuses, because pi has no JSON to merge.

| Payload | Capture field |
| --- | --- |
| `input.command` | `command` |
| `cwd`, added by the plugin | `cwd` |
| `session_id`, added by the plugin | `session_id` |
| `isError` false | `exit_code` 0 |
| `isError` true, `content[0].text` | `exit_code` from its `Command exited with code N` last line; omitted for a timeout or an abort |

- The plugin skips other tools, and a shutdown whose reason is `reload`, because that session goes on.
- At session end vade [resumes the session](authoring.md#resuming-a-session), then drafts the rest with the model, when `model` is set. `vade setup` rewrites the plugin, so use `resume = false` in `config.toml` to skip the run.
- A new, resumed or forked session ends the old one. A later end of the same session authors what it ran since.
- This mapping was checked against real runs of pi 0.74.2 with a local provider that asked for the commands, so no model ran. Their payloads are fixtures in `tests/test_harness.c`. Those runs also show that pi loads the skill, but no model has followed it yet.

## OpenCode

`vade setup opencode` writes one file and runs one command. It asks first.

- `plugins/vade.ts` is a plugin that hands each `bash` result and session end to `vade hook opencode`. It goes in `$OPENCODE_CONFIG_DIR`, else `$XDG_CONFIG_HOME/opencode`, else `~/.config/opencode`.
- `opencode mcp add vade -- <vade> mcp` writes `mcp.vade` to OpenCode's global config and keeps the file's comments.

The plugin file is vade's own. Setup rewrites it with no backup, and leaves alone a file it did not write, saying so. `--print` shows the steps to do by hand, and `--json` refuses, because OpenCode has no JSON to merge.

OpenCode 1.19.5 has no `mcp remove`, and `mcp add` replaces an entry of the same name, so setup runs only the add. To remove the server, delete `mcp.vade` from the config. The registration alone is one command.

```sh
opencode mcp add vade -- /usr/local/bin/vade mcp
```

| Payload | Capture field |
| --- | --- |
| `args.command` | `command` |
| `cwd`, added by the plugin from `args.workdir` | `cwd` |
| `sessionID` | `session_id` |
| `metadata.exit` | `exit_code`; omitted when null, as for a timeout or an abort |

- The plugin skips other tools, and leaves out the command's output.
- OpenCode has no session-end event. `session.idle` fires after every prompt, and `session.deleted` fires only when someone deletes a session, never at a normal exit, so vade uses neither.
- The plugin's `dispose` hook fires when OpenCode exits, so the plugin ends each session that ran commands in that process. In real runs it fired when `opencode run` finished, and in the TUI on `/exit`, Ctrl+C, SIGTERM and a closed terminal.
- `opencode serve` outlives its clients, so its sessions end only when its instances reload, as `POST /global/dispose` does. Stopping it with SIGTERM sends no end, and neither does killing any OpenCode. Run `vade write --session <id>` for those sessions.
- A reload can end a session early. A later end of the same session authors what it ran since.
- A resumed OpenCode session [could still run tools, start MCP servers and save a session](authoring.md#resuming-a-session), so at session end vade goes straight to the drafting model, when `model` is set. `--no-agent` changes nothing here.
- OpenCode honors `$SHELL`, so `SHELL=vade-sh` logs each command twice, once from the plugin with its exit code and once from the shim. Use the plugin alone, which is why `vade wrap` refuses OpenCode. A `shell` key in OpenCode's config overrides `$SHELL`, which also stops the second row.
- OpenCode reads plugins from `~/.config/opencode` and `$OPENCODE_CONFIG_DIR` alike, so a plugin left in both logs each command twice.
- `opencode --pure` skips plugins, so its commands are not captured.
- This mapping was checked against real runs of OpenCode 1.19.5 in a temporary config directory, with a local provider that asked for the commands, so no model ran. Their payloads are fixtures in `tests/test_harness.c`. An abort's null exit comes from OpenCode's source and was not run, and a session end with several sessions was run only through `opencode serve`.
- The docs at opencode.ai describe a newer plugin API, `Plugin.define` from `@opencode/plugin`, that ignores the `server()` export this plugin uses, and they move servers to `mcp.servers`. OpenCode 1.19.5 does neither. A version that drops the older API would stop this plugin without an error, and `vade doctor` could only show that OpenCode's captures stopped.

## Claude Desktop and Cursor

`vade setup claude-desktop` and `vade setup cursor` each merge one server into a file the agent shares, and run nothing. They ask first.

| Agent | File | Server |
| --- | --- | --- |
| Claude Desktop | `~/Library/Application Support/Claude/claude_desktop_config.json` on macOS, `$XDG_CONFIG_HOME/Claude` or `~/.config/Claude` on Linux | `mcpServers.vade`: `command` and `args` |
| Cursor | `~/.cursor/mcp.json` | `mcpServers.vade`: `type` `stdio`, `command` and `args` |

- Setup keeps every other key, saves the old file as `<file>.vade-backup`, and keeps its permissions and a symlink.
- A server called `vade` that runs this vade's `mcp` stays, extra arguments and all. Any other server called `vade` is replaced.
- A file that is not strict JSON stays as it is, and setup says where it stopped parsing. `--print` shows the server to add by hand.
- Claude Desktop reads its servers only as it starts, so setup says to quit and reopen it.
- Cursor's docs list `type` as required for a stdio server, though their examples leave it out, so vade writes it.
- Neither has hooks in vade yet, so their commands are not captured. A row grows hooks once a real run shows its payloads.
- `vade mcp` finds the project base in the directory the agent starts it in, and neither agent's docs say which directory that is. Add `"--project", "<dir>"` to `args` to name one.
- Each file, key and entry shape comes from the agent's own docs, read on 2026-11-15. No real run has confirmed them yet.

For a client with no row, `vade setup --print` shows the server to add, and `vade setup --json` prints it alone.

```json
{
  "mcpServers": {
    "vade": {
      "command": "/usr/local/bin/vade",
      "args": ["mcp"]
    }
  }
}
```

Most clients keep their servers under `mcpServers`. VS Code's `mcp.json` names the map `servers`, and Zed's settings name it `context_servers`, so check each client's docs.

## Your shell

```sh
eval "$(vade shell-init zsh)"     # in ~/.zshrc
eval "$(vade shell-init bash)"    # in ~/.bashrc
```

Commands you type are logged with agent `user`, their exit status and the directory they started in.

- In zsh, `preexec` keeps the line as typed and `precmd` sends it. A line that starts with a space is skipped.
- In bash, `PROMPT_COMMAND` sends the newest history entry when its number changes. A command that history skips, through `ignorespace` or `ignoredups`, is skipped too. The snippet works with bash 3.2.
- The snippet calls vade by absolute path and discards its output, so a missing binary never disturbs the prompt.

## Agents without hooks

```sh
vade wrap my-agent --some-flag
vade wrap --agent my-agent ./bin/my-agent-wrapper
```

`vade wrap` starts the program on your terminal with these variables set, and waits for it.

| Variable | Value |
| --- | --- |
| `SHELL` | `vade-sh`, found beside this vade, else on `PATH` |
| `VADE_SHELL` | Your `$SHELL`, unless you set `VADE_SHELL` yourself |
| `VADE_AGENT` | `--agent`, else the program's name |
| `VADE_SESSION` | A new id, `wrap-<ms>-<pid>` |

When the program exits, `vade wrap` exits with its status at once, and a detached process drafts what the session left undocumented with the configured `model`, as [`vade hook`](#integrations) does. The results go to `authoring.log`. With no model set, the commands stay in the queue for `vade write`. No row describes the agent, so vade never resumes its session.

- Capture needs an agent that runs commands through `$SHELL`. Codex, pi and dsh do not, so their commands never reach `vade-sh`. Codex and pi have hooks instead. A `vade wrap` that captures nothing says so as the agent exits, and `vade doctor` warns about it for 7 days or until the agent's next wrap. An agent that ran no commands at all gets the same warning.
- `vade wrap` refuses an agent whose row has hooks, by program name, by the binary set for it in `config.toml`, or by `--agent`, and points at `vade setup`. Such an agent captures through its hooks, and one that also reads `$SHELL`, as OpenCode does, would log each command twice. A wrapper script under another name gets past this check, so wrap only agents without hooks.
- The shim sees the command but not its exit code, so these captures have none.
- Interrupts go to the agent, which decides what they mean. SIGTERM and SIGHUP sent to `vade wrap` go on to the agent, so the session still ends and authors, even after a closed terminal. SIGKILL ends `vade wrap` alone, so no authoring runs. `vade write --session <id>` covers that session, and `log.db` holds the id.
- `VADE_DISABLE=1` starts the agent with nothing captured and nothing authored.
- The word test means `vade wrap <typo>` is a lookup rather than an error. `vade wrap -- <program>` always starts it, and reports a program it cannot start with status 127.

Setting the variables yourself still works, as `SHELL=vade-sh VADE_SHELL=/bin/zsh VADE_AGENT=my-agent my-agent`, but nothing then authors when it exits.

## Capture contract

Adapters send one JSON object to `vade capture` on stdin. Only `command` is required.

| Field | Type | Notes |
| --- | --- | --- |
| `command` | string | The command line, unexpanded |
| `cwd` | string | Working directory |
| `exit_code` | integer | Omitted when the adapter cannot see it |
| `timestamp` | number | Unix seconds; defaults to now |
| `agent` | string | Defaults to `unknown`; harnesses send their row's name, such as `claude-code` or `codex`, your shell sends `user`, and the shim sends `VADE_AGENT` |
| `session_id` | string | Agent session |

`vade hook contract` takes the same object on stdin and gives it a hook's manners, so it detaches, exits 0 whatever happens and leaves problems in `errors.log`. It reads one more field, `event`, so an integration can also end a session.

| `event` | What the object is |
| --- | --- |
| absent, `null` or `command` | A capture, with the fields above |
| `session_end` | A finished session to author, named by its `session_id` and authored in its `cwd` |

Any other value is a mistake, and goes to `errors.log` rather than to the log, so an integration filters its own events before it forwards them.

An integration that has no row in `src/harness.c` reaches vade this way, whether it is a plugin, a `jq` line in another agent's hook, or a harness vade does not know yet. No row describes the agent, so the drafting model writes the entries and vade resumes nothing.

```sh
printf '%s' '{"command":"tar -czf out.tgz src","cwd":"/src","exit_code":0,"agent":"goose","session_id":"g1"}' | vade hook contract
printf '%s' '{"event":"session_end","session_id":"g1","cwd":"/src"}' | vade hook contract
```

## Checking the chain

`vade doctor` reads each link that capture and authoring depend on, and prints one line per finding: `ok`, `warn` or `fail`, the link, and what it found.

| Link | What it reads | Fails when |
| --- | --- | --- |
| `settings` | Each harness found. Claude Code: `$CLAUDE_CONFIG_DIR/settings.json` or `~/.claude/settings.json`, then `.claude/settings.json` and `.claude/settings.local.json` here. Codex: `$CODEX_HOME/hooks.json` or `~/.codex/hooks.json`, then `.codex/hooks.json` here. pi: `$PI_CODING_AGENT_DIR/extensions/vade.ts` or `~/.pi/agent/extensions/vade.ts`. OpenCode: `plugins/vade.ts` under `$OPENCODE_CONFIG_DIR`, `$XDG_CONFIG_HOME/opencode` or `~/.config/opencode` | A file is not valid JSON or sets `disableAllHooks`, a hook names a missing program, a harness lacks its `PostToolUse` hook while nothing else captures, or no harness is found and nothing is captured |
| `mcp` | Each hooked harness's MCP registration, and the server called `vade` in each reader's MCP file | A hooked harness has no vade server, or a reader's server names no command, runs a missing program or does not run `vade mcp` |
| `captures` | `log.db`: captures per agent and the latest, and each agent's last `vade wrap` | `log.db` cannot be read |
| `base` | The global base, whether vade commits it where it sits, and the project base here | Neither exists, or `config.toml` cannot say where the global base is |
| `config` | `config.toml` and its model | It does not parse |
| `resume` | Each hooked harness's recipe, its promises and the model that drafts otherwise | Never |
| `session` | The last block of `authoring.log` | It cannot be read |
| `errors` | `errors.log` from the last 7 days | It cannot be read |

- A reader says nothing until its MCP file holds a server called `vade`, so an agent you do not use with vade stays quiet. A file doctor cannot parse earns a warning only when it mentions `"vade"`. Right after `vade setup`, a missing server fails.
- A JSON error names its line and column. A string left open at a newline counts as the error, because that is what a line cut short as it was copied leaves.
- A harness counts as found when its home directory or one of its project files exists. A harness not found says nothing.
- A missing hook is a failure only when nothing else captures. Another harness with a hook on a command event, or another agent's captures in `log.db`, make it a warning. Your own shell does not count, because its captures say nothing about the agent.
- A vade hook command is one whose words, past any `NAME=value` assignments, read `<program> hook <harness>`. Hooks on a command event count only when their matcher selects the harness's shell tool, `Bash` for Claude Code and Codex.
- The plugin of pi or OpenCode counts as a hook on each of its row's events, through the program it names. A file vade did not write counts as no hook.
- Codex keeps hook trust in its `config.toml` as a hash vade cannot recompute, so doctor does not read it. It warns and points at `/hooks` until a Codex command reaches vade after `hooks.json` last changed. That capture proves the `PostToolUse` hook ran, and nothing proves the `SessionEnd` hook.
- Doctor reads `hooks.json`, not hooks written inline in Codex's `config.toml`.
- Warnings cover a hook that runs another vade binary, a harness without hooks while something else captures, a Codex hook not yet proven trusted, a plugin whose text differs from what this vade writes, a missing `PostToolUseFailure` or `SessionEnd` hook, a harness that cannot resume or is told not to while no model is set, `VADE_DISABLE` set where it runs, an empty log, a `vade wrap` in the last 7 days that captured nothing, a session end that reported a problem, and recent errors.
- It exits 1 when any line fails, else 0.
- It writes nothing. `log.db` opens read-only, and a missing file is a finding.

`vade new` uses the same log to tell an empty log from a fully documented one.
