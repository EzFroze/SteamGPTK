// Spawn a fixture child, optionally with the insert list Steam sets for a game.
#include <errno.h>
#include <spawn.h>
#include <stdlib.h>
#include <sys/wait.h>
extern char **environ;

int main(int argc, char **argv) {
    if (argc != 2 && argc != 3) return 2;
    if (argc == 3 && setenv("DYLD_INSERT_LIBRARIES", argv[2], 1) != 0) return 111;
    char *a[] = { argv[1], NULL };
    pid_t pid;
    int st = 0;
    if (posix_spawn(&pid, argv[1], NULL, NULL, a, environ) != 0) return 111;
    while (waitpid(pid, &st, 0) < 0) {
        if (errno != EINTR) return 111;
    }
    return WIFEXITED(st) ? WEXITSTATUS(st) : 111;
}
