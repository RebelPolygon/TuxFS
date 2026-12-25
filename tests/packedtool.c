/* TuxFS - drives the working copies of packed vaults from scripts.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/app.h"

static void total(gpointer data, guint64 bytes)
{
}

/* Runs the command in MEANWHILE once, while the file is being written. */
static bool advance(gpointer data, guint64 bytes)
{
    const char *cmd = g_getenv("MEANWHILE");
    static bool done;
    if (cmd && !done && system(cmd))
        puts("ERROR in MEANWHILE");
    done = true;
    return true;
}

int main(int argc, char **argv)
{
    const Progress progress = {total, advance, NULL};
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
        ok = packed_finish(file, id, "Name", argc > 4 ? atoi(argv[4]) : 0, &progress, &notice, &e);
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
    if (g_getenv("STAY")) {         /* holds the working copy until its input ends */
        puts("ready");
        fflush(stdout);
        while (getchar() != EOF)
            ;
    }
    /* Until this file says that the working copy is on the disk; for a minute at most. */
    const char *ini = g_getenv("SETTLE");
    for (int i = 0; ini && i < 600; i++) {
        g_autofree char *text = NULL;
        if (g_file_get_contents(ini, &text, NULL, NULL) && strstr(text, "\nboot=\n"))
            break;
        g_usleep(100000);
    }
    return !ok;
}
