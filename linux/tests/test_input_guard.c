/* Contract tests for the unprivileged host-side guard client.

   A tiny fake guard server runs in a helper thread over a real AF_UNIX socket
   at a temporary path: it accepts one connection, reads the command line, and
   writes a canned reply. The point of the test is that a successful grab
   *holds the connection open* (the server sees no EOF until RELEASE), so the
   real guard can release the physical grab when the host dies. */
#include "host/tr_input_guard.h"

#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

/* ---- fake guard server ---------------------------------------------------- */

typedef struct {
    const char *path;
    const char *grab_reply;
    int silent; /* accept the connection but never reply */

    pthread_mutex_t mu;
    pthread_cond_t cv;
    int listening;
    int grab_seen;
    int release_seen;
    int eof_seen; /* server saw the peer close before it got RELEASE */
    char grab_cmd[64];
    char release_cmd[64];
} fake_guard_t;

/* Read one newline-terminated line. Returns the number of bytes read (0 means
   the peer closed before sending anything). */
static int read_line(int fd, char *out, size_t cap) {
    size_t n = 0;
    while (n + 1 < cap) {
        char c;
        const ssize_t r = read(fd, &c, 1);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) break;
        out[n++] = c;
        if (c == '\n') break;
    }
    out[n] = '\0';
    return (int)n;
}

static void write_all(int fd, const char *s) {
    const size_t len = strlen(s);
    size_t off = 0;
    while (off < len) {
        const ssize_t n = write(fd, s + off, len - off);
        if (n <= 0) break;
        off += (size_t)n;
    }
}

static void *fake_guard_thread(void *arg) {
    fake_guard_t *f = arg;

    const int lfd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(lfd >= 0);

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", f->path);

    unlink(f->path);
    assert(bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    assert(listen(lfd, 8) == 0);

    pthread_mutex_lock(&f->mu);
    f->listening = 1;
    pthread_cond_broadcast(&f->cv);
    pthread_mutex_unlock(&f->mu);

    const int cfd = accept(lfd, NULL, NULL);
    assert(cfd >= 0);

    read_line(cfd, f->grab_cmd, sizeof(f->grab_cmd));
    pthread_mutex_lock(&f->mu);
    f->grab_seen = 1;
    pthread_cond_broadcast(&f->cv);
    pthread_mutex_unlock(&f->mu);

    if (!f->silent) write_all(cfd, f->grab_reply);

    /* Block for the next command. If the client dropped the connection after
       GRAB instead of holding it, this read returns EOF (0 bytes) and the
       release flag is never set. A silent server keeps the connection open and
       never answers, so the client can only leave by timing out and closing. */
    const int got = read_line(cfd, f->release_cmd, sizeof(f->release_cmd));
    pthread_mutex_lock(&f->mu);
    if (got == 0) {
        f->eof_seen = 1;
    } else {
        f->release_seen = 1;
    }
    pthread_cond_broadcast(&f->cv);
    pthread_mutex_unlock(&f->mu);

    if (got > 0 && !f->silent) write_all(cfd, "OK\n");

    close(cfd);
    close(lfd);
    return NULL;
}

static void wait_flag(fake_guard_t *f, int *flag) {
    pthread_mutex_lock(&f->mu);
    while (!*flag) pthread_cond_wait(&f->cv, &f->mu);
    pthread_mutex_unlock(&f->mu);
}

static int flag_value(fake_guard_t *f, int *flag) {
    pthread_mutex_lock(&f->mu);
    const int v = *flag;
    pthread_mutex_unlock(&f->mu);
    return v;
}

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* Start a server thread and wait until it is listening. */
static void start_guard(fake_guard_t *f, pthread_t *th, const char *path,
                        const char *reply) {
    memset(f, 0, sizeof(*f));
    pthread_mutex_init(&f->mu, NULL);
    pthread_cond_init(&f->cv, NULL);
    f->path = path;
    f->grab_reply = reply;
    f->silent = (reply == NULL); /* NULL reply: accept but never answer */
    assert(pthread_create(th, NULL, fake_guard_thread, f) == 0);
    wait_flag(f, &f->listening);
}

static void stop_guard(fake_guard_t *f, pthread_t th, const char *path,
                       const char *dir) {
    assert(pthread_join(th, NULL) == 0);
    unlink(path);
    rmdir(dir);
    pthread_mutex_destroy(&f->mu);
    pthread_cond_destroy(&f->cv);
}

/* ---- tests ---------------------------------------------------------------- */

static void test_grab_ok_holds_connection(void) {
    char dir[] = "/tmp/tr_input_guard_ok_XXXXXX";
    assert(mkdtemp(dir) != NULL);
    char path[128];
    snprintf(path, sizeof(path), "%s/guard.sock", dir);

    fake_guard_t f;
    pthread_t th;
    start_guard(&f, &th, path, "OK\n");

    tr_input_guard_t g = {.fd = -1};
    assert(tr_input_guard_grab(&g, path) == 0);
    assert(g.fd >= 0);
    assert(strcmp(tr_input_guard_last_reply(&g), "OK") == 0);
    assert(strcmp(f.grab_cmd, "GRAB\n") == 0);

    /* Grab must hold: the server has not seen the peer go away. */
    wait_flag(&f, &f.grab_seen);
    assert(flag_value(&f, &f.eof_seen) == 0);

    tr_input_guard_release(&g);
    assert(g.fd == -1);

    stop_guard(&f, th, path, dir);
    assert(f.release_seen == 1);
    assert(f.eof_seen == 0);
    assert(strcmp(f.release_cmd, "RELEASE\n") == 0);

    /* A second release is a no-op. */
    tr_input_guard_release(&g);
    assert(g.fd == -1);
}

static void test_grab_degraded_holds_connection(void) {
    char dir[] = "/tmp/tr_input_guard_deg_XXXXXX";
    assert(mkdtemp(dir) != NULL);
    char path[128];
    snprintf(path, sizeof(path), "%s/guard.sock", dir);

    fake_guard_t f;
    pthread_t th;
    start_guard(&f, &th, path, "OK DEGRADED kbd,foo\n");

    tr_input_guard_t g = {.fd = -1};
    assert(tr_input_guard_grab(&g, path) == 1);
    assert(g.fd >= 0);
    assert(strcmp(tr_input_guard_last_reply(&g), "OK DEGRADED kbd,foo") == 0);

    wait_flag(&f, &f.grab_seen);
    assert(flag_value(&f, &f.eof_seen) == 0);

    tr_input_guard_release(&g);
    assert(g.fd == -1);

    stop_guard(&f, th, path, dir);
    assert(f.release_seen == 1);
    assert(f.eof_seen == 0);
}

static void test_grab_err_returns_minus_one(void) {
    char dir[] = "/tmp/tr_input_guard_err_XXXXXX";
    assert(mkdtemp(dir) != NULL);
    char path[128];
    snprintf(path, sizeof(path), "%s/guard.sock", dir);

    fake_guard_t f;
    pthread_t th;
    start_guard(&f, &th, path, "ERR busy\n");

    tr_input_guard_t g = {.fd = -1};
    assert(tr_input_guard_grab(&g, path) == -1);
    assert(g.fd == -1);
    assert(strcmp(tr_input_guard_last_reply(&g), "ERR busy") == 0);

    wait_flag(&f, &f.grab_seen);

    /* The client closed after ERR, so the server sees EOF; no grab is held. */
    stop_guard(&f, th, path, dir);
    assert(f.eof_seen == 1);
    assert(f.release_seen == 0);

    /* Release on a never-held client is a no-op. */
    tr_input_guard_release(&g);
    assert(g.fd == -1);
}

static void test_grab_missing_socket_returns_minus_one(void) {
    char dir[] = "/tmp/tr_input_guard_miss_XXXXXX";
    assert(mkdtemp(dir) != NULL);
    char path[128];
    snprintf(path, sizeof(path), "%s/absent.sock", dir);

    tr_input_guard_t g = {.fd = -1};
    assert(tr_input_guard_grab(&g, path) == -1);
    assert(g.fd == -1);

    rmdir(dir);
}

/* A guard that accepts the connection but never replies must not hang the
   caller: the bounded reply read returns -1 with a timeout reply, promptly, and
   the client closes. The test would hang (and ctest time out) without the
   bound. */
static void test_grab_no_reply_times_out(void) {
    char dir[] = "/tmp/tr_input_guard_silent_XXXXXX";
    assert(mkdtemp(dir) != NULL);
    char path[128];
    snprintf(path, sizeof(path), "%s/guard.sock", dir);

    fake_guard_t f;
    pthread_t th;
    start_guard(&f, &th, path, NULL); /* silent: accept, never answer */

    assert(setenv("TAILREMOTE_GUARD_TIMEOUT_MS", "200", 1) == 0);

    tr_input_guard_t g = {.fd = -1};
    const long t0 = now_ms();
    assert(tr_input_guard_grab(&g, path) == -1);
    const long elapsed = now_ms() - t0;

    assert(g.fd == -1);
    assert(strcmp(tr_input_guard_last_reply(&g), "ERR timeout") == 0);
    assert(elapsed >= 100);  /* actually waited for the configured timeout */
    assert(elapsed < 2000);  /* and did not hang */

    unsetenv("TAILREMOTE_GUARD_TIMEOUT_MS");
    stop_guard(&f, th, path, dir);
    assert(f.grab_seen == 1);
    assert(f.eof_seen == 1); /* client closed after timing out */
}

int main(void) {
    test_grab_ok_holds_connection();
    test_grab_degraded_holds_connection();
    test_grab_err_returns_minus_one();
    test_grab_missing_socket_returns_minus_one();
    test_grab_no_reply_times_out();

    puts("test_input_guard: all passed");
    return 0;
}
