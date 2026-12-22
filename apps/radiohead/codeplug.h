// SPDX-License-Identifier: AGPL-3.0-or-later
/* codeplug: the radio's configuration, one JSON file (codeplug.md in the
 * planning notes, RADIO-DESIGN.md, Code Plug): the station, settings,
 * devices and servers that every mode shares, a section for each mode, and
 * zones. Format version 2; version 1, which RadioHead 0.1.0 wrote, is read and
 * written back as version 2.
 *
 * DMR, YSF, D-STAR, M17, EchoLink and AllStarLink, each over a network, and SDR receivers, are used so far. Everything else in the
 * file is kept and written back as it came: other modes' sections, zones, DMR
 * receive groups, channels that need a radio, and any key the app does not
 * know on a record it does. So a code plug made by a newer app or a website loses
 * nothing when this one saves it. */
#ifndef RADIO_CODEPLUG_H
#define RADIO_CODEPLUG_H
#include <stdint.h>

#define CP_CODECS 3               /* settings.codecs: dmr-ambe, dstar-ambe, codec2-3200 */
#define CP_SERVERS 16
#define CP_CONTACTS 256
#define CP_MEMORIES 100
#define CP_DEVICES 8
#define CP_ZONES 64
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
    char designator[16];          /* m17-net: the reflector's name, as M17-XYZ, for calls to ALL (codeplug.c); dstar-net: its callsign, as XLX123 */
    int ds_dcs;                   /* dstar-net: "protocol": "dcs", not DExtra */
    char url[160];                /* an SDR receiver (module: its service, as ubersdr): its address, http:// or https:// */
    int rtp_port, peer_port;      /* echolink-net, for testing: our UDP port and the node's; 0 is EchoLink's 5198 */
    int plain_login;              /* echolink-net: "login": "plain", the old login that sends the password as it is */
    char proxy_host[64];          /* echolink-net: an EchoLink proxy to go through; "" with proxy_host_set: none (direct); not set: a public one, chosen by the app */
    int proxy_host_set;
    int proxy_port;               /* 0: 8100 */
    char proxy_password[64];
    int as_iax_auth;              /* allstar-net: "auth": "iax", a fixed IAX user the node gave us (password: its secret) */
    char iax_user[32];            /* allstar-net: the node's IAX user, allstar-public */
    char token_url[160];          /* allstar-net, for testing: App Authentication's address */
    char *extra;
};

/* a DMR contact: a talkgroup or a person */
struct cp_contact {
    char id[CP_ID], name[CP_NAME];
    int kind;                     /* CP_GROUP, CP_PRIVATE */
    uint32_t dmr_id;
    char *extra;
};

/* an M17 contact: a callsign, or ALL for everyone */
struct cp_m17_contact {
    char id[CP_ID], name[CP_NAME];
    char callsign[16];
    char *extra;
};

/* an EchoLink contact: a station, link, repeater or conference, by callsign */
struct cp_el_contact {
    char id[CP_ID], name[CP_NAME];
    char callsign[16];            /* as *ECHOTEST* or N0CALL-L */
    int node;                     /* its node number, if the file gives one: shown, not used to connect; 0 */
    char *extra;
};

/* an AllStarLink contact: a node by number, and its address if it is not in the directory */
struct cp_as_contact {
    char id[CP_ID], name[CP_NAME];
    char node[8];
    char host[64];
    int port;                     /* 0: 4569 */
    char *extra;
};

/* a channel reached through a server: DMR, YSF, D-STAR, M17, EchoLink or AllStarLink (mode), the only kinds this app can use yet */
struct cp_memory {
    char id[CP_ID];
    int number;
    char name[CP_NAME], mode[16];
    char server[CP_ID];           /* empty: use the active one */
    char contact[CP_ID];          /* the contact it refers to, by id, in its mode's section */
    /* DMR: who it talks to, from the contact */
    int kind;                     /* CP_GROUP, CP_PRIVATE */
    uint32_t dmr_id;
    int slot;
    /* M17, EchoLink's node, AllStarLink's node number, D-STAR's UR */
    char callsign[16];            /* the destination, from the contact */
    char module;                  /* the reflector module, A to Z: M17, D-STAR */
    int can;                      /* channel access number, 0 to 15 */
    int dg_id;                    /* YSF: the DG-ID sent, 0 to 99 */
    /* an SDR receiver's channel */
    long long freq;               /* Hz */
    char demod[8];                /* usb, lsb, cwu, cwl, am */
    int bandwidth;                /* the filter's width, Hz; 0: the demodulator's own */
    long long span;               /* the waterfall's view, Hz; 0: as it was */
    char *extra;
};

struct cp_device {
    char id[CP_ID], name[CP_NAME], module[CP_ID];
    char server[CP_ID];           /* a network device's active server */
    char conn[8];                 /* "usb", "udp", "tcp" or "" */
    unsigned vid, pid;            /* usb: 0 matches anything */
    char product[32];             /* usb: part of the product name, or "" */
    char host[64];                /* udp: an AMBEserver's address */
    int port;                     /* udp: its port; 0: 2460 */
    char *extra, *conn_extra;
};

/* a zone: a named group of channels, of any mode, a channel in as many as the owner
 * likes. The file's zones are written back as they came; this is what the app reads
 * of them: the channels it can use, by number, in the zone's order */
struct cp_zone {
    char id[CP_ID], name[CP_NAME];
    int n;
    int numbers[CP_MEMORIES];
};

/* a channel in the file that this app does not use: its number and id are still taken */
struct cp_taken { int number; char id[CP_ID]; };

struct codeplug {
    char callsign[16];            /* station.callsign: DMR's login, M17's source address */
    uint32_t dmr_id;              /* modes.dmr.radio_id */
    char dmr_id_lookup[240];      /* modes.dmr.id_lookup: where callers' names are asked for, the id appended; "" with dmr_id_lookup_set: nowhere */
    int dmr_id_lookup_set;
    int tx_timeout;               /* seconds, 1 to 600 */
    char tx_audio[8];             /* "mic", or "tone" for testing without speaking */
    char codec_use[CP_CODECS][48];   /* settings.codecs, by cp_codec_names: "" (auto), "device", or a module's id */
    char *codecs_extra;           /* settings.codecs' other keys, kept */
    int volume;                   /* settings.volume: the app's own, 0 to 15; -1: none in the file */
    int memory;                   /* the channel last used, by number (settings.channel names it by id) */
    int zone;                     /* the zone in use, settings.zone, by index; -1: none, every channel */
    int nzones;
    struct cp_zone zones[CP_ZONES];
    int nservers, ncontacts, nmemories, ndevices, ntaken;
    struct cp_server servers[CP_SERVERS];
    struct cp_contact contacts[CP_CONTACTS];
    struct cp_m17_contact m17_contacts[CP_CONTACTS];
    int nm17_contacts;
    int has_m17;                  /* an M17 section to write: the file had one, or the default */
    int has_ysf;                  /* a YSF section to write */
    int has_ds;                   /* a D-STAR section to write */
    int has_sdr;                  /* an SDR section to write */
    char sdr_directory[240];      /* modes.sdr.directory: the public receiver list's address; "" with sdr_directory_set: none */
    int sdr_directory_set;
    char ds_message[24];          /* modes.dstar.message: the slow data's text, 20 characters */
    char ds_suffix[8];            /* modes.dstar.suffix: MY's four-character suffix */
    struct cp_el_contact el_contacts[CP_CONTACTS];
    int nel_contacts;
    int has_el;                   /* an EchoLink section to write */
    char el_name[CP_NAME];        /* modes.echolink.name: the operator's name, sent with the callsign */
    char el_location[32];         /* modes.echolink.location: told to the addressing server */
    int el_accept;                /* modes.echolink.accept_calls: answer stations that call (default true) */
    struct cp_as_contact as_contacts[CP_CONTACTS];
    int nas_contacts;
    int has_as;                   /* an AllStarLink section to write */
    char as_client_id[40];        /* modes.allstar.client_id: App Authentication's, made once by the app */
    struct cp_memory memories[CP_MEMORIES];
    struct cp_device devices[CP_DEVICES];
    struct cp_taken taken[CP_TAKEN];
    /* kept as they came */
    char *extra, *station_extra, *settings_extra;
    char *dmr_extra;              /* modes.dmr's members this app does not know, such as rx_groups */
    char *dmr_contacts;           /* DMR contacts this app cannot keep (no id, an id twice, no room), "{...},{...}" */
    char *dmr_channels;           /* DMR channels this app cannot use (over a radio, no contact, a number twice), "{...},{...}" */
    char *dmr_section;            /* the whole DMR section, when its version is newer than this app knows */
    char *m17_extra, *m17_contacts_raw, *m17_channels, *m17_section;   /* as for DMR */
    char *ysf_extra, *ysf_channels, *ysf_section;                      /* as for DMR */
    char *ds_extra, *ds_channels, *ds_section;                         /* as for DMR */
    char *sdr_extra, *sdr_channels, *sdr_section;                      /* as for DMR */
    char *el_extra, *el_contacts_raw, *el_channels, *el_section;       /* as for DMR */
    char *as_extra, *as_contacts_raw, *as_channels, *as_section;       /* as for DMR */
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
/* who does a codec, from settings.codecs: "" for auto (an AMBE device first, else a
 * module offering it), "device" (the AMBE device only), or a codec module's id */
const char *cp_codec_use(const struct codeplug *cp, const char *codec);
const struct cp_m17_contact *cp_m17_contact_find(const struct codeplug *cp, const char *callsign);
const struct cp_el_contact *cp_el_contact_find(const struct codeplug *cp, const char *callsign);
const struct cp_as_contact *cp_as_contact_find(const struct codeplug *cp, const char *node);
/* A contact for a station heard, in its mode's section (dmr, m17, echolink, allstar):
 * by kind and dmr_id for DMR, else by callsign (an AllStarLink node's number). name
 * may be NULL or "" for the callsign or id. 0 added; 1 already there; -1 no room;
 * -2 not a contact that mode can have. The caller saves. */
int cp_add_contact(struct codeplug *cp, const char *mode, int kind, uint32_t dmr_id, const char *callsign, const char *name);
/* is a channel, by number, in a zone (by index; -1 is every channel) */
int cp_in_zone(const struct codeplug *cp, int zone, int number);
/* a channel number used anywhere in the file, by any mode */
int cp_number_taken(const struct codeplug *cp, int number);
/* an id for a new channel with this number, not used anywhere in the file */
void cp_new_channel_id(const struct codeplug *cp, int number, char *out, int n);
#endif
