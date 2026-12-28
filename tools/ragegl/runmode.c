/* tools/ragegl/runmode.c - run a command with the main display switched to W x H x BPP (restored afterwards).
 * usage: runmode W H BPP command [args...]   (the display is not captured; the mode reverts when this process exits, as well as explicitly)
 * Build: cc -O2 -o runmode runmode.c -framework ApplicationServices */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/wait.h>
#include <ApplicationServices/ApplicationServices.h>
int main(int argc, char **argv)
{
    CGDirectDisplayID d = CGMainDisplayID(); CFDictionaryRef old = CGDisplayCurrentMode(d), m; boolean_t exact = 0; pid_t pid; int st = 0;
    if (argc < 5) { fprintf(stderr, "usage: runmode W H BPP command [args...]\n"); return 2; }
    m = CGDisplayBestModeForParameters(d, (size_t)atoi(argv[3]), (size_t)atoi(argv[1]), (size_t)atoi(argv[2]), &exact);
    if (!m || !exact) { fprintf(stderr, "runmode: no exact %sx%sx%s mode\n", argv[1], argv[2], argv[3]); return 3; }
    if (CGDisplaySwitchToMode(d, m) != kCGErrorSuccess) { fprintf(stderr, "runmode: switch failed\n"); return 3; }
    sleep(2);
    pid = fork();
    if (pid == 0) { execvp(argv[4], argv + 4); perror("exec"); _exit(127); }
    waitpid(pid, &st, 0);
    CGDisplaySwitchToMode(d, old); sleep(1);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}
