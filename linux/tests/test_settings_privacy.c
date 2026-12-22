/* linux/tests/test_settings_privacy.c */
#include "tr_settings.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Best-effort removal of the files tr_settings wrote under $XDG_CONFIG_HOME. */
static void cleanup_config(const char *dir) {
    char p[512];
    snprintf(p, sizeof p, "%s/tailremote/settings.json", dir);
    remove(p);
    snprintf(p, sizeof p, "%s/tailremote/settings.json.lock", dir);
    remove(p);
    snprintf(p, sizeof p, "%s/tailremote/local.key", dir);
    remove(p);
    snprintf(p, sizeof p, "%s/tailremote", dir);
    rmdir(p);
}

int main(void) {
    char dir[] = "/tmp/tr-settings-privacy-XXXXXX";
    assert(mkdtemp(dir));
    setenv("XDG_CONFIG_HOME", dir, 1); /* match tr_settings_config_dir() */
    assert(tr_settings_load_privacy_hide_physical() == false); /* default off */
    assert(tr_settings_save_privacy_hide_physical(true));
    assert(tr_settings_load_privacy_hide_physical() == true);
    assert(tr_settings_save_privacy_hide_physical(false));
    assert(tr_settings_load_privacy_hide_physical() == false);

    /* Sibling-key preservation: each setter must not drop the other key. */
    assert(tr_settings_save_privacy_hide_physical(true));

    tr_direct_settings_t ds;
    memset(&ds, 0, sizeof ds);
    ds.enabled = true;
    ds.has_enabled = true;
    ds.port = 41641;
    snprintf(ds.token, sizeof ds.token, "%s", "0123456789abcdef");
    assert(tr_settings_save_direct(&ds));
    assert(tr_settings_load_privacy_hide_physical() == true); /* kept by save_direct */

    assert(tr_settings_save_share_tab_is_direct(true));
    assert(tr_settings_load_privacy_hide_physical() == true); /* kept by save_share_tab */

    assert(tr_settings_save_privacy_hide_physical(false));
    assert(tr_settings_load_share_tab_is_direct() == true); /* kept by save_privacy */

    cleanup_config(dir);
    unsetenv("XDG_CONFIG_HOME");
    rmdir(dir);
    puts("ok");
    return 0;
}
