#include "test.h"

#include "redact.h"

#include <math.h>
#include <stdlib.h>

#define GHP "ghp_abcdefghijklmnopqrstuvwxyz0123456789"

static void test_words(void)
{
    static const struct {
        const char *word, *prev, *stool, *want; /* want NULL: unchanged */
    } cases[] = {
        /* Assignments and --flag=value with secret-sounding names. */
        {"GITHUB_TOKEN=abc", NULL, NULL, "GITHUB_TOKEN=<redacted>"},
        {"PGPASSWORD=x", NULL, NULL, "PGPASSWORD=<redacted>"},
        {"OPENAI_API_KEY=x", NULL, NULL, "OPENAI_API_KEY=<redacted>"},
        {"KEY=x", NULL, NULL, "KEY=<redacted>"},
        {"PATH=/usr/bin", NULL, NULL, NULL},
        {"BYPASS_CACHE=1", NULL, NULL, NULL},
        {"TOKEN=", NULL, NULL, NULL},
        {"--token=abc", NULL, NULL, "--token=<redacted>"},
        {"--apiKey=abc", NULL, NULL, "--apiKey=<redacted>"},
        {"--token-file=/x", NULL, NULL, NULL},
        {"--no-auth=1", NULL, NULL, NULL},
        {"--color=auto", NULL, NULL, NULL},

        /* The word after a flag that takes a secret. */
        {"abc", "--password", NULL, "<redacted>"},
        {"abc", "--client-secret", NULL, "<redacted>"},
        {"abc", "--password-stdin", NULL, NULL},
        {"abc", "--password=x", NULL, NULL},
        {"abc", "-passin", NULL, "<redacted>"},
        {"abc", "-p", NULL, NULL},
        {"abc", "-", NULL, NULL},
        {"abc", "main", NULL, NULL},
        {"abc", "-p", "sshpass", "<redacted>"},
        {"abc", "-a", "redis-cli", "<redacted>"},
        {"abc", "-p", "mysql", NULL},
        {"user:pw", "-u", "curl", "user:<redacted>"},
        {"user:pw", "--user", "curl", "user:<redacted>"},
        {"user", "-u", "curl", NULL},
        {"user:", "-u", "curl", NULL},

        /* Secrets glued to a short flag. */
        {"-pS3cret", NULL, "mysql", "-p<redacted>"},
        {"-p", NULL, "mysql", NULL},
        {"-uuser:pw", NULL, "curl", "-uuser:<redacted>"},
        {"-uuser", NULL, "curl", NULL},

        /* Headers, URLs and key material. */
        {"Authorization: Bearer abc", "-H", NULL, "Authorization: <redacted>"},
        {"X-Api-Key:abc", NULL, NULL, "X-Api-Key:<redacted>"},
        {"PRIVATE-TOKEN: x", NULL, NULL, "PRIVATE-TOKEN: <redacted>"},
        {"Authorization:", NULL, NULL, NULL},
        {"Authorization:  ", NULL, NULL, NULL},
        {"https://u:pw@host/x", NULL, NULL, "https://u:<redacted>@host/x"},
        {"postgres://app:pw@db:5432/x", NULL, NULL, "postgres://app:<redacted>@db:5432/x"},
        {"ssh://git@github.com/x", NULL, NULL, NULL},
        {"https://u:@host", NULL, NULL, NULL},
        {"https://h/p?a=1&token=zz#f", NULL, NULL, "https://h/p?a=1&token=<redacted>#f"},
        {"https://h/p?X-Amz-Signature=abc&sig=def", NULL, NULL,
         "https://h/p?X-Amz-Signature=<redacted>&sig=<redacted>"},
        {"https://h/p?flag&x=&y", NULL, NULL, NULL},
        {"a=https://h/?k=v b=ftp://x", NULL, NULL, NULL},
        {"-----BEGIN RSA PRIVATE KEY-----MIIabc-----END", NULL, NULL, "<redacted>"},
        {"-----BEGIN CERTIFICATE-----", NULL, NULL, NULL},

        /* Known token shapes, anywhere in a word but never mid-identifier. */
        {GHP, NULL, NULL, "<redacted>"},
        {"url=" GHP, NULL, NULL, "url=<redacted>"},
        {"ghp_short", NULL, NULL, NULL},
        {"AKIAIOSFODNN7EXAMPLE", NULL, NULL, "<redacted>"},
        {"xoxb-1234567890-abcdef", NULL, NULL, "<redacted>"},
        {"sk-proj-abcdefghijklmnopqrstuvwx", NULL, NULL, "<redacted>"},
        {"mask-abcdefghijklmnopqrstuvwxyz", NULL, NULL, NULL},
        {"eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxIn0.abc123def", NULL, NULL, "<redacted>"},
        {"eyJust-a-long-word-without-any-dots", NULL, NULL, NULL},
        {"abc", "-psecret", "mysql", NULL},

        /* Entropy: long, mixed, generated-looking runs without path separators. */
        {"aB3dE5fG7hJ9kL1mN3pQ5", NULL, NULL, "<redacted>"},
        {"sha256:3f2a9c1e0b7d4a6f8e2c1b0a9d8e7f6a5b4c3d2e1f0a9b8c7d6e5f4a3b2c1d0e", NULL, NULL,
         "sha256:<redacted>"},
        {"3f2a9c1e0b7d4a6f8e2c1b0a9d8e7f6a5b4c3d2e", NULL, NULL, "<redacted>"},
        {"550e8400-e29b-41d4-a716-446655440000", NULL, NULL, "<redacted>"},
        {"k9x2m4p7q1w8e3r6t5y0u2i4o6", NULL, NULL, "<redacted>"},
        {"my-feature-branch-v2-final", NULL, NULL, NULL},
        {"release-2026-11-06-hotfix", NULL, NULL, NULL},
        {"test_something_long_name_v2", NULL, NULL, NULL},
        {"--max-old-space-size=4096", NULL, NULL, NULL},
        {"/usr/local/aB3dE5fG7hJ9kL1mN3pQ5", NULL, NULL, NULL},
        {"cd aB3dE5fG7hJ9kL1mN3pQ5", NULL, NULL, NULL},
        {"", NULL, NULL, NULL},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct redact_ctx ctx = {cases[k].prev, cases[k].stool};
        char *got = redact_word(cases[k].word, &ctx);
        if (got && cases[k].want ? strcmp(got, cases[k].want) != 0 : got != cases[k].want)
            test_fail(__FILE__, __LINE__, "redact_word(\"%s\") = \"%s\", want \"%s\"",
                      cases[k].word, got ? got : "(null)",
                      cases[k].want ? cases[k].want : "(null)");
        free(got);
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
    CHECK(redact_secret_tool("mysql"));
    CHECK(redact_secret_tool("curl"));
    CHECK(!redact_secret_tool("ls"));
}

void suite_redact(void)
{
    RUN(test_words);
    RUN(test_entropy);
    RUN(test_quote);
    RUN(test_tools);
}
