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
    const char *valopts; /* options at this level that take a value; they never count as flags */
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
    {"rtk", "", "", 1},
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

/*
 * Commands that run another command given as their remaining arguments. A
 * path of several words matches with the options of each level between them,
 * so kubectl -n prod exec matches kubectl exec.
 */
struct runner {
    const char *path;
    const char *valopts;
    int npos;        /* positional words between the options and the inner command, or DASHDASH */
    int transparent; /* the runner is not an invocation of its own */
    const char *own; /* words that make it a command of its own instead of a runner */
};

/* The inner command follows the first --, as in kubectl exec pod -c app -- ls. */
#define DASHDASH (-1)

static const char rtk_own[] =
    " cc-economics config deps discover format gain help hook hook-audit init json learn lint "
    "llm-proxy log methods pipe pipeline plugins recall rewrite session smart tasks telemetry "
    "trust untrust verify ";

/* Container runners read one positional word, the container, image or service, before the command.
 */
static const char container_exec_valopts[] =
    " -e --env --env-file -u --user -w --workdir --detach-keys ";
static const char container_run_valopts[] =
    " -a --attach --add-host --cap-add --cap-drop --cgroupns --cidfile -c --cpu-shares --cpus "
    "--cpuset-cpus --device --dns --entrypoint -e --env --env-file --expose --gpus --group-add -h "
    "--hostname --ip --ipc -l --label --label-file --link --log-driver --log-opt -m --memory "
    "--memory-swap --mount --name --net --network --network-alias --pid --platform -p --publish "
    "--pull --restart --runtime --security-opt --shm-size --stop-signal --stop-timeout --sysctl "
    "--tmpfs --ulimit -u --user --userns -v --volume --volumes-from -w --workdir ";
static const char compose_exec_valopts[] = " -e --env --index -u --user -w --workdir ";
static const char compose_run_valopts[] =
    " --entrypoint -e --env -l --label --name -p --publish -u --user -v --volume -w --workdir ";

static const struct runner runners[] = {
    {"builtin", "", 0, 1, ""},
    {"bundle exec", "", 0, 0, ""},
    {"bunx", "", 0, 1, ""},
    {"caffeinate", " -t -w ", 0, 1, ""},
    {"command", "", 0, 1, " -v -V "},
    {"doas", " -u -C ", 0, 1, ""},
    {"docker compose exec", compose_exec_valopts, 1, 0, ""},
    {"docker compose run", compose_run_valopts, 1, 0, ""},
    {"docker exec", container_exec_valopts, 1, 0, ""},
    {"docker run", container_run_valopts, 1, 0, ""},
    {"docker-compose exec", compose_exec_valopts, 1, 0, ""},
    {"docker-compose run", compose_run_valopts, 1, 0, ""},
    {"env", " -u -C -S --unset --chdir --split-string ", 0, 1, ""},
    {"exec", " -a ", 0, 1, ""},
    {"kubectl exec", "", DASHDASH, 0, ""},
    {"nice", " -n --adjustment ", 0, 1, ""},
    {"nohup", "", 0, 1, ""},
    {"npm exec", " -p --package -w --workspace ", 0, 0, ""},
    {"npx", " -p --package ", 0, 1, ""},
    {"pipenv run", "", 0, 0, ""},
    {"pnpm dlx", "", 0, 0, ""},
    {"pnpm exec", "", 0, 0, ""},
    {"pnpx", "", 0, 1, ""},
    {"podman exec", container_exec_valopts, 1, 0, ""},
    {"podman run", container_run_valopts, 1, 0, ""},
    {"poetry run", "", 0, 0, ""},
    {"rtk", "", 0, 1, rtk_own},
    {"rtk bypass", "", 0, 1, ""},
    {"rtk err", "", 0, 1, ""},
    {"rtk proxy", "", 0, 1, ""},
    {"rtk run", " --shell ", 0, 1, " -c --command "},
    {"rtk summary", "", 0, 1, ""},
    {"rtk test", "", 0, 1, ""},
    {"stdbuf", " -i -o -e ", 0, 1, ""},
    {"sudo", " -u -g -U -C -D -h -p -r -t -T -R ", 0, 1, ""},
    {"time", " -f -o --format --output ", 0, 1, ""},
    {"timeout", " -s -k --signal --kill-after ", 1, 0, ""},
    {"uv run", " --with --python -p --project --directory --package --extra --group --env-file ", 0,
     0, ""},
    {"uvx", " --from --with --python -p ", 0, 1, ""},
    {"xargs",
     " -a -d -E -I -L -n -P -s --arg-file --delimiter --eof --replace --max-lines --max-args "
     "--max-procs --max-chars ",
     0, 0, ""},
};

/* Tools whose short options take attached values, as in mysql -uroot or psql -hdb. */
static const char *const attached_tools[] = {
    "mariadb",   "mysql",   "mysqladmin", "mysqldump", "mysqlimport",
    "mysqlshow", "pg_dump", "pg_restore", "psql",
};

/*
 * Tools whose single-dash words are names, not bundled letters: find -name,
 * go test -run. A tool missing here still reads them whole in an invocation
 * where one word shows a name, as -keystore does.
 */
static const char *const dash_name_tools[] = {
    "7z",       "ant",          "c++",          "cc",        "clang",
    "clang++",  "clang-format", "clang-tidy",   "consul",    "convert",
    "defaults", "ffmpeg",       "ffplay",       "ffprobe",   "find",
    "g++",      "gcc",          "gfind",        "go",        "gofmt",
    "gs",       "hadoop",       "hdfs",         "identify",  "install_name_tool",
    "ip",       "jarsigner",    "java",         "javac",     "keytool",
    "kotlinc",  "ld",           "lipo",         "magick",    "mogrify",
    "mvn",      "mvnd",         "networksetup", "nmap",      "nomad",
    "openssl",  "packer",       "plutil",       "rustc",     "sox",
    "sqlite3",  "swiftc",       "tc",           "terraform", "tofu",
    "vault",    "xcodebuild",   "xcrun",
};

/* Single-dash words that are names for every tool. */
static const char dash_names[] = " -debug -force -help -quiet -usage -verbose -version ";

/* Tools whose first word is a bundle even without its dash: tar xzf, ps aux. */
static const char *const bare_bundle_tools[] = {"ps", "tar"};

/* The longest word read as a bundle, and the longest with a value attached: -rnA5, not -print0. */
#define MAX_BUNDLE       8
#define MAX_BUNDLE_VALUE 3

/* Where -N is a count that another flag also spells: head -5 means head -n 5. */
struct count {
    const char *coarse;
    const char *flag;
};

static const struct count counts[] = {
    {"egrep", "-C"},   {"fgrep", "-C"},        {"git:format-patch", "--max-count"},
    {"git:log", "-n"}, {"git:rev-list", "-n"}, {"grep", "-C"},
    {"head", "-n"},    {"tail", "-n"},
};

/* Options at a spec's level that take no value and leave the operation unchanged. */
struct switches {
    const char *path;
    const char *opts;
};

static const struct switches global_switches[] = {
    {"docker", " -D --debug --tls --tlsverify "},
    {"git", " -P -p --bare --no-advice --no-lazy-fetch --no-optional-locks --no-pager "
            "--no-replace-objects --paginate "},
};

/* Tools whose top-level value options mean the same after the subcommand: kubectl get pods -n x. */
static const char *const ambient_tools[] = {"aws", "az", "gcloud", "gh", "helm", "kubectl"};

/* Options that run a command given as the words after them, up to a terminator. */
struct embed {
    const char *tool;
    const char *opts;
};

static const struct embed embeds[] = {
    {"fd", " -X -x --exec --exec-batch "},
    {"fdfind", " -X -x --exec --exec-batch "},
    {"find", " -exec -execdir -ok -okdir "},
    {"gfind", " -exec -execdir -ok -okdir "},
};

static const char *const shells[] = {"bash", "dash", "fish", "ksh", "mksh", "sh", "zsh"};
static const char shell_valopts[] = " -O -o --init-file --rcfile ";

/*
 * Programs that run a script named by their first operand and pass it the
 * words after it, with the options of their own that take a value. A shell
 * and any python count too.
 */
static const struct embed interpreters[] = {
    {"lua", " -e -l "},
    {"node", " -C -r --conditions --import --loader --require "},
    {"nodejs", " -C -r --conditions --import --loader --require "},
    {"perl", " -E -e "},
    {"php", " -c -d -z "},
    {"Rscript", " -e "},
    {"ruby", " -C -E -I -e -r "},
};

static const char ssh_valopts[] =
    " -B -b -c -D -E -e -F -I -i -J -L -l -m -O -o -p -Q -R -S -W -w ";
static const char watch_valopts[] = " -n --interval ";
static const char python_valopts[] = " -W -X ";

static size_t skip_options(const char *const *argv, size_t argc, size_t j, const char *valopts);

static const char *const trivial[] = {
    ".",       ":",        "[",        "[[",     "alias",   "bg",      "break", "cd",       "clear",
    "command", "continue", "declare",  "dirs",   "disown",  "echo",    "exit",  "export",   "false",
    "fg",      "hash",     "history",  "jobs",   "let",     "local",   "popd",  "printf",   "pushd",
    "pwd",     "read",     "readonly", "return", "set",     "setopt",  "shift", "shopt",    "sleep",
    "source",  "test",     "true",     "type",   "typeset", "unalias", "unset", "unsetopt", "wait",
};

int sig_trivial(const char *tool)
{
    for (size_t k = 0; k < ARRAY_LEN(trivial); k++)
        if (strcmp(tool, trivial[k]) == 0)
            return 1;
    return 0;
}

/*
 * Commands an experienced developer already knows. A row covers its coarse
 * signature with only the listed flags, or with any flags when flags is NULL.
 * A flag outside the row makes the operation worth knowing again, so git log
 * --oneline is everyday and git log --follow is not.
 */
struct everyday {
    const char *coarse;
    const char *flags;
};

static const struct everyday everyday[] = {
    {"awk", " -F "},
    {"basename", NULL},
    {"cargo:build", " --release "},
    {"cargo:check", ""},
    {"cargo:run", " --release "},
    {"cargo:test", ""},
    {"cat", NULL},
    {"chmod", " -R "},
    {"chown", " -R "},
    {"cp", " -R -a -f -i -p -r -v "},
    {"cut", " -c -d -f "},
    {"date", NULL},
    {"df", " -h "},
    {"diff", " -q -r -u "},
    {"dirname", NULL},
    {"du", " -d -h -s "},
    {"file", NULL},
    {"find", " -iname -maxdepth -mindepth -name -path -print -type "},
    {"git:add", " --all -A -p -u "},
    {"git:blame", ""},
    {"git:branch", " --all -D -a -d -r -v "},
    {"git:checkout", " -b "},
    {"git:cherry-pick", ""},
    {"git:clone", ""},
    {"git:commit", " --all --amend --message --no-edit -a -m "},
    {"git:config", " --get --global --list --local -l "},
    {"git:diff", " --cached --name-only --staged --stat "},
    {"git:fetch", " --all --prune --tags -p "},
    {"git:init", ""},
    {"git:log", " --all --decorate --graph --oneline --stat -n -p "},
    {"git:ls-files", ""},
    {"git:merge", ""},
    {"git:mv", ""},
    {"git:pull", " --rebase "},
    {"git:push", " --set-upstream --tags -u "},
    {"git:rebase", ""},
    {"git:remote", " -v "},
    {"git:remote-add", ""},
    {"git:reset", " --hard --mixed --soft "},
    {"git:restore", " --staged "},
    {"git:rev-parse", " --abbrev-ref --git-dir --short --show-toplevel "},
    {"git:revert", ""},
    {"git:rm", " --cached -r "},
    {"git:show", " --name-only --stat "},
    {"git:stash", ""},
    {"git:stash-apply", ""},
    {"git:stash-drop", ""},
    {"git:stash-list", ""},
    {"git:stash-pop", ""},
    {"git:stash-push", " -m "},
    {"git:status", NULL},
    {"git:switch", " -c "},
    {"git:tag", " -a -d -l -m "},
    {"go:build", ""},
    {"go:fmt", ""},
    {"go:run", ""},
    {"go:test", " -v "},
    {"go:vet", ""},
    {"grep", " --color --exclude --include -A -B -C -E -F -H -R -c -h -i -l -n -o -q -r -s -v -w "},
    {"head", " -c -n "},
    {"hostname", NULL},
    {"kill", NULL},
    {"less", NULL},
    {"ln", " -f -s "},
    {"ls", NULL},
    {"make", ""},
    {"man", NULL},
    {"mkdir", " -p "},
    {"more", NULL},
    {"mv", " -f -i -n -v "},
    {"node", ""},
    {"npm:ci", ""},
    {"npm:install", " --save-dev -D -g "},
    {"npm:run", ""},
    {"npm:test", ""},
    {"open", NULL},
    {"pip3:install", " --upgrade -U -r "},
    {"pip:install", " --upgrade -U -r "},
    {"ps", " -a -e -f -u -x "},
    {"pytest", " -q -v -x "},
    {"python", " -c "},
    {"python3", " -c "},
    {"realpath", NULL},
    {"rm", " -R -f -i -r -v "},
    {"rmdir", NULL},
    {"sed", " -E -e -i -n -r "},
    {"sort", " -k -n -r -t -u "},
    {"stat", NULL},
    {"tail", " -F -c -f -n "},
    {"tee", " -a "},
    {"touch", NULL},
    {"tr", " -d -s "},
    {"tree", NULL},
    {"uname", NULL},
    {"uniq", " -c -d -u "},
    {"wc", NULL},
    {"which", NULL},
    {"whoami", NULL},
};

const char *sig_basename(const char *word)
{
    const char *slash = strrchr(word, '/');
    return slash ? slash + 1 : word;
}

int sig_assignment(const char *w, size_t n)
{
    size_t i = 0;
    if (n == 0 || !(isalpha((unsigned char)w[0]) || w[0] == '_'))
        return 0;
    while (i < n && (isalnum((unsigned char)w[i]) || w[i] == '_'))
        i++;
    if (i < n && w[i] == '[') {
        while (i < n && w[i] != ']')
            i++;
        i++;
    }
    if (i < n && w[i] == '+')
        i++;
    return i < n && w[i] == '=';
}

int sig_is_assignment(const char *w)
{
    return sig_assignment(w, strlen(w));
}

/*
 * The program argv0 runs. A name with spaces, as a macOS app's has, is lower
 * case with hyphens, so Google Chrome is google-chrome, as on Linux.
 */
static char *tool_name(const char *argv0)
{
    const char *s = sig_basename(argv0);
    if (!strchr(s, ' '))
        return xstrdup(s);
    struct buf b = BUF_INIT;
    for (; *s; s++) {
        if (*s != ' ')
            buf_putc(&b, (char)tolower((unsigned char)*s));
        else if (b.len && s[1] && s[1] != ' ')
            buf_putc(&b, '-');
    }
    return buf_detach(&b);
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

void sig_flags(const char *fine, struct strlist *out)
{
    const char *colon = fine ? strchr(fine, ':') : NULL;
    colon = colon ? strchr(colon + 1, ':') : NULL;
    if (!colon)
        return;
    for (const char *p = colon + 1; *p;) {
        size_t n = strcspn(p, ",");
        char *flag = xstrndup(p, n);
        strlist_push(out, flag);
        free(flag);
        p += n + (p[n] == ',');
    }
}

static int flags_within(const char *allowed, const char *fine)
{
    if (!allowed)
        return 1;
    struct strlist flags = STRLIST_INIT;
    sig_flags(fine, &flags);
    int rc = 1;
    for (size_t k = 0; rc && k < flags.n; k++)
        rc = word_in(allowed, flags.v[k]);
    strlist_free(&flags);
    return rc;
}

int sig_everyday(const char *coarse, const char *fine)
{
    if (sig_trivial(coarse))
        return 1;
    for (size_t k = 0; k < ARRAY_LEN(everyday); k++)
        if (strcmp(everyday[k].coarse, coarse) == 0)
            return flags_within(everyday[k].flags, fine);
    return 0;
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

static int tool_listed(const char *const *tools, size_t n, const char *tool)
{
    for (size_t k = 0; k < n; k++)
        if (strcmp(tools[k], tool) == 0)
            return 1;
    return 0;
}

/*
 * How many leading letters of w are flags: all of them in -la, -qO- and -rnA5,
 * the first in -iTCP:80, whose other letters are a value. 0 when w is a name,
 * as in -Wno-x and -print0.
 */
static size_t bundle_len(const char *w)
{
    size_t n = 0;
    while (isalpha((unsigned char)w[n + 1]))
        n++;
    char c = w[n + 1];
    if (n == 0 || n > MAX_BUNDLE || c == '=' || c == '_')
        return 0;
    if (c == '\0' || (c == '-' && w[n + 2] == '\0'))
        return n;
    if (c == '-')
        return 0;
    if (isdigit((unsigned char)c))
        return n <= MAX_BUNDLE_VALUE ? n : 0;
    return 1;
}

/* Add the flags in a word such as -la, -5 or -5f. name is the word's flag as sig_flag reads it. */
static void split_bundle(const char *coarse, const char *word, const char *name,
                         struct strlist *out)
{
    size_t digits = strspn(word + 1, "0123456789");
    if (digits) {
        const char *spelled = name;
        for (size_t k = 0; k < ARRAY_LEN(counts); k++)
            if (strcmp(counts[k].coarse, coarse) == 0)
                spelled = counts[k].flag;
        strlist_add(out, spelled);
    }
    const char *w = word + digits;
    size_t n = bundle_len(w);
    if (n == 0 && digits == 0)
        strlist_add(out, name);
    for (size_t k = 0; k < n; k++) {
        char flag[3] = {'-', w[k + 1], '\0'};
        strlist_add(out, flag);
    }
}

/*
 * Whether w is a single-dash word that only a tool with single-dash names
 * writes: lowercase letters with one repeated apart, as in -keystore. The
 * switches of a bundle are distinct, and a counted one repeats in place: -vvv.
 */
static int shows_name(const char *w)
{
    unsigned char seen[26] = {0};
    size_t n = 1;
    if (w[0] != '-')
        return 0;
    while (w[n] >= 'a' && w[n] <= 'z')
        n++;
    if (isalpha((unsigned char)w[n]))
        return 0;
    for (size_t k = 1; k < n; k++)
        if (w[k] != w[k - 1] && seen[w[k] - 'a']++)
            return 1;
    return 0;
}

/*
 * Add the flags word spells. With names set, the invocation shows that its
 * tool writes names. A tool with a spec row is known, so only the tables
 * above say it does: git merge -squash still spells -s, -q and the rest.
 */
static void word_flags(const char *coarse, const char *word, int names, struct strlist *out)
{
    char name[64];
    if (!sig_flag(word, name, sizeof name))
        return;
    char *tool = xstrndup(coarse, strcspn(coarse, ":"));
    if (word[1] == '-' || word_in(dash_names, word) ||
        tool_listed(dash_name_tools, ARRAY_LEN(dash_name_tools), tool)) {
        strlist_add(out, name);
    } else if (tool_listed(attached_tools, ARRAY_LEN(attached_tools), tool)) {
        name[2] = '\0';
        strlist_add(out, name);
    } else if (names && !spec_find(tool)) {
        strlist_add(out, name);
    } else {
        split_bundle(coarse, word, name, out);
    }
    free(tool);
}

void sig_word_flags(const char *coarse, const char *word, struct strlist *out)
{
    word_flags(coarse, word, shows_name(word), out);
}

static const struct embed *embed_find(const char *tool)
{
    for (size_t k = 0; k < ARRAY_LEN(embeds); k++)
        if (strcmp(embeds[k].tool, tool) == 0)
            return &embeds[k];
    return NULL;
}

/* Index of the word that ends the command starting at j, or argc. */
static size_t embed_end(const char *const *argv, size_t argc, size_t j)
{
    for (; j < argc; j++)
        if (strcmp(argv[j], ";") == 0 ||
            (strcmp(argv[j], "+") == 0 && strcmp(argv[j - 1], "{}") == 0))
            return j;
    return argc;
}

int sig_embedded(const char *const *argv, size_t argc, size_t from, size_t *start, size_t *end)
{
    const struct embed *em = argc ? embed_find(sig_basename(argv[0])) : NULL;
    for (size_t k = from; em && k + 1 < argc; k++) {
        if (!word_in(em->opts, argv[k]))
            continue;
        *start = k + 1;
        *end = embed_end(argv, argc, k + 1);
        if (*end > *start && strcmp(argv[*start], "{}") != 0)
            return 1;
        k = *end;
    }
    return 0;
}

/* Whether option word w at the level of sp leaves the operation unchanged. */
static int global_option(const struct spec *sp, const char *w)
{
    char f[64];
    if (!sig_flag(w, f, sizeof f))
        return 0;

    /* sig_flag holds w to two bytes at least. */
    const char attached[3] = {w[0], w[1], '\0'};
    if (word_in(sp->valopts, f) || word_in(sp->valopts, attached))
        return 1;
    for (size_t k = 0; k < ARRAY_LEN(global_switches); k++)
        if (strcmp(global_switches[k].path, sp->path) == 0)
            return word_in(global_switches[k].opts, f);
    return 0;
}

/* Add word as a bundle when tool writes its first word without the dash. */
static int add_bare_bundle(const char *tool, const char *coarse, const char *word,
                           struct strlist *flags)
{
    char dashed[MAX_BUNDLE + 2];
    size_t n = strlen(word);
    if (!tool_listed(bare_bundle_tools, ARRAY_LEN(bare_bundle_tools), tool) || n == 0 ||
        n > MAX_BUNDLE)
        return 0;
    for (size_t k = 0; k < n; k++)
        if (!isalpha((unsigned char)word[k]))
            return 0;
    dashed[0] = '-';
    memcpy(dashed + 1, word, n + 1);
    word_flags(coarse, dashed, 0, flags);
    return 1;
}

/* The value options of tool when it is an interpreter, or NULL when it is not. */
static const char *interpreter(const char *tool)
{
    if (strncmp(tool, "python", 6) == 0)
        return python_valopts;
    if (tool_listed(shells, ARRAY_LEN(shells), tool))
        return shell_valopts;
    for (size_t k = 0; k < ARRAY_LEN(interpreters); k++)
        if (strcmp(tool, interpreters[k].tool) == 0)
            return interpreters[k].opts;
    return NULL;
}

void sig_derive(const char *const *argv, size_t argc, struct sig *out)
{
    static const struct spec nested = {"", "", "", 1};
    char *tool = argc ? tool_name(argv[0]) : xstrdup("");
    struct buf sub = BUF_INIT, path = BUF_INIT;
    unsigned char *skip = xcalloc(argc + 1, 1);
    buf_puts(&path, tool);

    const struct spec *sp = spec_find(path.ptr);
    const struct spec *root = sp;
    int remaining = sp ? sp->depth : 0;
    for (size_t j = 1; sp && remaining > 0 && j < argc;) {
        const char *w = argv[j];
        if (strcmp(w, "--") == 0)
            break;
        if (is_option(w)) {
            skip[j] = (unsigned char)global_option(sp, w);
            j++;
            if (takes_value(sp->valopts, w) && j < argc)
                skip[j++] = 1;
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

    struct buf coarse = BUF_INIT, fine = BUF_INIT;
    buf_puts(&coarse, tool);
    if (sub.len)
        buf_printf(&coarse, ":%s", sub.ptr);

    /*
     * The tool's own option words, without global ones, the commands it runs
     * and, for an interpreter, its script's: python3 run.py --out x.
     */
    const struct embed *em = embed_find(tool);
    int ambient = root && tool_listed(ambient_tools, ARRAY_LEN(ambient_tools), tool);
    const char *interp = interpreter(tool);
    size_t end = interp ? skip_options(argv, argc, 1, interp) : argc;
    size_t *own = xreallocarray(NULL, argc ? argc : 1, sizeof *own), nown = 0;
    for (size_t k = 1; k < end && strcmp(argv[k], "--") != 0; k++) {
        if (skip[k] || (ambient && global_option(root, argv[k])))
            continue;
        own[nown++] = k;
        if (em && word_in(em->opts, argv[k]))
            k = embed_end(argv, argc, k + 1);
    }

    int names = 0;
    for (size_t m = 0; m < nown && !names; m++)
        names = shows_name(argv[own[m]]);
    struct strlist flags = STRLIST_INIT;
    for (size_t m = 0; m < nown; m++) {
        size_t k = own[m];
        if (k > 1 || !add_bare_bundle(tool, coarse.ptr, argv[k], &flags))
            word_flags(coarse.ptr, argv[k], names, &flags);
    }
    free(own);

    /* A bundle can end in an ambient option: kubectl get pods -An. */
    if (ambient) {
        size_t kept = 0;
        for (size_t m = 0; m < flags.n; m++) {
            if (word_in(root->valopts, flags.v[m])) {
                free(flags.v[m]);
            } else {
                flags.v[kept++] = flags.v[m];
            }
        }
        flags.n = kept;
    }
    if (flags.n > 1)
        qsort(flags.v, flags.n, sizeof *flags.v, cmp_str);

    if (flags.n) {
        buf_printf(&fine, "%s:%s:", tool, buf_str(&sub));
        for (size_t m = 0; m < flags.n; m++)
            buf_printf(&fine, "%s%s", m ? "," : "", flags.v[m]);
    } else {
        buf_puts(&fine, coarse.ptr);
    }
    strlist_free(&flags);
    free(skip);
    buf_free(&sub);
    buf_free(&path);

    out->tool = tool;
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

int sig_reachable(const char *sig, char **spelled, char **fine)
{
    const char *a = strchr(sig, ':');
    const char *b = a ? strchr(a + 1, ':') : NULL;
    size_t subn = !a ? 0 : b ? (size_t)(b - a - 1) : strlen(a + 1);
    char *tool = xstrndup(sig, a ? (size_t)(a - sig) : strlen(sig));
    const struct embed *em = embed_find(tool);
    struct strlist words = STRLIST_INIT, flags = STRLIST_INIT;
    struct buf text = BUF_INIT;
    strlist_push(&words, tool);
    buf_puts(&text, tool);
    if (subn) {
        char *sub = xstrndup(a + 1, subn);
        strlist_push(&words, sub);
        buf_printf(&text, " %s", sub);
        free(sub);
    }
    sig_flags(sig, &flags);
    for (size_t k = 0; k < flags.n; k++) {
        strlist_push(&words, flags.v[k]);
        buf_printf(&text, " %s", flags.v[k]);

        /* End the command an option such as find -exec runs, so the flags after it count. */
        if (em && word_in(em->opts, flags.v[k]))
            strlist_push(&words, ";");
    }

    struct sig s;
    sig_derive((const char *const *)words.v, words.n, &s);
    int same = strcmp(s.fine, sig) == 0;
    *spelled = buf_detach(&text);
    *fine = s.fine;
    s.fine = NULL;
    sig_free(&s);
    strlist_free(&words);
    strlist_free(&flags);
    free(tool);
    return same;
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

/*
 * Whether argv starts with the words of path, each level's options allowed
 * before the next word. *first is the index of the word after the last one.
 */
static int path_matches(const char *path, const char *const *argv, size_t argc, size_t *first)
{
    char level[64] = "";
    size_t j = 0, len = 0;
    for (const char *p = path; *p; j++) {
        size_t n = strcspn(p, " ");
        if (j > 0) {
            const struct spec *sp = spec_find(level);
            j = skip_options(argv, argc, j, sp ? sp->valopts : "");
            level[len++] = ' ';
        }
        const char *w = j == 0 ? sig_basename(argv[0]) : j < argc ? argv[j] : "";
        if (strlen(w) != n || strncmp(w, p, n) != 0 || len + n >= sizeof level)
            return 0;
        memcpy(level + len, p, n);
        len += n;
        level[len] = '\0';
        p += n + (p[n] == ' ');
    }
    *first = j;
    return 1;
}

/* The runner argv starts with, preferring a path of several words to the tool alone. */
static const struct runner *runner_find(const char *const *argv, size_t argc, size_t *first)
{
    const struct runner *bare = NULL;
    size_t at;
    for (size_t k = 0; k < ARRAY_LEN(runners); k++) {
        if (!path_matches(runners[k].path, argv, argc, &at))
            continue;
        if (strchr(runners[k].path, ' ')) {
            *first = at;
            return &runners[k];
        }
        bare = &runners[k];
    }
    *first = 1;
    return bare;
}

static int unwrap_runner(const char *const *argv, size_t argc, struct unwrap *u)
{
    size_t first, j;
    const struct runner *r = runner_find(argv, argc, &first);
    if (!r)
        return 0;
    j = first;
    if (r->npos == DASHDASH) {
        while (j < argc && strcmp(argv[j], "--") != 0)
            j++;
        j++;
    } else {
        for (;;) {
            j = skip_options(argv, argc, j, r->valopts);
            if (j < argc && strcmp(r->path, "env") == 0 && sig_is_assignment(argv[j])) {
                j++;
                continue;
            }
            break;
        }
        for (size_t k = first; k <= j && k < argc; k++)
            if (word_in(r->own, argv[k]))
                return 0;
        j += (size_t)r->npos;
    }

    /* A command never starts with a dash, as an image's arguments may: docker run img -v. */
    if (j >= argc || is_option(argv[j]))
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
