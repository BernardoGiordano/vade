#include "analyze.h"
#include "redact.h"
#include "util.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

/*
 * Analyze arbitrary bytes. Beyond memory safety, check that a dropped command
 * leaves nothing behind and that a secret seeded into the input never survives.
 */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const char secret[] = "ghp_Zq8Xw2Lk9Vb4Nm7Rt1Yp6Hs3Df5Gj0Ka2Q";
    struct analysis a;
    struct buf src = BUF_INIT;

    buf_put(&src, (const char *)data, size);
    if (memchr(src.ptr, '\0', size)) {
        buf_free(&src);
        return 0;
    }
    analyze(src.ptr, &a);
    if (a.dropped && (a.redacted || a.ninv))
        abort();
    analysis_free(&a);

    buf_puts(&src, " --token ");
    buf_puts(&src, secret);
    analyze(src.ptr, &a);
    if (a.redacted && strstr(a.redacted, secret))
        abort();
    for (size_t k = 0; k < a.ninv; k++)
        if (strstr(a.inv[k].text, secret) || strstr(a.inv[k].fine, secret))
            abort();
    analysis_free(&a);
    buf_free(&src);
    return 0;
}
