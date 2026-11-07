#include "shim.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char *argv[])
{
    if (argc == 2 && strcmp(argv[1], SHIM_WORKER_ARG) == 0)
        return shim_worker(argv);

    const char *shell = shim_real_shell();
    const char *script = shim_script(argc, argv);
    const char *off = getenv("VADE_DISABLE");

    if (script && !(off && *off && strcmp(off, "0") != 0))
        shim_capture_async(script);

    execv(shell, shim_argv(argc, argv, shell));
    fprintf(stderr, "vade-sh: exec %s: %s\n", shell, strerror(errno));
    return 127;
}
