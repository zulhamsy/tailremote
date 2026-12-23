/* Integration smoke test for the tailremote-guard executable.
 *
 * The unit tests (test_guard_evdev / test_guard_server) drive the evdev backend
 * and the command protocol in-process. This test instead exercises the shipped
 * binary end to end: it fork/execs tailremote-guard with --no-socket-activation
 * and a private socket path, waits for the listener, connects, sends STATUS and
 * expects RELEASED, then asks the daemon to stop with SIGTERM.
 *
 * Only STATUS is exercised. GRAB additionally needs root to open and EVIOCGRAB
 * the device nodes, so the grab path stays covered by the unit tests. The
 * accept gate is made host-independent by pinning the expected seat owner to
 * this process via TAILREMOTE_GUARD_ACTIVE_SEAT_UID (a root-only test/debug
 * override), so the status exchange works on any host, including seatless CI.
 *
 * argv[1] is the path to the built tailremote-guard (passed by CTest as
 * $<TARGET_FILE:tailremote-guard>). */
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

/* Connect to the guard socket, retrying while the child binds it. Fails fast if
   the child dies before it can serve. Returns a connected fd, or -1. */
static int connect_guard(const char *path, pid_t child, int attempts) {
    for (int i = 0; i < attempts; i++) {
        /* kill(pid, 0) probes liveness without reaping; the child is reaped by
           the caller. */
        if (kill(child, 0) != 0) {
            fprintf(stderr, "test_guard_integration: guard exited before serving\n");
            return -1;
        }

        const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) return -1;

        struct sockaddr_un addr;
        memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
        if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
            return fd;
        }
        close(fd);
        usleep(20 * 1000);
    }
    fprintf(stderr, "test_guard_integration: could not connect to %s\n", path);
    return -1;
}

/* Read one newline-terminated line with a timeout. Returns 0 on a complete
   line, -1 on timeout, EOF or error. */
static int read_reply_line(int fd, char *out, size_t cap, int timeout_ms) {
    size_t n = 0;
    while (n + 1 < cap) {
        struct pollfd p = {.fd = fd, .events = POLLIN, .revents = 0};
        if (poll(&p, 1, timeout_ms) <= 0) break;
        char c;
        const ssize_t r = read(fd, &c, 1);
        if (r <= 0) break;
        out[n++] = c;
        if (c == '\n') {
            out[n] = '\0';
            return 0;
        }
    }
    out[n] = '\0';
    return -1;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <path-to-tailremote-guard>\n", argv[0]);
        return 2;
    }
    const char *guard_bin = argv[1];

    char tmpl[] = "/tmp/tailremote-guard-test-XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (dir == NULL) {
        perror("mkdtemp");
        return 1;
    }

    char sock_path[256];
    snprintf(sock_path, sizeof(sock_path), "%s/guard.sock", dir);

    const pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return 1;
    }
    if (pid == 0) {
        /* Pin the gate's expected seat owner to this process so the STATUS gate
           passes regardless of which user owns seat0 (or on a seatless host). */
        char uid_str[32];
        snprintf(uid_str, sizeof(uid_str), "%u", (unsigned)getuid());
        setenv("TAILREMOTE_GUARD_SOCKET", sock_path, 1);
        setenv("TAILREMOTE_GUARD_ACTIVE_SEAT_UID", uid_str, 1);
        execl(guard_bin, "tailremote-guard", "--no-socket-activation", (char *)NULL);
        _exit(127);
    }

    int failures = 0;
    const int fd = connect_guard(sock_path, pid, 250);
    if (fd < 0) {
        failures++;
    } else {
        const char *request = "STATUS\n";
        if (write(fd, request, strlen(request)) != (ssize_t)strlen(request)) {
            fprintf(stderr, "test_guard_integration: write failed\n");
            failures++;
        }

        char reply[64];
        if (read_reply_line(fd, reply, sizeof(reply), 5000) != 0) {
            fprintf(stderr, "test_guard_integration: no reply to STATUS\n");
            failures++;
        } else if (strcmp(reply, "RELEASED\n") != 0) {
            fprintf(stderr, "test_guard_integration: unexpected reply '%s'\n", reply);
            failures++;
        }
        close(fd);
    }

    /* The daemon must stop cleanly on SIGTERM (handler ungrabs and exits 0). */
    kill(pid, SIGTERM);
    int status = 0;
    if (waitpid(pid, &status, 0) != pid) {
        fprintf(stderr, "test_guard_integration: waitpid failed\n");
        failures++;
    } else if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "test_guard_integration: guard did not exit cleanly (status=%d)\n", status);
        failures++;
    }

    unlink(sock_path);
    rmdir(dir);

    if (failures != 0) {
        fprintf(stderr, "test_guard_integration: %d failure(s)\n", failures);
        return 1;
    }
    puts("test_guard_integration: all passed");
    return 0;
}
