/* TuxFS - converts pictures in a vault from scripts, by what the front ends use.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Usage: converttool VAULT jxl|jpeg     All files at the top of the vault are selected. */
#include <stdio.h>
#include <string.h>

#include "nofront.h"

int main(int argc, char **argv)
{
    g_autoptr(GError) e = NULL;
    const char *pass = g_getenv("PASS");
    const VaultSecret secret = {.password = pass ? pass : "test"};
    const bool back = argc > 2 && !strcmp(argv[2], "jpeg");
    TfVault *tv = g_object_new(TF_TYPE_VAULT, NULL);
    GPtrArray *entries;
    app_prepare("org.tuxfs.Convert");
    settings_load();
    tv->id = g_strdup("test");
    tv->name = g_strdup("Test");
    tv->path = g_strdup(argv[1]);
    tv->type = vault_detect(argv[1]);
    tv->vault = vault_open(argv[1], &secret, 0, g_getenv("STATE"), NULL, &e);
    if (!tv->vault || vault_list(tv->vault, "/", true, &entries)) {
        printf("ERROR %s\n", e ? e->message : "no list");
        return 1;
    }
    g_autoptr(GPtrArray) files = g_ptr_array_new_with_free_func(g_object_unref);
    for (guint i = 0; i < entries->len; i++)
        g_ptr_array_add(files, tf_file_new("/", entries->pdata[i], NULL));
    const char *label = files_can_convert(tv, files, back);
    printf("menu: %s\n", label ? label : "-");
    if (label) {
        files_convert(tv, files, back);
        while (!nofront_said || activity_running(NULL))
            g_main_context_iteration(NULL, TRUE);
    }
    return vault_lock(tv->vault) != 0;
}
