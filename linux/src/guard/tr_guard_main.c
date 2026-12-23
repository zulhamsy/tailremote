/* tailremote-guard: the privileged, root input-isolation daemon.
 *
 * Listens on /run/tailremote/guard.sock (or a systemd-activated socket) and
 * serves GRAB / RELEASE / STATUS for the unprivileged host, which holds the
 * connection open for as long as physical input must stay blocked. The heavy
 * lifting lives in tr_guard_evdev (EVIOCGRAB backend), tr_guard_auth (SO_PEERCRED
 * vs the active seat0 owner) and tr_guard_server (the command/read loop); this
 * file only resolves the listen fd, installs signal handling and runs the loop.
 *
 * Two ways to get the listen fd:
 *   - socket activation (default): systemd passes it on fd 3 (sd_listen_fds).
 *   - `--no-socket-activation`: we create and bind a socket ourselves, at
 *     $TAILREMOTE_GUARD_SOCKET or /run/tailremote/guard.sock. Used by the
 *     integration test to run a standalone daemon.
 *
 * A stop signal must never leave physical input grabbed: SIGTERM/SIGINT release
 * every EVIOCGRAB and exit. */
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <systemd/sd-daemon.h>

#include "guard/tr_guard_evdev.h"
#include "guard/tr_guard_server.h"

#define TR_GUARD_DEFAULT_SOCKET "/run/tailremote/guard.sock"
#define TR_GUARD_LISTEN_BACKLOG 4
#define TR_GUARD_SOCKET_MODE 0666
#define TR_GUARD_DIR_MODE 0755

/* Cleared by a stop-signal handler. The handler exits the process, so this flag
   documents intent and guards future cleanup that might not exit directly. */
static volatile sig_atomic_t g_run = 1;
/* The live backend, so the (otherwise context-free) handler can release grabs. */
static tr_guard_evdev_t *g_ev = NULL;

/* ---- seat-uid test override ----------------------------------------------- */

/* Root-only test/debug override: when TAILREMOTE_GUARD_ACTIVE_SEAT_UID is set to
   a non-negative integer, pin the seat-owner uid the accept gate checks against
   (via the existing tr_guard_server seam). Honored only under
   --no-socket-activation (the standalone/integration-test mode), so the
   production socket-activated daemon has no seat-gate override surface: a
   system service's environment is root-owned, but keeping the knob off the
   shipped code path removes the surface entirely. Unset in production. */
static uid_t g_forced_seat_uid = (uid_t)-1;
static uid_t guard_forced_seat_uid(void) { return g_forced_seat_uid; }

static void apply_seat_uid_override(void) {
    const char *env = getenv("TAILREMOTE_GUARD_ACTIVE_SEAT_UID");
    if (env == NULL || env[0] == '\0') return;

    char *end = NULL;
    errno = 0;
    const long value = strtol(env, &end, 10);
    if (errno == 0 && end != env && *end == '\0' && value >= 0) {
        g_forced_seat_uid = (uid_t)value;
        tr_guard_server_set_active_seat_uid(guard_forced_seat_uid);
    } else {
        fprintf(stderr, "tailremote-guard: ignoring invalid TAILREMOTE_GUARD_ACTIVE_SEAT_UID='%s'\n", env);
    }
}

/* ---- listen fd ------------------------------------------------------------ */

static const char *guard_socket_path(void) {
    const char *env = getenv("TAILREMOTE_GUARD_SOCKET");
    if (env != NULL && env[0] != '\0') return env;
    return TR_GUARD_DEFAULT_SOCKET;
}

/* Create the parent directory of `path` (best effort: a failure is left for
   bind() to report with a clearer message). */
static void ensure_parent_dir(const char *path) {
    char dir[sizeof(((struct sockaddr_un *)0)->sun_path)];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash == NULL || slash == dir) return; /* relative or root-level path */
    *slash = '\0';
    if (mkdir(dir, TR_GUARD_DIR_MODE) < 0 && errno != EEXIST) {
        fprintf(stderr, "tailremote-guard: cannot create %s: %s\n", dir, strerror(errno));
    }
}

/* Create, bind and listen on a blocking AF_UNIX stream socket. Returns the
   listen fd, or -1. */
static int guard_create_listener(const char *path) {
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(addr.sun_path)) {
        fprintf(stderr, "tailremote-guard: socket path too long: %s\n", path);
        return -1;
    }
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);

    ensure_parent_dir(path);
    unlink(path); /* drop a stale socket from a previous run */

    /* Blocking on purpose: tr_guard_serve's accept/read loop retries only on
       EINTR and treats EAGAIN as fatal. */
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("tailremote-guard: socket");
        return -1;
    }
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("tailremote-guard: bind");
        close(fd);
        return -1;
    }
    /* Any seat0-session client may connect; the accept gate still checks the
       caller's uid. */
    if (chmod(path, TR_GUARD_SOCKET_MODE) < 0) {
        perror("tailremote-guard: chmod");
    }
    if (listen(fd, TR_GUARD_LISTEN_BACKLOG) < 0) {
        perror("tailremote-guard: listen");
        close(fd);
        return -1;
    }
    return fd;
}

/* Resolve the listen fd: the systemd-passed one when socket-activated, else a
   self-bound socket. */
static int guard_listen_fd(bool socket_activation) {
    if (socket_activation) {
        const int n = sd_listen_fds(0);
        if (n >= 1) {
            const int fd = SD_LISTEN_FDS_START; /* 3 */
            if (sd_is_socket(fd, AF_UNIX, SOCK_STREAM, 1) > 0) {
                return fd;
            }
            fprintf(stderr, "tailremote-guard: fd %d is not a listening AF_UNIX stream socket\n", fd);
            return -1;
        }
        /* No activated socket: fall back so the daemon is still runnable by hand. */
    }
    return guard_create_listener(guard_socket_path());
}

/* ---- signals -------------------------------------------------------------- */

/* The serve loop retries on EINTR, so a flag alone would never be observed.
   Release the grab and exit straight from the handler instead: the whole point
   is that input must come back the moment the guard is asked to stop. */
static void guard_stop_signal(int signo) {
    (void)signo;
    g_run = 0;
    if (g_ev != NULL) tr_guard_evdev_ungrab(g_ev);
    _exit(0);
}

static void install_signal_handlers(void) {
    struct sigaction stop;
    memset(&stop, 0, sizeof(stop));
    stop.sa_handler = guard_stop_signal;
    sigemptyset(&stop.sa_mask);
    stop.sa_flags = 0; /* no SA_RESTART: blocking calls must be interruptible */
    sigaction(SIGTERM, &stop, NULL);
    sigaction(SIGINT, &stop, NULL);

    /* A vanished client must not kill the guard (the server already writes with
       MSG_NOSIGNAL; this is belt and braces). */
    struct sigaction ignore;
    memset(&ignore, 0, sizeof(ignore));
    ignore.sa_handler = SIG_IGN;
    sigemptyset(&ignore.sa_mask);
    sigaction(SIGPIPE, &ignore, NULL);
}

/* ---- main ----------------------------------------------------------------- */

int main(int argc, char **argv) {
    bool socket_activation = true;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--no-socket-activation") == 0) {
            socket_activation = false;
        } else {
            fprintf(stderr, "tailremote-guard: unknown argument '%s'\n", argv[i]);
            return 2;
        }
    }

    const int listen_fd = guard_listen_fd(socket_activation);
    if (listen_fd < 0) return 1;

    g_ev = tr_guard_evdev_new(NULL); /* NULL selects the real evdev/udev backend */
    if (g_ev == NULL) {
        fprintf(stderr, "tailremote-guard: cannot create evdev backend\n");
        close(listen_fd);
        return 1;
    }

    install_signal_handlers();
    /* The seat-gate override exists only for the standalone/test mode; the
       socket-activated daemon never consults it. */
    if (!socket_activation) apply_seat_uid_override();

    tr_guard_serve(listen_fd, g_ev);

    /* Reached only when the listener stopped on its own (a stop signal exits
       inside the handler). Release defensively so input is never left grabbed. */
    fprintf(stderr, "tailremote-guard: listener closed, shutting down\n");
    tr_guard_evdev_ungrab(g_ev);
    tr_guard_evdev_free(g_ev);
    close(listen_fd);
    return 0;
}
