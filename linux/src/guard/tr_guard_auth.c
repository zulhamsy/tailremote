#include "guard/tr_guard_auth.h"

#include <stdlib.h>
#include <sys/socket.h>

#include <systemd/sd-login.h>

bool tr_guard_verify_peer(uid_t peer_uid, uid_t active_seat_uid) {
    return peer_uid != (uid_t)-1 && active_seat_uid != (uid_t)-1 &&
           peer_uid != 0 && peer_uid == active_seat_uid;
}

uid_t tr_guard_peer_uid(int fd) {
    struct ucred cred;
    socklen_t len = sizeof(cred);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) < 0) {
        return (uid_t)-1;
    }
    return cred.uid;
}

uid_t tr_guard_active_seat_uid(void) {
    char *session = NULL;
    uid_t uid = (uid_t)-1;
    if (sd_seat_get_active("seat0", &session, &uid) < 0) {
        uid = (uid_t)-1;
    }
    free(session);
    return uid;
}
