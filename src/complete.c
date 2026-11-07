#include "complete.h"

#include <ctype.h>
#include <string.h>

static const struct {
    const char *name;
    const char *words;   /* the arguments it takes that a shell can offer */
    const char *dynamic; /* what vade __complete adds; NULL for nothing */
} commands[] = {
    {"new", "-n --all", NULL},
    {"why", "--project", NULL},
    {"digest", "--once", NULL},
    {"quiz", "-n", NULL},
    {"init", "--project", NULL},
    {"write", "-n --all --session --project --dry-run", "sigs"},
    {"add", "--project", NULL},
    {"index", "", NULL},
    {"sync", "", NULL},
    {"redact", "--value", NULL},
    {"capture", "", NULL},
    {"sig", "", NULL},
    {"setup", "claude-code --yes --print --json", NULL},
    {"doctor", "", NULL},
    {"hook", "claude-code shell", NULL},
    {"shell-init", "zsh bash", NULL},
    {"completion", "zsh bash", NULL},
    {"mcp", "--project", NULL},
    {"help", "", NULL},
    {"version", "", NULL},
    {"--", "", "ids"},
};

/*
 * bash splits words at colons, so the word being completed comes from the raw
 * line, and each reply drops what bash will not replace. Candidates are never
 * passed through compgen -W, which would expand $(...) in a logged signature.
 */
static const char bash_script[] =
    "_vade() {\n"
    "  local line=${COMP_LINE:0:COMP_POINT} cur colon cmd= w\n"
    "  cur=${line##*[[:space:]]}\n"
    "  colon=${cur%\"${cur##*:}\"}\n"
    "  [ \"$COMP_CWORD\" -gt 1 ] && cmd=${COMP_WORDS[1]}\n"
    "  COMPREPLY=()\n"
    "  while IFS= read -r w; do\n"
    "    case $w in \"$cur\"*) COMPREPLY+=(\"${w#\"$colon\"}\") ;; esac\n"
    "  done < <(_vade_words \"$cmd\")\n"
    "}\n"
    "complete -o default -F _vade vade\n";

static const char zsh_script[] =
    "_vade() {\n"
    "  local -a cands\n"
    "  if (( CURRENT > 2 )); then\n"
    "    cands=(${(f)\"$(_vade_words $words[2])\"})\n"
    "  else\n"
    "    cands=(${(f)\"$(_vade_words '')\"})\n"
    "  fi\n"
    "  if (( $#cands )); then compadd -- $cands; else _files; fi\n"
    "}\n"
    "(( ${+functions[compdef]} )) || { autoload -Uz compinit && compinit; }\n"
    "compdef _vade vade\n";

static void put_words(struct buf *out, const char *vade)
{
    buf_puts(out, "_vade_words() {\n  case $1 in\n  '')\n    printf '%s\\n'");
    for (size_t k = 0; k < ARRAY_LEN(commands); k++)
        buf_printf(out, " %s", commands[k].name);
    buf_printf(out, "\n    %s __complete ids\n    ;;\n", vade);
    for (size_t k = 0; k < ARRAY_LEN(commands); k++) {
        if (!commands[k].words[0] && !commands[k].dynamic)
            continue;
        buf_printf(out, "  %s)\n", commands[k].name);
        if (commands[k].words[0])
            buf_printf(out, "    printf '%%s\\n' %s\n", commands[k].words);
        if (commands[k].dynamic)
            buf_printf(out, "    %s __complete %s\n", vade, commands[k].dynamic);
        buf_puts(out, "    ;;\n");
    }
    buf_puts(out, "  esac 2>/dev/null\n}\n");
}

int complete_script(const char *shell, const char *vade, struct buf *out)
{
    const char *script = strcmp(shell, "zsh") == 0    ? zsh_script
                         : strcmp(shell, "bash") == 0 ? bash_script
                                                      : NULL;
    if (!script)
        return -1;
    struct buf q = BUF_INIT;
    shell_quote(vade, &q);
    buf_printf(out,
               "# vade: complete subcommands, entry ids and signatures. Load with:\n"
               "#   eval \"$(vade completion %s)\"\n",
               shell);
    put_words(out, q.ptr);
    buf_puts(out, script);
    buf_free(&q);
    return 0;
}

int complete_word_ok(const char *word)
{
    if (!*word)
        return 0;
    for (const unsigned char *p = (const unsigned char *)word; *p; p++)
        if (isspace(*p) || iscntrl(*p))
            return 0;
    return 1;
}
