// SPDX-License-Identifier: AGPL-3.0-or-later
/* svc: the radio service. See svc.h; the protocol is RADIO-DESIGN.md's.
 *
 * Two setups, one in use at a time:
 *   - DMR over IP: the network client (net.c, module "mmdvm-net") is the
 *     device, an AMBE chip (ambe.c, module "ambe") is the codec, and DMR
 *     (here, and dmr.c) is the mode;
 *   - YSF over IP: the YSF reflector client (ysf.c, module "ysf-net") is
 *     the device, the same AMBE chip at the same rate the codec (V/D mode 2
 *     carries DMR's AMBE+2, repacked), and System Fusion (here) the mode;
 *   - D-STAR over IP: the DExtra or DCS reflector client (dstar.c, module
 *     "dstar-net") is the device, the AMBE chip at D-STAR's rate the codec,
 *     and D-STAR (here) the mode;
 *   - an SDR receiver: a session with an SDR service (lib/sdr: UberSDR so
 *     far, module "ubersdr") is the device, receive only. The service
 *     demodulates; its sound comes here as samples, its spectrum goes into
 *     a store in shared memory that the UI maps and draws with the same
 *     waterfall code as the UberSDR app. The tuner (frequency, demodulator,
 *     filter, step, band, view) is lib/sdr's, moved by "tune" requests;
 *   - M17 over IP: the reflector client (m17.c, module "m17-net") is the
 *     device, Codec2 3200 in software the codec, and M17 (here) the mode;
 *   - EchoLink: the EchoLink client (echolink.c, module "echolink-net") is
 *     the device, holding a QSO with one node, GSM 06.10 in software (libgsm)
 *     the codec, and EchoLink (here) the mode. A call heard is the node's
 *     audio, from its first packet until a gap;
 *   - AllStarLink: the AllStarLink client (allstar.c, module "allstar-net"),
 *     an app connected to one node over IAX2, is the device, G.711 the codec,
 *     and AllStarLink (here) the mode. A call heard is the node's voice, which
 *     app_rpt sends only while it transmits, until a gap.
 * The modules are linked in rather than separate processes for now, each
 * behind its own file. Recalling a channel of the other mode changes setup.
 *
 * PTT: IDLE -> RX -> KEYING -> TX -> RX. KEYING lasts until the first voice
 * burst (DMR) or stream packet (M17) has gone to the server, which proves the
 * vocoder and the link; TX is shown only then. Releasing, a lost heartbeat, the transmit timeout, a lost
 * link or vocoder, disabling TX and leaving the app all end it. */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netdb.h>
#include <pthread.h>
#include <sys/mman.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "ambe.h"
#include "allstar.h"
#include "audio.h"
#include "codeplug.h"
#include "dmrid.h"
#include "dmr.h"
#include "dstar.h"
#include "sdr.h"
#include "echolink.h"
#include "gsm.h"
#include "ipc.h"
#include "jw.h"
#include "m17.h"
#include "net.h"
#include "svc.h"
#include "t48.h"
#include "rfoundry.h"
#include "vmod.h"
#include "ysf.h"

#define PROTO_VERSION 1
#define HEARTBEAT_MS 600
#define KEYING_MS 1000            /* the device confirming TX */
#define CALL_GAP_MS 1500          /* no burst for this long: the call has ended */
#define RECENT 10                 /* calls kept for a UI that comes back */
#define CH_ENC 0                  /* vocoder channels: one to encode, one to decode (ambe_dec_channel: a third, or the same) */
#define CH_DEC ambe_dec_channel(&S.ambe)

enum { P_IDLE, P_RX, P_KEYING, P_TX, P_ERROR };
enum { SETUP_NONE, SETUP_DMR, SETUP_YSF, SETUP_DS, SETUP_M17, SETUP_EL, SETUP_AS, SETUP_SDR, SETUP_RF, SETUPS };
/* each setup: its device (and the module that speaks to its servers) and its mode */
static const struct { const char *device, *server_module, *mode, *label; } setups[] = {
    {NULL, NULL, NULL, NULL},
    {"dmr-net", "mmdvm-net", "dmr", "DMR over IP"},
    {"ysf-net", "ysf-net", "ysf", "YSF over IP"},
    {"dstar-net", "dstar-net", "dstar", "D-STAR over IP"},
    {"m17-net", "m17-net", "m17", "M17 over IP"},
    {"echolink-net", "echolink-net", "echolink", "EchoLink"},
    {"allstar-net", "allstar-net", "allstar", "AllStarLink"},
    {"sdr", "sdr", "sdr", "SDR receiver"},   /* servers: any whose module is an SDR service (server_fits) */
    {"rfoundry", "", "rfoundry", "Radio Foundry radio"},   /* no server: a radio on its cable (rfoundry.h) */
};
static const char *ptt_names[] = {"idle", "rx", "keying", "tx", "error"};
static const char *route_names[] = {"speaker", "handset", "headset"};

static struct {
    struct ipc ui, host;
    int ui_hello;
    struct codeplug cp;
    char cp_path[512];
    struct stat cp_st;            /* the file as last read or written: another change is someone else's */
    int cp_watch;                 /* inotify on the code plug's folder: the kernel says when a file lands there; -1 without */
    int cp_pending;               /* it has changed, and is to be read once not transmitting */
    int cp_readonly;              /* it did not load and could not be moved aside: never saved over */
    int selected;                 /* the setup in use, SETUP_* (0: none) */
    /* the current values: from a memory, perhaps changed */
    char server[CP_ID];
    int kind;                     /* DMR */
    uint32_t dmr_id;
    int slot;
    char dst_call[16];            /* M17's destination, or EchoLink's node; then M17's reflector module and CAN */
    char m17_module;
    int m17_can;
    int ysf_dg;                   /* YSF: the DG-ID sent */
    int memory, modified;
    int revision;
    int tx_enabled;
    /* PTT */
    int ptt, need_release, paused;
    long long hb_deadline, keying_deadline, tx_deadline, tx_t0;
    char reason[24], reason_text[48];
    /* the link */
    struct net net;
    struct m17net m17;
    struct ysfnet ysf;
    struct dsnet ds;
    /* an SDR receiver */
    sdr_tuner sdr_t;
    sdr_session *sdr;
    sdr_state sdr_st;
    sdr_spectrum *sp;             /* in shared memory (sp_fd), which the UI maps */
    int sp_fd;
    int sdr_pipe[2];              /* the session's thread says sound is waiting */
    pthread_mutex_t sdr_lock;     /* the sound and level below, written on that thread */
    int16_t sdr_pcm[8000];        /* a second at 8 kHz */
    int sdr_pcm_n;
    int sdr_have;
    float sdr_power, sdr_noise;
    int sdr_up;                   /* the session's link as last told: NET_* */
    long long sdr_retry_at, sdr_level_at;
    /* the receivers' public list (the service's own, lib/sdr), fetched on a thread */
    uber_list dir;
    pthread_t dir_thread;
    volatile int dir_busy;
    int dir_seen;                 /* a fetch had been running: the UI is told when it ends */
    long long dir_at;             /* when it was last fetched */
    char dir_url[240], dir_cache[512];
    const sdr_service *dir_svc;
    struct cp_server dir_pick;    /* the listed receiver chosen, as a server not in the code plug ("dir-N") */
    /* EchoLink's public proxies, fetched on a thread when one is to be chosen */
    struct el_proxy elpx[EL_PROXIES];
    int nelpx;
    char elpx_error[64];
    long long elpx_at;            /* when the list last came (or failed); 0: never */
    pthread_t elpx_thread;
    volatile int elpx_busy;
    int elpx_seen, elpx_wait;     /* a fetch was started; EchoLink waits for it to connect */
    struct ds_slow_rx ds_text;    /* D-STAR: the message of the call being heard */
    struct elnet el;
    struct asnet as;
    enum net_link link;
    char link_code[24], link_text[48];
    /* the vocoder */
    struct ambe ambe;
    int ambe_fd, port_pending;
    long long port_next;
    /* a codec module (MODULES.md): the installed ones, and the one running,
     * for M17's Codec2, or DMR's, YSF's and D-STAR's AMBE when no device has it */
    struct vmod_info mods[VMOD_MAX];
    int nmods;
    struct vmod vm;
    long long vm_next;            /* when to start it (again) */
    /* a RadioFoundry radio on its cable: the app as its control head (rfoundry.h) */
    struct rf rf;
    int rf_fd, rf_close_pending, port_for, rf_no_usrp_said, rf_modem_voice_said;
    char rf_tx_said[48];               /* why the radio can't talk, as the form last said (empty: it can) */   /* port_for: what the port asked for is for, 0 the vocoder, 1 the radio */
    long long rf_next;            /* when to ask for its port (again) */
    char rf_seen[96];             /* its channel last logged */
    /* GSM for EchoLink: made when EchoLink is chosen */
    gsm gsm_enc, gsm_dec;
    /* audio */
    int route, volume;
    long long volume_save;        /* us: when the volume changed is saved; 0: nothing to save */
    /* a call being received */
    struct {
        int active, id;
        uint32_t stream, src, dst;
        int slot, priv;
        long long start, last;
        char src_call[16], dst_call[16];   /* M17, YSF */
        char via[16];             /* YSF: the gateway it came through */
        int dt, noted;            /* YSF: its data type, and whether one we cannot hear was logged */
        int can, to_me, audio;
        uint16_t fn;
    } rx;
    /* how a call arrived, logged when it ends: packets, sequence numbers missing (DMR), the gaps between packets,
     * and the holes heard: the sound ran out and more came after */
    struct {
        unsigned packets, missing, late, holes0;
        long long worst_us;
        int have_seq; uint8_t seq;
    } rxs;
    int next_call_id;
    char recent[RECENT][1024];
    int nrecent;
    /* a call being sent */
    struct {
        int ending, taken, pending, place, qn;
        uint32_t stream;
        long long t0;             /* the frame clock: one frame each 20 ms from here */
        uint8_t q[YSF_VOICE][DMR_AMBE];   /* DMR: a burst's three frames; YSF: a frame's five */
        int ds_seq;               /* D-STAR: the frames sent */
        int ysf_count;            /* YSF: the network's frame count, and the frame number */
        uint8_t frag[4][4];
        struct dmr_lc lc;
        struct m17_stream m17;    /* M17: the stream's LSD, and the frame number next */
        uint8_t c2q[M17_PAYLOAD];
        uint8_t gq[EL_FRAMES][EL_GSM_BYTES];   /* EchoLink: the frames of the packet being made */
        unsigned long bursts;
        long long burst_at, burst_worst;   /* when the last went, and the longest wait between two: a late send */
        int peak;                 /* the loudest frame, 0 to 100 */
        int meter;                /* the loudest sample since the last status */
        long long meter_at;       /* when the level was last sent */
    } tx;
    int status_dirty, form_dirty;
    struct dmrid ids;             /* DMR callers' names, looked up and kept in memory */
    volatile int ids_news;        /* the lookup's thread has an answer */
} S;

static long long now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...)
{
    /* one write a line: the shell writes to the same log */
    char b[512];                  /* room for three full paths, as a code plug kept aside names */
    va_list ap;
    va_start(ap, fmt);
    int n = snprintf(b, sizeof b, "radiohead: ");
    n += vsnprintf(b + n, sizeof b - (size_t)n - 1, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof b - 2) n = (int)sizeof b - 2;
    b[n++] = '\n';
    if (write(2, b, (size_t)n) < 0) { /* nowhere to say so */ }
}

/* ---------- sending ---------- */

static char out[IPC_MAX];

static void send_line(struct ipc *c, struct jw *w)
{
    int n = jw_line(w);
    if (n < 0) { logf_("message too long, not sent"); return; }
    ipc_send(c, w->b, (size_t)n, -1);
}

static void ack(long long seq)
{
    struct jw w;
    jw_init(&w, out, sizeof out);
    jw_obj(&w); jw_kstr(&w, "type", "ack"); jw_kint(&w, "seq", seq); jw_obj_end(&w);
    send_line(&S.ui, &w);
}

static void nak(long long seq, const char *code, const char *text)
{
    struct jw w;
    jw_init(&w, out, sizeof out);
    jw_obj(&w); jw_kstr(&w, "type", "nak"); jw_kint(&w, "seq", seq); jw_kstr(&w, "code", code); jw_kstr(&w, "text", text);
    jw_obj_end(&w);
    send_line(&S.ui, &w);
}

static void host_send(const char *json)
{
    ipc_send(&S.host, json, strlen(json), -1);
}

static struct cp_server *find_server(const char *id);

static const char *server_name(const char *id)
{
    struct cp_server *s = find_server(id);
    return s ? s->name : id;
}

static int is_m17(void) { return S.selected == SETUP_M17; }
static int is_el(void) { return S.selected == SETUP_EL; }
static int is_dmr(void) { return S.selected == SETUP_DMR; }
static int is_as(void) { return S.selected == SETUP_AS; }
static int is_ysf(void) { return S.selected == SETUP_YSF; }
static int is_ds(void) { return S.selected == SETUP_DS; }
/* the codec a setup's voice is in, or NULL for one with its own (GSM, G.711) or none */
static const char *setup_codec(int setup)
{
    return setup == SETUP_DMR || setup == SETUP_YSF ? "dmr-ambe" : setup == SETUP_DS ? "dstar-ambe" : setup == SETUP_M17 ? "codec2-3200" : NULL;
}
/* a vocoder device the app can reach: on USB (the default), or an AMBEserver over UDP */
static int ambe_conn_ok(const struct cp_device *d)
{
    return !d->conn[0] || !strcmp(d->conn, "usb") || !strcmp(d->conn, "udp");
}
static int have_ambe_device(void)
{
    for (int i = 0; i < S.cp.ndevices; i++) if (!strcmp(S.cp.devices[i].module, "ambe") && ambe_conn_ok(&S.cp.devices[i])) return 1;
    return 0;
}
/* who the code plug says does the setup's codec (settings.codecs): "" auto, "device", or a module's id */
static const char *setup_codec_use(int setup)
{
    return cp_codec_use(&S.cp, setup_codec(setup));
}
/* the module that does the setup's codec, or NULL: the one the code plug names, if it
 * is installed and offers the codec; with auto, the first that offers it */
static const struct vmod_info *setup_vmod(int setup)
{
    const char *c = setup_codec(setup), *use = setup_codec_use(setup);
    if (!c || !strcmp(use, "device")) return NULL;
    if (!use[0]) return vmod_find(S.mods, S.nmods, c);
    for (int i = 0; i < S.nmods; i++)
        if (!strcmp(S.mods[i].id, use))
            for (int k = 0; k < S.mods[i].ncodecs; k++) if (!strcmp(S.mods[i].codecs[k], c)) return &S.mods[i];
    return NULL;
}
/* Who does the setup's codec. Codec2: a module. AMBE, as the code plug says:
 * the device ("device"), a module by its id, or with auto a configured AMBE
 * device (a DVstick or an AMBEserver) first, else a module that offers it. With
 * neither, AMBE is still the device's, to say the vocoder is missing. */
static int uses_vmod_for(int setup)
{
    if (setup == SETUP_M17) return 1;
    if (!setup_codec(setup)) return 0;
    const char *use = setup_codec_use(setup);
    if (!strcmp(use, "device")) return 0;
    if (use[0]) return 1;
    return !have_ambe_device() && setup_vmod(setup);
}
static int uses_vmod(void) { return uses_vmod_for(S.selected); }
/* Something can be the setup's codec: for AMBE a vocoder device in the code
 * plug (which does every AMBE rate) or a module offering that codec; for
 * Codec2 a module. A setup whose codec nothing provides is listed as not
 * available, saying why: a module that does DMR's AMBE alone makes DMR and
 * YSF available, not D-STAR. */
static int setup_has_codec(int setup)
{
    if (!setup_codec(setup)) return 1;
    if (!uses_vmod_for(setup) && have_ambe_device()) return 1;
    return setup_vmod(setup) != NULL;
}
static int uses_ambe(void) { return (is_dmr() || is_ysf() || is_ds()) && !uses_vmod(); }   /* the AMBE chip is the codec */
/* the vocoder can encode now, and decode */
static int voc_tx_ready(void) { return uses_vmod() ? S.vm.state == VMOD_READY && S.vm.enc_ok : S.ambe.state == AMBE_READY; }
static int voc_rx_ready(void) { return uses_vmod() ? S.vm.state == VMOD_READY && S.vm.dec_ok : S.ambe.state == AMBE_READY; }
static long long now_us(void);
/* a frame to decode: the speech comes back through on_pcm or on_vm_pcm */
static void voc_decode(const uint8_t *bits)
{
    if (uses_vmod()) { if (voc_rx_ready()) vmod_decode(&S.vm, bits, now_us()); }
    else if (S.ambe.state == AMBE_READY) ambe_decode(&S.ambe, CH_DEC, bits);
}
/* speech to encode: the frame comes back through on_bits or on_vm_bits. -1: no vocoder */
static int voc_encode(const int16_t *pcm)
{
    if (uses_vmod()) return voc_tx_ready() ? vmod_encode(&S.vm, pcm, now_us()) : -1;
    return ambe_encode(&S.ambe, CH_ENC, pcm);
}
static int is_sdr(void) { return S.selected == SETUP_SDR; }
static int is_rf(void) { return S.selected == SETUP_RF; }
/* the code plug's RadioFoundry radiohead: a device whose module is rfoundry */
static struct cp_device *rf_device(void)
{
    for (int i = 0; i < S.cp.ndevices; i++) if (!strcmp(S.cp.devices[i].module, "rfoundry")) return &S.cp.devices[i];
    return NULL;
}

/* a server the setup's device can speak to: for an SDR receiver, any of an SDR service */
static int server_fits(int setup, const struct cp_server *s)
{
    if (setup == SETUP_SDR) return sdr_service_find(s->module) != NULL;
    return !strcmp(s->module, setups[setup].server_module);
}

/* a setup can be chosen: a server for it in the code plug, or for an SDR
 * receiver a public list to choose one from */
/* why a setup whose codec nothing provides cannot be used, for its row in the list */
static const char *codec_missing_text(int setup)
{
    static char b[64];
    const char *use = setup_codec_use(setup);
    if (use[0] && strcmp(use, "device")) { snprintf(b, sizeof b, "Needs the %s module", use); return b; }
    return setup == SETUP_M17 ? "Needs a Codec2 module" : "Needs a vocoder";
}
static int setup_available(int setup)
{
    if (!setup_has_codec(setup)) return 0;   /* no vocoder for it */
    if (setup == SETUP_RF) return rf_device() != NULL;
    for (int k = 0; k < S.cp.nservers; k++) if (server_fits(setup, &S.cp.servers[k])) return 1;
    if (setup == SETUP_SDR && (!S.cp.sdr_directory_set || S.cp.sdr_directory[0]))
        for (int i = 0; sdr_service_at(i); i++) if (sdr_service_at(i)->list) return 1;
    return 0;
}

/* an AllStarLink node as the owner knows it: the contact's name, else "Node N" */
static void as_name(const char *node, char *buf, size_t n)
{
    const struct cp_as_contact *c = cp_as_contact_find(&S.cp, node);
    if (c && c->name[0] && strcmp(c->name, node)) snprintf(buf, n, "%s", c->name);
    else snprintf(buf, n, "Node %s", node);
}

/* an EchoLink node as the owner knows it: the contact's name, else the callsign */
static void el_name(const char *call, char *buf, size_t n)
{
    const struct cp_el_contact *c = cp_el_contact_find(&S.cp, call);
    snprintf(buf, n, "%s", c && c->name[0] ? c->name : call);
}

/* an M17 callsign as the owner knows it: the contact's name, else the callsign */
static void m17_name(const char *call, char *buf, size_t n)
{
    const struct cp_m17_contact *c = cp_m17_contact_find(&S.cp, call);
    snprintf(buf, n, "%s", c && c->name[0] ? c->name : call);
}

static void contact_name(int kind, uint32_t id, char *buf, size_t n)
{
    const struct cp_contact *c = cp_contact_find(&S.cp, kind, id);
    if (c && c->name[0]) snprintf(buf, n, "%s", c->name);
    else if (kind == CP_GROUP) snprintf(buf, n, "TG %u", id);
    else snprintf(buf, n, "%u", id);
}

/* ---------- DMR callers' names, from the lookup ---------- */

static int id_fetch(const char *url, char *out, int on, char *why, int wn)
{
    return as_http_get(url, AS_CA_FILE, out, on, why, wn);
}

/* on the lookup's thread: wake the loop, which shows the call again */
static void on_id_answer(void *arg, uint32_t id)
{
    (void)arg; (void)id;
    S.ids_news = 1;
    char b = 1;
    ssize_t r = write(S.sdr_pipe[1], &b, 1);
    (void)r;
}

/* the lookup's address, from the code plug: dv-lists if it names none. RADIO_ID_LOOKUP
 * overrides it, for the tests' stand-in service (tests/net/idstub.py) */
static void ids_config(void)
{
    const char *t = getenv("RADIO_ID_LOOKUP");
    dmrid_set_base(&S.ids, t ? t : S.cp.dmr_id_lookup_set ? S.cp.dmr_id_lookup : DMRID_URL);
}

/* a caller not in the contacts, named by the lookup if it can: 1 with the name in buf, else 0 (and asked for) */
static int id_name(uint32_t id, char *buf, size_t n, char *country, size_t cn)
{
    struct dmrid_entry e;
    if (dmrid_get(&S.ids, id, now_us(), &e) != DMRID_KNOWN) return 0;
    dmrid_label(&e, buf, (int)n);
    if (country) snprintf(country, cn, "%s", e.country);
    return 1;
}

/* the caller of a DMR call: a contact's name, the lookup's, or the id */
static void caller_name(uint32_t id, char *buf, size_t n, char *country, size_t cn)
{
    if (country) country[0] = 0;
    const struct cp_contact *c = cp_contact_find(&S.cp, CP_PRIVATE, id);
    if (c && c->name[0]) { snprintf(buf, n, "%s", c->name); return; }
    if (id_name(id, buf, n, country, cn)) return;
    snprintf(buf, n, "%u", id);
}

/* why TX would be refused now, or NULL */
static const char *tx_refusal(const char **text)
{
    if (!S.selected) { *text = "No radio"; return "device_lost"; }
    if (is_sdr()) { *text = "Receive only"; return "receive_only"; }
    if (!S.tx_enabled) { *text = "TX disabled"; return "tx_disabled"; }
    if (is_rf() && S.rf.state == RF_UP && S.rf.view.have) {
        /* what the radio can take: DMR where its modem doesn't keep the voice (dmr.modem_voice), and FM where its
         * board has FM transmit audio. That is the radio's to say: it refuses frames it can't send, and once it has
         * in a mode on this link, so do we */
        static char why[48];
        if (S.rf.view.usrp_have && !S.rf.view.usrp_built) { *text = "Audio stays on the radio"; return "receive_only"; }
        if (!strcmp(S.rf.view.mode, "fm") && S.rf.fm_refused) { *text = "FM audio stays on the radio"; return "receive_only"; }
        if (!strcmp(S.rf.view.mode, "dmr") && (S.rf.dmr_refused || S.rf.view.modem_voice)) {
            *text = "DMR audio stays on the radio";
            return "receive_only";
        }
        if (strcmp(S.rf.view.mode, "dmr") && strcmp(S.rf.view.mode, "fm")) { *text = "Only DMR and FM are linked"; return "receive_only"; }
        if (strcmp(S.rf.view.tx_deny, "none") && S.rf.view.tx_deny[0]) {
            snprintf(why, sizeof why, "The radio says no: %s", S.rf.view.tx_deny);
            *text = why;
            return "tx_denied";
        }
    }
    if ((uses_ambe() || uses_vmod()) && !voc_tx_ready()) { *text = "Vocoder missing"; return "vocoder_missing"; }
    if (is_el() && !S.gsm_enc) { *text = "Vocoder missing"; return "vocoder_missing"; }
    if (S.link != NET_UP) { *text = "Not linked"; return "link_down"; }
    uint8_t a[6];
    if (is_m17() && m17_addr_encode(S.dst_call, a) < 0) { *text = "Destination cannot be sent"; return "invalid_destination"; }
    if (is_el() && !el_callsign_ok(S.dst_call)) { *text = "No node"; return "invalid_destination"; }
    if (is_as() && !as_node_ok(S.dst_call)) { *text = "No node"; return "invalid_destination"; }
    return NULL;
}

static const struct cp_zone *zone_in_use(void);

static void write_form(struct jw *w)
{
    char name[CP_NAME];
    jw_obj(w);
    jw_kstr(w, "type", "form");
    jw_kint(w, "revision", S.revision);
    jw_kstr(w, "tuning", "memory");
    struct cp_memory *m = cp_memory_number(&S.cp, S.memory);
    jw_key(w, "memory");
    if (m) {
        jw_obj(w);
        jw_kstr(w, "id", m->id); jw_kint(w, "number", m->number); jw_kstr(w, "name", m->name); jw_kbool(w, "modified", S.modified);
        jw_obj_end(w);
    } else {
        jw_null(w);
    }
    if (S.cp.nzones && !is_rf()) {
        jw_kstr(w, "zone", zone_in_use() ? zone_in_use()->name : "");
        jw_kint(w, "zones", S.cp.nzones);
    }
    jw_key(w, "fields"); jw_arr(w);

    if (is_rf()) {
        /* the radiohead: its channel, its frequency, and on DMR its talk target */
        const struct rf_view *v = &S.rf.view;
        jw_obj(w);
        jw_kstr(w, "id", "server"); jw_kstr(w, "label", "Radio"); jw_kstr(w, "role", "channel"); jw_kstr(w, "type", "choice");
        jw_kstr(w, "value", "radio"); jw_kstr(w, "value_label", S.rf.board[0] ? S.rf.board : "Radio Foundry radio");
        jw_obj_end(w);
        jw_obj(w);
        jw_kstr(w, "id", "channel"); jw_kstr(w, "label", "Channel"); jw_kstr(w, "role", "channel"); jw_kstr(w, "type", "integer");
        jw_kint(w, "min", 1); jw_kint(w, "max", v->zone_size > 0 ? v->zone_size : 1); jw_kint(w, "value", v->zone_pos + 1);
        jw_kstr(w, "value_label", v->channel_name);
        jw_obj_end(w);
        jw_obj(w);
        jw_kstr(w, "id", "frequency"); jw_kstr(w, "label", "Frequency"); jw_kstr(w, "role", "channel"); jw_kstr(w, "type", "frequency");
        jw_kint(w, "value", v->rx_hz);
        jw_obj_end(w);
        if (!strcmp(v->mode, "dmr")) {
            jw_obj(w);
            jw_kstr(w, "id", "contact"); jw_kstr(w, "label", v->target_private ? "Private call" : "Talkgroup");
            jw_kstr(w, "role", "destination"); jw_kstr(w, "type", "contact");
            jw_key(w, "kinds"); jw_arr(w); jw_str(w, "group"); jw_str(w, "private"); jw_arr_end(w);
            jw_kint(w, "min", 1); jw_kint(w, "max", 16777215);
            jw_key(w, "value"); jw_obj(w);
            jw_kstr(w, "kind", v->target_private ? "private" : "group");
            jw_kint(w, "dmr_id", v->target_id);
            if (v->target_name[0]) jw_kstr(w, "name", v->target_name);
            else { contact_name(v->target_private ? CP_PRIVATE : CP_GROUP, v->target_id, name, sizeof name); jw_kstr(w, "name", name); }
            jw_obj_end(w);
            jw_obj_end(w);
        }
        jw_arr_end(w);
        goto functions;
    }

    jw_obj(w);
    jw_kstr(w, "id", "server"); jw_kstr(w, "label", "Server"); jw_kstr(w, "role", "channel"); jw_kstr(w, "type", "choice");
    jw_kstr(w, "source", "servers"); jw_kstr(w, "value", S.server); jw_kstr(w, "value_label", server_name(S.server));
    jw_obj_end(w);

    if (is_m17()) {
        char mod[2] = {S.m17_module, 0};
        jw_obj(w);
        jw_kstr(w, "id", "contact"); jw_kstr(w, "label", "Destination");
        jw_kstr(w, "role", "destination"); jw_kstr(w, "type", "contact");
        jw_key(w, "kinds"); jw_arr(w); jw_str(w, "callsign"); jw_arr_end(w);
        jw_key(w, "value"); jw_obj(w);
        jw_kstr(w, "kind", "callsign");
        jw_kstr(w, "callsign", S.dst_call);
        m17_name(S.dst_call, name, sizeof name);
        jw_kstr(w, "name", name);
        jw_obj_end(w);
        jw_obj_end(w);
        jw_obj(w);
        jw_kstr(w, "id", "module"); jw_kstr(w, "label", "Module"); jw_kstr(w, "role", "channel"); jw_kstr(w, "type", "choice");
        jw_key(w, "options"); jw_arr(w);
        for (char c = 'A'; c <= 'Z'; c++) { char o[2] = {c, 0}; jw_str(w, o); }
        jw_arr_end(w);
        jw_kstr(w, "value", mod);
        jw_obj_end(w);
        jw_obj(w);
        jw_kstr(w, "id", "can"); jw_kstr(w, "label", "CAN"); jw_kstr(w, "role", "setting"); jw_kstr(w, "type", "integer");
        jw_kint(w, "min", 0); jw_kint(w, "max", 15); jw_kint(w, "value", S.m17_can);
        jw_obj_end(w);
        jw_arr_end(w);
        goto functions;
    }
    if (is_sdr()) {
        /* the receiver's tuning: in the form for a UI that shows it; changed with "tune" */
        jw_obj(w);
        jw_kstr(w, "id", "frequency"); jw_kstr(w, "label", "Frequency"); jw_kstr(w, "role", "channel"); jw_kstr(w, "type", "frequency");
        jw_kint(w, "min", 0); jw_kint(w, "max", SDR_TOP_HZ); jw_kint(w, "step", sdr_steps[S.sdr_t.step]); jw_kint(w, "value", S.sdr_t.freq);
        jw_obj_end(w);
        jw_obj(w);
        jw_kstr(w, "id", "demod"); jw_kstr(w, "label", "Mode"); jw_kstr(w, "role", "setting"); jw_kstr(w, "type", "choice");
        jw_key(w, "options"); jw_arr(w);
        for (int i = 0; i < sdr_mode_count; i++) jw_str(w, sdr_modes[i].key);
        jw_arr_end(w);
        jw_kstr(w, "value", S.sdr_t.mode);
        jw_obj_end(w);
        jw_arr_end(w);
        jw_key(w, "capabilities"); jw_obj(w); jw_kbool(w, "spectrum", 1); jw_obj_end(w);
        goto functions;
    }
    if (is_ds()) {
        /* UR, from the channel; the reflector module, which is part of the connection */
        char mod[2] = {S.m17_module, 0};
        jw_obj(w);
        jw_kstr(w, "id", "contact"); jw_kstr(w, "label", "UR");
        jw_kstr(w, "role", "destination"); jw_kstr(w, "type", "contact");
        jw_key(w, "kinds"); jw_arr(w); jw_str(w, "callsign"); jw_arr_end(w);
        jw_key(w, "value"); jw_obj(w);
        jw_kstr(w, "kind", "callsign"); jw_kstr(w, "callsign", S.dst_call); jw_kstr(w, "name", S.dst_call);
        jw_obj_end(w);
        jw_obj_end(w);
        jw_obj(w);
        jw_kstr(w, "id", "module"); jw_kstr(w, "label", "Module"); jw_kstr(w, "role", "channel"); jw_kstr(w, "type", "choice");
        jw_key(w, "options"); jw_arr(w);
        for (char c = 'A'; c <= 'Z'; c++) { char o[2] = {c, 0}; jw_str(w, o); }
        jw_arr_end(w);
        jw_kstr(w, "value", mod);
        jw_obj_end(w);
        jw_arr_end(w);
        goto functions;
    }
    if (is_ysf()) {
        /* no destination on a reflector: every call is to ALL. The DG-ID goes with it. */
        jw_obj(w);
        jw_kstr(w, "id", "dg_id"); jw_kstr(w, "label", "DG-ID"); jw_kstr(w, "role", "setting"); jw_kstr(w, "type", "integer");
        jw_kint(w, "min", 0); jw_kint(w, "max", 99); jw_kint(w, "value", S.ysf_dg);
        jw_obj_end(w);
        jw_arr_end(w);
        goto functions;
    }
    if (is_el() || is_as()) {
        /* the node: changing it connects again */
        jw_obj(w);
        jw_kstr(w, "id", "contact"); jw_kstr(w, "label", "Node");
        jw_kstr(w, "role", "destination"); jw_kstr(w, "type", "contact");
        jw_key(w, "kinds"); jw_arr(w); jw_str(w, "callsign"); jw_arr_end(w);
        jw_key(w, "value"); jw_obj(w);
        jw_kstr(w, "kind", "callsign");
        jw_kstr(w, "callsign", S.dst_call);
        if (is_as()) as_name(S.dst_call, name, sizeof name);
        else el_name(S.dst_call, name, sizeof name);
        jw_kstr(w, "name", name);
        jw_obj_end(w);
        jw_obj_end(w);
        jw_arr_end(w);
        goto functions;
    }
    jw_obj(w);
    jw_kstr(w, "id", "contact"); jw_kstr(w, "label", S.kind == CP_PRIVATE ? "Private call" : "Talkgroup");
    jw_kstr(w, "role", "destination"); jw_kstr(w, "type", "contact");
    jw_key(w, "kinds"); jw_arr(w); jw_str(w, "group"); jw_str(w, "private"); jw_arr_end(w);
    jw_kint(w, "min", 1); jw_kint(w, "max", 16777215);
    jw_key(w, "value"); jw_obj(w);
    jw_kstr(w, "kind", S.kind == CP_PRIVATE ? "private" : "group");
    jw_kint(w, "dmr_id", S.dmr_id);
    contact_name(S.kind, S.dmr_id, name, sizeof name);
    jw_kstr(w, "name", name);
    jw_obj_end(w);
    jw_obj_end(w);

    jw_obj(w);
    jw_kstr(w, "id", "slot"); jw_kstr(w, "label", "Slot"); jw_kstr(w, "role", "setting"); jw_kstr(w, "type", "integer");
    jw_kint(w, "min", 1); jw_kint(w, "max", 2); jw_kint(w, "value", S.slot);
    jw_obj_end(w);
    jw_arr_end(w);

functions:
    jw_key(w, "functions"); jw_arr(w);
    jw_obj(w);
    jw_kstr(w, "id", "reconnect"); jw_kstr(w, "label", "Reconnect"); jw_kbool(w, "enabled", S.selected);
    jw_kbool(w, "during_tx", 0);
    jw_obj_end(w);
    if (is_el()) {
        /* end the QSO and wait for calls */
        jw_obj(w);
        jw_kstr(w, "id", "disconnect"); jw_kstr(w, "label", "Disconnect"); jw_kbool(w, "enabled", elnet_in_qso(&S.el));
        jw_kbool(w, "during_tx", 0);
        jw_obj_end(w);
    }
    jw_arr_end(w);

    jw_key(w, "keypad"); jw_obj(w);
    jw_key(w, "idle"); jw_obj(w);
    jw_key(w, "memory"); jw_obj(w); jw_kstr(w, "action", "select_memory"); jw_obj_end(w);
    if (is_dmr()) { jw_key(w, "destination"); jw_obj(w); jw_kstr(w, "action", "enter"); jw_kstr(w, "field", "contact"); jw_obj_end(w); }
    jw_obj_end(w);
    jw_obj_end(w);

    const char *text, *code = tx_refusal(&text);
    jw_key(w, "tx"); jw_obj(w);
    jw_kbool(w, "allowed", code == NULL);
    if (code) { jw_kstr(w, "code", code); jw_kstr(w, "text", text); }
    jw_obj_end(w);
    jw_obj_end(w);
}

static void write_status(struct jw *w)
{
    jw_obj(w);
    jw_kstr(w, "type", "status");
    jw_kstr(w, "ptt", ptt_names[S.ptt]);
    jw_kstr(w, "link", S.link == NET_UP ? "up" : S.link == NET_CONNECTING ? "connecting" : "down");
    if (S.link != NET_UP && S.link_code[0]) {
        jw_key(w, "link_reason"); jw_obj(w); jw_kstr(w, "code", S.link_code); jw_kstr(w, "text", S.link_text); jw_obj_end(w);
    }
    if (S.reason[0]) {
        jw_key(w, "reason"); jw_obj(w); jw_kstr(w, "code", S.reason); jw_kstr(w, "text", S.reason_text); jw_obj_end(w);
    }
    jw_key(w, "audio"); jw_obj(w);
    jw_kstr(w, "route", route_names[S.route]);
    jw_key(w, "routes"); jw_arr(w); for (int i = 0; i < 3; i++) jw_str(w, route_names[i]); jw_arr_end(w);
    jw_kint(w, "volume", S.volume); jw_kint(w, "volume_max", 15);
    jw_obj_end(w);
    if (uses_vmod()) jw_kstr(w, "vocoder", S.vm.state == VMOD_READY ? "ready" : S.vm.state == VMOD_STARTING || S.vm.state == VMOD_OPENING ? "starting" : "missing");   /* a codec module */
    else if (is_rf()) jw_kstr(w, "vocoder", "ready");                             /* the radio's own */
    else if (is_el()) jw_kstr(w, "vocoder", S.gsm_enc ? "ready" : "missing");   /* GSM, in software */
    else if (is_as()) jw_kstr(w, "vocoder", "ready");                             /* G.711: no vocoder */
    else if (is_sdr()) jw_kstr(w, "vocoder", "ready");                            /* the receiver demodulates */
    else jw_kstr(w, "vocoder", S.ambe.state == AMBE_READY ? "ready" : S.ambe_fd >= 0 ? "starting" : "missing");
    jw_kint(w, "tx_timeout", S.cp.tx_timeout);
    if (is_rf()) {
        /* the radio, as its view says: what a control head shows */
        const struct rf_view *v = &S.rf.view;
        jw_key(w, "radio"); jw_obj(w);
        jw_kstr(w, "board", S.rf.board); jw_kstr(w, "version", S.rf.version); jw_kint(w, "dmr_id", S.rf.dmr_id);
        jw_kbool(w, "have", v->have && S.rf.state == RF_UP);
        jw_kstr(w, "state", v->state); jw_kstr(w, "mode", v->mode); jw_kstr(w, "tx_deny", v->tx_deny);
        jw_kint(w, "zone", v->zone_index + 1); jw_kint(w, "zones", v->zone_count); jw_kstr(w, "zone_name", v->zone_name);
        jw_kint(w, "position", v->zone_pos + 1); jw_kint(w, "size", v->zone_size);
        jw_kstr(w, "channel", v->channel_name); jw_kbool(w, "vfo", v->vfo);
        jw_kint(w, "rx_hz", v->rx_hz); jw_kint(w, "tx_hz", v->tx_hz);
        jw_kstr(w, "power", v->power_name); jw_kint(w, "squelch", v->squelch); jw_kbool(w, "monitor", v->monitor);
        jw_kint(w, "rssi_dbm", v->rssi_dbm); jw_kint(w, "battery", v->battery_pct);
        if (!strcmp(v->mode, "dmr")) {
            jw_kint(w, "target", v->target_id); jw_kbool(w, "target_private", v->target_private); jw_kstr(w, "target_name", v->target_name);
        }
        jw_obj_end(w);
    }
    if (is_sdr()) {
        pthread_mutex_lock(&S.sdr_lock);
        int have = S.sdr_have;
        float pw = S.sdr_power, nz = S.sdr_noise;
        pthread_mutex_unlock(&S.sdr_lock);
        if (have) { jw_key(w, "signal"); jw_obj(w); jw_kint(w, "power_db", lrintf(pw)); jw_kint(w, "noise_db", lrintf(nz)); jw_obj_end(w); }
    }
    if (S.ptt == P_TX || S.ptt == P_KEYING) {
        jw_kint(w, "tx_ms", (now_us() - S.tx_t0) / 1000);
        /* what goes out, for a meter: the loudest sample since the last status, in dB below full scale */
        int db = S.tx.meter > 0 ? (int)lrint(20 * log10(S.tx.meter / 32767.0)) : -90;
        jw_kint(w, "tx_level_db", db < -90 ? -90 : db);
        S.tx.meter = 0;
    }
    jw_obj_end(w);
}

static void send_form(void)
{
    struct jw w;
    if (!S.ui_hello) return;
    jw_init(&w, out, sizeof out);
    write_form(&w);
    send_line(&S.ui, &w);
    S.form_dirty = 0;
}

static void send_status(void)
{
    struct jw w;
    if (!S.ui_hello) return;
    jw_init(&w, out, sizeof out);
    write_status(&w);
    send_line(&S.ui, &w);
    S.status_dirty = 0;
}

/* a call message, kept as the call's latest for a UI that comes back */
static void write_m17_call(struct jw *w)
{
    char name[48], dst[48], b[64];
    m17_name(S.rx.src_call, name, sizeof name);
    if (S.rx.to_me) snprintf(dst, sizeof dst, "You");
    else m17_name(S.rx.dst_call, dst, sizeof dst);
    jw_key(w, "items"); jw_arr(w);
    jw_obj(w); jw_kstr(w, "role", "source"); jw_kstr(w, "label", "Caller"); jw_kstr(w, "value", S.rx.src_call); jw_obj_end(w);
    jw_obj(w); jw_kstr(w, "role", "source_detail"); jw_kstr(w, "label", "Name");
    jw_kstr(w, "value", strcmp(name, S.rx.src_call) ? name : "M17"); jw_obj_end(w);
    jw_obj(w); jw_kstr(w, "role", "destination"); jw_kstr(w, "label", "To"); jw_kstr(w, "value", dst); jw_obj_end(w);
    snprintf(b, sizeof b, "Call to %s%s", dst, S.rx.audio ? "" : " (no audio)");
    jw_obj(w); jw_kstr(w, "role", "summary"); jw_kstr(w, "label", "Call"); jw_kstr(w, "value", b); jw_obj_end(w);
    snprintf(b, sizeof b, "Module %c", S.m17_module);
    jw_obj(w); jw_kstr(w, "role", "detail"); jw_kstr(w, "label", "Module"); jw_kstr(w, "value", b); jw_obj_end(w);
    snprintf(b, sizeof b, "CAN %d", S.rx.can);
    jw_obj(w); jw_kstr(w, "role", "detail"); jw_kstr(w, "label", "CAN"); jw_kstr(w, "value", b); jw_obj_end(w);
    jw_arr_end(w);
    /* a reply goes where the call went, or to the caller if it came to us */
    jw_key(w, "reply"); jw_obj(w);
    jw_key(w, "contact"); jw_obj(w);
    jw_kstr(w, "kind", "callsign");
    jw_kstr(w, "callsign", S.rx.to_me ? S.rx.src_call : S.rx.dst_call);
    jw_obj_end(w);
    jw_obj_end(w);
}

/* YSF: the caller by callsign, and the gateway it came through */
static void write_ysf_call(struct jw *w)
{
    char b[64];
    jw_key(w, "items"); jw_arr(w);
    jw_obj(w); jw_kstr(w, "role", "source"); jw_kstr(w, "label", "Caller"); jw_kstr(w, "value", S.rx.src_call); jw_obj_end(w);
    if (S.rx.via[0] && strcmp(S.rx.via, S.rx.src_call)) snprintf(b, sizeof b, "Via %s", S.rx.via);
    else snprintf(b, sizeof b, "YSF");
    jw_obj(w); jw_kstr(w, "role", "source_detail"); jw_kstr(w, "label", "Via"); jw_kstr(w, "value", b); jw_obj_end(w);
    jw_obj(w); jw_kstr(w, "role", "destination"); jw_kstr(w, "label", "To"); jw_kstr(w, "value", S.rx.dst_call[0] ? S.rx.dst_call : "ALL"); jw_obj_end(w);
    snprintf(b, sizeof b, "Call to %s%s", S.rx.dst_call[0] ? S.rx.dst_call : "ALL",
             S.rx.dt == YSF_DT_VW ? " (Voice Wide: not heard)" : S.rx.audio ? "" : " (no audio)");
    jw_obj(w); jw_kstr(w, "role", "summary"); jw_kstr(w, "label", "Call"); jw_kstr(w, "value", b); jw_obj_end(w);
    jw_obj(w); jw_kstr(w, "role", "detail"); jw_kstr(w, "label", "Mode"); jw_kstr(w, "value", S.rx.dt == YSF_DT_VW ? "VW" : "DN"); jw_obj_end(w);
    snprintf(b, sizeof b, "DG-ID %d", S.rx.can);
    jw_obj(w); jw_kstr(w, "role", "detail"); jw_kstr(w, "label", "DG-ID"); jw_kstr(w, "value", b); jw_obj_end(w);
    jw_arr_end(w);
}

/* D-STAR: MY and its suffix, the message the slow data carried, UR */
static void write_ds_call(struct jw *w)
{
    char b[64];
    jw_key(w, "items"); jw_arr(w);
    jw_obj(w); jw_kstr(w, "role", "source"); jw_kstr(w, "label", "Caller"); jw_kstr(w, "value", S.rx.src_call); jw_obj_end(w);
    char text[DS_TEXT + 1];
    ds_trim(text, S.ds_text.text, DS_TEXT);
    if (S.ds_text.parts == 15 && text[0]) snprintf(b, sizeof b, "%s", text);
    else if (S.rx.via[0]) snprintf(b, sizeof b, "Via %s", S.rx.via);
    else snprintf(b, sizeof b, "D-STAR");
    jw_obj(w); jw_kstr(w, "role", "source_detail"); jw_kstr(w, "label", "Message"); jw_kstr(w, "value", b); jw_obj_end(w);
    jw_obj(w); jw_kstr(w, "role", "destination"); jw_kstr(w, "label", "UR"); jw_kstr(w, "value", S.rx.dst_call); jw_obj_end(w);
    snprintf(b, sizeof b, "Call to %s", S.rx.dst_call);
    jw_obj(w); jw_kstr(w, "role", "summary"); jw_kstr(w, "label", "Call"); jw_kstr(w, "value", b); jw_obj_end(w);
    jw_obj(w); jw_kstr(w, "role", "detail"); jw_kstr(w, "label", "Mode"); jw_kstr(w, "value", "D-STAR"); jw_obj_end(w);
    snprintf(b, sizeof b, "Module %c", S.m17_module);
    jw_obj(w); jw_kstr(w, "role", "detail"); jw_kstr(w, "label", "Module"); jw_kstr(w, "value", b); jw_obj_end(w);
    jw_arr_end(w);
}

/* EchoLink: the node is who is heard; a conference or link passes on others, whom it does not name */
static void write_el_call(struct jw *w)
{
    char name[48], b[64];
    el_name(S.rx.src_call, name, sizeof name);
    jw_key(w, "items"); jw_arr(w);
    jw_obj(w); jw_kstr(w, "role", "source"); jw_kstr(w, "label", "Node"); jw_kstr(w, "value", S.rx.src_call); jw_obj_end(w);
    jw_obj(w); jw_kstr(w, "role", "source_detail"); jw_kstr(w, "label", "Name");
    jw_kstr(w, "value", strcmp(name, S.rx.src_call) ? name : S.el.who.name[0] ? S.el.who.name : "EchoLink"); jw_obj_end(w);
    jw_obj(w); jw_kstr(w, "role", "destination"); jw_kstr(w, "label", "To"); jw_kstr(w, "value", "You"); jw_obj_end(w);
    snprintf(b, sizeof b, "EchoLink from %s", S.rx.src_call);
    jw_obj(w); jw_kstr(w, "role", "summary"); jw_kstr(w, "label", "Call"); jw_kstr(w, "value", b); jw_obj_end(w);
    jw_obj(w); jw_kstr(w, "role", "detail"); jw_kstr(w, "label", "Mode"); jw_kstr(w, "value", "EchoLink"); jw_obj_end(w);
    jw_obj(w); jw_kstr(w, "role", "detail"); jw_kstr(w, "label", "Codec"); jw_kstr(w, "value", "GSM"); jw_obj_end(w);
    jw_arr_end(w);
    /* a reply goes to the node, which is where we are already */
    jw_key(w, "reply"); jw_obj(w);
    jw_key(w, "contact"); jw_obj(w);
    jw_kstr(w, "kind", "callsign");
    jw_kstr(w, "callsign", S.rx.src_call);
    jw_obj_end(w);
    jw_obj_end(w);
}

/* AllStarLink: the node is who is heard; others linked to it are not named */
static void write_as_call(struct jw *w)
{
    char name[48], b[64];
    as_name(S.rx.src_call, name, sizeof name);
    jw_key(w, "items"); jw_arr(w);
    snprintf(b, sizeof b, "%s", S.rx.src_call);
    jw_obj(w); jw_kstr(w, "role", "source"); jw_kstr(w, "label", "Node"); jw_kstr(w, "value", b); jw_obj_end(w);
    jw_obj(w); jw_kstr(w, "role", "source_detail"); jw_kstr(w, "label", "Name"); jw_kstr(w, "value", name); jw_obj_end(w);
    jw_obj(w); jw_kstr(w, "role", "destination"); jw_kstr(w, "label", "To"); jw_kstr(w, "value", "You"); jw_obj_end(w);
    snprintf(b, sizeof b, "AllStarLink from node %s", S.rx.src_call);
    jw_obj(w); jw_kstr(w, "role", "summary"); jw_kstr(w, "label", "Call"); jw_kstr(w, "value", b); jw_obj_end(w);
    jw_obj(w); jw_kstr(w, "role", "detail"); jw_kstr(w, "label", "Mode"); jw_kstr(w, "value", "AllStarLink"); jw_obj_end(w);
    jw_obj(w); jw_kstr(w, "role", "detail"); jw_kstr(w, "label", "Codec"); jw_kstr(w, "value", "G.711"); jw_obj_end(w);
    jw_arr_end(w);
    jw_key(w, "reply"); jw_obj(w);
    jw_key(w, "contact"); jw_obj(w);
    jw_kstr(w, "kind", "callsign");
    jw_kstr(w, "callsign", S.rx.src_call);
    jw_obj_end(w);
    jw_obj_end(w);
}

/* a call the radio heard: DMR with who and to whom, as its view says; FM just a signal on its channel */
static void write_rf_call(struct jw *w)
{
    const struct rf_view *v = &S.rf.view;
    char b[96], f[24];
    int dmr = !strcmp(v->mode, "dmr");
    rf_mhz(v->rx_hz, f, sizeof f);
    jw_key(w, "items"); jw_arr(w);
    jw_obj(w); jw_kstr(w, "role", "source"); jw_kstr(w, "label", "Caller");
    jw_kstr(w, "value", S.rx.src_call[0] ? S.rx.src_call : dmr ? "DMR call" : "Signal"); jw_obj_end(w);
    if (dmr && S.rx.src) snprintf(b, sizeof b, "DMR ID %u", S.rx.src);
    else snprintf(b, sizeof b, "%s MHz", f);
    jw_obj(w); jw_kstr(w, "role", "source_detail"); jw_kstr(w, "label", dmr ? "DMR ID" : "Frequency"); jw_kstr(w, "value", b); jw_obj_end(w);
    jw_obj(w); jw_kstr(w, "role", "destination"); jw_kstr(w, "label", dmr ? "Talkgroup" : "Channel");
    jw_kstr(w, "value", S.rx.dst_call[0] ? S.rx.dst_call : v->channel_name); jw_obj_end(w);
    snprintf(b, sizeof b, "Heard by the radio on %s%s", v->channel_name, dmr ? "" : ": FM, on the radio's speaker");
    jw_obj(w); jw_kstr(w, "role", "summary"); jw_kstr(w, "label", "Call"); jw_kstr(w, "value", b); jw_obj_end(w);
    jw_obj(w); jw_kstr(w, "role", "detail"); jw_kstr(w, "label", "Channel"); jw_kstr(w, "value", v->channel_name); jw_obj_end(w);
    snprintf(b, sizeof b, "%s MHz", f);
    jw_obj(w); jw_kstr(w, "role", "detail"); jw_kstr(w, "label", "Frequency"); jw_kstr(w, "value", b); jw_obj_end(w);
    jw_arr_end(w);
    if (dmr && S.rx.dst) {
        jw_key(w, "reply"); jw_obj(w);
        jw_key(w, "contact"); jw_obj(w);
        jw_kstr(w, "kind", S.rx.priv ? "private" : "group");
        jw_kint(w, "dmr_id", S.rx.priv ? S.rx.src : S.rx.dst);
        jw_obj_end(w);
        jw_obj_end(w);
    }
}

/* who called, as a contact could hold them: the mode, the DMR id or the callsign (an
 * AllStarLink node's number), a name for it, and whether a contact has them already */
static void write_caller(struct jw *w)
{
    char name[48];
    const char *mode = setups[S.selected].mode;
    int have;
    if (is_dmr()) {
        if (!S.rx.src || S.rx.src == S.cp.dmr_id) return;   /* not ourselves, back from the parrot */
        caller_name(S.rx.src, name, sizeof name, NULL, 0);
        have = cp_contact_find(&S.cp, CP_PRIVATE, S.rx.src) != NULL;
    } else {
        if (!S.rx.src_call[0]) return;
        if (is_m17()) { m17_name(S.rx.src_call, name, sizeof name); have = cp_m17_contact_find(&S.cp, S.rx.src_call) != NULL; }
        else if (is_el()) {
            el_name(S.rx.src_call, name, sizeof name);
            if (!strcmp(name, S.rx.src_call) && S.el.who.name[0]) snprintf(name, sizeof name, "%s", S.el.who.name);
            have = cp_el_contact_find(&S.cp, S.rx.src_call) != NULL;
        }
        else if (is_as()) { as_name(S.rx.src_call, name, sizeof name); have = cp_as_contact_find(&S.cp, S.rx.src_call) != NULL; }
        else return;
    }
    jw_key(w, "caller"); jw_obj(w);
    jw_kstr(w, "mode", mode);
    if (is_dmr()) jw_kint(w, "dmr_id", S.rx.src);
    else jw_kstr(w, "callsign", S.rx.src_call);
    jw_kstr(w, "name", name);
    jw_kbool(w, "contact", have);
    jw_obj_end(w);
}

static void write_call(struct jw *w, const char *state)
{
    char src[48], dst[48], b[64];
    jw_obj(w);
    jw_kstr(w, "type", "call");
    jw_kstr(w, "state", state);
    jw_kint(w, "id", S.rx.id);
    jw_kstr(w, "device", setups[S.selected ? S.selected : SETUP_DMR].device);
    jw_kstr(w, "mode", setups[S.selected ? S.selected : SETUP_DMR].mode);
    jw_kint(w, "ms", (S.rx.last - S.rx.start) / 1000);
    time_t t = time(NULL);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%SZ", &tm);
    jw_kstr(w, "time", b);
    if (is_m17()) { write_m17_call(w); write_caller(w); jw_obj_end(w); return; }
    if (is_ysf()) { write_ysf_call(w); jw_obj_end(w); return; }
    if (is_ds()) { write_ds_call(w); jw_obj_end(w); return; }
    if (is_el()) { write_el_call(w); write_caller(w); jw_obj_end(w); return; }
    if (is_as()) { write_as_call(w); write_caller(w); jw_obj_end(w); return; }
    if (is_rf()) { write_rf_call(w); jw_obj_end(w); return; }
    char country[32];
    caller_name(S.rx.src, src, sizeof src, country, sizeof country);
    if (S.rx.priv) {
        if (S.rx.dst == S.cp.dmr_id) snprintf(dst, sizeof dst, "You");
        else contact_name(CP_PRIVATE, S.rx.dst, dst, sizeof dst);
    } else {
        contact_name(CP_GROUP, S.rx.dst, dst, sizeof dst);
    }
    jw_key(w, "items"); jw_arr(w);
    jw_obj(w); jw_kstr(w, "role", "source"); jw_kstr(w, "label", "Caller"); jw_kstr(w, "value", src); jw_obj_end(w);
    snprintf(b, sizeof b, "DMR ID %u", S.rx.src);
    jw_obj(w); jw_kstr(w, "role", "source_detail"); jw_kstr(w, "label", "DMR ID"); jw_kstr(w, "value", b); jw_obj_end(w);
    jw_obj(w); jw_kstr(w, "role", "destination"); jw_kstr(w, "label", S.rx.priv ? "Private call" : "Talkgroup");
    jw_kstr(w, "value", dst); jw_obj_end(w);
    snprintf(b, sizeof b, "%s call to %s", S.rx.priv ? "Private" : "Group", dst);
    jw_obj(w); jw_kstr(w, "role", "summary"); jw_kstr(w, "label", "Call"); jw_kstr(w, "value", b); jw_obj_end(w);
    if (S.rx.priv) snprintf(b, sizeof b, "Private");
    else snprintf(b, sizeof b, "TG %u", S.rx.dst);
    jw_obj(w); jw_kstr(w, "role", "detail"); jw_kstr(w, "label", "Talkgroup"); jw_kstr(w, "value", b); jw_obj_end(w);
    snprintf(b, sizeof b, "Slot %d", S.rx.slot);
    jw_obj(w); jw_kstr(w, "role", "detail"); jw_kstr(w, "label", "Slot"); jw_kstr(w, "value", b); jw_obj_end(w);
    /* after the talkgroup and slot, which a UI showing two details shows */
    if (country[0]) { jw_obj(w); jw_kstr(w, "role", "detail"); jw_kstr(w, "label", "Country"); jw_kstr(w, "value", country); jw_obj_end(w); }
    jw_arr_end(w);
    jw_key(w, "reply"); jw_obj(w);
    jw_key(w, "contact"); jw_obj(w);
    jw_kstr(w, "kind", S.rx.priv ? "private" : "group");
    jw_kint(w, "dmr_id", S.rx.priv ? S.rx.src : S.rx.dst);
    jw_obj_end(w);
    jw_kint(w, "slot", S.rx.slot);
    jw_obj_end(w);
    write_caller(w);
    jw_obj_end(w);
}

static void send_call(const char *state)
{
    struct jw w;
    jw_init(&w, out, sizeof out);
    write_call(&w, state);
    if (!strcmp(state, "end") && jw_line(&w) > 0) {
        if (S.nrecent == RECENT) { memmove(S.recent[0], S.recent[1], sizeof S.recent[0] * (RECENT - 1)); S.nrecent--; }
        snprintf(S.recent[S.nrecent++], sizeof S.recent[0], "%s", out);
        if (S.ui_hello) ipc_send(&S.ui, out, strlen(out), -1);
        return;
    }
    if (S.ui_hello) send_line(&S.ui, &w);
}

static void send_tuner(void);

static void send_state(void)
{
    struct jw w;
    jw_init(&w, out, sizeof out);
    jw_obj(&w);
    jw_kstr(&w, "type", "state");
    if (S.selected) { jw_kstr(&w, "device", setups[S.selected].device); jw_kstr(&w, "mode", setups[S.selected].mode); }
    else { jw_key(&w, "device"); jw_null(&w); jw_key(&w, "mode"); jw_null(&w); }
    jw_kbool(&w, "tx_enabled", S.tx_enabled);
    if (S.selected) { jw_key(&w, "form"); write_form(&w); }
    jw_key(&w, "status"); write_status(&w);
    jw_key(&w, "call");
    if (S.rx.active) write_call(&w, "update");
    else jw_null(&w);
    jw_obj_end(&w);
    send_line(&S.ui, &w);
    for (int i = 0; i < S.nrecent; i++) ipc_send(&S.ui, S.recent[i], strlen(S.recent[i]), -1);
    S.status_dirty = S.form_dirty = 0;
    if (is_sdr()) send_tuner();
}

static void set_reason(const char *code, const char *text)
{
    snprintf(S.reason, sizeof S.reason, "%s", code ? code : "");
    snprintf(S.reason_text, sizeof S.reason_text, "%s", text ? text : "");
    S.status_dirty = 1;
}

/* ---------- the network ---------- */

static void cp_remember(void)
{
    if (stat(S.cp_path, &S.cp_st) < 0) memset(&S.cp_st, 0, sizeof S.cp_st);
}

/* The app's own volume, 0 to 15 (level 10): the main thread tells the shell
 * (t48_sound_volume), and it is kept in the code plug's settings, saved a
 * moment after the last change and never while transmitting. */
#define VOLUME_DEFAULT 12   /* with the 4x gain in audio.c, as loud as RadioHead 0.2's default on the loudspeaker */
#define VOLUME_SAVE_US 2000000LL

static void volume_tell(void)
{
    char b[48];
    snprintf(b, sizeof b, "{\"type\":\"volume\",\"level\":%d}\n", S.volume);
    host_send(b);
}

static void save_codeplug(void)
{
    if (S.cp_readonly) return;
    int r = cp_save(&S.cp, S.cp_path);
    if (r == -2) {
        logf_("not saved: the code plug would be over %d KB", CP_FILE_MAX / 1024);
        set_reason("codeplug_full", "Code plug full: change not saved");
    }
    else if (r < 0) logf_("cannot save the code plug to %s", S.cp_path);
    cp_remember();
}

/* The code plug at start. One that does not load is never saved over: it is moved to
 * PATH.bad for the owner to put right, and the app starts from PATH.old if that loads,
 * else from the default, and says so. With no file at all, the default is written. */
static void codeplug_start(void)
{
    char err[128], bad[600], old[600], text[48];
    if (cp_load(&S.cp, S.cp_path, err, sizeof err) == 0) {
        if (S.cp.note[0]) { logf_("code plug: %s", S.cp.note); set_reason("codeplug_note", S.cp.note); }
        return;
    }
    if (access(S.cp_path, F_OK) != 0) {
        logf_("%s: %s; starting from the default", S.cp_path, err);
        cp_default(&S.cp);
        save_codeplug();
        return;
    }
    snprintf(bad, sizeof bad, "%s.bad", S.cp_path);
    snprintf(old, sizeof old, "%s.old", S.cp_path);
    if (rename(S.cp_path, bad) < 0) {
        /* cannot move it aside: run on the default and save nothing over it */
        logf_("%s: %s, and cannot move it aside (%s): starting from the default, not saved", S.cp_path, err, strerror(errno));
        cp_default(&S.cp);
        S.cp_readonly = 1;
        set_reason("codeplug_invalid", "Code plug not read: changes not saved");
        return;
    }
    char olderr[128];
    if (cp_load(&S.cp, old, olderr, sizeof olderr) == 0) {
        logf_("%s: %s; kept as %s, starting from %s", S.cp_path, err, bad, old);
        snprintf(text, sizeof text, "Code plug not read: the one before is used");
    } else {
        logf_("%s: %s; kept as %s, starting from the default", S.cp_path, err, bad);
        cp_default(&S.cp);
        snprintf(text, sizeof text, "Code plug not read: kept as .bad");
    }
    set_reason("codeplug_invalid", text);
    save_codeplug();
}

static void m17_connect(struct cp_server *s)
{
    struct m17net_cfg c;
    memset(&c, 0, sizeof c);
    snprintf(c.host, sizeof c.host, "%s", s->host);
    c.port = s->port;
    snprintf(c.callsign, sizeof c.callsign, "%s", S.cp.callsign);
    c.module = S.m17_module;
    logf_("connecting to %s (%s:%d) module %c as %s", s->name, s->host, s->port, c.module ? c.module : '?', c.callsign);
    m17net_start(&S.m17, &c, now_us());
}

static void on_link(void *ctx, enum net_link link, const char *code, const char *text);

/* EchoLink's list of public proxies, read on its own thread: the page is large and the network slow */
static void *elpx_work(void *arg)
{
    (void)arg;
    const int cap = 640 * 1024;
    char *b = malloc((size_t)cap), why[64] = "";
    const char *url = getenv("RADIO_EL_PROXIES");   /* the tests' stand-in */
    int st = b ? as_http_get(url ? url : EL_PROXY_LIST_URL, AS_CA_FILE, b, cap, why, sizeof why) : -1;
    S.nelpx = st == 200 ? el_proxy_parse(b, S.elpx, EL_PROXIES) : 0;
    if (st >= 0 && st != 200) snprintf(why, sizeof why, "the list answered %d", st);
    else if (!b) snprintf(why, sizeof why, "out of memory");
    else if (st == 200 && !S.nelpx) snprintf(why, sizeof why, "none ready");
    snprintf(S.elpx_error, sizeof S.elpx_error, "%s", why);
    free(b);
    S.elpx_busy = 0;
    char w = 1;
    ssize_t r = write(S.sdr_pipe[1], &w, 1);   /* wake the loop */
    (void)r;
    return NULL;
}

static void elpx_fetch(void)
{
    if (S.elpx_busy) return;
    if (S.elpx_seen) { pthread_join(S.elpx_thread, NULL); S.elpx_seen = 0; }
    S.elpx_busy = 1;
    if (pthread_create(&S.elpx_thread, NULL, elpx_work, NULL) != 0) { S.elpx_busy = 0; S.nelpx = 0; S.elpx_at = now_us(); return; }
    S.elpx_seen = 1;
}

#define ELPX_FRESH_US (15 * 60000000LL)   /* the list is used this long, then fetched again */

static void el_connect(struct cp_server *s)
{
    struct elnet_cfg c;
    memset(&c, 0, sizeof c);
    if (!s->proxy_host_set) {
        /* a public proxy, as EchoLink's own program chooses one: from its list, the nearest first */
        long long now = now_us();
        if (S.elpx_busy || !S.elpx_at || now - S.elpx_at > ELPX_FRESH_US) {
            elpx_fetch();
            S.elpx_wait = 1;
            elnet_stop(&S.el);
            on_link(NULL, NET_CONNECTING, "echolink.proxy_list", "Finding a proxy");
            return;
        }
        c.proxy_auto = 1;
        c.nproxies = S.nelpx;
        memcpy(c.proxies, S.elpx, sizeof c.proxies);
    }
    snprintf(c.host, sizeof c.host, "%s", s->host);
    c.port = s->port;
    snprintf(c.callsign, sizeof c.callsign, "%s", S.cp.callsign);
    snprintf(c.password, sizeof c.password, "%s", s->password);
    snprintf(c.name, sizeof c.name, "%s", S.cp.el_name);
    snprintf(c.location, sizeof c.location, "%s", S.cp.el_location);
    snprintf(c.node, sizeof c.node, "%s", S.dst_call);
    c.rtp_port = s->rtp_port;
    c.peer_port = s->peer_port;
    c.plain_login = s->plain_login;
    c.accept_calls = S.cp.el_accept;
    snprintf(c.proxy_host, sizeof c.proxy_host, "%s", s->proxy_host);
    c.proxy_port = s->proxy_port;
    snprintf(c.proxy_password, sizeof c.proxy_password, "%s", s->proxy_password[0] ? s->proxy_password : "PUBLIC");
    logf_("connecting to %s through %s (%s:%d%s%s) as %s, %s login", c.node[0] ? c.node : "no node", s->name, s->host, s->port,
          c.proxy_host[0] ? ", proxy " : c.proxy_auto ? (c.nproxies ? ", a public proxy" : ", direct: no public proxy") : "",
          c.proxy_host, c.callsign, c.plain_login ? "plain" : "challenge");
    elnet_start(&S.el, &c, now_us());
    const struct el_proxy *x = elnet_public_proxy(&S.el);
    if (x) logf_("echolink: trying public proxy %s (%s:%d)", x->name, x->host, x->port);
}

static void save_codeplug(void);

/* App Authentication's client id: made once, from the kernel's randomness, and kept in the code plug */
static void as_client_id(void)
{
    uint8_t r[16];
    if (S.cp.as_client_id[0]) return;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    ssize_t got = fd >= 0 ? read(fd, r, sizeof r) : -1;
    if (fd >= 0) close(fd);
    if (got != (ssize_t)sizeof r) for (int i = 0; i < 16; i++) r[i] = (uint8_t)(rand() ^ (now_us() >> (i % 8)));
    as_uuid4(r, S.cp.as_client_id);
    S.cp.has_as = 1;
    logf_("allstar: client id %s made", S.cp.as_client_id);
    save_codeplug();
}

static void as_connect(struct cp_server *s)
{
    struct asnet_cfg c;
    const struct cp_as_contact *k = cp_as_contact_find(&S.cp, S.dst_call);
    memset(&c, 0, sizeof c);
    as_client_id();
    snprintf(c.callsign, sizeof c.callsign, "%s", S.cp.callsign);
    c.app_auth = !s->as_iax_auth;
    if (c.app_auth) snprintf(c.password, sizeof c.password, "%s", s->password);
    else snprintf(c.iax_secret, sizeof c.iax_secret, "%s", s->password);
    snprintf(c.iax_user, sizeof c.iax_user, "%s", s->iax_user);
    snprintf(c.client_id, sizeof c.client_id, "%s", S.cp.as_client_id);
    snprintf(c.token_url, sizeof c.token_url, "%s", s->token_url);
    snprintf(c.node, sizeof c.node, "%s", S.dst_call);
    if (k) { snprintf(c.host, sizeof c.host, "%s", k->host); c.port = k->port; }
    logf_("connecting to node %s%s%s as %s, %s", c.node[0] ? c.node : "(none)", c.host[0] ? " at " : "", c.host, c.callsign,
          c.app_auth ? "App Authentication" : "IAX user");
    asnet_start(&S.as, &c, now_us());
}

/* the setup's link down, whichever it is */
/* ---------- an SDR receiver ---------- */


static void net_connect(void);
static void on_link(void *ctx, enum net_link link, const char *code, const char *text);

/* the session's thread: sound for the service's thread to play, and the level */
static void sdr_pcm_cb(void *ctx, const int16_t *pcm, int n)
{
    (void)ctx;
    pthread_mutex_lock(&S.sdr_lock);
    int room = (int)(sizeof S.sdr_pcm / sizeof S.sdr_pcm[0]) - S.sdr_pcm_n;
    if (n > room) n = room;   /* the service has fallen a second behind: the rest is lost */
    memcpy(S.sdr_pcm + S.sdr_pcm_n, pcm, (size_t)n * sizeof pcm[0]);
    S.sdr_pcm_n += n;
    pthread_mutex_unlock(&S.sdr_lock);
    char b = 1;
    ssize_t r = write(S.sdr_pipe[1], &b, 1);
    (void)r;
}

static void sdr_level_cb(void *ctx, int have, float power, float noise)
{
    (void)ctx;
    pthread_mutex_lock(&S.sdr_lock);
    S.sdr_have = have;
    S.sdr_power = power;
    S.sdr_noise = noise;
    pthread_mutex_unlock(&S.sdr_lock);
}

/* the store the session fills and the UI draws: shared memory, made once */
static int sdr_store(void)
{
    if (S.sp) return 0;
    int fd = memfd_create("radio-spectrum", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)sizeof(sdr_spectrum)) < 0) { if (fd >= 0) close(fd); return -1; }
    void *m = mmap(NULL, sizeof(sdr_spectrum), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (m == MAP_FAILED) { close(fd); return -1; }
    S.sp = m;
    S.sp_fd = fd;
    sdr_spectrum_init(S.sp, 1);
    return 0;
}

static void send_tuner(void)
{
    struct jw w;
    if (!S.ui_hello) return;
    jw_init(&w, out, sizeof out);
    jw_obj(&w);
    jw_kstr(&w, "type", "tuner");
    jw_kint(&w, "frequency", S.sdr_t.freq);
    jw_kstr(&w, "demod", S.sdr_t.mode);
    jw_kint(&w, "filter", S.sdr_t.filter);
    jw_kint(&w, "bw_low", S.sdr_t.bwlow);
    jw_kint(&w, "bw_high", S.sdr_t.bwhigh);
    jw_kint(&w, "step", S.sdr_t.step);
    jw_kint(&w, "band", S.sdr_t.band);
    jw_kint(&w, "center", S.sdr_t.center);
    jw_kint(&w, "span", S.sdr_t.span);
    jw_obj_end(&w);
    send_line(&S.ui, &w);
}

static void sdr_end(void)
{
    if (S.sdr) sdr_stop(S.sdr);
    S.sdr = NULL;
    pthread_mutex_lock(&S.sdr_lock);
    S.sdr_pcm_n = 0;
    S.sdr_have = 0;
    pthread_mutex_unlock(&S.sdr_lock);
}

static void sdr_connect(struct cp_server *s)
{
    sdr_address a;
    sdr_params p;
    sdr_sink sink = {NULL, 8000, sdr_pcm_cb, sdr_level_cb};   /* 8 kHz: what play_push takes */
    const sdr_service *svc = sdr_service_find(s->module);
    sdr_end();
    memset(&a, 0, sizeof a);
    snprintf(a.url, sizeof a.url, "%s", s->url[0] ? s->url : s->host);
    snprintf(a.host, sizeof a.host, "%s", s->host);
    a.port = s->port;
    sdr_params_from(&p, &S.sdr_t);
    if (sdr_store() < 0) { snprintf(S.link_text, sizeof S.link_text, "No memory for the spectrum"); return; }
    sdr_spectrum_reset(S.sp);
    sdr_state_set(&S.sdr_st, 1, 0, 0, 0, 0, "Connecting", "");
    S.sdr_up = -1;
    logf_("connecting to %s (%s), %s", s->name, a.url, svc ? svc->label : "?");
    /* a steady stream, not calls: what the last call left held back (240 ms or more) would only add delay to tuning */
    play_flush();
    play_prime(120);
    play_hole_reset();
    S.sdr = sdr_start(svc, &a, s->password, &p, S.sp, &sink, &S.sdr_st);
    S.sdr_retry_at = 0;
}

/* the session's state as a link: up, connecting, or down with why. One
 * that has given up (lost, and its one retry spent) is started again. */
static void sdr_tick(long long now)
{
    if (!is_sdr()) return;
    if (!S.sdr) {
        if (S.sdr_retry_at && now >= S.sdr_retry_at && !S.paused) net_connect();
        return;
    }
    pthread_mutex_lock(&S.sdr_st.lock);
    int connected = S.sdr_st.connected, connecting = S.sdr_st.connecting, refused = S.sdr_st.refused;
    char err[128];
    snprintf(err, sizeof err, "%s", S.sdr_st.error[0] ? S.sdr_st.error : S.sdr_st.status);
    pthread_mutex_unlock(&S.sdr_st.lock);
    int up = connected ? NET_UP : connecting ? NET_CONNECTING : NET_DOWN;
    if (up == S.sdr_up) return;
    S.sdr_up = up;
    if (up == NET_UP) on_link(NULL, NET_UP, NULL, NULL);
    else if (up == NET_CONNECTING) on_link(NULL, NET_CONNECTING, NULL, NULL);
    else if (refused) on_link(NULL, NET_DOWN, "login_refused", err);
    else {
        /* lost: try again in a while */
        sdr_end();
        S.sdr_retry_at = now + 5000000;
        on_link(NULL, NET_CONNECTING, "link_lost", err[0] ? err : "Link lost");
    }
}

/* the sound waiting from the session, to the speaker */
static void sdr_sound(void)
{
    char b[64];
    while (read(S.sdr_pipe[0], b, sizeof b) > 0) {}
    int16_t pcm[8000];
    pthread_mutex_lock(&S.sdr_lock);
    int n = S.sdr_pcm_n;
    memcpy(pcm, S.sdr_pcm, (size_t)n * sizeof pcm[0]);
    S.sdr_pcm_n = 0;
    pthread_mutex_unlock(&S.sdr_lock);
    if (n > 0 && !S.paused) play_push(pcm, n);
}

/* a memory's tuning: its frequency, demodulator and filter, its view if it has one */
static void sdr_apply_memory(const struct cp_memory *m)
{
    int what = 0, mi = sdr_mode_index(m->demod);
    what |= sdr_set_mode(&S.sdr_t, mi);
    if (m->bandwidth > 0) what |= sdr_set_filter(&S.sdr_t, sdr_filter_for_width(mi, m->bandwidth));
    what |= sdr_tune_to(&S.sdr_t, m->freq);
    what |= sdr_zoom_set(&S.sdr_t, m->span > 0 ? m->span : S.sdr_t.span);
    sdr_send(S.sdr, &S.sdr_t, what);
    send_tuner();
}

/* ---------- the receivers' public list ---------- */

static void *dir_work(void *arg)
{
    (void)arg;
    S.dir_svc->list(S.dir_url, S.dir_cache, &S.dir);
    S.dir_busy = 0;
    char b = 1;
    ssize_t r = write(S.sdr_pipe[1], &b, 1);   /* wake the loop */
    (void)r;
    return NULL;
}

/* fetch the list, unless one is under way or recent; force: from the network, not the cache */
static void dir_fetch(int force, long long now)
{
    const sdr_service *svc = NULL;
    if (S.dir_busy) return;
    if (S.dir_seen) { pthread_join(S.dir_thread, NULL); S.dir_seen = 0; }
    for (int i = 0; sdr_service_at(i); i++) if (sdr_service_at(i)->list) { svc = sdr_service_at(i); break; }
    const char *url = S.cp.sdr_directory_set ? S.cp.sdr_directory : svc ? svc->list_url : "";
    if (!svc || !url || !url[0]) return;
    if (!force && S.dir_at && now - S.dir_at < 600000000LL) return;
    S.dir_svc = svc;
    snprintf(S.dir_url, sizeof S.dir_url, "%s", url);
    char dir[512];
    snprintf(dir, sizeof dir, "%s", S.cp_path);
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0; else snprintf(dir, sizeof dir, ".");
    snprintf(S.dir_cache, sizeof S.dir_cache, "%s/sdr-receivers.json", dir);
    if (force) unlink(S.dir_cache);
    S.dir_busy = 1;
    S.dir_at = now;
    if (pthread_create(&S.dir_thread, NULL, dir_work, NULL) != 0) { S.dir_busy = 0; return; }
    S.dir_seen = 1;
    logf_("fetching the receiver list from %s", url);
}

/* a listed receiver, "dir-N", as a server */
static struct cp_server *dir_server(const char *id)
{
    if (strncmp(id, "dir-", 4)) return NULL;
    if (!strcmp(S.dir_pick.id, id)) return &S.dir_pick;
    int i = atoi(id + 4);
    struct cp_server *r = NULL;
    pthread_mutex_lock(&S.dir.lock);
    if (!S.dir_busy && i >= 0 && i < S.dir.n) {
        const uber_instance *x = &S.dir.items[i];
        memset(&S.dir_pick, 0, sizeof S.dir_pick);
        snprintf(S.dir_pick.id, sizeof S.dir_pick.id, "%s", id);
        snprintf(S.dir_pick.name, sizeof S.dir_pick.name, "%s", x->callsign[0] ? x->callsign : x->name);
        snprintf(S.dir_pick.module, sizeof S.dir_pick.module, "%s", S.dir_svc ? S.dir_svc->id : "ubersdr");
        snprintf(S.dir_pick.url, sizeof S.dir_pick.url, "%s", x->url);
        r = &S.dir_pick;
    }
    pthread_mutex_unlock(&S.dir.lock);
    return r;
}

/* a server by id: the code plug's, or the listed receiver chosen */
static struct cp_server *find_server(const char *id)
{
    struct cp_server *s = cp_server(&S.cp, id);
    return s ? s : dir_server(id);
}

/* A memory saved on a listed receiver: the receiver goes into the code plug
 * too, so the memory still finds it when the list has changed. */
static void dir_keep(void)
{
    if (strncmp(S.server, "dir-", 4) || S.cp.nservers >= CP_SERVERS) return;
    struct cp_server *d = find_server(S.server);
    if (!d) return;
    struct cp_server *s = &S.cp.servers[S.cp.nservers];
    char base[CP_ID], low[16];
    int j = 0;
    for (const char *c = d->name; *c && j < 15; c++)
        if ((*c >= 'A' && *c <= 'Z') || (*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9'))
            low[j++] = (char)(*c >= 'A' && *c <= 'Z' ? *c + 32 : *c);
    low[j] = 0;
    snprintf(base, sizeof base, "sdr-%s", low[0] ? low : "rx");
    memset(s, 0, sizeof *s);
    snprintf(s->id, sizeof s->id, "%s", base);
    for (int k = 2; cp_server(&S.cp, s->id); k++) snprintf(s->id, sizeof s->id, "%.16s-%d", base, k);
    snprintf(s->name, sizeof s->name, "%s", d->name);
    snprintf(s->module, sizeof s->module, "%s", d->module);
    snprintf(s->url, sizeof s->url, "%s", d->url);
    S.cp.nservers++;
    snprintf(S.server, sizeof S.server, "%s", s->id);
    S.dir_pick.id[0] = 0;
    struct cp_device *dev = cp_device(&S.cp, setups[S.selected].device);
    if (dev) snprintf(dev->server, sizeof dev->server, "%s", s->id);
    logf_("receiver %s kept in the code plug as %s", s->name, s->id);
}

static void ysf_connect(struct cp_server *s)
{
    struct ysfnet_cfg c;
    memset(&c, 0, sizeof c);
    snprintf(c.host, sizeof c.host, "%s", s->host);
    c.port = s->port;
    snprintf(c.callsign, sizeof c.callsign, "%s", S.cp.callsign);
    logf_("connecting to %s (%s:%d) as %s, YSF", s->name, s->host, s->port, c.callsign);
    ysfnet_start(&S.ysf, &c, now_us());
}

static void ds_connect(struct cp_server *s)
{
    struct dsnet_cfg c;
    memset(&c, 0, sizeof c);
    snprintf(c.host, sizeof c.host, "%s", s->host);
    c.port = s->port;
    c.proto = s->ds_dcs ? DS_DCS : DS_DEXTRA;
    snprintf(c.callsign, sizeof c.callsign, "%s", S.cp.callsign);
    c.module = 'D';   /* ours, as a dongle's */
    snprintf(c.reflector, sizeof c.reflector, "%s", s->designator[0] ? s->designator : s->ds_dcs ? "DCS000" : "XRF000");
    c.refl_module = S.m17_module;
    snprintf(c.text, sizeof c.text, "%s", S.cp.ds_message);
    logf_("connecting to %s (%s:%d) as %s, %s %s module %c", s->name, s->host, s->port, c.callsign, s->ds_dcs ? "DCS" : "DExtra",
          c.reflector, c.refl_module);
    dsnet_start(&S.ds, &c, now_us());
}

static void rf_close(void)
{
    if (S.rf_fd >= 0) {
        rf_stop(&S.rf);
        /* the shell made the cable exclusive (TIOCEXCL); a pty keeps that past our close while its other end is open */
        ioctl(S.rf_fd, TIOCNXCL);
        close(S.rf_fd);
        S.rf_fd = -1;
    }
    S.rf.state = RF_CLOSED;
    S.rf_close_pending = 0;
}

static void link_stop(void)
{
    rf_close();
    sdr_end();
    S.sdr_retry_at = 0;
    net_stop(&S.net);
    ysfnet_stop(&S.ysf);
    dsnet_stop(&S.ds);
    m17net_stop(&S.m17);
    elnet_stop(&S.el);
    asnet_stop(&S.as);
}

static void net_connect(void)
{
    if (is_rf()) {
        /* the radio on its cable: the others' links down, its own afresh (rf_want asks for the port) */
        link_stop();
        S.rf_next = 0;
        S.link = NET_CONNECTING;
        snprintf(S.link_code, sizeof S.link_code, "rfoundry.connecting");
        snprintf(S.link_text, sizeof S.link_text, "Looking for the radio");
        S.status_dirty = 1;
        return;
    }
    rf_close();
    struct cp_server *s = find_server(S.server);
    struct net_cfg c;
    memset(&c, 0, sizeof c);
    if (s && !is_dmr()) {
        /* the others' links down, then this one's */
        net_stop(&S.net);
        if (!is_ysf()) ysfnet_stop(&S.ysf);
        if (!is_ds()) dsnet_stop(&S.ds);
        if (!is_sdr()) { sdr_end(); S.sdr_retry_at = 0; }
        if (!is_m17()) m17net_stop(&S.m17);
        if (!is_el()) elnet_stop(&S.el);
        if (!is_as()) asnet_stop(&S.as);
        if (is_ysf()) ysf_connect(s);
        else if (is_ds()) ds_connect(s);
        else if (is_sdr()) sdr_connect(s);
        else if (is_m17()) m17_connect(s);
        else if (is_el()) el_connect(s);
        else as_connect(s);
        return;
    }
    if (s) { sdr_end(); ysfnet_stop(&S.ysf); dsnet_stop(&S.ds); m17net_stop(&S.m17); elnet_stop(&S.el); asnet_stop(&S.as); }
    if (!s) {
        link_stop();
        snprintf(S.link_code, sizeof S.link_code, "unreachable");
        snprintf(S.link_text, sizeof S.link_text, "No server");
        S.link = NET_DOWN;
        S.status_dirty = 1;
        return;
    }
    snprintf(c.host, sizeof c.host, "%s", s->host);
    c.port = s->port;
    snprintf(c.password, sizeof c.password, "%s", s->password);
    c.id = S.cp.dmr_id;
    snprintf(c.callsign, sizeof c.callsign, "%s", S.cp.callsign);
    c.colour_code = 1;
    snprintf(c.options, sizeof c.options, "%s", s->options);
    logf_("connecting to %s (%s:%d) as %u", s->name, s->host, s->port, c.id);
    net_start(&S.net, &c, now_us());
}

static void tx_force_end(const char *code, const char *text);

static void on_link(void *ctx, enum net_link link, const char *code, const char *text)
{
    (void)ctx;
    S.link = link;
    snprintf(S.link_code, sizeof S.link_code, "%s", code ? code : "");
    snprintf(S.link_text, sizeof S.link_text, "%s", text ? text : "");
    logf_("link %s%s%s", link == NET_UP ? "up" : link == NET_CONNECTING ? "connecting" : "down", code ? ": " : "",
          code ? code : "");
    if (code && !strcmp(code, "echolink.proxy_next")) logf_("echolink: %s", text ? text : "");
    if (link == NET_UP && is_el()) {
        const struct el_proxy *x = elnet_public_proxy(&S.el);
        if (x) logf_("echolink: through public proxy %s (%s:%d)", x->name, x->host, x->port);
    }
    if (link != NET_UP && (S.ptt == P_KEYING || S.ptt == P_TX)) tx_force_end("link_lost", "Link lost");
    if (code && (!strcmp(code, "echolink.bye") || !strcmp(code, "allstar.hangup"))) set_reason(code, text);   /* the far end went: say so */
    S.status_dirty = S.form_dirty = 1;
}

/* a burst (or packet) sent: how long since the one before, to tell a late send from a late arrival */
static void tx_sent(void)
{
    long long now = now_us();
    if (S.tx.bursts && now - S.tx.burst_at > S.tx.burst_worst) S.tx.burst_worst = now - S.tx.burst_at;
    S.tx.burst_at = now;
    S.tx.bursts++;
}

static void rxs_start(void)
{
    memset(&S.rxs, 0, sizeof S.rxs);
    play_hole_reset();
    play_prime(is_rf() ? 120 : 240);   /* over the internet, packets come unevenly: more in hand before playing */
    S.rxs.holes0 = play_holes();
}

/* a packet of the call: the gap since the one before */
static void rx_arrival(long long now)
{
    if (S.rxs.packets) {
        long long gap = now - S.rx.last;
        if (gap > S.rxs.worst_us) S.rxs.worst_us = gap;
        if (gap > 150000) S.rxs.late++;   /* past a YSF packet's 100 ms and a DMR burst's 60, with room */
    }
    S.rxs.packets++;
    S.rx.last = now;
}

static void rx_end(void)
{
    if (!S.rx.active) return;
    send_call("end");
    char at[64];
    unsigned sdry;
    play_hole_report(at, sizeof at, &sdry);
    logf_("call %d stats: %u packets, %u missing, worst gap %lld ms, %u gaps over 150 ms, %u holes in the sound%s%s%s; "
          "the phone's sound ran dry %u times, played at %d Hz, stretched %+.1f%%", S.rx.id, S.rxs.packets, S.rxs.missing,
          S.rxs.worst_us / 1000, S.rxs.late, play_holes() - S.rxs.holes0, at[0] ? " (at " : "", at, at[0] ? ")" : "", sdry,
          play_rate(), play_stretch() / 10.0);
    if (!is_dmr()) logf_("call %d ended: %s to %s, %lld ms", S.rx.id, S.rx.src_call, S.rx.dst_call, (S.rx.last - S.rx.start) / 1000);
    else logf_("call %d ended: %u to %u, %lld ms", S.rx.id, S.rx.src, S.rx.dst, (S.rx.last - S.rx.start) / 1000);
    S.rx.active = 0;
    S.status_dirty = 1;
}

static void on_dmrd(void *ctx, const struct hb_dmrd *d)
{
    (void)ctx;
    long long now = now_us();
    if (S.ptt == P_KEYING || S.ptt == P_TX || S.paused) return;
    if (S.rx.active && d->stream != S.rx.stream) {
        if (now - S.rx.last < CALL_GAP_MS * 1000LL && d->slot != S.rx.slot) return;   /* the other slot is busy: keep this call */
        rx_end();
    }
    int term = d->ftype == HB_FT_DATA_SYNC && d->dtype == DMR_DT_TERMINATOR;
    if (!S.rx.active) {
        if (term) return;   /* the end of a call we never heard */
        memset(&S.rx, 0, sizeof S.rx);
        S.rx.active = 1;
        S.rx.id = ++S.next_call_id;
        S.rx.stream = d->stream;
        S.rx.src = d->src; S.rx.dst = d->dst; S.rx.slot = d->slot; S.rx.priv = d->priv;
        S.rx.start = S.rx.last = now; rxs_start();
        play_flush();
        send_call("start");
        logf_("call %d: %u to %s%u slot %d", S.rx.id, d->src, d->priv ? "private " : "TG ", d->dst, d->slot);
        S.status_dirty = 1;
    }
    if (S.rxs.have_seq) {
        uint8_t skip = (uint8_t)(d->seq - S.rxs.seq - 1);
        if (skip && skip < 128) S.rxs.missing += skip;   /* a big step back is a repeat or a reorder, not a loss */
    }
    S.rxs.have_seq = 1;
    S.rxs.seq = d->seq;
    rx_arrival(now);
    if (term) { rx_end(); return; }
    if (d->ftype == HB_FT_VOICE || d->ftype == HB_FT_VOICE_SYNC) {
        uint8_t a[3][DMR_AMBE];
        dmr_get_ambe(d->burst, a);
        for (int i = 0; i < 3; i++) voc_decode(a[i]);
    }
}

/* A YSF frame from the reflector: a call is the frames from one caller,
 * ended by the end bit, a terminator or a gap. V/D mode 2's five voice frames
 * each go to the vocoder as DMR frames; Voice Wide (IMBE, full rate) and V/D
 * mode 1 are not heard: the chip has no rate for them. */
static void on_ysf_packet(void *ctx, const struct ysf_packet *k)
{
    (void)ctx;
    long long now = now_us();
    if (S.ptt == P_KEYING || S.ptt == P_TX || S.paused) return;
    struct ysf_fich f;
    int fich = ysf_fich_get(k->frame, &f) == 0;
    int term = k->end || (fich && f.fi == YSF_FI_TERM);
    if (S.rx.active && strcmp(S.rx.src_call, k->src)) {
        if (now - S.rx.last < CALL_GAP_MS * 1000LL) return;   /* someone else while the call goes on: keep the call */
        rx_end();
    }
    if (!S.rx.active) {
        if (term) return;   /* the end of a call we never heard */
        memset(&S.rx, 0, sizeof S.rx);
        S.rx.active = 1;
        S.rx.id = ++S.next_call_id;
        snprintf(S.rx.src_call, sizeof S.rx.src_call, "%s", k->src);
        snprintf(S.rx.dst_call, sizeof S.rx.dst_call, "%s", k->dst);
        snprintf(S.rx.via, sizeof S.rx.via, "%s", k->gateway);
        S.rx.can = fich ? f.sq : 0;
        S.rx.dt = fich ? f.dt : YSF_DT_VD2;
        S.rx.start = S.rx.last = now; rxs_start();
        play_flush();
        send_call("start");
        logf_("call %d: %s to %s via %s, YSF", S.rx.id, S.rx.src_call, S.rx.dst_call, S.rx.via);
        S.status_dirty = 1;
    }
    rx_arrival(now);
    if (term) { rx_end(); return; }
    if (!fich || f.fi != YSF_FI_COMM) return;
    if (f.dt != S.rx.dt) { S.rx.dt = f.dt; send_call("update"); }
    if (f.dt == YSF_DT_VD2) {
        if (!S.rx.audio) { S.rx.audio = 1; send_call("update"); }
        uint8_t a[DMR_AMBE];
        for (int i = 0; i < YSF_VOICE; i++) {
            ysf_vch_get(k->frame, i, a);
            voc_decode(a);
        }
    } else if (!S.rx.noted) {
        S.rx.noted = 1;
        logf_("call %d: %s, not heard", S.rx.id, f.dt == YSF_DT_VW ? "Voice Wide (full rate)" : f.dt == YSF_DT_VD1 ? "V/D mode 1" : "data");
    }
}

/* A D-STAR frame from the reflector: a call is a stream, from its header
 * (DExtra's own packet, or in each of DCS's) to its last frame or a gap. Its
 * frames go to the vocoder, at D-STAR's rate; the slow data's message is read
 * as it comes. A stream whose header was missed is still heard, its caller unknown. */
/* the caller, UR and RPT1 from a header */
static void ds_names(const struct ds_frame *f)
{
    char my[9], sfx[5];
    ds_trim(my, f->header.my, 8);
    ds_trim(sfx, f->header.sfx, 4);
    if (sfx[0]) snprintf(S.rx.src_call, sizeof S.rx.src_call, "%s/%s", my, sfx);
    else snprintf(S.rx.src_call, sizeof S.rx.src_call, "%s", my);
    ds_trim(S.rx.dst_call, f->header.ur, 8);
    ds_trim(S.rx.via, f->header.rpt1, 8);
    /* a callsign and its module, as N0TST B: the padding between them goes */
    char *w = S.rx.via;
    for (const char *r = S.rx.via; *r; r++) if (*r != ' ' || (w > S.rx.via && w[-1] != ' ')) *w++ = *r;
    *w = 0;
}

static void ds_call_start(const struct ds_frame *f, long long now)
{
    memset(&S.rx, 0, sizeof S.rx);
    ds_slow_reset(&S.ds_text);
    S.rx.active = 1;
    S.rx.id = ++S.next_call_id;
    S.rx.stream = f->stream;
    if (f->is_header) ds_names(f);
    else { snprintf(S.rx.src_call, sizeof S.rx.src_call, "?"); snprintf(S.rx.dst_call, sizeof S.rx.dst_call, "CQCQCQ"); }
    S.rx.start = S.rx.last = now; rxs_start();
    play_flush();
    send_call("start");
    logf_("call %d: %s to %s via %s, D-STAR", S.rx.id, S.rx.src_call, S.rx.dst_call, S.rx.via[0] ? S.rx.via : "?");
    S.status_dirty = 1;
}

static void on_ds_frame(void *ctx, const struct ds_frame *f)
{
    (void)ctx;
    long long now = now_us();
    if (S.ptt == P_KEYING || S.ptt == P_TX || S.paused) return;
    if (S.rx.active && f->stream != S.rx.stream) {
        if (now - S.rx.last < CALL_GAP_MS * 1000LL) return;   /* another while the call goes on: keep the call */
        rx_end();
    }
    if (!S.rx.active) {
        if (f->last) return;   /* the end of a call we never heard */
        ds_call_start(f, now);
    } else if (f->is_header && !strcmp(S.rx.src_call, "?")) {
        ds_names(f);   /* a header after all: the caller named */
        send_call("update");
    }
    rx_arrival(now);
    if (!f->voice) return;   /* DExtra's header alone */
    if (f->last) { rx_end(); return; }
    if (f->text[0] && S.ds_text.parts != 15) {   /* DCS carries the message whole in each packet */
        snprintf(S.ds_text.text, sizeof S.ds_text.text, "%-20.20s", f->text);
        S.ds_text.parts = 15;
        send_call("update");
    }
    if (ds_slow_add(&S.ds_text, f->seq, f->slow)) send_call("update");
    S.rx.audio = 1;
    voc_decode(f->ambe);
}

/* An M17 stream packet from the reflector: a call is the packets with one
 * stream id, ended by the last frame's bit or a gap. Each carries two Codec2
 * 3200 frames, 40 ms of speech. */
static void on_m17_stream(void *ctx, const struct m17_stream *m)
{
    (void)ctx;
    long long now = now_us();
    if (S.ptt == P_KEYING || S.ptt == P_TX || S.paused || !is_m17()) return;
    if (S.rx.active && m->sid != S.rx.stream) rx_end();
    int last = (m->fn & M17_FN_LAST) != 0;
    if (!S.rx.active) {
        if (last) return;   /* the end of a call we never heard */
        uint8_t me[6];
        memset(&S.rx, 0, sizeof S.rx);
        S.rx.active = 1;
        S.rx.id = ++S.next_call_id;
        S.rx.stream = m->sid;
        m17_addr_decode(m->src, S.rx.src_call);
        m17_addr_decode(m->dst, S.rx.dst_call);
        S.rx.to_me = m17_addr_encode(S.cp.callsign, me) == 0 && !memcmp(me, m->dst, 6);
        S.rx.can = M17_TYPE_CAN(m->type);
        /* Codec2 3200 without encryption is what can be played; anything else is shown */
        S.rx.audio = (m->type & M17_TYPE_DATA_MASK) == M17_TYPE_VOICE && !(m->type & M17_TYPE_ENC_MASK);
        S.rx.fn = 0xFFFF;
        S.rx.start = S.rx.last = now; rxs_start();
        play_flush();
        vmod_reset(&S.vm);   /* a fresh decoder for each call */
        send_call("start");
        logf_("call %d: %s to %s, CAN %d", S.rx.id, S.rx.src_call, S.rx.dst_call, S.rx.can);
        S.status_dirty = 1;
    }
    rx_arrival(now);
    uint16_t fn = m->fn & ~M17_FN_LAST;
    if (fn != S.rx.fn && S.rx.audio) {   /* a frame sent twice is played once; the speech comes back from the module */
        voc_decode(m->payload);
        voc_decode(m->payload + M17_C2_BYTES);
    }
    S.rx.fn = fn;
    if (last) rx_end();
}

/* EchoLink: four GSM frames from the node, 80 ms. A call is the audio until a gap. */
static void on_el_audio(void *ctx, const uint8_t gsm[EL_FRAMES][EL_GSM_BYTES])
{
    (void)ctx;
    long long now = now_us();
    if (S.ptt == P_KEYING || S.ptt == P_TX || S.paused || !is_el()) return;
    if (!S.rx.active) {
        memset(&S.rx, 0, sizeof S.rx);
        S.rx.active = 1;
        S.rx.id = ++S.next_call_id;
        snprintf(S.rx.src_call, sizeof S.rx.src_call, "%s", S.el.who.callsign[0] ? S.el.who.callsign : S.dst_call);
        snprintf(S.rx.dst_call, sizeof S.rx.dst_call, "%s", S.cp.callsign);
        S.rx.to_me = 1;
        S.rx.audio = 1;
        S.rx.start = S.rx.last = now; rxs_start();
        play_flush();
        if (S.gsm_dec) gsm_destroy(S.gsm_dec);   /* a fresh decoder for each call */
        S.gsm_dec = gsm_create();
        send_call("start");
        logf_("call %d: %s", S.rx.id, S.rx.src_call);
        S.status_dirty = 1;
    }
    rx_arrival(now);
    for (int i = 0; i < EL_FRAMES && S.gsm_dec; i++) {
        gsm_signal pcm[EL_SAMPLES];
        if (gsm_decode(S.gsm_dec, (gsm_byte *)gsm[i], pcm) < 0) memset(pcm, 0, sizeof pcm);   /* not a GSM frame: silence */
        play_push(pcm, EL_SAMPLES);
    }
}

/* AllStarLink: the node's voice, 20 ms of G.711, decoded. A call is it until a gap. */
static void on_as_audio(void *ctx, const int16_t *pcm, int n)
{
    (void)ctx;
    long long now = now_us();
    if (S.ptt == P_KEYING || S.ptt == P_TX || S.paused || !is_as()) return;
    if (!S.rx.active) {
        memset(&S.rx, 0, sizeof S.rx);
        S.rx.active = 1;
        S.rx.id = ++S.next_call_id;
        snprintf(S.rx.src_call, sizeof S.rx.src_call, "%s", S.dst_call);
        snprintf(S.rx.dst_call, sizeof S.rx.dst_call, "%s", S.cp.callsign);
        S.rx.to_me = 1;
        S.rx.audio = 1;
        S.rx.start = S.rx.last = now; rxs_start();
        play_flush();
        send_call("start");
        logf_("call %d: node %s", S.rx.id, S.rx.src_call);
        S.status_dirty = 1;
    }
    rx_arrival(now);
    play_push(pcm, n);
}

static void on_as_text(void *ctx, const char *text)
{
    (void)ctx;
    logf_("allstar text: %.80s", text);
}

/* EchoLink: a station called us. Accepted, it is the node until another is chosen. */
static void on_el_caller(void *ctx, const char *callsign, const char *name, int accepted, const char *why)
{
    char text[48];
    (void)ctx;
    if (!accepted) { logf_("echolink call from %s refused: %s", callsign, why ? why : ""); return; }
    logf_("echolink QSO from %s (%s)", callsign, name);
    snprintf(S.dst_call, sizeof S.dst_call, "%s", callsign);
    struct cp_memory *m = cp_memory_number(&S.cp, S.memory);
    S.modified = !m || strcmp(m->callsign, callsign);
    S.revision++;
    snprintf(text, sizeof text, "%s connected", callsign);
    set_reason("echolink.caller", text);
    S.form_dirty = 1;
}

/* EchoLink's text: the node's station information, and chat. Logged, first line only. */
static void on_el_text(void *ctx, enum el_text kind, const char *text)
{
    (void)ctx;
    char line[96];
    snprintf(line, sizeof line, "%.*s", (int)strcspn(text, "\n"), text);
    logf_("echolink %s: %s", kind == EL_TEXT_CHAT ? "chat" : "information", line);
}

/* ---------- transmitting ---------- */

/* the first voice gone to the server: TX is confirmed */
static void tx_confirmed(void)
{
    if (S.ptt != P_KEYING) return;
    S.ptt = P_TX;
    S.tx_t0 = now_us();
    S.tx_deadline = S.tx_t0 + S.cp.tx_timeout * 1000000LL;
    logf_("TX confirmed");
    S.status_dirty = 1;
}

/* ---------- a RadioFoundry radio ---------- */

/* the call being heard, from the radio's view: who, to whom (DMR), or the channel (FM) */
static int rf_call_fill(void)
{
    const struct rf_view *v = &S.rf.view;
    char src[sizeof S.rx.src_call], dst[sizeof S.rx.dst_call];
    unsigned was = S.rx.src;
    if (!strcmp(v->mode, "dmr") && v->call_have) {
        S.rx.src = v->call_src;
        S.rx.dst = v->call_dst;
        S.rx.priv = !v->call_group;
        if (v->call_src_name[0]) snprintf(src, sizeof src, "%s", v->call_src_name);
        else caller_name(v->call_src, src, sizeof src, NULL, 0);
        if (v->call_dst_name[0]) snprintf(dst, sizeof dst, "%s", v->call_dst_name);
        else snprintf(dst, sizeof dst, "%s%u", S.rx.priv ? "" : "TG ", v->call_dst);
    } else {
        snprintf(src, sizeof src, "%s", strcmp(v->mode, "dmr") ? "Signal" : "");
        snprintf(dst, sizeof dst, "%s", v->channel_name);
    }
    int changed = was != S.rx.src || strcmp(src, S.rx.src_call) || strcmp(dst, S.rx.dst_call);
    snprintf(S.rx.src_call, sizeof S.rx.src_call, "%s", src);
    snprintf(S.rx.dst_call, sizeof S.rx.dst_call, "%s", dst);
    return changed;
}

static void on_rf_cos(void *ctx, int on)
{
    (void)ctx;
    long long now = now_us();
    if (!on) { if (is_rf()) rx_end(); return; }
    if (S.ptt == P_KEYING || S.ptt == P_TX || S.paused || !is_rf()) return;
    rx_end();
    memset(&S.rx, 0, sizeof S.rx);
    S.rx.active = 1;
    S.rx.id = ++S.next_call_id;
    S.rx.start = S.rx.last = now; rxs_start();
    S.rx.audio = 1;
    rf_call_fill();
    play_flush();
    send_call("start");
    logf_("call %d: heard on %s", S.rx.id, S.rf.view.channel_name);
    S.status_dirty = 1;
}

static void on_rf_pcm(void *ctx, const int16_t *pcm, int n)
{
    (void)ctx;
    if (!S.rx.active || S.paused || S.ptt == P_KEYING || S.ptt == P_TX) return;
    rx_arrival(now_us());
    play_push(pcm, n);
}

static void on_rf_view(void *ctx)
{
    (void)ctx;
    const struct rf_view *v = &S.rf.view;
    if (S.rf.tx_refused && (S.ptt == P_KEYING || S.ptt == P_TX)) {
        if (!v->usrp_built) {
            tx_force_end("receive_only", "Audio stays on the radio");
        } else {
            int fm = !strcmp(S.rf.tx_mode, "fm");
            logf_("rfoundry: the radio refused %s audio (usrp.refused %ld)", fm ? "FM" : "DMR", v->usrp_refused);
            tx_force_end("receive_only", fm ? "FM audio stays on the radio" : "DMR audio stays on the radio");
        }
    }
    if (v->usrp_have && !v->usrp_built && !S.rf_no_usrp_said) {
        S.rf_no_usrp_said = 1;
        logf_("rfoundry: no USRP in the radio's firmware (CONFIG_NET_USRP): audio stays on the radio");
    }
    if (v->modem_voice && !S.rf_modem_voice_said) {
        S.rf_modem_voice_said = 1;
        logf_("rfoundry: the radio's DMR modem keeps the voice: DMR audio stays on the radio, FM is linked");
    }
    char seen[sizeof S.rf_seen], f[24];
    rf_mhz(v->rx_hz, f, sizeof f);
    if (!strcmp(v->mode, "dmr")) snprintf(seen, sizeof seen, "%s, %s MHz dmr to %s%u", v->channel_name, f, v->target_private ? "private " : "", v->target_id);
    else snprintf(seen, sizeof seen, "%s, %s MHz %s", v->channel_name, f, v->mode);
    if (v->have && (strcmp(v->mode, "dmr") || v->target_fresh) && strcmp(seen, S.rf_seen)) {   /* a DMR channel once its talk target is read */
        snprintf(S.rf_seen, sizeof S.rf_seen, "%s", seen);
        logf_("rfoundry: %s", seen);
        S.form_dirty = 1;
    }
    if (S.rx.active && rf_call_fill()) {
        send_call("update");
        if (S.rx.src) logf_("call %d: %s to %s", S.rx.id, S.rx.src_call, S.rx.dst_call);
    }
    /* whether it can talk is in the form: what the radio said (usrp.built, dmr.modem_voice, a refusal) can change it */
    const char *txt, *tx = tx_refusal(&txt);
    if (strcmp(tx ? txt : "", S.rf_tx_said)) {
        snprintf(S.rf_tx_said, sizeof S.rf_tx_said, "%s", tx ? txt : "");
        S.form_dirty = 1;
    }
    S.status_dirty = 1;
}

static void on_rf_link(void *ctx, enum rf_state st, const char *why)
{
    (void)ctx;
    if (st == RF_PROBING || st == RF_PPP) {
        on_link(NULL, NET_CONNECTING, "rfoundry.connecting", st == RF_PROBING ? "Asking the radio" : "Linking to the radio");
    } else if (st == RF_UP) {
        logf_("rfoundry: %s %s, DMR ID %u, at %s", S.rf.board, S.rf.version, S.rf.dmr_id, why);
        S.rf_no_usrp_said = S.rf_modem_voice_said = 0;
        on_link(NULL, NET_UP, NULL, NULL);
    } else if (st == RF_FAILED) {
        logf_("rfoundry: %s", why);
        if (S.rx.active) rx_end();
        S.rf_close_pending = 1;   /* closed from the loop, not from inside the link's own read */
        S.rf_next = now_us() + 3000000;
        on_link(NULL, NET_DOWN, "rfoundry.failed", why);
    }
}

/* the radio's port, when it is wanted and not open */
static void rf_want(long long now)
{
    if (!is_rf() || S.paused || S.rf_fd >= 0 || S.port_pending || now < S.rf_next) return;
    struct cp_device *d = rf_device();
    if (!d) {
        S.rf_next = now + 3600 * 1000000LL;
        on_link(NULL, NET_DOWN, "not_configured", "No radio in the code plug");
        return;
    }
    char b[256];
    snprintf(b, sizeof b, "{\"type\":\"port_open\",\"vid\":%u,\"pid\":%u,\"product\":\"%s\"}\n", d->vid, d->pid, d->product);
    host_send(b);
    S.port_pending = 1;
    S.port_for = 1;
    S.rf_next = now + 5000000;
}

/* EchoLink: four GSM frames make a packet; what is left at the end is made up with silence */
static void el_send(void)
{
    elnet_send_audio(&S.el, (const uint8_t (*)[EL_GSM_BYTES])S.tx.gq);
    S.tx.qn = 0;
    tx_sent();
    tx_confirmed();
}

static void el_send_last(void)
{
    if (S.tx.qn == 0 || !S.gsm_enc) return;   /* EchoLink has no end packet: a gap ends it */
    gsm_signal zero[EL_SAMPLES] = {0};
    while (S.tx.qn < EL_FRAMES) gsm_encode(S.gsm_enc, zero, S.tx.gq[S.tx.qn++]);
    el_send();
}

/* M17: two Codec2 frames make a stream packet. The first one sent is TX confirmed. */
static void m17_send(int last)
{
    S.tx.m17.fn = (uint16_t)((S.tx.m17.fn & 0x7FFF) | (last ? M17_FN_LAST : 0));
    memcpy(S.tx.m17.payload, S.tx.c2q, M17_PAYLOAD);
    m17net_send(&S.m17, &S.tx.m17);
    S.tx.m17.fn = (uint16_t)(((S.tx.m17.fn & 0x7FFF) + 1) & 0x7FFF);
    S.tx.qn = 0;
    tx_sent();
    tx_confirmed();
}

/* the last packet: what is left, made up with silence, or silence alone */
static void m17_send_last(void)
{
    /* the module's encoding of silence, asked for when it opened; nothing better if it is not there */
    static const uint8_t none[M17_C2_BYTES];
    const uint8_t *quiet = S.vm.silence_ok ? S.vm.silence : none;
    if (S.tx.qn == 0) memcpy(S.tx.c2q, quiet, M17_C2_BYTES);
    memcpy(S.tx.c2q + M17_C2_BYTES, quiet, M17_C2_BYTES);
    m17_send(1);
}

/* the stream's LSD: to the destination, from the station, voice with the CAN.
 * The destination is one that encodes: tx_refusal() refuses PTT otherwise.
 * A call to ALL through a reflector with a designator goes to "M17-XYZ C", the
 * only destination a legacy reflector forwards (Part II); newer ones make it
 * BROADCAST again. */
static void m17_lsd(struct m17_stream *m)
{
    struct cp_server *srv = find_server(S.server);
    memset(m, 0, sizeof *m);
    m17_addr_encode(S.dst_call, m->dst);
    if (m17_addr_is_broadcast(m->dst) && srv && srv->designator[0]) {
        char d[16];
        snprintf(d, sizeof d, "%-8.8s%c", srv->designator, S.m17_module);
        if (m17_addr_encode(d, m->dst) < 0) memset(m->dst, 0xFF, 6);
    }
    m17_addr_encode(S.cp.callsign, m->src);
    m->type = M17_TYPE(S.m17_can);
    m->sid = (uint16_t)(rand() % 0xFFFF + 1);
}

static void tx_send(int ftype, int dtype, const uint8_t *burst)
{
    struct hb_dmrd d;
    memset(&d, 0, sizeof d);
    d.src = S.cp.dmr_id;
    d.dst = S.dmr_id;
    d.slot = S.slot;
    d.priv = S.kind == CP_PRIVATE;
    d.ftype = ftype;
    d.dtype = dtype;
    d.stream = S.tx.stream;
    memcpy(d.burst, burst, DMR_BURST);
    net_send(&S.net, &d);
}

static void tx_burst(void)
{
    uint8_t b[DMR_BURST];
    dmr_make_voice(b, S.tx.place, (const uint8_t (*)[DMR_AMBE])S.tx.q, (const uint8_t (*)[4])S.tx.frag, 1);
    tx_send(S.tx.place == 0 ? HB_FT_VOICE_SYNC : HB_FT_VOICE, S.tx.place, b);
    S.tx.place = (S.tx.place + 1) % 6;
    S.tx.qn = 0;
    tx_sent();
    tx_confirmed();
}

/* YSF: a frame. The header and terminator carry the callsigns in CSD1 and
 * CSD2; a communications frame, V/D mode 2, five voice frames and a DCH
 * whose text goes with the frame number: the destination, the source, then
 * down and uplink, then blank. Seven frames to a round, as YSF2DMR sends. */
#define YSF_FT 6
static void ysf_send(int fi, int end)
{
    struct ysf_packet k;
    struct ysf_fich f;
    memset(&k, 0, sizeof k);
    memset(&f, 0, sizeof f);
    snprintf(k.gateway, sizeof k.gateway, "%s", S.cp.callsign);
    snprintf(k.src, sizeof k.src, "%s", S.cp.callsign);
    snprintf(k.dst, sizeof k.dst, "ALL");
    k.count = S.tx.ysf_count;
    k.end = end;
    int fn = fi == YSF_FI_COMM ? (S.tx.ysf_count - 1) % (YSF_FT + 1) : 0;
    f.fi = fi; f.cs = 2; f.cm = 0; f.fn = fn; f.ft = YSF_FT; f.voip = 1; f.dt = YSF_DT_VD2; f.sq = S.ysf_dg;
    ysf_sync_put(k.frame);
    ysf_fich_put(k.frame, &f);
    char text[YSF_CALL + 1];
    if (fi != YSF_FI_COMM) {
        uint8_t csd1[20], csd2[20];
        memset(csd1, ' ', sizeof csd1);
        memset(csd2, ' ', sizeof csd2);
        memcpy(csd1, "ALL", 3);
        for (int i = 0; i < YSF_CALL && S.cp.callsign[i]; i++) csd1[YSF_CALL + i] = (uint8_t)S.cp.callsign[i];
        ysf_csd_put(k.frame, csd1, csd2);
    } else {
        snprintf(text, sizeof text, "%-10.10s", fn == 0 ? "ALL" : fn == 1 ? S.cp.callsign : "");
        ysf_dch_put(k.frame, (const uint8_t *)text);
        for (int i = 0; i < YSF_VOICE; i++) ysf_vch_put(k.frame, i, S.tx.q[i]);
    }
    ysfnet_send(&S.ysf, &k);
    S.tx.ysf_count++;
}

/* D-STAR: a voice frame, its slow data the message in turn */
static void ds_send(const uint8_t *ambe, int last)
{
    uint8_t slow[DS_SLOW];
    ds_slow_put(S.tx.ds_seq % DS_SUPER, S.cp.ds_message, slow);
    dsnet_send_voice(&S.ds, (uint16_t)S.tx.stream, S.tx.ds_seq % DS_SUPER, last, ambe, slow);
    S.tx.ds_seq++;
}

static void tx_terminate(void)
{
    if (is_rf()) { rf_send(&S.rf, NULL); return; }   /* keyup 0: the radio unkeys */
    if (is_m17()) { m17_send_last(); return; }
    if (is_el()) { el_send_last(); return; }
    if (is_as()) { asnet_unkey(&S.as, now_us()); return; }   /* RADIO_UNKEY */
    if (is_ysf()) { ysf_send(YSF_FI_TERM, 1); return; }
    if (is_ds()) { ds_send(ds_end_ambe, 1); return; }
    uint8_t b[DMR_BURST];
    dmr_make_lc_burst(b, &S.tx.lc, DMR_DT_TERMINATOR, 1);
    tx_send(HB_FT_DATA_SYNC, DMR_DT_TERMINATOR, b);
}

static void tx_stop_audio(void)
{
    cap_stop();
    host_send("{\"type\":\"mic\",\"on\":false}\n");
}

static void tx_begin(long long now)
{
    uint8_t b[DMR_BURST];
    memset(&S.tx, 0, sizeof S.tx);
    S.tx.stream = (uint32_t)rand() ^ (uint32_t)now;
    S.tx.t0 = now;
    rx_end();
    play_flush();
    if (is_m17()) {
        m17_lsd(&S.tx.m17);   /* M17 has no header: the LSD rides in every packet */
    } else if (is_dmr()) {
        S.tx.lc.flco = S.kind == CP_PRIVATE ? DMR_FLCO_PRIVATE : DMR_FLCO_GROUP;
        S.tx.lc.src = S.cp.dmr_id;
        S.tx.lc.dst = S.dmr_id;
        dmr_embedded_lc(&S.tx.lc, S.tx.frag);
        dmr_make_lc_burst(b, &S.tx.lc, DMR_DT_VOICE_HEADER, 1);
        tx_send(HB_FT_DATA_SYNC, DMR_DT_VOICE_HEADER, b);
    } else if (is_ysf()) {
        ysf_send(YSF_FI_HEADER, 0);
    } else if (is_ds()) {
        struct ds_header h;
        S.tx.stream = (S.tx.stream & 0xFFFF) ? S.tx.stream & 0xFFFF : 1;
        dsnet_tx_header(&S.ds, S.dst_call, S.cp.ds_suffix, &h);
        dsnet_send_header(&S.ds, (uint16_t)S.tx.stream, &h);
    }
    int tone = !strcmp(S.cp.tx_audio, "tone");
    cap_start(tone);
    if (!tone) host_send("{\"type\":\"mic\",\"on\":true}\n");
    S.ptt = P_KEYING;
    S.tx_t0 = now;
    S.keying_deadline = now + KEYING_MS * 1000LL;
    S.hb_deadline = now + HEARTBEAT_MS * 1000LL;
    set_reason(NULL, NULL);
    if (is_m17()) {
        char dst[16];
        m17_addr_decode(S.tx.m17.dst, dst);   /* what goes out, which for ALL may be the reflector's designator */
        logf_("keying: %s to %s (sent as %s) module %c CAN %d", S.cp.callsign, S.dst_call, dst, S.m17_module, S.m17_can);
    }
    else if (is_el()) logf_("keying: %s to %s", S.cp.callsign, S.dst_call);
    else if (is_as()) logf_("keying: %s to node %s", S.cp.callsign, S.dst_call);
    else if (is_ysf()) logf_("keying: %s to ALL, DG-ID %d, YSF", S.cp.callsign, S.ysf_dg);
    else if (is_ds()) logf_("keying: %s to %s, module %c, D-STAR", S.cp.callsign, S.dst_call, S.m17_module);
    else logf_("keying: %u to %s%u slot %d", S.cp.dmr_id, S.kind == CP_PRIVATE ? "private " : "TG ", S.dmr_id, S.slot);
}

/* a key released: send what is left, then the terminator */
static void tx_release(void)
{
    if (S.ptt != P_KEYING && S.ptt != P_TX) return;
    if (S.ptt == P_KEYING) {   /* nothing has gone yet but the header (DMR) */
        tx_stop_audio();
        if (is_dmr() || is_ysf() || is_ds()) tx_terminate();
        S.ptt = P_RX;
        S.status_dirty = 1;
        return;
    }
    S.tx.ending = 1;
    tx_stop_audio();
}

static void tx_finish(void)
{
    if (is_dmr()) {
        while (S.tx.qn > 0 && S.tx.qn < 3) memcpy(S.tx.q[S.tx.qn++], dmr_ambe_silence, DMR_AMBE);
        if (S.tx.qn == 3) tx_burst();
    }
    if (is_ysf() && S.tx.qn > 0) {
        while (S.tx.qn < YSF_VOICE) memcpy(S.tx.q[S.tx.qn++], dmr_ambe_silence, DMR_AMBE);
        ysf_send(YSF_FI_COMM, 0);
        S.tx.qn = 0;
        tx_sent();
    }
    tx_terminate();
    logf_("TX ended: %lu bursts, loudest %d%%, worst gap between bursts %lld ms", S.tx.bursts, S.tx.peak, S.tx.burst_worst / 1000);
    if (uses_vmod()) logf_("codec module %s: slowest answer %d ms", S.vm.name, vmod_slowest(&S.vm));
    S.ptt = S.selected ? P_RX : P_IDLE;
    S.tx.ending = 0;
    S.status_dirty = S.form_dirty = 1;
}

static void tx_force_end(const char *code, const char *text)
{
    if (S.ptt != P_KEYING && S.ptt != P_TX) return;
    tx_stop_audio();
    if (S.link == NET_UP && (is_dmr() || is_ysf() || is_ds() || S.ptt == P_TX)) tx_terminate();
    S.ptt = S.selected ? P_RX : P_IDLE;
    S.tx.ending = 0;
    S.need_release = 1;
    set_reason(code, text);
    logf_("TX ended: %s", code);
    S.status_dirty = S.form_dirty = 1;
}

static void tx_tick(long long now)
{
    if (S.ptt != P_KEYING && S.ptt != P_TX) return;
    if (now - S.tx.meter_at >= 100000) { S.tx.meter_at = now; S.status_dirty = 1; }
    if (S.ptt == P_KEYING && now > S.keying_deadline) { tx_force_end("no_ack", "No answer from vocoder"); return; }
    if (!S.tx.ending && now > S.hb_deadline) { tx_force_end("heartbeat_lost", "PTT lost"); return; }
    if (S.ptt == P_TX && now > S.tx_deadline) { tx_force_end("timeout", "Transmit timeout"); return; }
    if (S.tx.ending) {
        if (S.tx.pending <= 0) tx_finish();
        return;
    }
    cap_tick();
    long long due = (now - S.tx.t0) / 20000 + 1;
    if (is_rf()) {
        /* the radio's own vocoder: speech as ADPCM over its cable, a frame each 20 ms, with keyup */
        for (int k = 0; S.tx.taken < due && k < 4; k++) {
            int16_t pcm[RF_SAMPLES];
            cap_frame(pcm);
            if (cap_level() > S.tx.peak) S.tx.peak = cap_level();
            if (cap_peak() > S.tx.meter) S.tx.meter = cap_peak();
            S.tx.taken++;
            if (rf_send(&S.rf, pcm) < 0) { tx_force_end("link_lost", "Radio not linked"); return; }
            tx_sent();
            tx_confirmed();
        }
        return;
    }
    if (is_as()) {
        /* G.711: a frame each 20 ms, each its own packet; RADIO_KEY before the first */
        for (int k = 0; S.tx.taken < due && k < 4; k++) {
            int16_t pcm[AS_FRAME];
            cap_frame(pcm);
            if (cap_level() > S.tx.peak) S.tx.peak = cap_level();
            if (cap_peak() > S.tx.meter) S.tx.meter = cap_peak();
            S.tx.taken++;
            if (asnet_send(&S.as, pcm, now) == 0) { tx_sent(); tx_confirmed(); }
        }
        return;
    }
    if (is_el()) {
        /* GSM here too: a frame each 20 ms, a packet each four */
        for (int k = 0; S.tx.taken < due && k < 4; k++) {
            int16_t pcm[EL_SAMPLES];
            cap_frame(pcm);
            if (cap_level() > S.tx.peak) S.tx.peak = cap_level();
            if (cap_peak() > S.tx.meter) S.tx.meter = cap_peak();
            gsm_encode(S.gsm_enc, pcm, S.tx.gq[S.tx.qn]);
            S.tx.taken++;
            if (++S.tx.qn == EL_FRAMES) el_send();
        }
        return;
    }
    /* the rest: a vocoder elsewhere, a DVstick, an AMBEserver or a codec module,
     * a frame each 20 ms, the frames coming back through on_bits */
    while (S.tx.taken < due && S.tx.pending < 6) {
        int16_t pcm[AMBE_SAMPLES];
        cap_frame(pcm);
        if (cap_level() > S.tx.peak) S.tx.peak = cap_level();
        if (cap_peak() > S.tx.meter) S.tx.meter = cap_peak();
        if (voc_encode(pcm) < 0) { tx_force_end("vocoder_missing", "Vocoder missing"); return; }
        S.tx.pending++;
        S.tx.taken++;
    }
}

/* ---------- the vocoder ---------- */

static void on_pcm(void *ctx, int ch, const int16_t *pcm, int n)
{
    (void)ctx;
    if (ch == CH_DEC && S.rx.active && !S.paused) play_push(pcm, n);
}

/* an encoded frame, from whichever vocoder */
static void got_bits(const uint8_t *bits)
{
    if (S.ptt != P_KEYING && S.ptt != P_TX) return;
    S.tx.pending--;
    if (is_m17()) {   /* two Codec2 frames to a stream packet */
        memcpy(S.tx.c2q + S.tx.qn * M17_C2_BYTES, bits, M17_C2_BYTES);
        if (++S.tx.qn == 2) m17_send(0);
        return;
    }
    if (is_ds()) {   /* each frame as it comes, 20 ms apart */
        ds_send(bits, 0);
        tx_sent();
        tx_confirmed();
        return;
    }
    memcpy(S.tx.q[S.tx.qn++], bits, DMR_AMBE);
    if (is_ysf()) {
        if (S.tx.qn == YSF_VOICE) {   /* five to a frame */
            ysf_send(YSF_FI_COMM, 0);
            S.tx.qn = 0;
            tx_sent();
            tx_confirmed();
        }
        return;
    }
    if (S.tx.qn == 3) tx_burst();
}

static void on_bits(void *ctx, int ch, const uint8_t *bits)
{
    (void)ctx;
    if (ch == CH_ENC) got_bits(bits);
}

/* a codec module's results: speech is played unless we are transmitting,
 * as the last of a call can come back after the call has ended */
static void on_vm_pcm(void *ctx, int ch, const int16_t *pcm, int n)
{
    (void)ctx; (void)ch;
    if (!S.paused && S.ptt != P_KEYING && S.ptt != P_TX) play_push(pcm, n);
}

static void on_vm_bits(void *ctx, int ch, const uint8_t *bits, int n)
{
    (void)ctx; (void)ch; (void)n;
    got_bits(bits);
}

static void on_vm_state(void *ctx, enum vmod_state st, const char *why)
{
    (void)ctx;
    logf_("codec module %s: %s (%s)", S.vm.name, vmod_state_name(st), why ? why : "");
    if (st == VMOD_FAILED) {
        if (S.ptt == P_KEYING || S.ptt == P_TX) tx_force_end("vocoder_missing", "Vocoder missing");
        S.vm_next = now_us() + 3000000;
    }
    S.status_dirty = S.form_dirty = 1;
}

static void codec_close(long long retry_ms)
{
    if (S.ambe_fd >= 0) { ioctl(S.ambe_fd, TIOCNXCL); close(S.ambe_fd); }   /* exclusive, as the radio's cable is */
    S.ambe_fd = -1;
    S.ambe.fd = -1;
    S.ambe.state = AMBE_CLOSED;
    S.port_next = now_us() + retry_ms * 1000;
    S.status_dirty = S.form_dirty = 1;
}

static void on_ambe_state(void *ctx, enum ambe_state st, const char *why)
{
    (void)ctx;
    logf_("vocoder %s (%s)", ambe_state_name(st), why ? why : "");
    if (st == AMBE_READY) logf_("vocoder %s %s, %d channels, %s", S.ambe.product, S.ambe.version, S.ambe.channels, S.ambe.dstar ? "D-STAR" : "AMBE+2");
    if (st == AMBE_FAILED) {
        if (S.ptt == P_KEYING || S.ptt == P_TX) tx_force_end("vocoder_missing", "Vocoder missing");
        codec_close(3000);
    }
    S.status_dirty = S.form_dirty = 1;
}

/* an AMBEserver: a UDP socket connected to it, which the chip's packets go over */
static void codec_net(struct cp_device *d, long long now)
{
    struct addrinfo hints, *res = NULL;
    char port[8];
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    snprintf(port, sizeof port, "%d", d->port ? d->port : 2460);
    int fd = -1;
    if (getaddrinfo(d->host, port, &hints, &res) == 0 && res) {
        fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd >= 0 && connect(fd, res->ai_addr, res->ai_addrlen) < 0) { close(fd); fd = -1; }
    }
    if (res) freeaddrinfo(res);
    if (fd < 0) {
        logf_("AMBEserver %s:%s not reachable", d->host, port);
        S.port_next = now + 5000000;
        return;
    }
    S.ambe_fd = fd;
    S.ambe.dstar = is_ds();
    ambe_start_net(&S.ambe, fd);
    logf_("vocoder: AMBEserver %s:%s", d->host, port);
    S.status_dirty = 1;
}

static void codec_want(long long now)
{
    if (uses_vmod()) {
        if ((S.vm.state == VMOD_CLOSED || S.vm.state == VMOD_FAILED) && now >= S.vm_next && S.selected && !S.paused) {
            const struct vmod_info *m = setup_vmod(S.selected);
            if (m) vmod_start(&S.vm, m, setup_codec(S.selected), now);
            else S.vm_next = now + 3600 * 1000000LL;
        }
        return;
    }
    if (!uses_ambe() || S.ambe_fd >= 0 || S.port_pending || now < S.port_next) return;
    struct cp_device *d = NULL;
    for (int i = 0; i < S.cp.ndevices; i++) if (!strcmp(S.cp.devices[i].module, "ambe")) d = &S.cp.devices[i];
    if (!d) { S.port_next = now + 3600 * 1000000LL; return; }
    if (!ambe_conn_ok(d)) {
        /* a connection the app cannot make (there is no TCP vocoder): not taken for a USB stick */
        logf_("vocoder %s: connection type %s is not one the app knows (usb or udp)", d->id, d->conn);
        S.port_next = now + 3600 * 1000000LL;
        return;
    }
    if (!strcmp(d->conn, "udp")) {
        if (d->host[0]) codec_net(d, now);
        else S.port_next = now + 3600 * 1000000LL;
        return;
    }
    char b[256];
    snprintf(b, sizeof b, "{\"type\":\"port_open\",\"vid\":%u,\"pid\":%u,\"product\":\"%s\"}\n", d->vid, d->pid, d->product);
    host_send(b);
    S.port_pending = 1;
    S.port_for = 0;
}

/* ---------- selecting and changing ---------- */

static int setup_of_mode(const char *mode)
{
    return !strcmp(mode, "m17") ? SETUP_M17 : !strcmp(mode, "dmr") ? SETUP_DMR : !strcmp(mode, "ysf") ? SETUP_YSF : !strcmp(mode, "dstar") ? SETUP_DS : !strcmp(mode, "sdr") ? SETUP_SDR : !strcmp(mode, "echolink") ? SETUP_EL
         : !strcmp(mode, "allstar") ? SETUP_AS : !strcmp(mode, "rfoundry") ? SETUP_RF : SETUP_NONE;
}

/* a server the setup's device can use */
static struct cp_server *setup_server(int setup, const char *id)
{
    struct cp_server *s = find_server(id);
    return s && server_fits(setup, s) ? s : NULL;
}

/* a memory of the setup in use: its values, and its server if it names one. Its
 * server, reflector module or node connects again, but not while a setup is being
 * chosen, which connects once when it is done. */
static int selecting;

static void apply_memory(struct cp_memory *m)
{
    S.memory = m->number;
    S.kind = m->kind;
    S.dmr_id = m->dmr_id;
    S.slot = m->slot == 2 ? 2 : 1;
    int module_changed = ((is_m17() || is_ds()) && S.m17_module != m->module) || ((is_el() || is_as()) && strcmp(S.dst_call, m->callsign));
    snprintf(S.dst_call, sizeof S.dst_call, "%s", m->callsign);
    S.m17_module = m->module;
    S.m17_can = m->can;
    S.ysf_dg = m->dg_id;
    if (is_sdr()) sdr_apply_memory(m);
    S.modified = 0;
    int server_changed = m->server[0] && setup_server(S.selected, m->server) && strcmp(m->server, S.server);
    if (server_changed) snprintf(S.server, sizeof S.server, "%s", m->server);
    /* a reflector module, or a node, is part of the connection */
    if ((server_changed || module_changed) && S.selected && !S.paused && !selecting) net_connect();
}

static int memory_cmp(const void *a, const void *b);

static const struct cp_zone *zone_in_use(void)
{
    return S.cp.zone >= 0 && S.cp.zone < S.cp.nzones ? &S.cp.zones[S.cp.zone] : NULL;
}

/* the memories the list shows and up and down step through: in a zone, its channels of every
 * mode, in the zone's order; with every channel, the setup's own, by number */
static int listed_memories(int setup, struct cp_memory *out)
{
    int n = 0;
    const struct cp_zone *z = zone_in_use();
    if (z) {
        for (int i = 0; i < z->n; i++) {
            struct cp_memory *m = cp_memory_number(&S.cp, z->numbers[i]);
            if (m && setup_of_mode(m->mode)) out[n++] = *m;
        }
        return n;
    }
    for (int i = 0; i < S.cp.nmemories; i++)
        if (setup_of_mode(S.cp.memories[i].mode) == setup) out[n++] = S.cp.memories[i];
    qsort(out, (size_t)n, sizeof out[0], memory_cmp);
    return n;
}

static void select_setup(int setup, struct cp_memory *want)
{
    if (S.selected && S.selected != setup) {
        rx_end();
        link_stop();
        if (S.ambe_fd >= 0) codec_close(0);   /* closed between DMR and YSF too: the next one starts it afresh */
        vmod_stop(&S.vm);
        S.vm_next = 0;
        S.selected = SETUP_NONE;
    }
    if (setup == SETUP_EL && !S.gsm_enc) S.gsm_enc = gsm_create();
    struct cp_device *dev = cp_device(&S.cp, setups[setup].device);
    S.selected = setup;
    S.ptt = P_RX;
    S.server[0] = 0;
    if (dev && setup_server(setup, dev->server)) snprintf(S.server, sizeof S.server, "%s", dev->server);
    for (int i = 0; !S.server[0] && i < S.cp.nservers; i++)
        if (server_fits(setup, &S.cp.servers[i])) snprintf(S.server, sizeof S.server, "%s", S.cp.servers[i].id);
    struct cp_memory *m = want;
    if (!m) {
        m = cp_memory_number(&S.cp, S.cp.memory);
        if (m && setup_of_mode(m->mode) != setup) m = NULL;
        for (int i = 0; !m && i < S.cp.nmemories; i++)
            if (setup_of_mode(S.cp.memories[i].mode) == setup) m = &S.cp.memories[i];
    }
    S.m17_module = 'A';
    selecting = 1;
    if (m) apply_memory(m);
    else { S.memory = 0; S.kind = CP_GROUP; S.dmr_id = 9; S.slot = 2; snprintf(S.dst_call, sizeof S.dst_call, "%s", setup == SETUP_EL || setup == SETUP_AS ? "" : setup == SETUP_DS ? "CQCQCQ" : "ALL"); S.m17_can = 0; S.ysf_dg = 0; }
    selecting = 0;
    S.revision++;
    S.port_next = 0;
    logf_("setup %s", setups[setup].label);
    if (setup == SETUP_SDR) dir_fetch(0, now_us());
    if (!S.paused) net_connect();
}

/* a memory recalled: of the other mode, it changes the setup */
static void recall(struct cp_memory *m)
{
    int setup = setup_of_mode(m->mode);
    if (setup != S.selected) select_setup(setup, m);
    else apply_memory(m);
}

/* A new code plug put in place by someone else: the web setup page writes a
 * new file and renames it over the old one, and the kernel tells us
 * (inotify, IN_MOVED_TO), as it does for one copied in by hand. Nothing is
 * polled. Our own saves land the same way: the file is then the one we last
 * wrote, and is left alone. */
static void codeplug_watch(void)
{
    char dir[512];
    snprintf(dir, sizeof dir, "%s", S.cp_path);
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0; else snprintf(dir, sizeof dir, ".");
    S.cp_watch = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (S.cp_watch >= 0 && inotify_add_watch(S.cp_watch, dir, IN_MOVED_TO | IN_CLOSE_WRITE) < 0) {
        close(S.cp_watch);
        S.cp_watch = -1;
    }
    if (S.cp_watch < 0) logf_("cannot watch %s (%s): a new code plug is read when the app starts", dir, strerror(errno));
}

static void codeplug_events(void)
{
    char b[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    const char *name = strrchr(S.cp_path, '/');
    name = name ? name + 1 : S.cp_path;
    ssize_t n;
    while ((n = read(S.cp_watch, b, sizeof b)) > 0)
        for (char *p = b; p < b + n; p += sizeof(struct inotify_event) + ((struct inotify_event *)p)->len) {
            struct inotify_event *ev = (struct inotify_event *)p;
            if (ev->len && !strcmp(ev->name, name)) S.cp_pending = 1;
        }
}

/* read the changed file, never while transmitting. One that does not read
 * changes nothing, and is not tried again until it changes once more. */
static void codeplug_check(void)
{
    struct stat st;
    char err[128], text[48];
    if (!S.cp_pending || S.ptt == P_KEYING || S.ptt == P_TX) return;
    S.cp_pending = 0;
    if (stat(S.cp_path, &st) < 0) return;
    if (st.st_ino == S.cp_st.st_ino && st.st_size == S.cp_st.st_size && st.st_mtime == S.cp_st.st_mtime &&
        st.st_mtim.tv_nsec == S.cp_st.st_mtim.tv_nsec) return;
    S.cp_st = st;
    /* who does the codec now: if the new file changes it (settings.codecs, a vocoder added or
     * removed), the codec in use is stopped and the right one started */
    int was_vmod = S.selected ? uses_vmod() : 0;
    const struct vmod_info *was_mod = was_vmod ? setup_vmod(S.selected) : NULL;
    /* a file that does not load leaves the one in use as it was */
    if (cp_load(&S.cp, S.cp_path, err, sizeof err) < 0) {
        logf_("%s has changed, but %s: keeping the one in use", S.cp_path, err);
        snprintf(text, sizeof text, "Code plug refused: %s", err);
        set_reason("codeplug_invalid", text);
        return;
    }
    logf_("%s has changed: read again", S.cp_path);
    ids_config();
    if (S.selected && (was_vmod != uses_vmod() || (was_vmod && setup_vmod(S.selected) != was_mod))) {
        logf_("the codec for %s is now %s", setups[S.selected].label, uses_vmod() ? (setup_vmod(S.selected) ? setup_vmod(S.selected)->id : "a module not installed") : "the vocoder device");
        if (S.ambe_fd >= 0) codec_close(0);
        vmod_stop(&S.vm);
        S.vm_next = 0;
    }
    if (S.cp.volume >= 0 && S.cp.volume != S.volume) { S.volume = S.cp.volume; volume_tell(); }
    else S.cp.volume = S.volume;   /* a file without one keeps the level in use */
    if (S.cp.note[0]) { logf_("code plug: %s", S.cp.note); set_reason("codeplug_note", S.cp.note); }
    else set_reason("codeplug_loaded", "Code plug updated");
    if (S.selected) {
        rx_end();
        select_setup(S.selected, NULL);   /* the server, the memory and the contact, from the new file */
    }
    S.form_dirty = S.status_dirty = 1;
}

static int memory_cmp(const void *a, const void *b)
{
    return ((const struct cp_memory *)a)->number - ((const struct cp_memory *)b)->number;
}

/* ---------- requests from the UI ---------- */

static int busy_tx(long long seq)
{
    if (S.ptt == P_KEYING || S.ptt == P_TX) { nak(seq, "transmitting", "Transmitting"); return 1; }
    return 0;
}

static const char *line_now, *line_end;   /* the request being answered, for its other members */

/* A list is answered in one message: items go in while there is room for
 * another and the end, and "total" says how many there are, so a UI asks
 * again from where the answer stopped. */
#define ROOM(w) ((w).n + 900 < (w).cap)

static void list_items(long long seq, const char *src, int offset, int count)
{
    struct jw w;
    jw_init(&w, out, sizeof out);
    jw_obj(&w);
    jw_kstr(&w, "type", "items"); jw_kint(&w, "seq", seq); jw_kstr(&w, "source", src); jw_kint(&w, "offset", offset);
    int total = 0;
    jw_key(&w, "items"); jw_arr(&w);
    if (!strcmp(src, "setups")) {
        /* the one last used is "preferred": a UI starts with it */
        struct cp_memory *last = cp_memory_number(&S.cp, S.cp.memory);
        int pref = last ? setup_of_mode(last->mode) : rf_device() ? SETUP_RF : SETUP_DMR;   /* a radio in the code plug: it first */
        /* one with no vocoder is listed, not available, and not where a UI starts */
        if (!setup_has_codec(pref)) pref = SETUP_DMR;
        total = SETUPS - 1;
        for (int i = offset; i < total && i < offset + count && ROOM(w); i++) {
            int setup = i + 1, avail = setup_available(setup);
            jw_obj(&w);
            jw_kstr(&w, "device", setups[setup].device); jw_kstr(&w, "mode", setups[setup].mode); jw_kstr(&w, "label", setups[setup].label);
            jw_kbool(&w, "available", avail);
            if (!avail && !setup_has_codec(setup)) { jw_kstr(&w, "code", "vocoder_missing"); jw_kstr(&w, "text", codec_missing_text(setup)); }
            else if (!avail) { jw_kstr(&w, "code", "not_configured"); jw_kstr(&w, "text", setup == SETUP_RF ? "No radio in the code plug" : "No server in the code plug"); }
            jw_kbool(&w, "preferred", setup == pref);
            jw_kbool(&w, "active", setup == S.selected);
            jw_obj_end(&w);
        }
    } else if (!strcmp(src, "modules")) {
        static const char *m[17][4] = {{"mmdvm-net", "MMDVM network", "device", "0.1.0"}, {"ambe", "AMBE vocoder", "device", "0.1.0"},
                                      {"dmr", "DMR", "mode", "0.1.0"}, {"m17-net", "M17 reflector", "device", "0.3.0"},
                                      {"m17", "M17", "mode", "0.3.0"},
                                      {"echolink-net", "EchoLink", "device", "0.4.0"}, {"gsm", "GSM 06.10, in software", "codec", "0.4.0"},
                                      {"echolink", "EchoLink", "mode", "0.4.0"}, {"allstar-net", "AllStarLink, as an app", "device", "0.5.0"},
                                      {"g711", "G.711", "codec", "0.5.0"}, {"allstar", "AllStarLink", "mode", "0.5.0"},
                                      {"ysf-net", "YSF reflector", "device", "0.6.0"}, {"ysf", "System Fusion, V/D mode 2", "mode", "0.6.0"},
                                      {"dstar-net", "D-STAR reflector, DExtra or DCS", "device", "0.7.0"}, {"dstar", "D-STAR", "mode", "0.7.0"},
                                      {"ubersdr", "UberSDR receiver", "device", "0.8.0"}, {"sdr", "SDR receiver, receive only", "mode", "0.8.0"}};
        /* what is built in, then the codec modules installed */
        total = 17 + S.nmods;
        for (int i = offset; i < total && i < offset + count && ROOM(w); i++) {
            jw_obj(&w);
            if (i < 17) {
                jw_kstr(&w, "name", m[i][0]); jw_kstr(&w, "label", m[i][1]); jw_kstr(&w, "role", m[i][2]);
                jw_kstr(&w, "version", m[i][3]);
                int avail = i != 1 || S.ambe.state == AMBE_READY;
                jw_kbool(&w, "available", avail);
                if (!avail) jw_kstr(&w, "code", "device_lost");
            } else {
                const struct vmod_info *x = &S.mods[i - 17];
                int failed = S.vm.state == VMOD_FAILED && !strcmp(S.vm.name, x->id);
                jw_kstr(&w, "name", x->id); jw_kstr(&w, "label", x->name); jw_kstr(&w, "role", "codec");
                jw_kstr(&w, "version", x->version);
                jw_kbool(&w, "available", !failed);
                if (failed) jw_kstr(&w, "code", "failed");
            }
            jw_obj_end(&w);
        }
    } else if (!strcmp(src, "servers") && is_sdr()) {
        /* the receivers: the code plug's, then the public list's by distance */
        static int shown[CP_SERVERS];
        int nc = 0;
        if (jr_bool_or(line_now, line_end, "refresh", 0)) dir_fetch(1, now_us());
        for (int i = 0; i < S.cp.nservers; i++) if (server_fits(SETUP_SDR, &S.cp.servers[i])) shown[nc++] = i;
        pthread_mutex_lock(&S.dir.lock);
        int nd = S.dir_busy ? 0 : S.dir.n;
        total = nc + nd;
        for (int i = offset; i < total && i < offset + count && ROOM(w); i++) {
            char id[CP_ID], detail[160];
            const char *name, *host = "";
            int port = 0, avail = 1, nfree = -1;
            if (i < nc) {
                struct cp_server *s = &S.cp.servers[shown[i]];
                snprintf(id, sizeof id, "%s", s->id);
                name = s->name;
                host = s->url[0] ? s->url : s->host;
                port = s->port;
                snprintf(detail, sizeof detail, "%s", host);
            } else {
                const uber_instance *x = &S.dir.items[i - nc];
                snprintf(id, sizeof id, "dir-%d", i - nc);
                name = x->callsign[0] ? x->callsign : x->name;
                host = x->url;
                char km[24] = "";
                if (x->distance_km > 0) snprintf(km, sizeof km, "%.0f km  -  ", x->distance_km);
                snprintf(detail, sizeof detail, "%s%s%s%s", km, x->name, x->location[0] ? ", " : "", x->location);
                avail = !x->load_ok || x->max_clients <= 0 || x->available > 0;
                if (x->load_ok && x->max_clients > 0) nfree = x->available;
            }
            int active = !strcmp(id, S.server);
            jw_obj(&w);
            jw_kstr(&w, "id", id); jw_kstr(&w, "name", name); jw_kstr(&w, "module", "ubersdr");
            jw_kstr(&w, "host", host); jw_kint(&w, "port", port); jw_kstr(&w, "detail", detail);
            jw_kbool(&w, "active", active); jw_kbool(&w, "available", avail);
            if (nfree >= 0) jw_kint(&w, "free", nfree);
            if (active) {
                jw_kstr(&w, "link", S.link == NET_UP ? "up" : S.link == NET_CONNECTING ? "connecting" : "down");
                if (S.link != NET_UP && S.link_code[0]) {
                    jw_key(&w, "link_reason"); jw_obj(&w); jw_kstr(&w, "code", S.link_code); jw_kstr(&w, "text", S.link_text);
                    jw_obj_end(&w);
                }
            }
            jw_obj_end(&w);
        }
        pthread_mutex_unlock(&S.dir.lock);
    } else if (!strcmp(src, "servers")) {
        /* the servers the setup's device speaks to */
        static int shown[CP_SERVERS];
        total = 0;
        for (int i = 0; i < S.cp.nservers; i++)
            if (!S.selected || server_fits(S.selected, &S.cp.servers[i])) shown[total++] = i;
        for (int i = offset; i < total && i < offset + count && ROOM(w); i++) {
            struct cp_server *s = &S.cp.servers[shown[i]];
            int active = !strcmp(s->id, S.server);
            jw_obj(&w);
            jw_kstr(&w, "id", s->id); jw_kstr(&w, "name", s->name); jw_kstr(&w, "module", s->module);
            jw_kstr(&w, "host", s->host); jw_kint(&w, "port", s->port);
            jw_kbool(&w, "active", active); jw_kbool(&w, "available", 1);
            if (active) {
                jw_kstr(&w, "link", S.link == NET_UP ? "up" : S.link == NET_CONNECTING ? "connecting" : "down");
                if (S.link != NET_UP && S.link_code[0]) {
                    jw_key(&w, "link_reason"); jw_obj(&w); jw_kstr(&w, "code", S.link_code); jw_kstr(&w, "text", S.link_text);
                    jw_obj_end(&w);
                }
            }
            jw_obj_end(&w);
        }
    } else if (!strcmp(src, "zones")) {
        /* every channel first (the mode in use's), then the zones: each with how many channels, and their modes */
        total = S.cp.nzones + 1;
        int cur = S.selected ? S.selected : SETUP_DMR;
        for (int i = offset; i < total && i < offset + count && ROOM(w); i++) {
            int z = i - 1, n = 0, seen = 0;
            jw_obj(&w);
            jw_kint(&w, "index", z);
            jw_kstr(&w, "name", z < 0 ? "All channels" : S.cp.zones[z].name);
            jw_key(&w, "modes"); jw_arr(&w);
            if (z < 0) {
                for (int k = 0; k < S.cp.nmemories; k++) if (setup_of_mode(S.cp.memories[k].mode) == cur) n++;
                jw_str(&w, setups[cur].mode);
            } else {
                const struct cp_zone *zz = &S.cp.zones[z];
                for (int k = 0; k < zz->n; k++) {
                    struct cp_memory *m = cp_memory_number(&S.cp, zz->numbers[k]);
                    int st = m ? setup_of_mode(m->mode) : 0;
                    if (!st) continue;
                    n++;
                    if (!(seen & 1 << st)) { seen |= 1 << st; jw_str(&w, setups[st].mode); }
                }
            }
            jw_arr_end(&w);
            jw_kint(&w, "count", n);
            jw_kbool(&w, "active", z == (zone_in_use() ? S.cp.zone : -1));
            jw_obj_end(&w);
        }
    } else if (!strcmp(src, "memories")) {
        /* a zone's, of every mode, or the setup's own; one of another mode is recalled by its number */
        static struct cp_memory sorted[CP_MEMORIES];
        total = listed_memories(S.selected ? S.selected : SETUP_DMR, sorted);
        for (int i = offset; i < total && i < offset + count && ROOM(w); i++) {
            struct cp_memory *m = &sorted[i];
            char d[64];
            if (!strcmp(m->mode, "m17")) snprintf(d, sizeof d, "To %s, module %c%s", m->callsign, m->module, m->can ? ", CAN set" : "");
            else if (!strcmp(m->mode, "echolink") || !strcmp(m->mode, "allstar")) snprintf(d, sizeof d, "Node %s", m->callsign);
            else if (!strcmp(m->mode, "sdr")) {
                char f[24], bw[12];
                int mi = sdr_mode_index(m->demod);
                sdr_fmt_freq(f, sizeof f, m->freq);
                if (m->bandwidth > 0) sdr_fmt_width(bw, sizeof bw, m->bandwidth);
                else sdr_fmt_width(bw, sizeof bw, sdr_modes[mi].width[sdr_modes[mi].def]);
                snprintf(d, sizeof d, "%s MHz %s %s", f, sdr_modes[mi].label, bw);
            }
            else if (!strcmp(m->mode, "dstar")) { if (strcmp(m->callsign, "CQCQCQ")) snprintf(d, sizeof d, "To %s, module %c", m->callsign, m->module); else snprintf(d, sizeof d, "Module %c", m->module); }
            else if (!strcmp(m->mode, "ysf")) { if (m->dg_id) snprintf(d, sizeof d, "To ALL, DG-ID %d", m->dg_id); else snprintf(d, sizeof d, "To ALL"); }
            else snprintf(d, sizeof d, "%s %u, slot %d", m->kind == CP_PRIVATE ? "Private" : "TG", m->dmr_id, m->slot);
            jw_obj(&w);
            jw_kstr(&w, "id", m->id); jw_kint(&w, "number", m->number); jw_kstr(&w, "name", m->name); jw_kstr(&w, "mode", m->mode);
            jw_kstr(&w, "detail", d);
            jw_kbool(&w, "active", m->number == S.memory);
            jw_obj_end(&w);
        }
    } else if (!strcmp(src, "contacts") && (is_ysf() || is_ds() || is_sdr())) {
        total = 0;   /* none: ALL, or UR from the channel */
    } else if (!strcmp(src, "contacts") && is_m17()) {
        total = S.cp.nm17_contacts;
        for (int i = offset; i < total && i < offset + count && ROOM(w); i++) {
            struct cp_m17_contact *c = &S.cp.m17_contacts[i];
            jw_obj(&w);
            jw_kstr(&w, "id", c->id); jw_kstr(&w, "name", c->name);
            jw_key(&w, "m17"); jw_obj(&w); jw_kstr(&w, "callsign", c->callsign); jw_obj_end(&w);
            jw_obj_end(&w);
        }
    } else if (!strcmp(src, "contacts") && is_as()) {
        total = S.cp.nas_contacts;
        for (int i = offset; i < total && i < offset + count && ROOM(w); i++) {
            struct cp_as_contact *c = &S.cp.as_contacts[i];
            jw_obj(&w);
            jw_kstr(&w, "id", c->id); jw_kstr(&w, "name", c->name);
            jw_key(&w, "allstar"); jw_obj(&w); jw_kstr(&w, "callsign", c->node);
            jw_obj_end(&w);
            jw_obj_end(&w);
        }
    } else if (!strcmp(src, "contacts") && is_el()) {
        total = S.cp.nel_contacts;
        for (int i = offset; i < total && i < offset + count && ROOM(w); i++) {
            struct cp_el_contact *c = &S.cp.el_contacts[i];
            jw_obj(&w);
            jw_kstr(&w, "id", c->id); jw_kstr(&w, "name", c->name);
            jw_key(&w, "echolink"); jw_obj(&w); jw_kstr(&w, "callsign", c->callsign);
            if (c->node > 0) jw_kint(&w, "node", c->node);
            jw_obj_end(&w);
            jw_obj_end(&w);
        }
    } else if (!strcmp(src, "contacts")) {
        /* the talkgroups of the server in use: the contacts its channels use, and those no
         * channel uses, which belong to no one network. The same number on two networks is
         * two contacts (schema/README.md) */
        static int shown[CP_CONTACTS];
        total = 0;
        for (int i = 0; i < S.cp.ncontacts; i++) {
            const char *id = S.cp.contacts[i].id;
            int used = 0, here = 0;
            for (int k = 0; k < S.cp.nmemories; k++) {
                const struct cp_memory *m = &S.cp.memories[k];
                if (strcmp(m->contact, id)) continue;
                used = 1;
                if (!m->server[0] || !strcmp(m->server, S.server)) here = 1;
            }
            if (here || !used) shown[total++] = i;
        }
        for (int i = offset; i < total && i < offset + count && ROOM(w); i++) {
            struct cp_contact *c = &S.cp.contacts[shown[i]];
            jw_obj(&w);
            jw_kstr(&w, "id", c->id); jw_kstr(&w, "name", c->name);
            jw_key(&w, "dmr"); jw_obj(&w);
            jw_kstr(&w, "kind", c->kind == CP_PRIVATE ? "private" : "group"); jw_kint(&w, "dmr_id", c->dmr_id);
            jw_obj_end(&w);
            jw_obj_end(&w);
        }
    } else {
        nak(seq, "not_found", "No such list");
        return;
    }
    jw_arr_end(&w);
    jw_kint(&w, "total", total);
    if (!strcmp(src, "memories") && S.cp.nzones) {
        /* the zone the list is of: "" for every channel */
        jw_kstr(&w, "zone", zone_in_use() ? zone_in_use()->name : "");
        jw_kint(&w, "zones", S.cp.nzones);
    }
    jw_obj_end(&w);
    send_line(&S.ui, &w);
}

static void ptt_request(const char *state, long long now)
{
    if (!strcmp(state, "up")) {
        S.need_release = 0;
        tx_release();
        return;
    }
    if (!strcmp(state, "hold")) {
        if (S.ptt == P_KEYING || S.ptt == P_TX) S.hb_deadline = now + HEARTBEAT_MS * 1000LL;
        return;
    }
    if (strcmp(state, "down")) return;
    if (S.ptt == P_KEYING || S.ptt == P_TX) { S.hb_deadline = now + HEARTBEAT_MS * 1000LL; return; }
    const char *text, *code = tx_refusal(&text);
    if (!code && S.paused) { code = "session_ended"; text = "RadioHead paused"; }
    if (code) { set_reason(code, text); logf_("PTT refused: %s", code); return; }
    tx_begin(now);
}

static int read_contact(const char *v, const char *e, int *kind, uint32_t *id)
{
    double d;
    char k[16];
    if (t48_json_num(v, e, &d)) { *kind = CP_GROUP; *id = (uint32_t)d; return 1; }
    long long n;
    if (!jr_int(v, e, "dmr_id", &n)) return 0;
    *id = (uint32_t)n;
    *kind = jr_str(v, e, "kind", k, sizeof k) && !strcmp(k, "private") ? CP_PRIVATE : CP_GROUP;
    return 1;
}

/* a change to the radiohead: what it does shows in its next view */
static void rf_set(long long seq, const char *field, const char *v, const char *e)
{
    const struct rf_view *rv = &S.rf.view;
    double d = 0;
    int r = -1;
    if (S.rf.state != RF_UP) { nak(seq, "link_down", "Radio not linked"); return; }
    if (!strcmp(field, "contact")) {
        int kind;
        uint32_t id;
        if (!read_contact(v, e, &kind, &id) || id < 1 || id > 16777215) { nak(seq, "invalid_value", "1 to 16777215"); return; }
        if (strcmp(rv->mode, "dmr")) { nak(seq, "unsupported", "Not a DMR channel"); return; }
        r = rf_radio32(&S.rf, RF_OP_DMR_TARGET, id | (kind == CP_PRIVATE ? 1u << 24 : 0));
    } else if (!strcmp(field, "frequency")) {
        if (!t48_json_num(v, e, &d) || d < 30e6 || d > 1000e6) { nak(seq, "invalid_value", "30 to 1000 MHz"); return; }
        r = rf_radio32(&S.rf, RF_OP_VFO_SET, (uint32_t)llround(d));
    } else if (!strcmp(field, "zone")) {
        int n = rv->zone_count > 0 ? rv->zone_count : 1;
        if (!t48_json_num(v, e, &d)) { nak(seq, "invalid_value", "A step"); return; }
        r = rf_radio16(&S.rf, RF_OP_ZONE, (unsigned)(((rv->zone_index + (int)d) % n + n) % n));
    } else if (!strcmp(field, "power") || !strcmp(field, "squelch")) {
        if (!t48_json_num(v, e, &d)) { nak(seq, "invalid_value", "A step"); return; }
        r = rf_radio8(&S.rf, !strcmp(field, "power") ? RF_OP_POWER : RF_OP_SQUELCH, d < 0 ? -1 : 1);
    } else if (!strcmp(field, "monitor")) {
        r = rf_radio8(&S.rf, RF_OP_MONITOR, t48_json_true(v, e));
    } else {
        nak(seq, "not_found", "No such field");
        return;
    }
    if (r < 0) { nak(seq, "busy", "Try again"); return; }
    ack(seq);
}

static void ui_message(char *line, size_t len)
{
    const char *e = line + len;
    char type[24];
    long long seq = jr_int_or(line, e, "seq", 0);
    long long now = now_us();
    if (!jr_str(line, e, "type", type, sizeof type)) return;

    if (!strcmp(type, "hello")) {
        int ok = 0;
        for (const char *v = t48_json_first(t48_json_get(line, e, "versions"), e); v; v = t48_json_next(v, e)) {
            double d;
            if (t48_json_num(v, e, &d) && (int)d == PROTO_VERSION) ok = 1;
        }
        if (!ok) { nak(seq, "unsupported_version", "Update needed"); return; }
        struct jw w;
        jw_init(&w, out, sizeof out);
        jw_obj(&w); jw_kstr(&w, "type", "hello"); jw_kint(&w, "seq", seq); jw_kint(&w, "version", PROTO_VERSION); jw_obj_end(&w);
        send_line(&S.ui, &w);
        S.ui_hello = 1;
        send_state();
        return;
    }
    if (!S.ui_hello) { nak(seq, "unsupported", "Say hello first"); return; }

    if (!strcmp(type, "list")) {
        char src[24] = "";
        jr_str(line, e, "source", src, sizeof src);
        line_now = line; line_end = e;
        list_items(seq, src, (int)jr_int_or(line, e, "offset", 0), (int)jr_int_or(line, e, "count", 20));
    } else if (!strcmp(type, "select")) {
        char dev[CP_ID] = "", mode[16] = "";
        jr_str(line, e, "device", dev, sizeof dev);
        jr_str(line, e, "mode", mode, sizeof mode);
        if (busy_tx(seq)) return;
        int setup = setup_of_mode(mode);
        if (!setup || strcmp(dev, setups[setup].device)) { nak(seq, "not_found", "No such setup"); return; }
        int avail = setup_available(setup);
        if (!avail && !setup_has_codec(setup)) { nak(seq, "vocoder_missing", codec_missing_text(setup)); return; }
        if (!avail) { nak(seq, "not_configured", setup == SETUP_RF ? "No radio in the code plug" : "No server for it in the code plug"); return; }
        ack(seq);
        if (S.selected != setup) select_setup(setup, NULL);
        send_state();
    } else if (!strcmp(type, "zone") && !is_rf()) {
        /* the next zone or the one before; after the last, every channel again */
        if (!S.cp.nzones) { nak(seq, "not_found", "No zones"); return; }
        long long index;
        if (jr_int(line, e, "index", &index)) {
            /* one picked from the list: -1 for every channel */
            if (index < -1 || index >= S.cp.nzones) { nak(seq, "not_found", "No such zone"); return; }
            S.cp.zone = (int)index;
        } else {
            int d = jr_int_or(line, e, "delta", 1) < 0 ? -1 : 1, n = S.cp.nzones + 1;
            int at = S.cp.zone >= 0 && S.cp.zone < S.cp.nzones ? S.cp.zone + 1 : 0;
            at = ((at + d) % n + n) % n;
            S.cp.zone = at - 1;
        }
        ack(seq);
        logf_("zone: %s", S.cp.zone >= 0 ? S.cp.zones[S.cp.zone].name : "all");
        /* from the main screen: onto the zone's first channel that can be used, unless the one in use is in it */
        const struct cp_zone *z = zone_in_use();
        int was = S.selected;
        if (jr_bool_or(line, e, "select", 0) && z && !cp_in_zone(&S.cp, S.cp.zone, S.memory) && S.ptt != P_KEYING && S.ptt != P_TX) {
            for (int i = 0; i < z->n; i++) {
                struct cp_memory *m = cp_memory_number(&S.cp, z->numbers[i]);
                if (!m || !setup_of_mode(m->mode) || !setup_has_codec(setup_of_mode(m->mode))) continue;
                recall(m);
                S.cp.memory = m->number;
                break;
            }
        }
        save_codeplug();
        S.revision++;
        if (was != S.selected) send_state();
        else send_form();
    } else if (!strcmp(type, "add_contact")) {
        /* a station heard, kept as a contact of its mode */
        char mode[16] = "", call[16] = "", name[CP_NAME] = "";
        jr_str(line, e, "mode", mode, sizeof mode);
        jr_str(line, e, "callsign", call, sizeof call);
        jr_str(line, e, "name", name, sizeof name);
        long long id = jr_int_or(line, e, "dmr_id", 0);
        if (S.cp_readonly) { nak(seq, "readonly", "Code plug not read: not saved"); return; }
        int r = cp_add_contact(&S.cp, mode, CP_PRIVATE, id > 0 && id <= 16777215 ? (uint32_t)id : 0, call, name);
        if (r == -2) { nak(seq, "invalid_value", "Not a contact this mode can have"); return; }
        if (r == -1) { nak(seq, "full", "No room for more contacts"); return; }
        if (r == 1) { nak(seq, "exists", "Already a contact"); return; }
        ack(seq);
        if (!strcmp(mode, "dmr")) logf_("contact added: %lld", id);
        else logf_("contact added: %s %s", mode, call);
        save_codeplug();
    } else if (!strcmp(type, "recall") && is_rf()) {
        /* a channel number: its position in the radio's zone, from 1 as the radio shows it */
        if (busy_tx(seq)) return;
        long long n = jr_int_or(line, e, "number", -1);
        if (n < 1 || (S.rf.view.zone_size > 0 && n > S.rf.view.zone_size)) { nak(seq, "not_found", "No such channel in this zone"); return; }
        if (rf_radio16(&S.rf, RF_OP_ZONE_POS, (unsigned)(n - 1)) < 0) { nak(seq, "link_down", "Radio not linked"); return; }
        ack(seq);
    } else if (!strcmp(type, "recall")) {
        if (busy_tx(seq)) return;
        struct cp_memory *m = cp_memory_number(&S.cp, (int)jr_int_or(line, e, "number", -1));
        if (!m || !setup_of_mode(m->mode)) { nak(seq, "not_found", "No such channel"); return; }
        if (!setup_has_codec(setup_of_mode(m->mode))) { nak(seq, "vocoder_missing", codec_missing_text(setup_of_mode(m->mode))); return; }
        ack(seq);
        int was = S.selected;
        recall(m);
        S.cp.memory = m->number;
        save_codeplug();
        S.revision++;
        if (was != S.selected) send_state();   /* another setup: everything changes */
        else send_form();
    } else if (!strcmp(type, "step") && is_rf()) {
        if (busy_tx(seq)) return;
        int delta = (int)jr_int_or(line, e, "delta", 1);
        if (rf_radio8(&S.rf, RF_OP_CHANNEL_STEP, delta < 0 ? -1 : 1) < 0) { nak(seq, "link_down", "Radio not linked"); return; }
        ack(seq);
    } else if (!strcmp(type, "step")) {
        if (busy_tx(seq)) return;
        int delta = (int)jr_int_or(line, e, "delta", 1) < 0 ? -1 : 1;
        static struct cp_memory sorted[CP_MEMORIES];
        int nm = listed_memories(S.selected, sorted);   /* the zone's, or the setup's own */
        if (!nm) { nak(seq, "not_found", "No channels"); return; }
        int at = -1;
        for (int i = 0; i < nm; i++) if (sorted[i].number == S.memory) { at = i; break; }
        if (at < 0) at = delta > 0 ? -1 : 0;   /* not in the list: its first, or its last */
        /* the next one that can be used: one of a mode without its vocoder is passed over */
        struct cp_memory *m = NULL;
        for (int k = 0; k < nm && !m; k++) {
            at = ((at + delta) % nm + nm) % nm;
            struct cp_memory *c = cp_memory_number(&S.cp, sorted[at].number);
            if (c && setup_has_codec(setup_of_mode(c->mode))) m = c;
        }
        if (!m) { nak(seq, "vocoder_missing", "No vocoder for this zone's channels"); return; }
        ack(seq);
        int was = S.selected;
        recall(m);
        S.cp.memory = m->number;
        save_codeplug();
        S.revision++;
        if (was != S.selected) send_state();   /* another mode: everything changes */
        else send_form();
    } else if (!strcmp(type, "vfo")) {
        nak(seq, "unsupported", "No VFO for a network");
    } else if (!strcmp(type, "set")) {
        char field[24] = "";
        jr_str(line, e, "field", field, sizeof field);
        const char *v = t48_json_get(line, e, "value");
        if (busy_tx(seq)) return;
        if (is_rf()) { rf_set(seq, field, v, e); return; }   /* the radio's own: no revision of ours to match */
        if (jr_int_or(line, e, "revision", -1) != S.revision) { nak(seq, "stale_revision", "Settings have changed"); return; }
        if (!strcmp(field, "server")) {
            char id[CP_ID];
            struct cp_server *s;
            if (!t48_json_str(v, e, id, sizeof id) || !(s = setup_server(S.selected, id))) { nak(seq, "not_found", "No such server"); return; }
            ack(seq);
            snprintf(S.server, sizeof S.server, "%s", id);
            struct cp_device *dev = cp_device(&S.cp, setups[S.selected].device);
            if (dev && strncmp(id, "dir-", 4)) { snprintf(dev->server, sizeof dev->server, "%s", id); save_codeplug(); }
            struct cp_memory *m = cp_memory_number(&S.cp, S.memory);
            if (m && m->server[0] && strcmp(m->server, id)) S.modified = 1;
            if (!S.paused) net_connect();
        } else if (is_m17() && !strcmp(field, "contact")) {
            char call[16] = "";
            uint8_t a[6];
            if (!t48_json_str(v, e, call, sizeof call)) jr_str(v, e, "callsign", call, sizeof call);
            for (char *c = call; *c; c++) if (*c >= 'a' && *c <= 'z') *c = (char)(*c - 32);
            if (m17_addr_encode(call, a) < 0) { nak(seq, "invalid_value", "Up to 9 of A-Z 0-9 - / ., or # first"); return; }
            ack(seq);
            snprintf(S.dst_call, sizeof S.dst_call, "%s", call);
            S.modified = 1;
        } else if (is_el() && !strcmp(field, "contact")) {
            char call[24] = "";
            if (!t48_json_str(v, e, call, sizeof call)) jr_str(v, e, "callsign", call, sizeof call);
            for (char *c = call; *c; c++) if (*c >= 'a' && *c <= 'z') *c = (char)(*c - 32);
            if (!el_callsign_ok(call)) { nak(seq, "invalid_value", "Up to 15 of A-Z 0-9 * - / ."); return; }
            ack(seq);
            if (strcmp(S.dst_call, call)) {
                snprintf(S.dst_call, sizeof S.dst_call, "%s", call);
                S.modified = 1;
                if (!S.paused) net_connect();   /* another node: another QSO */
            }
        } else if (is_as() && !strcmp(field, "contact")) {
            char node[24] = "";
            if (!t48_json_str(v, e, node, sizeof node)) jr_str(v, e, "callsign", node, sizeof node);
            if (!as_node_ok(node)) { nak(seq, "invalid_value", "A node number: 1 to 7 digits"); return; }
            ack(seq);
            if (strcmp(S.dst_call, node)) {
                snprintf(S.dst_call, sizeof S.dst_call, "%s", node);
                S.modified = 1;
                if (!S.paused) net_connect();   /* another node: another call */
            }
        } else if ((is_m17() || is_ds()) && !strcmp(field, "module")) {
            char mod[4] = "";
            if (!t48_json_str(v, e, mod, sizeof mod) || mod[0] < 'A' || mod[0] > 'Z' || mod[1]) { nak(seq, "invalid_value", "A to Z"); return; }
            ack(seq);
            if (S.m17_module != mod[0]) {
                S.m17_module = mod[0];
                S.modified = 1;
                if (!S.paused) net_connect();
            }
        } else if (is_ysf() && !strcmp(field, "dg_id")) {
            double d;
            if (!t48_json_num(v, e, &d) || d < 0 || d > 99 || d != (int)d) { nak(seq, "invalid_value", "0 to 99"); return; }
            ack(seq);
            S.ysf_dg = (int)d; S.modified = 1;
        } else if (is_m17() && !strcmp(field, "can")) {
            double d;
            if (!t48_json_num(v, e, &d) || d < 0 || d > 15 || d != (int)d) { nak(seq, "invalid_value", "0 to 15"); return; }
            ack(seq);
            S.m17_can = (int)d; S.modified = 1;
        } else if (is_dmr() && !strcmp(field, "contact")) {
            int kind;
            uint32_t id;
            if (!read_contact(v, e, &kind, &id) || id < 1 || id > 16777215) { nak(seq, "invalid_value", "1 to 16777215"); return; }
            ack(seq);
            S.kind = kind; S.dmr_id = id; S.modified = 1;
        } else if (is_dmr() && !strcmp(field, "slot")) {
            double d;
            if (!t48_json_num(v, e, &d) || (d != 1 && d != 2)) { nak(seq, "invalid_value", "Slot 1 or 2"); return; }
            ack(seq);
            S.slot = (int)d; S.modified = 1;
        } else {
            nak(seq, "not_found", "No such field");
            return;
        }
        S.revision++;
        send_form();
    } else if (!strcmp(type, "save")) {
        if (busy_tx(seq)) return;
        if (jr_int_or(line, e, "revision", -1) != S.revision) { nak(seq, "stale_revision", "Settings have changed"); return; }
        long long number = jr_int_or(line, e, "number", 0);
        if (number == -1) {   /* a new memory, at the first free number */
            number = 1;
            while (number < 1000 && cp_number_taken(&S.cp, (int)number)) number++;
        }
        struct cp_memory *m = number ? cp_memory_number(&S.cp, (int)number) : cp_memory_number(&S.cp, S.memory);
        if (number && (m || cp_number_taken(&S.cp, (int)number))) { nak(seq, "invalid_value", "That channel number is taken"); return; }
        if (!m) {
            if (S.cp.nmemories >= CP_MEMORIES || number < 1) { nak(seq, "invalid_value", "No room"); return; }
            m = &S.cp.memories[S.cp.nmemories++];
            memset(m, 0, sizeof *m);
            m->number = (int)number;
            cp_new_channel_id(&S.cp, (int)number, m->id, sizeof m->id);
            snprintf(m->mode, sizeof m->mode, "%s", setups[S.selected].mode);
            snprintf(m->server, sizeof m->server, "%s", is_dmr() ? "" : S.server);
            if (is_m17()) S.cp.has_m17 = 1;
            if (is_ysf()) S.cp.has_ysf = 1;
            if (is_ds()) S.cp.has_ds = 1;
            if (is_sdr()) S.cp.has_sdr = 1;
            if (is_el()) S.cp.has_el = 1;
            if (is_as()) S.cp.has_as = 1;
            if (!jr_str(line, e, "name", m->name, sizeof m->name)) {
                if (is_sdr()) {
                    char f[24];
                    sdr_fmt_freq(f, sizeof f, S.sdr_t.freq);
                    snprintf(m->name, sizeof m->name, "%s %s", f, sdr_modes[sdr_mode_index(S.sdr_t.mode)].label);
                } else {
                    snprintf(m->name, sizeof m->name, "Channel %lld", number);
                }
            }
        }
        if (setup_of_mode(m->mode) != S.selected) { nak(seq, "invalid_value", "That channel is another mode"); return; }
        ack(seq);
        m->kind = S.kind; m->dmr_id = S.dmr_id; m->slot = S.slot;
        snprintf(m->callsign, sizeof m->callsign, "%s", S.dst_call);
        m->module = S.m17_module; m->can = S.m17_can; m->dg_id = S.ysf_dg;
        if (is_sdr()) {
            dir_keep();
            snprintf(m->server, sizeof m->server, "%s", S.server);
            m->freq = S.sdr_t.freq;
            snprintf(m->demod, sizeof m->demod, "%s", S.sdr_t.mode);
            m->bandwidth = S.sdr_t.bwhigh - S.sdr_t.bwlow;
            m->span = S.sdr_t.span;
        }
        logf_("memory %d saved", m->number);
        S.memory = m->number; S.modified = 0; S.cp.memory = m->number;
        save_codeplug();
        S.revision++;
        send_form();
    } else if (!strcmp(type, "ptt")) {
        char st[8] = "";
        jr_str(line, e, "state", st, sizeof st);
        if (strcmp(st, "hold")) ack(seq);   /* a hold is a report: not answered */
        ptt_request(st, now);
    } else if (!strcmp(type, "tx_enable")) {
        ack(seq);
        S.tx_enabled = jr_bool_or(line, e, "enabled", 0);
        if (!S.tx_enabled) tx_force_end("tx_disabled", "TX disabled");
        S.status_dirty = S.form_dirty = 1;
    } else if (!strcmp(type, "audio")) {
        char r[16];
        long long v;
        ack(seq);
        if (jr_str(line, e, "route", r, sizeof r))
            for (int i = 0; i < 3; i++)
                if (!strcmp(r, route_names[i]) && S.route != i) {
                    char b[64];
                    S.route = i;
                    snprintf(b, sizeof b, "{\"type\":\"route\",\"route\":\"%s\"}\n", r);
                    host_send(b);
                }
        if (jr_int(line, e, "volume", &v)) {
            S.volume = v < 0 ? 0 : v > 15 ? 15 : (int)v;
            S.cp.volume = S.volume;
            S.volume_save = now_us() + VOLUME_SAVE_US;
            volume_tell();
        }
        S.status_dirty = 1;
    } else if (!strcmp(type, "function")) {
        char id[24] = "", st[8] = "";
        jr_str(line, e, "id", id, sizeof id);
        jr_str(line, e, "state", st, sizeof st);
        if (strcmp(id, "reconnect") && (strcmp(id, "disconnect") || !is_el())) { nak(seq, "not_found", "No such function"); return; }
        if (busy_tx(seq)) return;
        ack(seq);
        if (strcmp(st, "down") || !S.selected || S.paused) return;
        if (!strcmp(id, "disconnect")) { logf_("echolink: disconnected, waiting for calls"); rx_end(); elnet_disconnect(&S.el, now_us()); }
        else net_connect();
    } else if (!strcmp(type, "tune")) {
        /* the receiver's tuner, moved by lib/sdr's rules, which the UberSDR app uses too */
        if (!is_sdr()) { nak(seq, "unsupported", "Not a receiver"); return; }
        int what = 0, retune = 0;
        long long v;
        char k[16];
        double d;
        const char *x;
        if (jr_int(line, e, "by", &v)) { what = sdr_tune_by(&S.sdr_t, v); retune = 1; }
        else if (jr_int(line, e, "to", &v)) { what = sdr_tune_to(&S.sdr_t, v); retune = 1; }
        else if (jr_int(line, e, "go", &v)) { what = sdr_go_to(&S.sdr_t, v); retune = 1; }
        else if (jr_str(line, e, "demod", k, sizeof k)) {
            int mi = -1;
            for (int i = 0; i < sdr_mode_count; i++) if (!strcmp(sdr_modes[i].key, k)) mi = i;
            if (!strcmp(k, "next")) what = sdr_cycle_mode(&S.sdr_t);
            else if (mi < 0) { nak(seq, "invalid_value", "No such mode"); return; }
            else what = sdr_set_mode(&S.sdr_t, mi);
            retune = 1;
        }
        else if (jr_str(line, e, "filter", k, sizeof k) && !strcmp(k, "next")) { what = sdr_cycle_filter(&S.sdr_t); retune = 1; }
        else if (jr_int(line, e, "filter", &v)) { what = sdr_set_filter(&S.sdr_t, (int)v); retune = 1; }
        else if (jr_str(line, e, "band", k, sizeof k) && !strcmp(k, "next")) { what = sdr_cycle_band(&S.sdr_t); retune = 1; }
        else if (jr_int(line, e, "band", &v)) { what = sdr_set_band(&S.sdr_t, (int)v); retune = 1; }
        else if (jr_str(line, e, "step", k, sizeof k) && !strcmp(k, "next")) S.sdr_t.step = (S.sdr_t.step + 1) % sdr_step_count;
        else if (jr_int(line, e, "step", &v)) { if (v >= 0 && v < sdr_step_count) S.sdr_t.step = (int)v; }
        else if ((x = t48_json_get(line, e, "zoom")) && t48_json_num(x, e, &d) && d > 0) what = sdr_zoom_by(&S.sdr_t, d);
        else if (jr_bool_or(line, e, "zoom_cycle", 0)) what = sdr_zoom_cycle(&S.sdr_t);
        else if (jr_int(line, e, "span", &v)) what = sdr_zoom_set(&S.sdr_t, v);
        else if (jr_int(line, e, "pan_px", &v)) {
            /* a drag: dx pixels across a waterfall "width" wide, from "from" */
            long long wdt = jr_int_or(line, e, "width", 0), from = jr_int_or(line, e, "from", S.sdr_t.center);
            what = sdr_pan_px(&S.sdr_t, (int)v, (int)wdt, from);
        }
        else { nak(seq, "invalid_value", "Nothing to tune"); return; }
        ack(seq);
        sdr_send(S.sdr, &S.sdr_t, what);
        if (retune && S.memory && !S.modified) { S.modified = 1; S.revision++; S.form_dirty = 1; }
        else S.form_dirty = 1;
        send_tuner();
    } else if (!strcmp(type, "spectrum")) {
        /* the store the spectrum rows are in, mapped by the UI (RADIO-DESIGN, Spectrum and Waterfall) */
        char st[8] = "";
        jr_str(line, e, "state", st, sizeof st);
        if (!is_sdr()) { nak(seq, "unsupported", "No spectrum here"); return; }
        if (strcmp(st, "on")) { ack(seq); return; }
        if (sdr_store() < 0) { nak(seq, "unavailable", "No memory for the spectrum"); return; }
        char b[160];
        snprintf(b, sizeof b, "{\"type\":\"spectrum\",\"seq\":%lld,\"state\":\"on\",\"store\":\"sdr_spectrum\",\"size\":%zu,\"rows\":%d,\"max_bins\":%d}\n",
                 seq, sizeof(sdr_spectrum), SDR_ROWS, SDR_MAX_BINS);
        ipc_send(&S.ui, b, strlen(b), S.sp_fd);
    } else if (!strcmp(type, "key")) {
        ack(seq);   /* nothing is sent on keys during TX in DMR yet */
    } else {
        nak(seq, "unsupported", "Not supported");
    }
}

static void host_message(char *line, size_t len)
{
    const char *e = line + len;
    char type[24];
    if (!jr_str(line, e, "type", type, sizeof type)) return;
    if (!strcmp(type, "port") && S.port_for == 1) {
        /* the radio's cable */
        int fd = ipc_take_fd(&S.host);
        S.port_pending = 0;
        S.port_for = 0;
        if (jr_bool_or(line, e, "ok", 0) && fd >= 0 && is_rf() && S.rf_fd < 0) {
            S.rf_fd = fd;
            S.rf.on_link = on_rf_link; S.rf.on_view = on_rf_view; S.rf.on_pcm = on_rf_pcm; S.rf.on_cos = on_rf_cos; S.rf.ctx = NULL;
            rf_start(&S.rf, fd, now_us() / 1000);
            logf_("rfoundry: the radio's cable is open");
        } else {
            if (fd >= 0) close(fd);
            if (is_rf() && S.link != NET_DOWN) on_link(NULL, NET_DOWN, "rfoundry.unplugged", "RadioHead not plugged in");
            S.rf_next = now_us() + 3000000;
        }
        S.status_dirty = 1;
    } else if (!strcmp(type, "port")) {
        int fd = ipc_take_fd(&S.host);
        S.port_pending = 0;
        if (jr_bool_or(line, e, "ok", 0) && fd >= 0) {
            S.ambe_fd = fd;
            S.ambe.dstar = is_ds();
            ambe_start(&S.ambe, fd);
            logf_("vocoder port open");
        } else {
            if (fd >= 0) close(fd);
            S.port_next = now_us() + 5000000;
        }
        S.status_dirty = 1;
    } else if (!strcmp(type, "ports_changed")) {
        S.port_next = 0;
        if (S.rf_fd < 0) S.rf_next = 0;
    } else if (!strcmp(type, "pause")) {
        tx_force_end("session_ended", "RadioHead paused");
        rx_end();
        play_flush();
        link_stop();
        S.paused = 1;
        host_send("{\"type\":\"paused\"}\n");
    } else if (!strcmp(type, "resume")) {
        S.paused = 0;
        if (S.selected) net_connect();
        S.status_dirty = 1;
    }
}

/* ---------- the loop ---------- */

int svc_main(int ui_fd, int host_fd, const char *codeplug_path)
{
    memset(&S, 0, sizeof S);
    ipc_init(&S.ui, ui_fd);
    ipc_init(&S.host, host_fd);
    snprintf(S.cp_path, sizeof S.cp_path, "%s", codeplug_path);
    codeplug_start();
    cp_remember();
    codeplug_watch();
    srand((unsigned)now_us());
    S.ambe_fd = -1;
    S.ambe.fd = -1;
    S.ambe.on_pcm = on_pcm;
    S.rf_fd = -1;
    rf_init(&S.rf);
    S.ambe.on_bits = on_bits;
    S.ambe.on_state = on_ambe_state;
    S.vm.on_pcm = on_vm_pcm;
    S.vm.on_bits = on_vm_bits;
    S.vm.on_state = on_vm_state;
    vmod_init(&S.vm);
    S.nmods = vmod_scan(getenv("T48_MODULES"), S.mods, VMOD_MAX);
    for (int i = 0; i < S.nmods; i++) {
        char list[VMOD_CODECS * 26] = "";
        for (int k = 0; k < S.mods[i].ncodecs; k++) snprintf(list + strlen(list), sizeof list - strlen(list), "%s%s", k ? ", " : "", S.mods[i].codecs[k]);
        logf_("codec module %s %s: %s", S.mods[i].id, S.mods[i].version, list);
    }
    {   /* the modes there is a vocoder for: the others are listed as needing one */
        char list[200] = "";
        for (int k = 1; k < SETUPS; k++)
            if (setup_has_codec(k)) snprintf(list + strlen(list), sizeof list - strlen(list), "%s%s", list[0] ? ", " : "", setups[k].label);
        logf_("modes with a vocoder: %s", list);
    }
    net_init(&S.net);
    S.net.on_link = on_link;
    S.net.on_dmrd = on_dmrd;
    S.sp_fd = -1;
    pthread_mutex_init(&S.sdr_lock, NULL);
    pthread_mutex_init(&S.dir.lock, NULL);
    sdr_state_init(&S.sdr_st);
    sdr_tuner_init(&S.sdr_t);
    http_ua("t48s-radio/0.10");
    if (pipe2(S.sdr_pipe, O_CLOEXEC | O_NONBLOCK) < 0) S.sdr_pipe[0] = S.sdr_pipe[1] = -1;
    dsnet_init(&S.ds);
    S.ds.on_link = on_link;
    S.ds.on_frame = on_ds_frame;
    ysfnet_init(&S.ysf);
    S.ysf.on_link = on_link;
    S.ysf.on_packet = on_ysf_packet;
    m17net_init(&S.m17);
    S.m17.on_link = on_link;
    S.m17.on_stream = on_m17_stream;
    elnet_init(&S.el);
    S.el.on_link = on_link;
    S.el.on_audio = on_el_audio;
    S.el.on_text = on_el_text;
    S.el.on_caller = on_el_caller;
    asnet_init(&S.as);
    S.as.on_link = on_link;
    S.as.on_audio = on_as_audio;
    S.as.on_text = on_as_text;
    if (dmrid_start(&S.ids, "", id_fetch, on_id_answer, NULL) < 0) logf_("DMR ID lookups: no thread");
    ids_config();
    S.volume = S.cp.volume >= 0 ? S.cp.volume : VOLUME_DEFAULT;
    play_open();
    volume_tell();

    for (;;) {
        struct pollfd p[11 + ELNET_FDS + ASNET_FDS];
        int n = 0, ni = -1, yi = -1, di = -1, qi = -1, mi = -1, ai = -1, vi = -1, ri = -1, wi = -1, ei, en, si, sn;
        p[n++] = (struct pollfd){S.ui.fd, POLLIN, 0};
        p[n++] = (struct pollfd){S.host.fd, POLLIN, 0};
        if (net_fd(&S.net) >= 0) { ni = n; p[n++] = (struct pollfd){net_fd(&S.net), POLLIN, 0}; }
        if (ysfnet_fd(&S.ysf) >= 0) { yi = n; p[n++] = (struct pollfd){ysfnet_fd(&S.ysf), POLLIN, 0}; }
        if (dsnet_fd(&S.ds) >= 0) { di = n; p[n++] = (struct pollfd){dsnet_fd(&S.ds), POLLIN, 0}; }
        if (S.sdr_pipe[0] >= 0) { qi = n; p[n++] = (struct pollfd){S.sdr_pipe[0], POLLIN, 0}; }
        if (m17net_fd(&S.m17) >= 0) { mi = n; p[n++] = (struct pollfd){m17net_fd(&S.m17), POLLIN, 0}; }
        if (S.ambe_fd >= 0) { ai = n; p[n++] = (struct pollfd){S.ambe_fd, POLLIN, 0}; }
        if (S.vm.fd >= 0) { vi = n; p[n++] = (struct pollfd){S.vm.fd, POLLIN, 0}; }
        if (S.rf_fd >= 0) { ri = n; p[n++] = (struct pollfd){S.rf_fd, POLLIN, 0}; }
        if (S.cp_watch >= 0) { wi = n; p[n++] = (struct pollfd){S.cp_watch, POLLIN, 0}; }
        ei = n;
        en = elnet_poll(&S.el, p + n);
        n += en;
        si = n;
        sn = asnet_poll(&S.as, p + n);
        n += sn;
        int busy = S.ptt == P_KEYING || S.ptt == P_TX || S.rx.active || play_active() || (S.rf_fd >= 0 && S.rf.state != RF_UP);
        poll(p, (nfds_t)n, busy ? 5 : 100);
        long long now = now_us();

        if (p[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            if (ipc_read(&S.ui) < 0) break;
            size_t len;
            char *line;
            while ((line = ipc_next(&S.ui, &len))) ui_message(line, len);
        }
        if (p[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            if (ipc_read(&S.host) < 0) break;
            size_t len;
            char *line;
            while ((line = ipc_next(&S.host, &len))) host_message(line, len);
        }
        if (ni >= 0 && (p[ni].revents & (POLLIN | POLLERR))) net_read(&S.net, now);
        if (yi >= 0 && (p[yi].revents & (POLLIN | POLLERR))) ysfnet_read(&S.ysf, now);
        if (di >= 0 && (p[di].revents & (POLLIN | POLLERR))) dsnet_read(&S.ds, now);
        if (qi >= 0 && (p[qi].revents & POLLIN)) sdr_sound();
        if (S.ids_news) {
            /* a caller's name is in: the call being heard, shown again */
            S.ids_news = 0;
            char name[48];
            if (S.rx.active && (is_dmr() || is_rf()) && S.rx.src && !cp_contact_find(&S.cp, CP_PRIVATE, S.rx.src) &&
                id_name(S.rx.src, name, sizeof name, NULL, 0))
                logf_("call %d: %u is %s", S.rx.id, S.rx.src, name);
            if (S.rx.active && is_dmr()) send_call("update");
            else if (S.rx.active && is_rf() && rf_call_fill()) send_call("update");
        }
        if (S.elpx_seen && !S.elpx_busy) {
            /* the public proxies are in: EchoLink, if it is waiting, connects */
            pthread_join(S.elpx_thread, NULL);
            S.elpx_seen = 0;
            S.elpx_at = now_us();
            logf_("echolink proxies: %d ready%s%s", S.nelpx, S.elpx_error[0] ? ", " : "", S.elpx_error);
            if (S.elpx_wait) { S.elpx_wait = 0; if (is_el()) net_connect(); }
        }
        if (S.dir_seen && !S.dir_busy) {
            pthread_join(S.dir_thread, NULL);
            S.dir_seen = 0;
            pthread_mutex_lock(&S.dir.lock);
            logf_("receiver list: %d%s%s", S.dir.n, S.dir.error[0] ? ", " : "", S.dir.error);
            pthread_mutex_unlock(&S.dir.lock);
            S.status_dirty = 1;
        }
        sdr_tick(now);
        if (is_sdr() && now - S.sdr_level_at > 250000) { S.sdr_level_at = now; S.status_dirty = 1; }   /* the S-meter */
        if (mi >= 0 && (p[mi].revents & (POLLIN | POLLERR))) m17net_read(&S.m17, now);
        if (en) elnet_events(&S.el, p + ei, en, now);
        if (sn) asnet_events(&S.as, p + si, sn, now);
        if (ai >= 0 && (p[ai].revents & (POLLIN | POLLHUP | POLLERR)) && S.ambe_fd >= 0) {
            if (ambe_read(&S.ambe, now) < 0 && S.ambe_fd >= 0) codec_close(1000);
        }
        net_tick(&S.net, now);
        ysfnet_tick(&S.ysf, now);
        dsnet_tick(&S.ds, now);
        m17net_tick(&S.m17, now);
        elnet_tick(&S.el, now);
        asnet_tick(&S.as, now);
        if (S.ambe_fd >= 0) ambe_tick(&S.ambe, now);
        if (vi >= 0 && (p[vi].revents & (POLLIN | POLLHUP | POLLERR)) && S.vm.fd >= 0) vmod_read(&S.vm, now);
        vmod_tick(&S.vm, now);
        if (ri >= 0 && (p[ri].revents & (POLLIN | POLLHUP | POLLERR)) && S.rf_fd >= 0) rf_read(&S.rf, now / 1000);
        if (S.rf_fd >= 0) rf_tick(&S.rf, now / 1000);
        if (S.rf_close_pending) rf_close();
        rf_want(now);
        codec_want(now);
        tx_tick(now);
        if (wi >= 0 && (p[wi].revents & POLLIN)) codeplug_events();
        codeplug_check();
        if (S.volume_save && now >= S.volume_save && S.ptt != P_KEYING && S.ptt != P_TX) {
            S.volume_save = 0;
            save_codeplug();
        }
        if (S.rx.active && now - S.rx.last > CALL_GAP_MS * 1000LL) rx_end();
        play_tick();
        if (S.form_dirty) send_form();
        if (S.status_dirty) send_status();
    }
    tx_force_end("session_ended", "RadioHead closed");
    link_stop();
    if (S.dir_seen) pthread_join(S.dir_thread, NULL);
    if (S.elpx_seen) pthread_join(S.elpx_thread, NULL);
    if (S.sp) munmap(S.sp, sizeof(sdr_spectrum));
    if (S.sp_fd >= 0) close(S.sp_fd);
    /* EchoLink's OFF to the addressing server: a second to finish, so the station is not left logged in */
    for (long long t0 = now_us(); elnet_busy(&S.el) && now_us() - t0 < 1000000;) {
        struct pollfd p[3];
        int k = elnet_poll(&S.el, p);
        poll(p, (nfds_t)k, 50);
        elnet_events(&S.el, p, k, now_us());
        elnet_tick(&S.el, now_us());
    }
    vmod_stop(&S.vm);
    dmrid_stop(&S.ids);
    rf_close();
    if (S.gsm_enc) gsm_destroy(S.gsm_enc);
    if (S.gsm_dec) gsm_destroy(S.gsm_dec);
    if (S.ambe_fd >= 0) close(S.ambe_fd);
    if (S.cp_watch >= 0) close(S.cp_watch);
    logf_("service stopped");
    return 0;
}
