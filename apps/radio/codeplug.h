// SPDX-License-Identifier: AGPL-3.0-or-later
/* codeplug: the radio's configuration, one JSON file (RADIO-DESIGN.md, Code
 * Plug): the station, settings, devices, servers, contacts and memories.
 * Only what the service uses so far is read; the file is written back whole. */
#ifndef RADIO_CODEPLUG_H
#define RADIO_CODEPLUG_H
#include <stdint.h>

#define CP_SERVERS 16
#define CP_CONTACTS 256
#define CP_MEMORIES 100
#define CP_DEVICES 8
#define CP_ID 24
#define CP_NAME 40
/* the most the code plug file may be, read or written. The same as "max" for
 * codeplug.json in manifest.json's "files", which the web setup page enforces */
#define CP_FILE_MAX (1024 * 1024)

enum { CP_GROUP = 0, CP_PRIVATE = 1 };

struct cp_server {
    char id[CP_ID], name[CP_NAME], module[CP_ID], host[64];
    int port;
    char password[64];
    char options[128];            /* values.options: sent to the master as RPTO */
};

struct cp_contact {
    char id[CP_ID], name[CP_NAME];
    int kind;                     /* CP_GROUP, CP_PRIVATE */
    uint32_t dmr_id;
};

struct cp_memory {
    char id[CP_ID];
    int number;
    char name[CP_NAME], mode[16];
    char server[CP_ID];           /* empty: use the active one */
    int kind;                     /* the contact, inline */
    uint32_t dmr_id;
    int slot;
};

struct cp_device {
    char id[CP_ID], name[CP_NAME], module[CP_ID];
    char server[CP_ID];           /* a network device's active server */
    char conn[8];                 /* "usb", "udp", "tcp" or "" */
    unsigned vid, pid;            /* usb: 0 matches anything */
    char product[32];             /* usb: part of the product name, or "" */
};

struct codeplug {
    char callsign[16];
    uint32_t dmr_id;
    int tx_timeout;               /* seconds, 1 to 600 */
    char tx_audio[8];             /* "mic", or "tone" for testing without speaking */
    int memory;                   /* the memory last used, by number */
    int nservers, ncontacts, nmemories, ndevices;
    struct cp_server servers[CP_SERVERS];
    struct cp_contact contacts[CP_CONTACTS];
    struct cp_memory memories[CP_MEMORIES];
    struct cp_device devices[CP_DEVICES];
};

void cp_default(struct codeplug *cp);
/* 0; or -1 with why in err (cp is then the default) */
int cp_load(struct codeplug *cp, const char *path, char *err, int errn);
/* atomically, keeping the old file as PATH.old. 0; -1, or -2 when it would be
 * over CP_FILE_MAX (nothing is written) */
int cp_save(const struct codeplug *cp, const char *path);

struct cp_server *cp_server(struct codeplug *cp, const char *id);
struct cp_device *cp_device(struct codeplug *cp, const char *id);
struct cp_memory *cp_memory_number(struct codeplug *cp, int number);
/* the contact with this identity, or NULL */
const struct cp_contact *cp_contact_find(const struct codeplug *cp, int kind, uint32_t dmr_id);
#endif
