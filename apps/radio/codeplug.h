// SPDX-License-Identifier: AGPL-3.0-or-later
/* codeplug: the radio's configuration, one JSON file (codeplug.md in the
 * planning notes, RADIO-DESIGN.md, Code Plug): the station, settings,
 * devices and servers that every mode shares, a section for each mode, and
 * zones. Format version 2; version 1, which Radio 0.1.0 wrote, is read and
 * written back as version 2.
 *
 * Only DMR over a network is used so far. Everything else in the file is kept
 * and written back as it came: other modes' sections, zones, DMR receive
 * groups, channels that need a radio, and any key the app does not know on a
 * record it does. So a code plug made by a newer app or a website loses
 * nothing when this one saves it. */
#ifndef RADIO_CODEPLUG_H
#define RADIO_CODEPLUG_H
#include <stdint.h>

#define CP_SERVERS 16
#define CP_CONTACTS 256
#define CP_MEMORIES 100
#define CP_DEVICES 8
#define CP_TAKEN 2000             /* channels in the file this app does not use, whose numbers and ids are taken */
#define CP_ID 24
#define CP_NAME 40
/* the most the code plug file may be, read or written. The same as "max" for
 * codeplug.json in manifest.json's "files", which the web setup page enforces */
#define CP_FILE_MAX (1024 * 1024)

enum { CP_GROUP = 0, CP_PRIVATE = 1 };

/* Each record's "extra" is the text of the members this app does not know,
 * kept to be written back: malloc'd, or NULL. cp_free() frees them all. */

struct cp_server {
    char id[CP_ID], name[CP_NAME], module[CP_ID], host[64];
    int port;
    char password[64];
    char options[128];            /* login options: sent to a DMR master as RPTO */
    char *extra;
};

/* a DMR contact: a talkgroup or a person */
struct cp_contact {
    char id[CP_ID], name[CP_NAME];
    int kind;                     /* CP_GROUP, CP_PRIVATE */
    uint32_t dmr_id;
    char *extra;
};

/* a DMR channel reached through a server: the only kind this app can use yet */
struct cp_memory {
    char id[CP_ID];
    int number;
    char name[CP_NAME], mode[16];
    char server[CP_ID];           /* empty: use the active one */
    char contact[CP_ID];          /* the contact it refers to, by id; kind and dmr_id are that contact's */
    int kind;                     /* who it talks to: CP_GROUP, CP_PRIVATE */
    uint32_t dmr_id;
    int slot;
    char *extra;
};

struct cp_device {
    char id[CP_ID], name[CP_NAME], module[CP_ID];
    char server[CP_ID];           /* a network device's active server */
    char conn[8];                 /* "usb", "udp", "tcp" or "" */
    unsigned vid, pid;            /* usb: 0 matches anything */
    char product[32];             /* usb: part of the product name, or "" */
    char *extra, *conn_extra;
};

/* a channel in the file that this app does not use: its number and id are still taken */
struct cp_taken { int number; char id[CP_ID]; };

struct codeplug {
    char callsign[16];
    uint32_t dmr_id;              /* modes.dmr.radio_id */
    int tx_timeout;               /* seconds, 1 to 600 */
    char tx_audio[8];             /* "mic", or "tone" for testing without speaking */
    int volume;                   /* settings.volume: the app's own, 0 to 15; -1: none in the file */
    int memory;                   /* the channel last used, by number (settings.channel names it by id) */
    int nservers, ncontacts, nmemories, ndevices, ntaken;
    struct cp_server servers[CP_SERVERS];
    struct cp_contact contacts[CP_CONTACTS];
    struct cp_memory memories[CP_MEMORIES];
    struct cp_device devices[CP_DEVICES];
    struct cp_taken taken[CP_TAKEN];
    /* kept as they came */
    char *extra, *station_extra, *settings_extra;
    char *dmr_extra;              /* modes.dmr's members this app does not know, such as rx_groups */
    char *dmr_contacts;           /* DMR contacts this app cannot keep (no id, an id twice, no room), "{...},{...}" */
    char *dmr_channels;           /* DMR channels this app cannot use (over a radio, no contact, a number twice), "{...},{...}" */
    char *dmr_section;            /* the whole DMR section, when its version is newer than this app knows */
    char *modes;                  /* the other modes' sections, "fm":{...},... */
    char note[96];                /* something about the file the owner should hear, or "" */
};

void cp_default(struct codeplug *cp);
void cp_free(struct codeplug *cp);   /* the kept text; the code plug is then empty */
/* 0, with cp replaced; or -1 with why in err, and cp as it was */
int cp_load(struct codeplug *cp, const char *path, char *err, int errn);
/* atomically, keeping the old file as PATH.old. 0; -1, or -2 when it would be
 * over CP_FILE_MAX (nothing is written). A channel whose contact is not in the
 * file is given one. */
int cp_save(struct codeplug *cp, const char *path);

struct cp_server *cp_server(struct codeplug *cp, const char *id);
struct cp_device *cp_device(struct codeplug *cp, const char *id);
struct cp_memory *cp_memory_number(struct codeplug *cp, int number);
/* the contact with this identity, or NULL */
const struct cp_contact *cp_contact_find(const struct codeplug *cp, int kind, uint32_t dmr_id);
/* a channel number used anywhere in the file, by any mode */
int cp_number_taken(const struct codeplug *cp, int number);
/* an id for a new channel with this number, not used anywhere in the file */
void cp_new_channel_id(const struct codeplug *cp, int number, char *out, int n);
#endif
