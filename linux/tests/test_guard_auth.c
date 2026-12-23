/* Contract tests for the guard authorization primitives. */
#include "guard/tr_guard_auth.h"

#include <assert.h>
#include <stdio.h>
#include <sys/socket.h>
#include <unistd.h>

int main(void) {
    assert(!tr_guard_verify_peer(0, 1000));            /* root never accepted */
    assert(!tr_guard_verify_peer(1000, 1001));          /* not the seat owner */
    assert(tr_guard_verify_peer(1000, 1000));           /* the seat owner */
    assert(!tr_guard_verify_peer((uid_t)-1, 1000));     /* unknown peer */
    assert(!tr_guard_verify_peer(1000, (uid_t)-1));     /* no active seat */
    assert(!tr_guard_verify_peer((uid_t)-1, (uid_t)-1)); /* neither known */

    /* SO_PEERCRED round-trip: both ends of a socketpair report our own uid. */
    int sv[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    uid_t self = getuid();
    assert(tr_guard_peer_uid(sv[0]) == self);
    assert(tr_guard_peer_uid(sv[1]) == self);
    /* an invalid descriptor yields no peer credentials */
    assert(tr_guard_peer_uid(-1) == (uid_t)-1);
    close(sv[0]);
    close(sv[1]);

    puts("test_guard_auth: all passed");
    return 0;
}
