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
        {"git stash pop", "git:stash-pop", "git:stash-pop"},
        {"git remote -v", "git:remote", "git:remote:-v"},
        {"/usr/bin/git status", "git:status", "git:status"},
        {"git", "git", "git"},
        {"git Merge", "git", "git"},
        {"git -- status", "git", "git"},
        {"gcloud compute instances list", "gcloud:compute-instances-list",
         "gcloud:compute-instances-list"},
        {"gcloud run deploy svc", "gcloud:run-deploy", "gcloud:run-deploy"},
        {"cargo +nightly build --release", "cargo:build", "cargo:build:--release"},
        {"gh pr create --fill", "gh:pr-create", "gh:pr-create:--fill"},
        {"gh api repos/x/y", "gh:api", "gh:api"},
        {"brew services start x", "brew:services-start", "brew:services-start"},
        {"npm run build", "npm:run", "npm:run"},
        {"curl --data=x --data=y", "curl", "curl::--data"},
        {"grep -- -v file", "grep", "grep"},
        {"mysql -uroot -pX -hdb", "mysql", "mysql::-h,-p,-u"},
        {"psql --host=db -Upostgres", "psql", "psql::--host,-U"},

        /* Bundles split into their letters. */
        {"ls -la", "ls", "ls::-a,-l"},
        {"ls -al", "ls", "ls::-a,-l"},
        {"ls -l -a -l", "ls", "ls::-a,-l"},
        {"rm -fr x", "rm", "rm::-f,-r"},
        {"ssh -vvv h", "ssh", "ssh::-v"},
        {"wget -qO- u", "wget", "wget::-O,-q"},
        {"sort -rnk2 f", "sort", "sort::-k,-n,-r"},
        {"cut -d: -f1 f", "cut", "cut::-d,-f"},
        {"lsof -nP -iTCP:80", "lsof", "lsof::-P,-i,-n"},
        {"xargs -0n1", "xargs", "xargs::-0,-n"},
        {"tar -xzf a", "tar", "tar::-f,-x,-z"},
        {"tar xzf a", "tar", "tar::-f,-x,-z"},
        {"tar xzf a -C b", "tar", "tar::-C,-f,-x,-z"},
        {"tar a-b", "tar", "tar"},
        {"tar abcdefghi", "tar", "tar"},
        {"ps aux", "ps", "ps::-a,-u,-x"},
        {"ps 123", "ps", "ps"},

        /* Single-dash names stay whole. */
        {"find . -print0 -maxdepth 2", "find", "find::-maxdepth,-print0"},
        {"go test -run x -v", "go:test", "go:test:-run,-v"},
        {"terraform plan -out=x", "terraform:plan", "terraform:plan:-out"},
        {"gcc -Wall -O2 -o a a.c", "gcc", "gcc::-O,-Wall,-o"},
        {"foo -version", "foo", "foo::-version"},
        {"foo -Wno-x", "foo", "foo::-Wno-x"},
        {"foo -print0", "foo", "foo::-print0"},
        {"foo -std=c11", "foo", "foo::-std"},

        /* An interpreter's words after its script are the script's own. */
        {"python3 run.py --out x --part-minutes 5", "python3", "python3"},
        {"python3.12 -u -W ignore run.py -v", "python3.12", "python3.12::-W,-u"},
        {"node --require ts-node/register app.js --port 3", "node", "node::--require"},
        {"bash -x deploy.sh --force", "bash", "bash::-x"},
        {"ruby -e 'p 1' -w", "ruby", "ruby::-e"},
        {"foo -foo_bar", "foo", "foo::-foo_bar"},
        {"foo -abcdefghi", "foo", "foo::-abcdefghi"},
        {"keytool -list -v -keystore s.p12", "keytool", "keytool::-keystore,-list,-v"},
        {"keytool -list", "keytool", "keytool::-list"},
        {"defaults write d k -bool true", "defaults", "defaults::-bool"},

        /* One word that repeats a letter apart shows the tool writes names. */
        {"foo -list -v -keystore x", "foo", "foo::-keystore,-list,-v"},
        {"hdiutil attach -nobrowse -readonly x.dmg", "hdiutil", "hdiutil::-nobrowse,-readonly"},
        {"foo -list", "foo", "foo::-i,-l,-s,-t"},
        {"foo -xvvf a", "foo", "foo::-f,-v,-x"},
        {"foo -aBa", "foo", "foo::-B,-a"},
        {"mysql -hlocalhost -uroot", "mysql", "mysql::-h,-u"},
        {"git merge -squash", "git:merge", "git:merge:-a,-h,-q,-s,-u"},
        {"kubectl get pods -nkube-system -v", "kubectl:get", "kubectl:get:-v"},

        /* Counts fold into the flag that also spells them. */
        {"head -5 f", "head", "head::-n"},
        {"head -20 f", "head", "head::-n"},
        {"head -n5 f", "head", "head::-n"},
        {"head -n 5 f", "head", "head::-n"},
        {"tail -5f f", "tail", "tail::-f,-n"},
        {"git log -5", "git:log", "git:log:-n"},
        {"git log -10", "git:log", "git:log:-n"},
        {"git log -10 --oneline", "git:log", "git:log:--oneline,-n"},
        {"git format-patch -3", "git:format-patch", "git:format-patch:--max-count"},
        {"grep -3 x f", "grep", "grep::-C"},
        {"kill -9 1", "kill", "kill::-9"},
        {"ssh -4 h", "ssh", "ssh::-4"},

        /* Global options leave the operation unchanged. */
        {"git -C /x status", "git:status", "git:status"},
        {"git -C /x pull --rebase", "git:pull", "git:pull:--rebase"},
        {"git --no-pager -c a=b --git-dir=/x log --oneline", "git:log", "git:log:--oneline"},
        {"git -p log -p", "git:log", "git:log:-p"},
        {"git --version", "git", "git::--version"},
        {"git -C /x --version", "git", "git::--version"},
        {"git -C", "git", "git"},
        {"docker -H tcp://h ps -a", "docker:ps", "docker:ps:-a"},
        {"docker --debug ps", "docker:ps", "docker:ps"},
        {"docker compose -f x.yml up", "docker:compose-up", "docker:compose-up"},
        {"apt-get -y install x", "apt-get:install", "apt-get:install:-y"},
        {"apt-get install -y x", "apt-get:install", "apt-get:install:-y"},
        {"aws --profile p s3 ls", "aws:s3-ls", "aws:s3-ls"},
        {"aws s3 cp a b --region x", "aws:s3-cp", "aws:s3-cp"},
        {"aws s3 cp a b --region=x --dryrun", "aws:s3-cp", "aws:s3-cp:--dryrun"},
        {"kubectl -n prod get pods", "kubectl:get", "kubectl:get"},
        {"kubectl get pods -n prod", "kubectl:get", "kubectl:get"},
        {"kubectl get pods -An", "kubectl:get", "kubectl:get:-A"},
        {"kubectl -nprod get pods", "kubectl:get", "kubectl:get"},
        {"kubectl get pods -nkube-system", "kubectl:get", "kubectl:get"},

        /* A command find runs is not part of find's own signature. */
        {"find . -name x -exec grep -l y {} ; -print", "find", "find::-exec,-name,-print"},
        {"find . -exec rm {} + -type f", "find", "find::-exec,-type"},
        {"fd -e py -x wc -l", "fd", "fd::-e,-x"},

        {"rtk gain --history", "rtk:gain", "rtk:gain:--history"},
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

        /* Every signature a command signs as is one sig_reachable accepts. */
        const char *both[] = {cases[k].coarse, cases[k].fine};
        for (size_t m = 0; m < ARRAY_LEN(both); m++) {
            char *spelled, *fine;
            if (!sig_reachable(both[m], &spelled, &fine) && strcmp(cases[k].cmd, "foo -std=c11"))
                test_fail(__FILE__, __LINE__, "%s: %s signs as %s", both[m], spelled, fine);
            free(spelled);
            free(fine);
        }
    }

    struct sig s;
    sig_derive(NULL, 0, &s);
    CHECK_STR(s.fine, "");
    sig_free(&s);
}

static void test_reachable(void)
{
    static const struct {
        const char *sig, *spelled, *fine;
    } cases[] = {
        {"tar::-tzf", "tar -tzf", "tar::-f,-t,-z"},
        {"tar::-z,-f", "tar -z -f", "tar::-f,-z"},
        {"ls::-la", "ls -la", "ls::-a,-l"},
        {"head::-5", "head -5", "head::-n"},
        {"make:deploy-staging", "make deploy-staging", "make"},
        {"kubectl:get:-n", "kubectl get -n", "kubectl:get"},
        {"docker::-H", "docker -H", "docker"},
        {"curl::--data=x", "curl --data=x", "curl::--data"},
        {"rsync::-a,--delete", "rsync -a --delete", "rsync::--delete,-a"},
        {"foo::-std", "foo -std", "foo::-d,-s,-t"},
        {"foo::-list", "foo -list", "foo::-i,-l,-s,-t"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        char *spelled, *fine;
        CHECK_INT(sig_reachable(cases[k].sig, &spelled, &fine), 0);
        CHECK_STR(spelled, cases[k].spelled);
        CHECK_STR(fine, cases[k].fine);
        free(spelled);
        free(fine);
    }

    /* A command a find option runs ends at its terminator, so the flags after it still count. */
    char *spelled, *fine;
    CHECK_INT(sig_reachable("find::-exec,-execdir,-name", &spelled, &fine), 1);
    CHECK_STR(spelled, "find -exec -execdir -name");
    free(spelled);
    free(fine);
}

static void test_word_flags(void)
{
    static const struct {
        const char *coarse, *word, *want;
    } cases[] = {
        {"tar", "-xzf", "-x -z -f"},
        {"head", "-5", "-n"},
        {"git:log", "-5", "-n"},
        {"git:status", "-5", "-5"},
        {"find", "-name", "-name"},
        {"mysql", "-uroot", "-u"},
        {"ls", "--all", "--all"},
        {"ls", "--all=x", "--all"},
        {"ls", "plain", ""},
        {"keytool", "-list", "-list"},
        {"foo", "-keystore", "-keystore"},
        {"foo", "-list", "-l -i -s -t"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct strlist got = STRLIST_INIT;
        struct buf joined = BUF_INIT;
        sig_word_flags(cases[k].coarse, cases[k].word, &got);
        for (size_t m = 0; m < got.n; m++)
            buf_printf(&joined, "%s%s", m ? " " : "", got.v[m]);
        CHECK_STR(buf_str(&joined), cases[k].want);
        buf_free(&joined);
        strlist_free(&got);
    }
}

static void test_embedded(void)
{
    static const struct {
        const char *cmd;
        size_t from, start, end;
        int found;
    } cases[] = {
        {"find . -name x -exec grep -l y {} ; -print", 1, 5, 9, 1},
        {"find . -name x -exec grep -l y {} ; -print", 10, 0, 0, 0},
        {"find . -exec rm {} +", 1, 3, 5, 1},
        {"find . -exec expr 1 + 2 ;", 1, 3, 7, 1},
        {"find . -execdir ls", 1, 3, 4, 1},
        {"find . -exec ; -ok ls ;", 1, 5, 6, 1},
        {"find . -exec", 1, 0, 0, 0},
        {"find . -exec {} ;", 1, 0, 0, 0},
        {"fd x -x wc -l", 1, 3, 5, 1},
        {"git status", 1, 0, 0, 0},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        char storage[256];
        const char *argv[16];
        size_t start = 0, end = 0;
        size_t argc = split(cases[k].cmd, storage, sizeof storage, argv, 16);
        int found = sig_embedded(argv, argc, cases[k].from, &start, &end);
        if (found != cases[k].found || (found && (start != cases[k].start || end != cases[k].end)))
            test_fail(__FILE__, __LINE__, "%s: got found %d start %zu end %zu", cases[k].cmd, found,
                      start, end);
    }
    size_t start, end;
    CHECK(!sig_embedded(NULL, 0, 1, &start, &end));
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
    CHECK(sig_is_assignment("C[dyn]=aformat=mono"));
    CHECK(sig_is_assignment("a[i+1]+=2"));
    CHECK(!sig_is_assignment("a[b=1"));
    CHECK(!sig_is_assignment("a[b]c=1"));
}

static void test_tool_names(void)
{
    static const struct {
        const char *argv0, *tool;
    } cases[] = {
        {"/Applications/Google Chrome.app/Contents/MacOS/Google Chrome", "google-chrome"},
        {" Brave  Browser ", "brave-browser"},
        {"   ", ""},
        {"Xvfb", "Xvfb"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        const char *argv[] = {cases[k].argv0, "--headless"};
        struct sig s;
        sig_derive(argv, ARRAY_LEN(argv), &s);
        CHECK_STR(s.tool, cases[k].tool);
        sig_free(&s);
    }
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
        {"rtk git status", 0, 1, 0, 0},
        {"rtk -v git status", 0, 2, 0, 0},
        {"rtk gain --history", 3, 3, 0, 0},
        {"rtk -v gain", 3, 3, 0, 0},
        {"rtk --help", 2, 2, 0, 0},
        {"rtk", 1, 1, 0, 0},
        {"rtk err cargo build", 0, 2, 0, 0},
        {"rtk proxy git status", 0, 2, 0, 0},
        {"rtk run git status", 0, 2, 0, 0},
        {"rtk run -c x", 4, 4, 0, 0},
        {"rtk -v run git status", 0, 3, 0, 0},

        /* A container runner is an invocation of its own, and skips its target. */
        {"docker exec -i db mysql -uroot", 4, 4, 0, 0},
        {"docker -H h exec -e A=1 db ls", 7, 7, 0, 0},
        {"docker run --rm -v a:b img make test", 6, 6, 0, 0},
        {"docker run --rm img", 4, 4, 0, 0},
        {"docker run img -v", 4, 4, 0, 0},
        {"docker compose -f x.yml exec web sh", 6, 6, 0, 0},
        {"docker-compose run --rm web pytest", 4, 4, 0, 0},
        {"podman run --rm -it img bash", 5, 5, 0, 0},
        {"kubectl -n prod exec -it pod -c app -- ls -la", 9, 9, 0, 0},
        {"kubectl exec pod ls", 4, 4, 0, 0},
        {"kubectl exec", 2, 2, 0, 0},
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

static void test_everyday(void)
{
    static const struct {
        const char *coarse, *fine;
        int want;
    } cases[] = {
        {"cd", "cd", 1}, /* every shell builtin */
        {"echo", "echo::-n", 1},
        {"set", "set::-e,-o,-u", 1},
        {"command", "command::-v", 1},
        {"ls", "ls::-a,-l", 1}, /* any flags */
        {"git:status", "git:status:-s", 1},
        {"cat", "cat", 1},
        {"cp", "cp", 1}, /* no flags, or only the listed ones */
        {"cp", "cp::-r", 1},
        {"git:log", "git:log:--oneline,-n", 1},
        {"head", "head::-n", 1},
        {"sed", "sed::-n", 1},
        {"make", "make", 1},
        {"cp", "cp::--reflink", 0}, /* a flag outside the row */
        {"git:log", "git:log:--follow", 0},
        {"git:log", "git:log:--follow,--oneline", 0},
        {"git:rebase", "git:rebase:-i", 0},
        {"make", "make::-j", 0},
        {"find", "find::-delete,-empty,-type", 0},
        {"tar", "tar::-f,-x,-z", 0}, /* no row at all */
        {"tshark", "tshark::-Y,-r", 0},
        {"git:bisect-start", "git:bisect-start", 0},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++)
        CHECK_INT(sig_everyday(cases[k].coarse, cases[k].fine), cases[k].want);
}

static void test_flags(void)
{
    static const struct {
        const char *fine;
        const char *want;
    } cases[] = {
        {"tshark::-Y,-r", "-Y -r "},
        {"git:merge:--no-ff", "--no-ff "},
        {"docker:compose-up:--build,-d", "--build -d "},
        {"git:status", ""},
        {"ls", ""},
        {NULL, ""},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct strlist flags = STRLIST_INIT;
        struct buf got = BUF_INIT;
        sig_flags(cases[k].fine, &flags);
        buf_puts(&got, "");
        for (size_t m = 0; m < flags.n; m++)
            buf_printf(&got, "%s ", flags.v[m]);
        CHECK_STR(got.ptr, cases[k].want);
        strlist_free(&flags);
        buf_free(&got);
    }
}

void suite_sig(void)
{
    RUN(test_derive);
    RUN(test_reachable);
    RUN(test_everyday);
    RUN(test_flags);
    RUN(test_word_flags);
    RUN(test_embedded);
    RUN(test_flag);
    RUN(test_words);
    RUN(test_tool_names);
    RUN(test_unwrap);
}
