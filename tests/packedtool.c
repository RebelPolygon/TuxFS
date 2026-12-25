/* TuxFS - drives the working copies of packed vaults from scripts.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdio.h>
#include <string.h>

#include "app/app.h"

int main(int argc, char **argv)
{
    g_autoptr(GError) e = NULL;
    g_autofree char *notice = NULL;
    const char *cmd = argv[1], *file = argv[2], *id = argv[3];
    const char *pass = g_getenv("PASS") ?: "test";
    bool ok = true, damaged = false;
    if (!strcmp(cmd, "prepare")) {
        VaultSecret s = {.password = pass};
        VaultKey k = {0};
        ok = packed_prepare(file, id, "Name", &s, &k, NULL, &damaged, &notice, &e);
        vault_key_clear(&k);
    } else if (!strcmp(cmd, "finish")) {
        ok = packed_finish(file, id, "Name", argc > 4 ? atoi(argv[4]) : 0, NULL, &notice, &e);
    } else if (!strcmp(cmd, "closed")) {
        packed_closed(id);
    } else {
        static const char *const names[] = {"nothing", "waiting", "unfinished"};
        PackedState st = packed_state(id, argc > 4 && !strcmp(argv[4], "cryfs") ? VAULT_CRYFS
                                                                                : VAULT_GOCRYPTFS);
        puts(names[st]);
        ok = st != PACKED_NOTHING;
    }
    if (damaged)
        puts("DAMAGED");
    if (notice)
        printf("NOTICE %s\n", notice);
    if (e)
        printf("ERROR %s\n", e->message);
    fflush(stdout);
    if (g_getenv("STAY"))           /* holds the working copy until its input ends */
        while (getchar() != EOF)
            ;
    g_usleep(g_getenv("SETTLE") ? 300000 : 0);
    return !ok;
}
