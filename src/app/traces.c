/* TuxFS - removes what other programs keep of a mounted vault.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * While a vault is mounted, file managers store preview pictures of what they show
 * in ~/.cache/thumbnails: small, but not encrypted. (KDE leaves that out for vaults,
 * GNOME does not.) And programs enter what they open into the list of recently used
 * files, names and all. Both would still be there when the vault is locked.
 *
 * Every preview says inside which file it belongs to, so only those from the mounted
 * folder are touched. */
#include <dirent.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "app.h"

#define LATER       20              /* seconds until a second look */

typedef struct {
    char  *folder;
    gint64 since;                   /* seconds; older previews are not ours */
} Traces;

static bool in_folder(const char *uri, const char *folder)
{
    g_autofree char *path = g_filename_from_uri(uri, NULL, NULL);
    size_t n = strlen(folder);
    return path && !strncmp(path, folder, n) && (path[n] == '/' || !path[n]);
}

/* Goes through the chunks of a PNG file for the text "Thumb::URI". */
static bool preview_of(int fd, const char *folder)
{
    static const char key[] = "Thumb::URI";
    guint8 head[8];
    off_t at = 8;                   /* behind the signature */
    for (int i = 0; i < 100 && pread(fd, head, 8, at) == 8; i++) {
        guint32 len;
        memcpy(&len, head, 4);
        len = GUINT32_FROM_BE(len);
        if (!memcmp(head + 4, "IEND", 4))
            return false;
        if (!memcmp(head + 4, "tEXt", 4) && len > sizeof key && len < 16384) {
            g_autofree char *text = g_malloc0(len + 1);
            if (pread(fd, text, len, at + 8) != (ssize_t)len)
                return false;
            if (!memcmp(text, key, sizeof key))
                return in_folder(text + sizeof key, folder);
        }
        at += 12 + (off_t)len;
    }
    return false;
}

/* depth: ~/.cache/thumbnails has large/, normal/, ... and fail/PROGRAM/ */
static void clean_previews(int parent, const char *name, const Traces *t, int depth)
{
    int top = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    DIR *d = top < 0 ? NULL : fdopendir(top);
    if (!d) {
        if (top >= 0)
            close(top);
        return;
    }
    for (struct dirent *de; (de = readdir(d));) {
        struct stat st;
        if (de->d_name[0] == '.' || fstatat(top, de->d_name, &st, AT_SYMLINK_NOFOLLOW))
            continue;
        if (S_ISDIR(st.st_mode) && depth > 0) {
            clean_previews(top, de->d_name, t, depth - 1);
        } else if (S_ISREG(st.st_mode) && st.st_mtim.tv_sec >= t->since - 60 &&
                   g_str_has_suffix(de->d_name, ".png")) {
            int fd = openat(top, de->d_name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
            if (fd >= 0 && preview_of(fd, t->folder))
                unlinkat(top, de->d_name, 0);
            if (fd >= 0)
                close(fd);
        }
    }
    closedir(d);
}

static void clean_recent(const Traces *t)
{
    g_autofree char *file =
        g_build_filename(g_get_user_data_dir(), "recently-used.xbel", NULL);
    GBookmarkFile *b = g_bookmark_file_new();
    if (g_bookmark_file_load_from_file(b, file, NULL)) {
        g_auto(GStrv) uris = g_bookmark_file_get_uris(b, NULL);
        bool found = false;
        for (int i = 0; uris[i]; i++)
            if (in_folder(uris[i], t->folder))
                found |= g_bookmark_file_remove_item(b, uris[i], NULL);
        if (found)
            g_bookmark_file_to_file(b, file, NULL);
    }
    g_bookmark_file_free(b);
}

/* Previews are named after the MD5 of the file's address. */
static void forget_preview(int thumbnails, const char *folder, const char *name,
                           int depth)
{
    int top = openat(thumbnails, folder, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    DIR *d = top < 0 ? NULL : fdopendir(top);
    if (!d) {
        if (top >= 0)
            close(top);
        return;
    }
    unlinkat(top, name, 0);
    for (struct dirent *de; depth && (de = readdir(d));)
        if (de->d_name[0] != '.')
            forget_preview(top, de->d_name, name, depth - 1);
    closedir(d);
}

static void forget_run(gpointer data)
{
    char **paths = data;
    g_autofree char *cache = g_build_filename(g_get_user_cache_dir(), "thumbnails", NULL);
    g_autofree char *file =
        g_build_filename(g_get_user_data_dir(), "recently-used.xbel", NULL);
    GBookmarkFile *b = g_bookmark_file_new();
    bool recent = g_bookmark_file_load_from_file(b, file, NULL), found = false;
    for (int i = 0; paths[i]; i++) {
        g_autofree char *uri = g_filename_to_uri(paths[i], NULL, NULL);
        if (!uri)
            continue;
        g_autofree char *sum = g_compute_checksum_for_string(G_CHECKSUM_MD5, uri, -1);
        g_autofree char *name = g_strconcat(sum, ".png", NULL);
        forget_preview(AT_FDCWD, cache, name, 2);
        found |= recent && g_bookmark_file_remove_item(b, uri, NULL);
    }
    if (found)
        g_bookmark_file_to_file(b, file, NULL);
    g_bookmark_file_free(b);
}

static void forget_done(gpointer data)
{
    g_strfreev(data);
}

void traces_forget(char *const *paths)
{
    if (paths && *paths)
        run_async(forget_run, forget_done, g_strdupv((char **)paths));
}

static void traces_run(gpointer data)
{
    const Traces *t = data;
    g_autofree char *previews =
        g_build_filename(g_get_user_cache_dir(), "thumbnails", NULL);
    clean_previews(AT_FDCWD, previews, t, 2);
    clean_recent(t);
}

static void traces_free(gpointer data)
{
    Traces *t = data;
    g_free(t->folder);
    g_free(t);
}

static gboolean traces_again(gpointer data)
{
    run_async(traces_run, traces_free, data);
    return G_SOURCE_REMOVE;
}

static guint under_way;             /* first passes */

/* Some previews are only finished after the folder is gone. */
static void traces_first_done(gpointer data)
{
    under_way--;
    g_timeout_add_seconds(LATER, traces_again, data);
}

void traces_remove(const char *folder, gint64 since, bool now)
{
    if (!settings.remove_traces || !since)
        return;
    Traces *t = g_new(Traces, 1);
    *t = (Traces){g_strdup(folder), since};
    if (now) {
        traces_run(t);
        traces_free(t);
    } else {
        under_way++;
        run_async(traces_run, traces_first_done, t);
    }
}

void traces_finish(void)
{
    while (under_way)
        g_main_context_iteration(NULL, TRUE);
}
