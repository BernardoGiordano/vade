#include "test.h"

#include "sig.h"

#include <stdlib.h>

/* Split on spaces; the tests below need no quoting. */
static size_t split(const char *s, char *storage, size_t cap, const char **argv, size_t max)
{
    size_t argc = 0;
    snprintf(storage, cap, "%s", s);
    for (char *t = strtok(storage, " "); t && argc < max; t = strtok(NULL, " "))
        argv[argc++] = t;
    return argc;
}

static void test_derive(void)
{
    static const struct {
        const char *cmd, *coarse, *fine;
    } cases[] = {
        {"git merge --no-ff main", "git:merge", "git:merge:--no-ff"},
        {"tshark -r cap.pcap -Y http.host", "tshark", "tshark::-Y,-r"},
        {"docker compose up -d --build", "docker:compose-up", "docker:compose-up:--build,-d"},
        {"docker compose -f x.yml up", "docker:compose-up", "docker:compose-up:-f"},
        {"docker -H tcp://h ps -a", "docker:ps", "docker:ps:-H,-a"},
        {"git -C /x pull --rebase", "git:pull", "git:pull:--rebase,-C"},
        {"git stash pop", "git:stash-pop", "git:stash-pop"},
        {"git remote -v", "git:remote", "git:remote:-v"},
        {"git --version", "git", "git::--version"},
        {"/usr/bin/git status", "git:status", "git:status"},
        {"git", "git", "git"},
        {"git Merge", "git", "git"},
        {"git -- status", "git", "git"},
        {"aws s3 cp a b --region x", "aws:s3-cp", "aws:s3-cp:--region"},
        {"aws --profile p s3 ls", "aws:s3-ls", "aws:s3-ls:--profile"},
        {"gcloud compute instances list", "gcloud:compute-instances-list",
         "gcloud:compute-instances-list"},
        {"gcloud run deploy svc", "gcloud:run-deploy", "gcloud:run-deploy"},
        {"cargo +nightly build --release", "cargo:build", "cargo:build:--release"},
        {"kubectl -n prod get pods", "kubectl:get", "kubectl:get:-n"},
        {"gh pr create --fill", "gh:pr-create", "gh:pr-create:--fill"},
        {"gh api repos/x/y", "gh:api", "gh:api"},
        {"brew services start x", "brew:services-start", "brew:services-start"},
        {"npm run build", "npm:run", "npm:run"},
        {"ls -la", "ls", "ls::-la"},
        {"ls -l -a -l", "ls", "ls::-a,-l"},
        {"head -n5 f", "head", "head::-n"},
        {"head -5 f", "head", "head::-5"},
        {"find . -print0 -maxdepth 2", "find", "find::-maxdepth,-print0"},
        {"curl --data=x --data=y", "curl", "curl::--data"},
        {"grep -- -v file", "grep", "grep"},
        {"mysql -uroot -pX -hdb", "mysql", "mysql::-h,-p,-u"},
        {"psql --host=db -Upostgres", "psql", "psql::--host,-U"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        char storage[256];
        const char *argv[16];
        struct sig s;
        size_t argc = split(cases[k].cmd, storage, sizeof storage, argv, 16);
        sig_derive(argv, argc, &s);
        CHECK_STR(s.coarse, cases[k].coarse);
        CHECK_STR(s.fine, cases[k].fine);
        sig_free(&s);
        CHECK(s.fine == NULL);
    }

    struct sig s;
    sig_derive(NULL, 0, &s);
    CHECK_STR(s.fine, "");
    sig_free(&s);
}

static void test_flag(void)
{
    static const struct {
        const char *word, *want;
    } cases[] = {
        {"-", NULL},
        {"--", NULL},
        {"--=x", NULL},
        {"-.5", NULL},
        {"main", NULL},
        {"--a=b", "--a"},
        {"-Wall", "-Wall"},
        {"-xvf", "-xvf"},
        {"-n5", "-n"},
        {"-9", "-9"},
        {"-I/usr", "-I"},
        {"-Wno-x", "-Wno-x"},
        {"--no-ff", "--no-ff"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        char out[64];
        int ok = sig_flag(cases[k].word, out, sizeof out);
        CHECK_INT(ok, cases[k].want != NULL);
        if (ok && cases[k].want)
            CHECK_STR(out, cases[k].want);
    }
    char small[4];
    CHECK(sig_flag("--verbose", small, sizeof small));
    CHECK_STR(small, "--v");
    CHECK(!sig_flag("-x", small, 0));
}

static void test_words(void)
{
    CHECK_STR(sig_basename("/usr/bin/git"), "git");
    CHECK_STR(sig_basename("git"), "git");
    CHECK_STR(sig_basename("./build.sh"), "build.sh");
    CHECK(sig_is_assignment("A=1"));
    CHECK(sig_is_assignment("_x+=2"));
    CHECK(sig_is_assignment("PATH="));
    CHECK(!sig_is_assignment("1A=1"));
    CHECK(!sig_is_assignment("a"));
    CHECK(!sig_is_assignment("=x"));
    CHECK(!sig_is_assignment("a-b=1"));
}

static void test_unwrap(void)
{
    static const struct {
        const char *cmd;
        size_t self_end, next;
        int script;
        size_t script_end;
    } cases[] = {
        {"sudo -u bob git pull", 0, 3, 0, 0},
        {"sudo -i", 2, 2, 0, 0},
        {"env -i A=1 B=2 make", 0, 4, 0, 0},
        {"env - FOO=1 cmd", 0, 3, 0, 0},
        {"xargs -n1 rm", 2, 2, 0, 0},
        {"xargs -I {} rm {}", 3, 3, 0, 0},
        {"timeout -s KILL 30 make test", 4, 4, 0, 0},
        {"nohup", 1, 1, 0, 0},
        {"command -v git", 3, 3, 0, 0},
        {"command git status", 0, 1, 0, 0},
        {"uv run --with x pytest -q", 4, 4, 0, 0},
        {"npx -p pkg tool", 0, 3, 0, 0},
        {"python3 -m pip install x", 0, 2, 0, 0},
        {"python3 -W ignore -m venv .venv", 0, 4, 0, 0},
        {"python3 script.py", 2, 2, 0, 0},
        {"python3 -c x", 3, 3, 0, 0},
        {"python3 -u", 2, 2, 0, 0},
        {"bash -lc script", 0, 2, 1, 3},
        {"bash -o pipefail -c x", 0, 4, 1, 5},
        {"zsh --rcfile f --login -c x", 0, 5, 1, 6},
        {"bash -c -- x", 0, 3, 1, 4},
        {"bash script.sh", 2, 2, 0, 0},
        {"bash -c", 2, 2, 0, 0},
        {"ssh -p 22 host uptime -s", 4, 4, 1, 6},
        {"ssh host", 2, 2, 0, 0},
        {"eval echo hi", 0, 1, 1, 3},
        {"watch -n 1 kubectl get pods", 3, 3, 1, 6},
        {"git status", 2, 2, 0, 0},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        char storage[256];
        const char *argv[16];
        struct unwrap u;
        size_t argc = split(cases[k].cmd, storage, sizeof storage, argv, 16);
        sig_unwrap(argv, argc, &u);
        if (u.self_end != cases[k].self_end || u.next != cases[k].next ||
            u.script != cases[k].script || u.script_end != cases[k].script_end)
            test_fail(__FILE__, __LINE__, "%s: got self_end %zu next %zu script %d end %zu",
                      cases[k].cmd, u.self_end, u.next, u.script, u.script_end);
    }
    struct unwrap u;
    sig_unwrap(NULL, 0, &u);
    CHECK_INT(u.next, 0);
}

void suite_sig(void)
{
    RUN(test_derive);
    RUN(test_flag);
    RUN(test_words);
    RUN(test_unwrap);
}
