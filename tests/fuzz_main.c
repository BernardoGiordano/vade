#include "util.h"

#include <stdint.h>
#include <stdio.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

/* Replays corpus files through the fuzz target, for compilers without libFuzzer. */
int main(int argc, char *argv[])
{
    for (int i = 1; i < argc; i++) {
        struct buf b = BUF_INIT;
        FILE *f = fopen(argv[i], "rb");
        int rc = f ? read_all(f, 1u << 20, &b) : -1;
        if (f)
            fclose(f);
        if (rc != 0) {
            fprintf(stderr, "fuzz_replay: cannot read %s\n", argv[i]);
            buf_free(&b);
            return 1;
        }
        LLVMFuzzerTestOneInput((const uint8_t *)b.ptr, b.len);
        buf_free(&b);
    }
    printf("fuzz_replay: %d inputs\n", argc - 1);
    return 0;
}
