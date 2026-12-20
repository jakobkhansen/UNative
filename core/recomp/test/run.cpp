// recomp-run: runs a lifted program from a shell, without any Android UI.
//
//   recomp-run <the program's original executable> [arguments...]
//
// For bringing a port up over adb: the lifted code is linked into this
// executable, the original file only supplies the program's data (its
// segments), which the runtime maps at the addresses they were linked for.

#include "../src/rt.h"

#include <libgen.h>
#include <limits.h>
#include <stdlib.h>
#include <unistd.h>

extern char** environ;
void shell_host_init();

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <executable> [args...]\n", argv[0]);
        return 2;
    }
    shell_host_init();
    static char exe[PATH_MAX];
    if (!realpath(argv[1], exe)) { perror(argv[1]); return 1; }
    static char dir[PATH_MAX];
    strcpy(dir, exe);
    if (chdir(dirname(dir)) != 0) perror("chdir");
    g_config.exe_path = exe;
    if (const char* log = getenv("RECOMP_LOG")) rt_set_log_file(log);
    if (!rt_load_image(exe)) return 1;
    argv[1] = exe;
    rt_start(argc - 1, argv + 1, environ);
}
