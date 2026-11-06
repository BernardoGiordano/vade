#include "sig.h"

#include "util.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/*
 * Tools whose leading positional words select a subcommand. A row applies
 * once the words read so far equal its path, and reads depth more words.
 * When the last word read appears in nested, one more word is read.
 */
struct spec {
    const char *path;
    const char *valopts; /* options at this level that take a separate value */
    const char *nested;
    int depth;
};

static const struct spec specs[] = {
    {"apt", "", "", 1},
    {"apt-get", "", "", 1},
    {"aws", " --profile --region --output --endpoint-url --query --color --ca-bundle ", "", 2},
    {"az", " --subscription -o --output --query ", "", 2},
    {"brew", "", " bundle services ", 1},
    {"bun", " --cwd ", " pm ", 1},
    {"bundle", "", "", 1},
    {"cargo", " -Z --config --color -C ", "", 1},
    {"composer", "", "", 1},
    {"conda", "", " env config ", 1},
    {"deno", "", "", 1},
    {"dnf", "", "", 1},
    {"docker", " -H --host -c --context --config -l --log-level ",
     " buildx builder container context image manifest network node plugin secret service stack "
     "swarm system trust volume ",
     1},
    {"docker compose",
     " -f --file -p --project-name --env-file --profile --project-directory --ansi --progress ", "",
     1},
    {"docker-compose", " -f --file -p --project-name --env-file --profile --project-directory ", "",
     1},
    {"dotnet", "", " new nuget tool workload ", 1},
    {"flatpak", "", "", 1},
    {"fly", "", "", 1},
    {"gcloud", " --project --account --configuration --format --verbosity ", "", 2},
    {"gcloud compute", "", "", 2},
    {"gcloud container", "", "", 2},
    {"gcloud iam", "", "", 2},
    {"gcloud sql", "", "", 2},
    {"gem", "", "", 1},
    {"gh", " -R --repo ",
     " alias attestation auth cache codespace config extension gist gpg-key issue label org pr "
     "project release repo ruleset run search secret ssh-key variable workflow ",
     1},
    {"git", " -C -c --git-dir --work-tree --namespace --exec-path --config-env ",
     " bisect lfs maintenance notes reflog remote sparse-checkout stash submodule worktree ", 1},
    {"go", "", " mod tool work ", 1},
    {"helm", " -n --namespace --kube-context --kubeconfig ",
     " dependency get plugin registry repo show ", 1},
    {"hg", " -R --repository --cwd ", "", 1},
    {"ip", " -n -netns ", "", 2},
    {"jj", " -R --repository ", " bookmark git op workspace ", 1},
    {"kind", "", "", 2},
    {"kubectl", " -n --namespace --context --cluster --kubeconfig -s --server --user --token ",
     " auth certificate config rollout top ", 1},
    {"launchctl", "", "", 1},
    {"minikube", " -p --profile ", "", 1},
    {"npm", " --prefix -w --workspace ", "", 1},
    {"openssl", "", "", 1},
    {"pip", "", "", 1},
    {"pip3", "", "", 1},
    {"pnpm", " -C --dir -F --filter ", "", 1},
    {"podman", " -c --connection --url ", " container image machine network pod system volume ", 1},
    {"poetry", " -C --directory -P --project ", " cache env self source ", 1},
    {"rustup", "", " component override self target toolchain ", 1},
    {"snap", "", "", 1},
    {"svn", "", "", 1},
    {"swift", "", " package ", 1},
    {"systemctl", " -H --host -M --machine ", "", 1},
    {"terraform", "", " state workspace ", 1},
    {"tmux", " -L -S -f -c ", "", 1},
    {"tofu", "", " state workspace ", 1},
    {"uv", " --directory --project ", " cache pip python self tool ", 1},
    {"vagrant", "", " box plugin snapshot ", 1},
    {"xcrun", "", " simctl ", 1},
    {"yarn", " --cwd ", "", 1},
    {"yum", "", "", 1},
};

/* Commands that run another command given as their remaining arguments. */
struct runner {
    const char *path;
    const char *valopts;
    int npos;        /* positional words between the options and the inner command */
    int transparent; /* the runner is not an invocation of its own */
};

static const struct runner runners[] = {
    {"builtin", "", 0, 1},
    {"bundle exec", "", 0, 0},
    {"bunx", "", 0, 1},
    {"caffeinate", " -t -w ", 0, 1},
    {"command", "", 0, 1},
    {"doas", " -u -C ", 0, 1},
    {"env", " -u -C -S --unset --chdir --split-string ", 0, 1},
    {"exec", " -a ", 0, 1},
    {"nice", " -n --adjustment ", 0, 1},
    {"nohup", "", 0, 1},
    {"npm exec", " -p --package -w --workspace ", 0, 0},
    {"npx", " -p --package ", 0, 1},
    {"pipenv run", "", 0, 0},
    {"pnpm dlx", "", 0, 0},
    {"pnpm exec", "", 0, 0},
    {"pnpx", "", 0, 1},
    {"poetry run", "", 0, 0},
    {"stdbuf", " -i -o -e ", 0, 1},
    {"sudo", " -u -g -U -C -D -h -p -r -t -T -R ", 0, 1},
    {"time", " -f -o --format --output ", 0, 1},
    {"timeout", " -s -k --signal --kill-after ", 1, 0},
    {"uv run", " --with --python -p --project --directory --package --extra --group --env-file ", 0,
     0},
    {"uvx", " --from --with --python -p ", 0, 1},
    {"xargs",
     " -a -d -E -I -L -n -P -s --arg-file --delimiter --eof --replace --max-lines --max-args "
     "--max-procs --max-chars ",
     0, 0},
};

/* Tools whose short options take attached values, as in mysql -uroot or psql -hdb. */
static const char *const attached_tools[] = {
    "mariadb",   "mysql",   "mysqladmin", "mysqldump", "mysqlimport",
    "mysqlshow", "pg_dump", "pg_restore", "psql",
};

static const char *const shells[] = {"bash", "dash", "fish", "ksh", "mksh", "sh", "zsh"};

static const char ssh_valopts[] =
    " -B -b -c -D -E -e -F -I -i -J -L -l -m -O -o -p -Q -R -S -W -w ";
static const char watch_valopts[] = " -n --interval ";
static const char python_valopts[] = " -W -X ";

static const char *const trivial[] = {
    ".",     ":",      "[",      "[[",      "alias", "cd",     "clear",   "declare", "echo",
    "exit",  "export", "false",  "history", "local", "printf", "pwd",     "read",    "return",
    "shift", "sleep",  "source", "test",    "true",  "type",   "unalias", "unset",   "wait",
};

int sig_trivial(const char *tool)
{
    for (size_t k = 0; k < ARRAY_LEN(trivial); k++)
        if (strcmp(tool, trivial[k]) == 0)
            return 1;
    return 0;
}

const char *sig_basename(const char *word)
{
    const char *slash = strrchr(word, '/');
    return slash ? slash + 1 : word;
}

int sig_is_assignment(const char *w)
{
    if (!isalpha((unsigned char)*w) && *w != '_')
        return 0;
    while (isalnum((unsigned char)*w) || *w == '_')
        w++;
    if (*w == '+')
        w++;
    return *w == '=';
}

int sig_flag(const char *w, char *out, size_t cap)
{
    size_t n;
    if (w[0] != '-' || w[1] == '\0' || cap == 0)
        return 0;
    if (w[1] == '-') {
        if (!isalnum((unsigned char)w[2]))
            return 0;
        for (n = 2; w[n] && w[n] != '='; n++)
            ;
    } else if (isalpha((unsigned char)w[1])) {
        /* -xvf and -print0 are names; in -n5 the digits are a value. */
        for (n = 1; isalpha((unsigned char)w[n]); n++)
            ;
        if (n > 2)
            while (isalnum((unsigned char)w[n]) || w[n] == '-' || w[n] == '_')
                n++;
    } else if (isdigit((unsigned char)w[1])) {
        for (n = 1; isdigit((unsigned char)w[n]); n++)
            ;
    } else {
        return 0;
    }
    if (n >= cap)
        n = cap - 1;
    memcpy(out, w, n);
    out[n] = '\0';
    return 1;
}

static int is_option(const char *w)
{
    return w[0] == '-' && w[1] != '\0';
}

/* Whether w appears as a space-delimited entry of list. */
static int word_in(const char *list, const char *w)
{
    char needle[72];
    size_t n = strlen(w);
    if (n == 0 || n + 3 > sizeof needle)
        return 0;
    needle[0] = ' ';
    memcpy(needle + 1, w, n);
    needle[n + 1] = ' ';
    needle[n + 2] = '\0';
    return strstr(list, needle) != NULL;
}

static int takes_value(const char *valopts, const char *w)
{
    return strchr(w, '=') == NULL && word_in(valopts, w);
}

static int subcmd_like(const char *w)
{
    if (*w < 'a' || *w > 'z')
        return 0;
    for (size_t n = 0; w[n]; n++) {
        char c = w[n];
        if (n >= 40 || !((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.'))
            return 0;
    }
    return 1;
}

static const struct spec *spec_find(const char *path)
{
    for (size_t k = 0; k < ARRAY_LEN(specs); k++)
        if (strcmp(specs[k].path, path) == 0)
            return &specs[k];
    return NULL;
}

static int cmp_str(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

void sig_derive(const char *const *argv, size_t argc, struct sig *out)
{
    static const struct spec nested = {"", "", "", 1};
    const char *tool = argc ? sig_basename(argv[0]) : "";
    struct buf sub = BUF_INIT, path = BUF_INIT;
    buf_puts(&path, tool);

    const struct spec *sp = spec_find(path.ptr);
    int remaining = sp ? sp->depth : 0;
    for (size_t j = 1; sp && remaining > 0 && j < argc;) {
        const char *w = argv[j];
        if (strcmp(w, "--") == 0)
            break;
        if (is_option(w)) {
            j += takes_value(sp->valopts, w) ? 2 : 1;
            continue;
        }
        if (w[0] == '+' && sub.len == 0) {
            j++;
            continue;
        }
        if (!subcmd_like(w))
            break;
        if (sub.len)
            buf_putc(&sub, '-');
        buf_puts(&sub, w);
        buf_putc(&path, ' ');
        buf_puts(&path, w);
        j++;
        remaining--;
        const struct spec *row = spec_find(path.ptr);
        if (row) {
            sp = row;
            remaining = row->depth;
        } else if (remaining == 0 && word_in(sp->nested, w)) {
            sp = &nested;
            remaining = 1;
        }
    }

    int attached = 0;
    for (size_t k = 0; k < ARRAY_LEN(attached_tools) && !attached; k++)
        attached = strcmp(tool, attached_tools[k]) == 0;

    char **flags = NULL;
    size_t nflags = 0, capflags = 0;
    for (size_t k = 1; k < argc && strcmp(argv[k], "--") != 0; k++) {
        char f[64];
        if (!sig_flag(argv[k], f, sizeof f))
            continue;
        if (attached && f[1] != '-')
            f[2] = '\0';
        int dup = 0;
        for (size_t m = 0; m < nflags && !dup; m++)
            dup = strcmp(flags[m], f) == 0;
        if (!dup)
            VEC_PUSH(flags, nflags, capflags, xstrdup(f));
    }
    if (nflags > 1)
        qsort(flags, nflags, sizeof *flags, cmp_str);

    struct buf coarse = BUF_INIT, fine = BUF_INIT;
    buf_puts(&coarse, tool);
    if (sub.len)
        buf_printf(&coarse, ":%s", sub.ptr);
    if (nflags) {
        buf_printf(&fine, "%s:%s:", tool, buf_str(&sub));
        for (size_t m = 0; m < nflags; m++) {
            buf_printf(&fine, "%s%s", m ? "," : "", flags[m]);
            free(flags[m]);
        }
    } else {
        buf_puts(&fine, coarse.ptr);
    }
    free(flags);
    buf_free(&sub);
    buf_free(&path);

    out->tool = xstrdup(tool);
    out->coarse = buf_detach(&coarse);
    out->fine = buf_detach(&fine);
}

void sig_free(struct sig *s)
{
    free(s->tool);
    free(s->coarse);
    free(s->fine);
    s->tool = s->coarse = s->fine = NULL;
}

static const struct runner *runner_find(const char *const *argv, size_t argc, size_t *first)
{
    const char *tool = sig_basename(argv[0]);
    for (size_t k = 0; k < ARRAY_LEN(runners); k++) {
        const char *p = runners[k].path, *sp = strchr(p, ' ');
        if (!sp && strcmp(p, tool) == 0) {
            *first = 1;
            return &runners[k];
        }
        if (sp && argc > 1 && strlen(tool) == (size_t)(sp - p) &&
            strncmp(p, tool, (size_t)(sp - p)) == 0 && strcmp(sp + 1, argv[1]) == 0) {
            *first = 2;
            return &runners[k];
        }
    }
    return NULL;
}

/* Index of the first word after options, skipping values of valopts. */
static size_t skip_options(const char *const *argv, size_t argc, size_t j, const char *valopts)
{
    while (j < argc) {
        const char *w = argv[j];
        if (strcmp(w, "--") == 0)
            return j + 1;
        if (!is_option(w) && strcmp(w, "-") != 0)
            break;
        j += takes_value(valopts, w) ? 2 : 1;
    }
    return j < argc ? j : argc;
}

static int unwrap_runner(const char *const *argv, size_t argc, struct unwrap *u)
{
    size_t j;
    const struct runner *r = runner_find(argv, argc, &j);
    if (!r)
        return 0;
    if (strcmp(r->path, "command") == 0 && argc > 1 &&
        (strcmp(argv[1], "-v") == 0 || strcmp(argv[1], "-V") == 0))
        return 0;
    for (;;) {
        j = skip_options(argv, argc, j, r->valopts);
        if (j < argc && strcmp(r->path, "env") == 0 && sig_is_assignment(argv[j])) {
            j++;
            continue;
        }
        break;
    }
    j += (size_t)r->npos;
    if (j >= argc)
        return 0;
    u->self_end = r->transparent ? 0 : j;
    u->next = j;
    return 1;
}

static int unwrap_shell(const char *const *argv, size_t argc, struct unwrap *u)
{
    const char *tool = sig_basename(argv[0]);
    int is_shell = 0, has_c = 0;
    for (size_t k = 0; k < ARRAY_LEN(shells) && !is_shell; k++)
        is_shell = strcmp(tool, shells[k]) == 0;
    if (!is_shell)
        return 0;
    size_t j = 1;
    for (; j < argc; j++) {
        const char *w = argv[j];
        if (strcmp(w, "--") == 0 || strcmp(w, "-") == 0) {
            j++;
            break;
        }
        if ((w[0] != '-' && w[0] != '+') || w[1] == '\0')
            break;
        if (w[0] == '-' && w[1] == '-') {
            if (word_in(" --rcfile --init-file ", w))
                j++;
            continue;
        }
        if (w[0] == '-' && strchr(w + 1, 'c'))
            has_c = 1;
        if (strpbrk(w + 1, "oO"))
            j++;
    }
    if (!has_c || j >= argc)
        return 0;
    u->self_end = 0;
    u->next = j;
    u->script = 1;
    u->script_end = j + 1;
    return 1;
}

static int unwrap_remote(const char *const *argv, size_t argc, struct unwrap *u)
{
    const char *tool = sig_basename(argv[0]);
    size_t j;
    if (strcmp(tool, "eval") == 0) {
        j = 1;
    } else if (strcmp(tool, "ssh") == 0) {
        j = skip_options(argv, argc, 1, ssh_valopts) + 1;
    } else if (strcmp(tool, "watch") == 0) {
        j = skip_options(argv, argc, 1, watch_valopts);
    } else {
        return 0;
    }
    if (j >= argc)
        return 0;
    u->self_end = strcmp(tool, "eval") == 0 ? 0 : j;
    u->next = j;
    u->script = 1;
    u->script_end = argc;
    return 1;
}

static int unwrap_python(const char *const *argv, size_t argc, struct unwrap *u)
{
    if (strncmp(sig_basename(argv[0]), "python", 6) != 0)
        return 0;
    for (size_t j = 1; j < argc; j++) {
        const char *w = argv[j];
        if (strcmp(w, "-m") == 0 && j + 1 < argc) {
            u->self_end = 0;
            u->next = j + 1;
            return 1;
        }
        if (!is_option(w) || strcmp(w, "-c") == 0)
            return 0;
        if (takes_value(python_valopts, w))
            j++;
    }
    return 0;
}

void sig_unwrap(const char *const *argv, size_t argc, struct unwrap *u)
{
    memset(u, 0, sizeof *u);
    if (argc == 0)
        return;
    if (unwrap_shell(argv, argc, u) || unwrap_remote(argv, argc, u) ||
        unwrap_python(argv, argc, u) || unwrap_runner(argv, argc, u))
        return;
    u->self_end = argc;
    u->next = argc;
}
