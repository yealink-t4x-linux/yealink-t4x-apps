// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * wads.c: finding Doom WADs and unpacking the one that comes with the app.
 *
 * A WAD is a directory of lumps; the first 12 bytes are "IWAD" or "PWAD",
 * the number of lumps and where the directory starts. A file is playable if
 * it is an IWAD holding E1M1 (Doom) or MAP01 (Doom II). The checks are the
 * cheap ones: enough to keep the launcher list honest before the engine
 * loads the file for real.
 */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>
#include "wads.h"

#define MAX_WAD_LUMPS 40000

static const char *data_dir(void)
{
    const char *d = getenv("T48_APP_DATA");
    return d && *d ? d : ".";
}

static int has_suffix(const char *s, const char *suffix)
{
    size_t ls = strlen(s), lf = strlen(suffix);
    return ls >= lf && !strcasecmp(s + ls - lf, suffix);
}

/* the last part of a path, without its folder */
static const char *base_name(const char *path)
{
    const char *b = strrchr(path, '/');
    return b ? b + 1 : path;
}

static long long file_size(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? (long long)st.st_size : -1;
}

/* ---------- looking inside a WAD ---------- */

/* 2: Doom II (MAP01), 1: Doom (E1M1), 0: not an IWAD this engine can start */
static int wad_kind(const char *path)
{
    unsigned char hdr[12];
    unsigned char *dir = NULL;
    unsigned int n, off, i;
    int kind = 0;
    long size = (long)file_size(path);
    FILE *f = fopen(path, "rb");

    if (!f) return 0;
    if (size < 12 || fread(hdr, 1, 12, f) != 12 || memcmp(hdr, "IWAD", 4)) goto out;
    n = (unsigned)hdr[4] | (unsigned)hdr[5] << 8 | (unsigned)hdr[6] << 16 | (unsigned)hdr[7] << 24;
    off = (unsigned)hdr[8] | (unsigned)hdr[9] << 8 | (unsigned)hdr[10] << 16 | (unsigned)hdr[11] << 24;
    if (n < 1 || n > MAX_WAD_LUMPS || off > (unsigned)size ||
        (unsigned long long)n * 16 > (unsigned long long)(size - (long)off))
        goto out;
    if (!(dir = malloc((size_t)n * 16))) goto out;
    if (fseek(f, (long)off, SEEK_SET) || fread(dir, 16, n, f) != n) goto out;
    for (i = 0; i < n && !kind; i++) {
        const char *name = (const char *)dir + i * 16 + 8;
        if (!strncmp(name, "MAP01", 8)) kind = 2;
        else if (!strncmp(name, "E1M1", 8)) kind = 1;
    }
out:
    free(dir);
    fclose(f);
    return kind;
}

int wad_is_iwad(const char *path)
{
    return wad_kind(path) != 0;
}

/* ---------- the list ---------- */

const char *wads_src_name(int src)
{
    switch (src) {
    case WAD_APP: return "This app";
    case WAD_DATA: return "Data folder";
    case WAD_USB: return "USB";
    }
    return "";
}

/* What the list calls a WAD. File names are all it has to go on; the names
 * everyone uses are turned into the game's name. */
static void title_of(const char *path, char *name, size_t n)
{
    const char *b = base_name(path);
    char stem[64];
    size_t l = strlen(b), plain;

    if (l > 3 && !strcasecmp(b + l - 3, ".gz")) l -= 3;
    if (l > 4 && !strncasecmp(b + l - 4, ".wad", 4)) l -= 4;
    plain = l < sizeof stem - 1 ? l : sizeof stem - 1;
    for (size_t i = 0; i < plain; i++) stem[i] = (char)tolower((unsigned char)b[i]);
    stem[plain] = 0;

    if (!strcmp(stem, "freedoom1")) snprintf(name, n, "Freedoom: Phase 1");
    else if (!strcmp(stem, "freedoom2")) snprintf(name, n, "Freedoom: Phase 2");
    else if (!strcmp(stem, "doom1")) snprintf(name, n, "Doom shareware");
    else if (!strcmp(stem, "doom2")) snprintf(name, n, "Doom II");
    else if (!strcmp(stem, "doom")) snprintf(name, n, "Doom");
    else {
        if (!plain) snprintf(name, n, "%s", b);
        else snprintf(name, n, "%.*s", (int)plain, b);
    }
}

static int already(const doom_wad *list, int n, const char *path)
{
    for (int i = 0; i < n; i++)
        if (!strcmp(list[i].path, path)) return 1;
    return 0;
}

static void add_wad(doom_wad *list, int *n, int max, const char *path, int src, int packed)
{
    doom_wad *w;
    long long size = file_size(path);
    int kind;

    if (*n >= max || size <= 0 || already(list, *n, path)) return;
    kind = packed ? 1 : wad_kind(path);
    if (!kind) return;
    w = &list[*n];
    memset(w, 0, sizeof *w);
    snprintf(w->path, sizeof w->path, "%s", path);
    title_of(path, w->name, sizeof w->name);
    w->src = src;
    w->packed = packed;
    w->size = size;
    if (src == WAD_APP)
        snprintf(w->note, sizeof w->note, "Comes with the app");
    else
        snprintf(w->note, sizeof w->note, "%s, %s", wads_src_name(src), kind == 2 ? "Doom II" : "Doom");
    (*n)++;
}

/* a WAD in a folder: NAME.wad, and in the app's own folder the packed one */
static void scan_dir(doom_wad *list, int *n, int max, const char *dir, int src)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    char path[360];

    if (!d) return;
    while ((e = readdir(d)) && *n < max) {
        if (e->d_name[0] == '.') continue;
        if (has_suffix(e->d_name, ".wad")) {
            if (snprintf(path, sizeof path, "%s/%s", dir, e->d_name) >= (int)sizeof path) continue;
            add_wad(list, n, max, path, src, 0);
        } else if (src == WAD_APP && !strncasecmp(e->d_name, "freedoom1.wad.gz", 16)) {
            if (snprintf(path, sizeof path, "%s/%s", dir, e->d_name) >= (int)sizeof path) continue;
            add_wad(list, n, max, path, src, 1);
        }
    }
    closedir(d);
}

/* a mount table writes a space in a name as \040, and so on */
static void unescape(char *p)
{
    char *o = p;
    for (; *p; p++, o++) {
        if (p[0] == '\\' && p[1] >= '0' && p[1] <= '3' && p[2] >= '0' && p[2] <= '7' && p[3] >= '0' && p[3] <= '7') {
            *o = (char)((p[1] - '0') * 64 + (p[2] - '0') * 8 + (p[3] - '0'));
            p += 3;
        } else {
            *o = *p;
        }
    }
    *o = 0;
}

/* USB sticks: whatever is mounted from a disk. DOOM_MOUNTS names another
 * table to read, for the tests. */
static void scan_usb(doom_wad *list, int *n, int max)
{
    const char *table = getenv("DOOM_MOUNTS");
    FILE *f = fopen(table ? table : "/proc/mounts", "r");
    char line[512], dev[128], dir[256], sub[360];

    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "%127s %255s", dev, dir) != 2 || strncmp(dev, "/dev/sd", 7)) continue;
        unescape(dir);
        scan_dir(list, n, max, dir, WAD_USB);
        snprintf(sub, sizeof sub, "%s/wads", dir);
        scan_dir(list, n, max, sub, WAD_USB);
        snprintf(sub, sizeof sub, "%s/doom", dir);
        scan_dir(list, n, max, sub, WAD_USB);
    }
    fclose(f);
}

static int by_src_name(const void *a, const void *b)
{
    const doom_wad *x = a, *y = b;
    if (x->src != y->src) return x->src - y->src;
    return strcasecmp(x->name, y->name);
}

static void absolute(const char *in, char *out, size_t n)
{
    if (in[0] == '/') {
        snprintf(out, n, "%s", in);
    } else {
        char cwd[300];
        if (!getcwd(cwd, sizeof cwd)) snprintf(cwd, sizeof cwd, ".");
        snprintf(out, n, "%s/%s", cwd, in);
    }
}

int wads_scan(doom_wad *list, int max)
{
    char dir[320], sub[360];
    int n = 0;

    scan_dir(list, &n, max, ".", WAD_APP);

    absolute(data_dir(), dir, sizeof dir);
    scan_dir(list, &n, max, dir, WAD_DATA);
    snprintf(sub, sizeof sub, "%s/wads", dir);
    scan_dir(list, &n, max, sub, WAD_DATA);

    scan_usb(list, &n, max);
    qsort(list, (size_t)n, sizeof *list, by_src_name);
    return n;
}

/* ---------- unpacking the bundled Freedoom ---------- */

/* What a gzip member says it holds: the last eight bytes are its CRC-32 of
 * the data and its size, both little endian. The CRC names the cached copy,
 * so a new Freedoom in a new package is unpacked and the old one is not. */
static long long gzip_trailer(const char *path, unsigned *crc)
{
    unsigned char b[8];
    FILE *f = fopen(path, "rb");
    long size;
    long long want = -1;

    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) == 0 && (size = ftell(f)) >= 8 && fseek(f, size - 8, SEEK_SET) == 0 &&
        fread(b, 1, 8, f) == 8) {
        *crc = (unsigned)b[0] | (unsigned)b[1] << 8 | (unsigned)b[2] << 16 | (unsigned)b[3] << 24;
        want = (long long)b[4] | (long long)b[5] << 8 | (long long)b[6] << 16 | (long long)b[7] << 24;
    }
    fclose(f);
    return want;
}

static void cache_dir(char *out, size_t n)
{
    const char *tmp = getenv("TMPDIR");
    char base[300];
    if (!tmp || !*tmp) tmp = "/tmp";
    absolute(tmp, base, sizeof base);
    snprintf(out, n, "%s/t48-doom", base);
}

/* mkdir -p, so a TMPDIR with folders not made yet works too */
static int make_dirs(const char *dir)
{
    char path[400], *p;
    snprintf(path, sizeof path, "%s", dir);
    for (p = path + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        if (mkdir(path, 0700) < 0 && errno != EEXIST) return -1;
        *p = '/';
    }
    if (mkdir(path, 0700) < 0 && errno != EEXIST) return -1;
    return 0;
}

/* The other copies of an older Freedoom, so a temporary folder does not fill. */
static void clean_cache(const char *dir, const char *keep)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    char path[400];

    if (!d) return;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "freedoom1-", 10) || !has_suffix(e->d_name, ".wad")) continue;
        if (snprintf(path, sizeof path, "%s/%s", dir, e->d_name) >= (int)sizeof path) continue;
        if (strcmp(path, keep)) unlink(path);
    }
    closedir(d);
}

int wad_open(const doom_wad *w, char *out, size_t n, wad_progress cb, void *ctx,
             char *err, size_t errn)
{
    char dir[320], tmp[400], name[64];
    unsigned crc = 0;
    long long want, total = 0;
    unsigned char buf[65536];
    gzFile gz;
    FILE *f = NULL;
    int failed = 0, room = 1;

    if (!w->packed) {
        if (snprintf(out, n, "%s", w->path) >= (int)n) {
            snprintf(err, errn, "The path is too long");
            return -1;
        }
        return 0;
    }

    cache_dir(dir, sizeof dir);
    if (file_size(w->path) <= 0 || (want = gzip_trailer(w->path, &crc)) <= 0) {
        snprintf(err, errn, "The Freedoom file is damaged");
        return -1;
    }
    snprintf(name, sizeof name, "freedoom1-%08x.wad", crc);
    if (snprintf(out, n, "%s/%s", dir, name) >= (int)n) {
        snprintf(err, errn, "The path is too long");
        return -1;
    }
    clean_cache(dir, out);   /* an older Freedoom first, so there is room */
    if (file_size(out) == want && wad_is_iwad(out)) return 0;

    if (cb) cb(0, ctx);
    if (make_dirs(dir) < 0) {
        snprintf(err, errn, "No room for Freedoom");
        return -1;
    }
    snprintf(tmp, sizeof tmp, "%s.tmp", out);
    if (!(gz = gzopen(w->path, "rb"))) {
        snprintf(err, errn, "The Freedoom file is damaged");
        return -1;
    }
    if (!(f = fopen(tmp, "wb"))) {
        gzclose(gz);
        snprintf(err, errn, "No room for Freedoom");
        return -1;
    }
    for (;;) {
        int got = gzread(gz, buf, sizeof buf);
        if (got < 0) { failed = 1; break; }
        if (!got) break;
        if (fwrite(buf, 1, (size_t)got, f) != (size_t)got) {
            failed = 1;
            room = errno == ENOSPC;
            break;
        }
        total += got;
        if (cb && want > 0) cb((int)(total * 1000 / want), ctx);
    }
    if (!failed && total != want) failed = 1;
    if (fflush(f) != 0 || fsync(fileno(f)) != 0) { failed = 1; room = errno == ENOSPC; }
    if (fclose(f) != 0) failed = 1;
    gzclose(gz);
    if (failed || rename(tmp, out) < 0 || !wad_is_iwad(out)) {
        unlink(tmp);
        snprintf(err, errn, "%s", failed && room ? "No room for Freedoom" : "The Freedoom file is damaged");
        return -1;
    }
    if (cb) cb(1000, ctx);
    return 0;
}
