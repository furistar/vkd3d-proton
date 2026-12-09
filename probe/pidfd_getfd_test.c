#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <errno.h>

#ifndef SYS_pidfd_getfd
#define SYS_pidfd_getfd 438
#endif

int main(void)
{
    int fds[2];
    pid_t pid;

    if (pipe(fds)) { perror("pipe"); return 1; }
    pid = fork();
    if (pid < 0) { perror("fork"); return 1; }

    if (pid == 0)
    {
        /* child: holds fds[1], publishes its pid + fd number, waits */
        char buf[64];
        int n = snprintf(buf, sizeof(buf), "%d %d\n", (int)getpid(), fds[1]);
        FILE *f = fopen("/tmp/opencode/vkd3d-fd/probe/pidfd_handoff.txt", "w");
        if (!f) { perror("fopen"); _exit(2); }
        fwrite(buf, 1, n, f); fclose(f);
        sleep(3);
        _exit(0);
    }

    /* parent: read handoff, pidfd_getfd the child's fd */
    sleep(1);
    FILE *f = fopen("/tmp/opencode/vkd3d-fd/probe/pidfd_handoff.txt", "r");
    int target_pid, target_fd;
    if (!f) { perror("fopen read"); return 1; }
    if (fscanf(f, "%d %d", &target_pid, &target_fd) != 2) { printf("BAD FILE\n"); return 1; }
    fclose(f);
    printf("handoff: target_pid=%d target_fd=%d\n", target_pid, target_fd);

    int pidfd = syscall(SYS_pidfd_open, target_pid, 0);
    printf("pidfd_open -> %d (errno %d: %s)\n", pidfd, errno, strerror(errno));
    if (pidfd < 0) { waitpid(pid, NULL, 0); return 1; }

    int dupfd = syscall(SYS_pidfd_getfd, pidfd, target_fd, 0);
    printf("pidfd_getfd -> %d (errno %d: %s)\n", dupfd, errno, strerror(errno));
    if (dupfd >= 0)
    {
        const char *msg = "PIDFD_GETFD_OK";
        ssize_t w = write(dupfd, msg, strlen(msg));
        printf("write to duplicated fd -> %zd\n", w);
        close(dupfd);
    }
    close(pidfd);
    waitpid(pid, NULL, 0);
    return 0;
}
