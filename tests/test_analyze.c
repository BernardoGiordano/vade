#include "test.h"

#include "analyze.h"
#include "redact.h"

#include <stdlib.h>

#define GHP "ghp_abcdefghijklmnopqrstuvwxyz0123456789"

static char *fines(const struct analysis *a)
{
    struct buf b = BUF_INIT;
    for (size_t k = 0; k < a->ninv; k++)
        buf_printf(&b, "%s%s", k ? " " : "", a->inv[k].fine);
    return buf_detach(&b);
}

static void test_commands(void)
{
    static const struct {
        const char *cmd, *redacted, *fines;
    } cases[] = {
        {"git merge --no-ff main", "git merge --no-ff main", "git:merge:--no-ff"},
        {"cd x && make -j4 test", "cd x && make -j4 test", "cd make::-j"},
        {"FOO=1 BAR=2", "FOO=1 BAR=2", ""},
        {"C[dyn]=\"aformat=mono,highpass=f=80\"", "C[dyn]=\"aformat=mono,highpass=f=80\"", ""},
        {"C[k]+=1 make -j2", "C[k]+=1 make -j2", "make::-j"},
        {"\"/Applications/Google Chrome.app/Contents/MacOS/Google Chrome\" --headless",
         "\"/Applications/Google Chrome.app/Contents/MacOS/Google Chrome\" --headless",
         "google-chrome::--headless"},
        {"GITHUB_TOKEN=" GHP " gh pr list", "GITHUB_TOKEN=<redacted> gh pr list", "gh:pr-list"},
        {"sudo -u bob git pull", "sudo -u bob git pull", "git:pull"},
        {"gh pr list \"\"", "gh pr list \"\"", "gh:pr-list"},
        {"find . -name x | xargs -n1 rm -f", "find . -name x | xargs -n1 rm -f",
         "find::-name xargs::-n rm::-f"},
        {"bash -lc 'git status && npm test'", "bash -lc 'git status && npm test'",
         "git:status npm:test"},
        {"ssh -i k.pem box 'tcpdump -i eth0 -w - | gzip' > cap.gz",
         "ssh -i k.pem box 'tcpdump -i eth0 -w - | gzip' > cap.gz", "ssh::-i tcpdump::-i,-w gzip"},
        {"ssh box ls -la", "ssh box ls -la", "ssh ls::-a,-l"},
        {"if git diff --quiet; then echo same; fi", "if git diff --quiet; then echo same; fi",
         "git:diff:--quiet echo"},
        {"for f in a b; do gzip $f; done", "for f in a b; do gzip $f; done", "gzip"},
        {"while read l; do echo $l; done < f", "while read l; do echo $l; done < f", "read echo"},
        {"$EDITOR file", "$EDITOR file", ""},
        {"'ls' -a", "'ls' -a", "ls::-a"},
        {"ls # list files", "ls", "ls"},
        {"cat <<EOF\nsecret\nEOF", "cat <<EOF\n<redacted>\nEOF", "cat"},
        {"curl -H 'Authorization: Bearer abc' https://x",
         "curl -H 'Authorization: <redacted>' https://x", "curl::-H"},
        {"bash -c 'curl -u me:pw x'", "bash -c 'curl -u me:<redacted> x'", "curl::-u"},
        {"curl -H \"-ul --token " GHP "\" x", "curl -H '-ul --token <redacted>' x", "curl::-H,-u"},
        {"bash -c 'curl -H \"Cookie: a\" x'", "bash -c \"curl -H 'Cookie: <redacted>' x\"",
         "curl::-H"},
        {"bash -c 'echo hi'", "bash -c 'echo hi'", "echo"},
        {"echo " GHP " > out", "echo <redacted> > out", "echo"},
        {"cat > " GHP, "cat > <redacted>", "cat"},
        {"python3 -m pip install -U requests", "python3 -m pip install -U requests",
         "pip:install:-U"},
        {"( cd x; make )", "( cd x; make )", "cd make"},
        {"git log > out.txt 2>&1", "git log > out.txt 2>&1", "git:log"},
        {"mysql -uroot -psecret db", "mysql -uroot -p<redacted> db", "mysql::-p,-u"},
        {"rtk git status && rtk ls -la", "rtk git status && rtk ls -la", "git:status ls::-a,-l"},
        {"env FOO=1 rtk git log -5", "env FOO=1 rtk git log -5", "git:log:-n"},
        {"rtk read a.txt --head-lines 5", "rtk read a.txt --head-lines 5", "read::--head-lines"},
        {"rtk gain", "rtk gain", "rtk:gain"},
        {"find . -name x -exec grep -l y {} \\;", "find . -name x -exec grep -l y {} \\;",
         "find::-exec,-name grep::-l"},
        {"find . -exec sudo rm -f {} +", "find . -exec sudo rm -f {} +", "find::-exec rm::-f"},
        {"find . -exec ls {} \\; -exec wc -l {} \\;", "find . -exec ls {} \\; -exec wc -l {} \\;",
         "find::-exec ls wc::-l"},
        {"find . -exec sh -c 'curl -u me:pw x' _ {} \\;",
         "find . -exec sh -c 'curl -u me:<redacted> x' _ {} \\;", "find::-exec curl::-u"},
        {"find . -exec find . -exec find . -exec find . -exec ls \\;",
         "find . -exec find . -exec find . -exec find . -exec ls \\;",
         "find::-exec find::-exec find::-exec find::-exec"},
        {"docker login -u a -p secretvalue", "docker login -u a -p <redacted>",
         "docker:login:-p,-u"},
        {"kubectl create secret generic s --from-literal=password=hunter2",
         "kubectl create secret generic s --from-literal=password=<redacted>",
         "kubectl:create:--from-literal"},
        {"curl -d '{\"password\":\"hunter2\"}' https://x",
         "curl -d '{\"password\":\"<redacted>\"}' https://x", "curl::-d"},
        {"aws configure set aws_secret_access_key abc",
         "aws configure set aws_secret_access_key <redacted>", "aws:configure-set"},
        {"npm config set //r/:_authToken abc123", "npm config set //r/:_authToken <redacted>",
         "npm:config"},
        {"htpasswd -b f user hunter2", "htpasswd -b f user <redacted>", "htpasswd::-b"},
        {"echo hunter2 | sudo -S ls", "echo <redacted> | sudo -S ls", "echo ls"},
        {"printf '%s\\n' pw | docker login -u me --password-stdin",
         "printf <redacted> <redacted> | docker login -u me --password-stdin",
         "printf docker:login:--password-stdin,-u"},
        {"echo hi | cat", "echo hi | cat", "echo cat"},
        {"echo pw; sudo -S ls", "echo pw; sudo -S ls", "echo ls"},
        {"sudo -S ls <<< hunter2", "sudo -S ls <<< <redacted>", "ls"},
        {"sudo -S ls <<< \"$PW\"", "sudo -S ls <<< \"$PW\"", "ls"},
        {"cat <<< hunter2", "cat <<< hunter2", "cat"},
        {"git log --author=foo", "git log --author=foo", "git:log:--author"},
        {"PGPASSWORD=$PGPASSWORD psql -h db", "PGPASSWORD=$PGPASSWORD psql -h db", "psql::-h"},
        {"docker exec -i db mysql -uroot -psecret -e 'select 1'",
         "docker exec -i db mysql -uroot -p<redacted> -e 'select 1'",
         "docker:exec:-i mysql::-e,-p,-u"},
        {"kubectl exec -it pod -- sh -c 'ls -la'", "kubectl exec -it pod -- sh -c 'ls -la'",
         "kubectl:exec:-i,-t ls::-a,-l"},

        /* A function the script defines is no program, and its body still counts. */
        {"probe() { curl -s \"$1\"; }; probe a; probe b",
         "probe() { curl -s \"$1\"; }; probe a; probe b", "curl::-s"},
        {"f () { ls -a; }\nf", "f () { ls -a; }\nf", "ls::-a"},
        {"function g { make -j4; }; g", "function g { make -j4; }; g", "make::-j"},
        {"function g() { make; }; g x", "function g() { make; }; g x", "make"},
        {"'f'() { ls; }", "'f'() { ls; }", "f ls"},
        {"A=1 f() { ls; }", "A=1 f() { ls; }", "f ls"},
        {"set -euo pipefail; command -v git", "set -euo pipefail; command -v git",
         "set::-e,-o,-u command::-v"},
        {"curl -H \"Authorization: Bearer $TOKEN\" https://x",
         "curl -H \"Authorization: Bearer $TOKEN\" https://x", "curl::-H"},
        {"", "", ""},
        {"   \n", "", ""},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct analysis a;
        analyze(cases[k].cmd, &a);
        char *f = fines(&a);
        CHECK_INT(a.dropped, 0);
        CHECK_STR(a.redacted, cases[k].redacted);
        CHECK_STR(f, cases[k].fines);
        free(f);
        analysis_free(&a);
    }
}

static void test_dropped(void)
{
    static const char *const cases[] = {
        "pass show github",
        "echo hi && bash -c 'op read x'",
        "sudo security find-generic-password -s x",
        "git credential fill",
        "printf 'host=x' | git-credential-osxkeychain get",
        "ssh box 'vault kv get secret/x'",
        "rtk pass show github",
        "find . -exec pass show {} \\;",
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct analysis a;
        analyze(cases[k], &a);
        CHECK_INT(a.dropped, 1);
        CHECK(a.redacted == NULL);
        CHECK_INT(a.ninv, 0);
        analysis_free(&a);
    }
}

static void test_invocation_text(void)
{
    struct analysis a;
    analyze("A=1 TOKEN=x make -C dir build && sudo git pull", &a);
    CHECK_INT(a.ninv, 2);
    CHECK_STR(a.inv[0].text, "A=1 TOKEN=<redacted> make -C dir build");
    CHECK_STR(a.inv[0].tool, "make");
    CHECK_STR(a.inv[0].coarse, "make");
    CHECK_STR(a.inv[1].text, "git pull");
    CHECK_STR(a.inv[1].coarse, "git:pull");
    analysis_free(&a);

    analyze("find . -exec sh -c 'curl -u me:pw x' _ {} \\;", &a);
    CHECK_INT(a.ninv, 2);
    CHECK_STR(a.inv[0].coarse, "find");
    CHECK_STR(a.inv[0].text, "find . -exec sh -c 'curl -u me:<redacted> x' _ {} \\;");
    CHECK_STR(a.inv[1].coarse, "curl");
    analysis_free(&a);
}

/* sh -c nested n deep around ls -a. */
static char *nest(int n)
{
    char *cmd = xstrdup("ls -a");
    for (int i = 0; i < n; i++) {
        char *q = redact_quote(cmd);
        struct buf b = BUF_INIT;
        buf_printf(&b, "sh -c %s", q);
        free(q);
        free(cmd);
        cmd = buf_detach(&b);
    }
    return cmd;
}

static void test_depth(void)
{
    struct analysis a;
    char *cmd = nest(3);
    analyze(cmd, &a);
    CHECK_INT(a.ninv, 1);
    analysis_free(&a);
    free(cmd);

    cmd = nest(6);
    analyze(cmd, &a);
    CHECK_INT(a.ninv, 0);
    CHECK_STR(a.redacted, cmd);
    analysis_free(&a);
    free(cmd);
}

void suite_analyze(void)
{
    RUN(test_commands);
    RUN(test_dropped);
    RUN(test_invocation_text);
    RUN(test_depth);
}
