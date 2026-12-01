#include "test.h"

#include "redact.h"

#include <math.h>
#include <stdlib.h>

#define GHP "ghp_abcdefghijklmnopqrstuvwxyz0123456789"

/* Words judged alone, with no command around them. */
static void test_words(void)
{
    static const struct {
        const char *word, *want; /* want NULL: unchanged */
    } cases[] = {
        /* Assignments and --flag=value with secret-sounding names. */
        {"GITHUB_TOKEN=abc", "GITHUB_TOKEN=<redacted>"},
        {"PGPASSWORD=x", "PGPASSWORD=<redacted>"},
        {"OPENAI_API_KEY=x", "OPENAI_API_KEY=<redacted>"},
        {"KEY=x", "KEY=<redacted>"},
        {"PATH=/usr/bin", NULL},
        {"BYPASS_CACHE=1", NULL},
        {"TOKEN=", NULL},
        {"API_TOKEN[prod]=abc", "API_TOKEN[prod]=<redacted>"},
        {"TOKEN_FILE[prod]=/x", NULL},
        {"--token=abc", "--token=<redacted>"},
        {"--apiKey=abc", "--apiKey=<redacted>"},
        {"--token-file=/x", NULL},
        {"--no-auth=1", NULL},
        {"--color=auto", NULL},
        {"--auth=abc", "--auth=<redacted>"},
        {"--authorization=abc", "--authorization=<redacted>"},
        {"--author=foo", NULL},
        {"--certificate-authority=ca.pem", NULL},

        /* A reference or a placeholder names a secret without holding it. */
        {"PGPASSWORD=$PGPASSWORD", NULL},
        {"--token=${TOKEN}", NULL},
        {"--token=\"$TOKEN\"", NULL},
        {"--token=$1", NULL},
        {"--token=$TOKEN-x", "--token=<redacted>"},
        {"--token=${TOKEN", "--token=<redacted>"},
        {"--token=$", "--token=<redacted>"},
        {"--token=$@", "--token=<redacted>"},
        {"--token=<token>", NULL},
        {"--token=<redacted>", NULL},

        /* Headers, URLs and key material. */
        {"Authorization: Bearer abc", "Authorization: <redacted>"},
        {"Authorization: Bearer $TOKEN", NULL},
        {"Authorization: <redacted>", NULL},
        {"X-Api-Key:abc", "X-Api-Key:<redacted>"},
        {"PRIVATE-TOKEN: x", "PRIVATE-TOKEN: <redacted>"},
        {"Authorization:", NULL},
        {"Authorization:  ", NULL},
        {"https://u:pw@host/x", "https://u:<redacted>@host/x"},
        {"https://u:$PASS@host/x", NULL},
        {"postgres://app:pw@db:5432/x", "postgres://app:<redacted>@db:5432/x"},
        {"ssh://git@github.com/x", NULL},
        {"https://u:@host", NULL},
        {"https://h/p?a=1&token=zz#f", "https://h/p?a=1&token=<redacted>#f"},
        {"https://h/p?token=$TOKEN", NULL},
        {"https://h/p?X-Amz-Signature=abc&sig=def",
         "https://h/p?X-Amz-Signature=<redacted>&sig=<redacted>"},
        {"https://h/p?flag&x=&y", NULL},
        {"a=https://h/?k=v b=ftp://x", NULL},
        {"-----BEGIN RSA PRIVATE KEY-----MIIabc-----END", "<redacted>"},
        {"-----BEGIN CERTIFICATE-----", NULL},

        /* "key": "value" pairs, as in a JSON body. */
        {"{\"password\":\"hunter2\"}", "{\"password\":\"<redacted>\"}"},
        {"{\"user\":\"bob\",\"api_key\":\"k1\"}", "{\"user\":\"bob\",\"api_key\":\"<redacted>\"}"},

        /* Known token shapes, anywhere in a word; mid-word only behind a distinctive prefix. */
        {GHP, "<redacted>"},
        {"url=" GHP, "url=<redacted>"},
        {"x" GHP, "x<redacted>"},
        {"xxoxb-1234567890-abcdef", "x<redacted>"},
        {"ghp_short", NULL},
        {"AKIAIOSFODNN7EXAMPLE", "<redacted>"},
        {"xoxb-1234567890-abcdef", "<redacted>"},
        {"sk-proj-abcdefghijklmnopqrstuvwx", "<redacted>"},
        {"mask-abcdefghijklmnopqrstuvwxyz", NULL},
        {"eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxIn0.abc123def", "<redacted>"},
        {"eyJust-a-long-word-without-any-dots", NULL},

        /* Entropy: long, mixed, generated-looking runs without path separators. */
        {"aB3dE5fG7hJ9kL1mN3pQ5", "<redacted>"},
        {"sha256:3f2a9c1e0b7d4a6f8e2c1b0a9d8e7f6a5b4c3d2e1f0a9b8c7d6e5f4a3b2c1d0e",
         "sha256:<redacted>"},
        {"3f2a9c1e0b7d4a6f8e2c1b0a9d8e7f6a5b4c3d2e", "<redacted>"},
        {"550e8400-e29b-41d4-a716-446655440000", "<redacted>"},
        {"k9x2m4p7q1w8e3r6t5y0u2i4o6", "<redacted>"},
        {"my-feature-branch-v2-final", NULL},
        {"release-2026-11-06-hotfix", NULL},
        {"test_something_long_name_v2", NULL},
        {"--max-old-space-size=4096", NULL},
        {"/usr/local/aB3dE5fG7hJ9kL1mN3pQ5", NULL},
        {"cd aB3dE5fG7hJ9kL1mN3pQ5", NULL},
        {"", NULL},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        char *got = redact_word(cases[k].word);
        if (got && cases[k].want ? strcmp(got, cases[k].want) != 0 : got != cases[k].want)
            test_fail(__FILE__, __LINE__, "redact_word(\"%s\") = \"%s\", want \"%s\"",
                      cases[k].word, got ? got : "(null)",
                      cases[k].want ? cases[k].want : "(null)");
        free(got);
    }
}

/* Split a test command at spaces, with single quotes holding a word together. */
static size_t split(const char *cmd, char **w, size_t cap)
{
    size_t n = 0;
    for (const char *p = cmd; *p && n < cap;) {
        if (*p == ' ') {
            p++;
            continue;
        }
        const char *end = *p == '\'' ? strchr(p + 1, '\'') : strchr(p, ' ');
        if (*p == '\'') {
            w[n++] = xstrndup(p + 1, (size_t)(end - p - 1));
            p = end + 1;
        } else {
            w[n++] = end ? xstrndup(p, (size_t)(end - p)) : xstrdup(p);
            p = end ? end : p + strlen(p);
        }
    }
    return n;
}

/* The words joined again, with each changed one in place and any spaced one quoted. */
static char *join(char **w, char **out, size_t n)
{
    struct buf b = BUF_INIT;
    buf_put(&b, "", 0);
    for (size_t k = 0; k < n; k++) {
        const char *s = out[k] ? out[k] : w[k];
        buf_printf(&b, strchr(s, ' ') ? "%s'%s'" : "%s%s", k ? " " : "", s);
    }
    return buf_detach(&b);
}

typedef size_t (*command_fn)(const char *const *w, size_t n, char **out);

static void check_command(command_fn fn, const char *name, const char *cmd, const char *want,
                          int line)
{
    char *w[16], *out[16];
    size_t n = split(cmd, w, 16);
    size_t changed = fn((const char *const *)w, n, out);
    char *got = join(w, out, n);
    if (strcmp(got, want ? want : cmd) != 0 || (changed > 0) != (want != NULL))
        test_fail(__FILE__, line, "%s(\"%s\") = \"%s\" (%zu changed), want \"%s\"", name, cmd, got,
                  changed, want ? want : cmd);
    for (size_t k = 0; k < n; k++) {
        free(w[k]);
        free(out[k]);
    }
    free(got);
}

/* Words judged by the command around them. */
static void test_commands(void)
{
    static const struct {
        const char *cmd, *want; /* want NULL: unchanged */
    } cases[] = {
        /* The word after a flag that takes a secret. */
        {"x --password abc", "x --password <redacted>"},
        {"x --client-secret abc", "x --client-secret <redacted>"},
        {"x --password-stdin abc", NULL},
        {"x --password=x abc", "x --password=<redacted> abc"},
        {"openssl -passin abc", "openssl -passin <redacted>"},
        {"x -p abc", NULL},
        {"x - abc", NULL},
        {"x main abc", NULL},
        {"git commit --author 'A <a@b>'", NULL},
        {"x --oauth-token abc", "x --oauth-token <redacted>"},
        {"x --password <password>", NULL},
        {"x --token $TOKEN", NULL},
        {"x -H 'Authorization: Bearer abc'", "x -H 'Authorization: <redacted>'"},

        /* Tools whose short flags carry secrets. */
        {"sshpass -p abc ssh h", "sshpass -p <redacted> ssh h"},
        {"redis-cli -a abc ping", "redis-cli -a <redacted> ping"},
        {"mysql -p db", NULL},
        {"mysql -uroot -pS3cret db", "mysql -uroot -p<redacted> db"},
        {"mysql -psecret abc", "mysql -p<redacted> abc"},
        {"mysql -p$MYSQL_PWD db", NULL},
        {"sudo mysql -pS3cret", "sudo mysql -p<redacted>"},
        {"curl -u user:pw x", "curl -u user:<redacted> x"},
        {"curl --user user:pw x", "curl --user user:<redacted> x"},
        {"curl --user=me:pw x", "curl --user=me:<redacted> x"},
        {"curl -U proxy:pw x", "curl -U proxy:<redacted> x"},
        {"curl -u me:$PASS x", NULL},
        {"curl -u user x", NULL},
        {"curl -u user: x", NULL},
        {"curl -uuser:pw x", "curl -uuser:<redacted> x"},
        {"curl -uuser x", NULL},
        {"curl -u " GHP ":x-oauth-basic x", "curl -u <redacted>:<redacted> x"},
        {"curl -u " GHP " x", "curl -u <redacted> x"},
        {"curl -u" GHP " x", "curl -u<redacted> x"},
        {"curl -d '{\"password\":\"hunter2\"}' x", "curl -d {\"password\":\"<redacted>\"} x"},
        {"docker login -u a -p secretvalue", "docker login -u a -p <redacted>"},
        {"docker login -psecretvalue r", "docker login -p<redacted> r"},
        {"docker run -p 8080:80 img", NULL},
        {"podman login -p pw r", "podman login -p <redacted> r"},

        /* Values a tool's own syntax marks as secret. */
        {"kubectl create secret generic s --from-literal=password=hunter2",
         "kubectl create secret generic s --from-literal=password=<redacted>"},
        {"kubectl create secret generic s --from-literal db=hunter2",
         "kubectl create secret generic s --from-literal db=<redacted>"},
        {"kubectl create configmap c --from-literal=a=b", NULL},
        {"aws configure set aws_secret_access_key abc",
         "aws configure set aws_secret_access_key <redacted>"},
        {"aws configure get aws_secret_access_key --profile p", NULL},
        {"aws configure set region eu-west-1", NULL},
        {"npm config set //r/:_authToken abc123", "npm config set //r/:_authToken <redacted>"},
        {"npm config set //r/:_authToken=abc123", "npm config set //r/:_authToken=<redacted>"},
        {"npm config set registry https://r", NULL},
        {"yarn config set npmAuthToken abc", "yarn config set npmAuthToken <redacted>"},
        {"htpasswd -b f user hunter2", "htpasswd -b f user <redacted>"},
        {"htpasswd -nb user hunter2", "htpasswd -nb user <redacted>"},
        {"htpasswd -c f user", NULL},
        {"htpasswd -b f user \"$PW\"", NULL},

        /* A here-string feeding a command that reads a secret on stdin. */
        {"sudo -S ls <<< hunter2", "sudo -S ls <<< <redacted>"},
        {"sudo -S ls <<<hunter2", "sudo -S ls <<<<redacted>"},
        {"sudo -S ls <<< $PW", NULL},
        {"sudo -S ls <<<", NULL},
        {"sudo -S x <<< " GHP, "sudo -S x <<< <redacted>"},
        {"cat <<< hunter2", NULL},
        {"", NULL},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++)
        check_command(redact_command, "redact_command", cases[k].cmd, cases[k].want, __LINE__);
}

static void test_stdin(void)
{
    static const struct {
        const char *cmd;
        int reads;
    } readers[] = {
        {"sudo -S ls", 1},
        {"sudo -kS ls", 1},
        {"sudo -u root --stdin ls", 1},
        {"sudo ls", 0},
        {"sudo -k1 ls", 0},
        {"docker login -u me --password-stdin", 1},
        {"docker push --password-stdin", 0},
        {"gh auth login --with-token", 1},
        {"chpasswd", 1},
        {"/usr/sbin/chpasswd", 1},
        {"vade redact --value", 1},
        {"vade redact", 0},
        {"", 0},
    };
    for (size_t k = 0; k < ARRAY_LEN(readers); k++) {
        char *w[16];
        size_t n = split(readers[k].cmd, w, 16);
        if (redact_reads_secret((const char *const *)w, n) != readers[k].reads)
            test_fail(__FILE__, __LINE__, "redact_reads_secret(\"%s\") != %d", readers[k].cmd,
                      readers[k].reads);
        for (size_t m = 0; m < n; m++)
            free(w[m]);
    }

    static const struct {
        const char *cmd, *want;
    } writers[] = {
        {"echo hunter2", "echo <redacted>"},
        {"echo -n hunter2", "echo -n <redacted>"},
        {"echo -ne a b", "echo -ne <redacted> <redacted>"},
        {"echo -x hunter2", "echo <redacted> <redacted>"},
        {"printf %s pw", "printf <redacted> <redacted>"},
        {"builtin echo pw", "builtin echo <redacted>"},
        {"echo $PW", NULL},
        {"echo", NULL},
        {"cat f", NULL},
    };
    for (size_t k = 0; k < ARRAY_LEN(writers); k++)
        check_command(redact_piped, "redact_piped", writers[k].cmd, writers[k].want, __LINE__);
}

static void test_pairs(void)
{
    static const struct {
        const char *in, *want;
        size_t n;
    } cases[] = {
        {"{\"password\":\"hunter2\"}", "{\"password\":\"<redacted>\"}", 1},
        {"{\"password\": \"hunter2\", \"user\": \"bob\"}",
         "{\"password\": \"<redacted>\", \"user\": \"bob\"}", 1},
        {"{'api_key' : 'k1', 'token':'t2'}", "{'api_key' : '<redacted>', 'token':'<redacted>'}", 2},
        {"{\"token\":\"a\\\"b\"}", "{\"token\":\"<redacted>\"}", 1},
        {"{\"password\": \"$PW\"}", "{\"password\": \"$PW\"}", 0},
        {"{\"password\": 5}", "{\"password\": 5}", 0},
        {"\"password\" is a word", "\"password\" is a word", 0},
        {"{\"secret\": \"open", "{\"secret\": \"open", 0},
        {"'{\"password\": \"hunter2\"}'", "'{\"password\": \"<redacted>\"}'", 1},
        {"{\"a\": \"b\", \"secret\": \"c\"}", "{\"a\": \"b\", \"secret\": \"<redacted>\"}", 1},
        {"\"k\" : x", "\"k\" : x", 0},
        {"\"open", "\"open", 0},
        {"", "", 0},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct buf out = BUF_INIT;
        CHECK_INT((int)redact_pairs(cases[k].in, &out), (int)cases[k].n);
        CHECK_STR(buf_str(&out), cases[k].want);
        buf_free(&out);
    }
}

static void test_entropy(void)
{
    CHECK(fabs(redact_entropy("aaaa", 4)) < 1e-9);
    CHECK(fabs(redact_entropy("ab", 2) - 1.0) < 1e-9);
    CHECK(fabs(redact_entropy("abcd", 4) - 2.0) < 1e-9);
    CHECK(fabs(redact_entropy("", 0)) < 1e-9);
}

static void test_quote(void)
{
    static const struct {
        const char *in, *want;
    } cases[] = {
        {"abc", "abc"},
        {"", "''"},
        {"a b", "'a b'"},
        {"it's", "\"it's\""},
        {"it's $x", "'it'\\''s $x'"},
        {"<redacted>", "<redacted>"},
        {"--t=<redacted>", "--t=<redacted>"},
        {"a<b", "'a<b'"},
        {"user@host:/p,q", "user@host:/p,q"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        char *got = redact_quote(cases[k].in);
        CHECK_STR(got, cases[k].want);
        free(got);
    }
}

static void test_tools(void)
{
    CHECK(redact_denied("pass", "pass"));
    CHECK(redact_denied("op", "op"));
    CHECK(redact_denied("security", "security"));
    CHECK(redact_denied("git-credential-osxkeychain", "git-credential-osxkeychain"));
    CHECK(redact_denied("git", "git:credential"));
    CHECK(!redact_denied("git", "git:commit"));
    CHECK(!redact_denied("passwd", "passwd"));
}

void suite_redact(void)
{
    RUN(test_words);
    RUN(test_commands);
    RUN(test_stdin);
    RUN(test_pairs);
    RUN(test_entropy);
    RUN(test_quote);
    RUN(test_tools);
}
