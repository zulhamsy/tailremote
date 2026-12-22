/* linux/tests/test_settings_privacy.c */
#include "tr_settings.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(void) {
    char dir[] = "/tmp/tr-settings-privacy-XXXXXX";
    assert(mkdtemp(dir));
    setenv("XDG_CONFIG_HOME", dir, 1); /* match tr_settings_config_dir() */
    assert(tr_settings_load_privacy_hide_physical() == false); /* default off */
    assert(tr_settings_save_privacy_hide_physical(true));
    assert(tr_settings_load_privacy_hide_physical() == true);
    assert(tr_settings_save_privacy_hide_physical(false));
    assert(tr_settings_load_privacy_hide_physical() == false);
    puts("ok");
    return 0;
}
