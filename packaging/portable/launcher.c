/* TuxFS - starts a self-contained copy: the AppImage or the portable folder.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Three things have to fit together that come from different places:
 *  - the libraries in the bundle, which need the glibc they were built with;
 *  - this computer's graphics drivers, which need this computer's glibc;
 *  - other programs opened from here, which must not notice any of this.
 * A newer glibc runs everything made for an older one. So the newer of the two is
 * used, through its own loader, and so are the libraries that drivers use as well.
 * The loader gets all paths as arguments, as LD_LIBRARY_PATH would reach other
 * programs; lib/launch-clean takes care of the variables that have to be set.
 *
 * TUXFS_SAFE=1 uses nothing but the bundle, and draws without the graphics card. */
#define _GNU_SOURCE
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined __x86_64__
#define TRIPLET     "x86_64-linux-gnu"
#define LOADER_DIR  "/lib64/"
#define LOADER      "ld-linux-x86-64.so.2"
#define MACHINE     EM_X86_64
#elif defined __aarch64__
#define TRIPLET     "aarch64-linux-gnu"
#define LOADER_DIR  "/lib/"
#define LOADER      "ld-linux-aarch64.so.1"
#define MACHINE     EM_AARCH64
#elif defined __riscv && __riscv_xlen == 64
#define TRIPLET     "riscv64-linux-gnu"
#define LOADER_DIR  "/lib/"
#define LOADER      "ld-linux-riscv64-lp64d.so.1"
#define MACHINE     EM_RISCV
#else
#error "This processor is not supported yet"
#endif

static char base[PATH_MAX];

static char *format(const char *fmt, ...)
{
    char *s;
    va_list ap;
    va_start(ap, fmt);
    if (vasprintf(&s, fmt, ap) < 0)
        abort();
    va_end(ap);
    return s;
}

/* Changes a variable and keeps what it was for lib/launch-clean. */
static void set(const char *name, const char *value)
{
    const char *was = getenv(name);
    if (was)
        setenv(format("TUXFS_WAS_%s", name), was, 1);
    if (value)
        setenv(name, value, 1);
    else
        unsetenv(name);
}

/* Is version a newer than b, or the same? Compares number by number. */
static bool new_enough(const char *a, const char *b)
{
    for (;;) {
        char *ea, *eb;
        unsigned long x = strtoul(a, &ea, 10), y = strtoul(b, &eb, 10);
        if (ea == a || eb == b)
            return eb == b;         /* nothing more to compare with */
        if (x != y)
            return x > y;
        if (*ea != '.' || *eb != '.')
            return *eb != '.';
        a = ea + 1;
        b = eb + 1;
    }
}

/* The version of this computer's glibc, "" if it is too old to tell or has none. */
static void host_glibc(char *version, size_t size)
{
    char out[512];
    ssize_t n, len = 0;
    int fd[2], status;
    *version = 0;
    if (access(LOADER_DIR LOADER, X_OK) || pipe2(fd, O_CLOEXEC))
        return;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(fd[1], 1);
        dup2(open("/dev/null", O_WRONLY | O_CLOEXEC), 2);
        execl(LOADER_DIR LOADER, LOADER, "--version", (char *)NULL);
        _exit(127);
    }
    close(fd[1]);
    while (len < (ssize_t)sizeof out - 1 &&
           (n = read(fd[0], out + len, sizeof out - 1 - (size_t)len)) > 0)
        len += n;
    out[len] = 0;
    close(fd[0]);
    if (pid < 0 || waitpid(pid, &status, 0) != pid || status)
        return;
    /* "ld.so (Ubuntu GLIBC 2.39-0ubuntu8.3) stable release version 2.39." */
    char *end = strchrnul(out, '\n'), *v = NULL;
    *end = 0;
    for (char *p = out; (p = strstr(p, "version ")); p++)
        v = p + 8;
    if (v)
        snprintf(version, size, "%.*s", (int)strspn(v, "0123456789."), v);
}

static bool exists(const char *name)
{
    return !access(format("%s/%s", base, name), F_OK);
}

/* This computer's copy of a library, for this processor. */
static char *host_library(const char *name)
{
    static const char *const dirs[] = {
        "/usr/lib/" TRIPLET, "/lib/" TRIPLET, "/usr/lib64", "/lib64", "/usr/lib",
        "/lib"};
    for (size_t i = 0; i < sizeof dirs / sizeof *dirs; i++) {
        Elf64_Ehdr h;
        char *path = format("%s/%s", dirs[i], name);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        bool good = fd >= 0 && read(fd, &h, sizeof h) == sizeof h &&
                    !memcmp(h.e_ident, ELFMAG, SELFMAG) &&
                    h.e_ident[EI_CLASS] == ELFCLASS64 && h.e_machine == MACHINE;
        if (fd >= 0)
            close(fd);
        if (good)
            return path;
        free(path);
    }
    return NULL;
}

/* The libraries that drivers use too and that are as new here, for --preload.
 * lib/shared/versions lists the bundle's, "=" stands for "as the line before". */
static char *host_libraries(void)
{
    char *list = strdup(""), line[256], name[128], version[64];
    FILE *f = fopen(format("%s/lib/shared/versions", base), "re");
    bool take = false;
    while (f && fgets(line, sizeof line, f)) {
        if (sscanf(line, "%127s %63s", name, version) != 2)
            continue;
        char *path = host_library(name);
        if (strcmp(version, "=")) {
            char real[PATH_MAX];
            const char *so = path && realpath(path, real) ? strstr(real, ".so.") : NULL;
            take = so && new_enough(so + 4, version);
        }
        if (path && take) {
            char *longer = format("%s%s%s", list, *list ? ":" : "", path);
            free(list);
            list = longer;
        }
        free(path);
    }
    if (f)
        fclose(f);
    return list;
}

int main(int argc, char **argv)
{
    char ours[32] = "", theirs[32];
    struct stat st;
    const char *safe_wish = getenv("TUXFS_SAFE");
    bool safe = safe_wish && *safe_wish && strcmp(safe_wish, "0");
    ssize_t n = readlink("/proc/self/exe", base, sizeof base - 1);
    if (n <= 0) {
        fputs("tuxfs: /proc is needed\n", stderr);
        return 1;
    }
    base[n] = 0;
    *strrchr(base, '/') = 0;

    FILE *f = fopen(format("%s/lib/glibc/version", base), "re");
    if (!f || fscanf(f, "%31s", ours) != 1) {
        fprintf(stderr, "tuxfs: %s is not complete\n", base);
        return 1;
    }
    fclose(f);
    host_glibc(theirs, sizeof theirs);
    bool theirs_newer = !safe && *theirs && new_enough(theirs, ours);
    /* Without a glibc of their own (Alpine), this computer's drivers are of no use. */
    if (!*theirs && access(LOADER_DIR LOADER, X_OK))
        safe = true;
    bool qt = exists("bin/tuxfs-qt"), our_gl = false;
    if (qt) {
        /* Qt does not start without these, although nothing is drawn with them. */
        our_gl = safe || !host_library("libEGL.so.1") || !host_library("libGLX.so.0") ||
                 !host_library("libOpenGL.so.0") || !host_library("libGLdispatch.so.0");
        set("QT_PLUGIN_PATH", format("%s/lib/qt6", base));
        set("QT_QPA_PLATFORM_PLUGIN_PATH", NULL);
    } else {
        /* If a part of OpenGL is missing, the library that looks for it gives up. */
        if (safe || !host_library("libEGL.so.1") || !host_library("libGL.so.1") ||
            !host_library("libGLESv2.so.2")) {
            set("GSK_RENDERER", "cairo");
            set("GDK_DEBUG", "gl-disable,vulkan-disable");
        }
        set("GDK_PIXBUF_MODULE_FILE", format("%s/lib/gdk-pixbuf/loaders.cache", base));
        set("GSETTINGS_SCHEMA_DIR", format("%s/share/glib-2.0/schemas", base));
        set("GTK_PATH", NULL);
    }

    set("TUXFS_BUNDLE", "1");
    set("LIBHEIF_PLUGIN_PATH", format("%s/lib/libheif", base));
    set("GIO_MODULE_DIR", format("%s/lib/gio", base));
    set("GIO_EXTRA_MODULES", NULL);
    set("GIO_LAUNCH_DESKTOP", format("%s/lib/launch-clean", base));
    set("GST_PLUGIN_SYSTEM_PATH_1_0", format("%s/lib/gstreamer-1.0", base));
    set("GST_PLUGIN_SYSTEM_PATH", NULL);
    set("GST_PLUGIN_PATH_1_0", NULL);
    set("GST_PLUGIN_PATH", NULL);
    set("GST_REGISTRY_FORK", "no");
    set("GCONV_PATH", theirs_newer ? NULL : format("%s/lib/gconv", base));

    /* What every desktop has, but a bare system may not: a list of file types, which
     * comes last here, and a description of where fonts are. */
    const char *data = getenv("XDG_DATA_DIRS");
    set("XDG_DATA_DIRS", format("%s:%s/share", data && *data ? data
                                : "/usr/local/share:/usr/share", base));
    if (access("/etc/fonts/fonts.conf", R_OK) && !getenv("FONTCONFIG_FILE") &&
        !getenv("FONTCONFIG_PATH"))
        set("FONTCONFIG_FILE", format("%s/share/fonts.conf", base));

    /* The portable folder keeps its settings to itself as long as it can. */
    char *own = format("%s/settings", base);
    const char *cache = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");
    if (!stat(own, &st) && S_ISDIR(st.st_mode) && !access(own, W_OK)) {
        set("TUXFS_HOME", own);
        set("GST_REGISTRY_1_0", format("%s/cache/gstreamer.bin", own));
    } else if (cache && *cache == '/') {
        set("GST_REGISTRY_1_0", format("%s/tuxfs/gstreamer.bin", cache));
    } else if (home && *home == '/') {
        set("GST_REGISTRY_1_0", format("%s/.cache/tuxfs/gstreamer.bin", home));
    }

    char *loader = theirs_newer ? strdup(LOADER_DIR LOADER)
                                : format("%s/lib/glibc/%s", base, LOADER);
    char *paths = format("%s%s%s/lib/shared:%s/lib:%s/lib/%s",
                         theirs_newer ? "" : base,
                         theirs_newer ? "" : "/lib/glibc:", base, base, base,
                         !qt ? "gdk-pixbuf" : our_gl ? "gl" : "qt6");
    char *preload = safe ? strdup("") : host_libraries();
    char **args = calloc((size_t)argc + 10, sizeof *args), **a = args;
    *a++ = loader;
    *a++ = "--argv0";
    *a++ = qt ? "tuxfs-qt" : "tuxfs";
    *a++ = "--library-path";
    *a++ = paths;
    if (*preload) {
        *a++ = "--preload";
        *a++ = preload;
    }
    *a++ = format("%s/bin/%s", base, qt ? "tuxfs-qt" : "tuxfs");
    for (int i = 1; i < argc; i++)
        *a++ = argv[i];
    if (getenv("TUXFS_SHOW_LAUNCH"))
        for (a = args; *a; a++)
            fprintf(stderr, "%s%c", *a, a[1] ? ' ' : '\n');
    execv(loader, args);
    fprintf(stderr, "tuxfs: %s: %s\n", loader, strerror(errno));
    return 1;
}
