// SPDX-License-Identifier: AGPL-3.0-or-later
/* loopback: a check of a USB serial adapter with its TX joined to its RX. It
 * opens the first adapter plugged in, at 9600 baud unless the "speed" setting
 * says otherwise, sends each digit key pressed (and * and #), and shows what
 * comes back. Each byte back is checked against the next one sent: a wrong
 * byte is shown in the stop colour, and a byte not back within a second is
 * counted as lost. The header's lamp is go while everything has come back.
 *
 *   0 to 9, *, #   send that character
 *   OK             send 0123456789, or open the adapter again
 *   X              close
 *
 * What it does also goes to stderr, one line each, for the tests. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include "t48.h"

#define SHOW 64          /* characters kept for the screen, sent and back */
#define PENDING 256      /* sent and not back yet */
#define LOST_MS 1000     /* a byte not back by then is lost */
#define TICK 0           /* the timer that looks for lost bytes */
#define FD_ID 1

static t48_surface *s;
static int fd = -1, port_id = -1, speed;
static t48_port port;                         /* the one open */
static char status[96] = "";
static char sent[SHOW + 1];
static char back[SHOW + 1], back_bad[SHOW + 1];   /* bad: 1 where that byte was not the one sent */
static unsigned long n_sent, n_back, n_wrong, n_lost;
static struct { char c; long long at; } pending[PENDING];
static int p_head, p_count;

static const struct { int baud; speed_t b; } speeds[] = {
    {1200, B1200}, {2400, B2400}, {4800, B4800}, {9600, B9600}, {19200, B19200},
    {38400, B38400}, {57600, B57600}, {115200, B115200},
};

static void keep(char *buf, char *bad, char c, int wrong)
{
    size_t n = strlen(buf);
    if (n == SHOW) {
        memmove(buf, buf + 1, SHOW - 1);
        if (bad) memmove(bad, bad + 1, SHOW - 1);
        n--;
    }
    buf[n] = c; buf[n + 1] = 0;
    if (bad) bad[n] = (char)wrong;
}

static void reset_counts(void)
{
    sent[0] = back[0] = 0;
    n_sent = n_back = n_wrong = n_lost = 0;
    p_head = p_count = 0;
}

/* ---------- drawing ---------- */

/* the end of what was sent or came back, as much as fits from the right */
static void line(int x, int y, int w, const char *buf, const char *bad, uint32_t ink, uint32_t wrong_ink)
{
    const t48_font *f = &t48_font_big;
    size_t n = strlen(buf), from = n;
    int width = 0;
    while (from > 0) {
        char one[2] = {buf[from - 1], 0};
        int cw = t48_text_width(f, one);
        if (width + cw > w) break;
        width += cw;
        from--;
    }
    for (size_t i = from; i < n; i++) {
        char one[2] = {buf[i], 0};
        x = t48_text(s, x, y, f, bad && bad[i] ? wrong_ink : ink, one);
    }
}

static void draw(void)
{
    const t48_theme *th = t48_theme_now();
    char b[160];
    int lamp = 0;
    if (fd >= 0) lamp = n_wrong || n_lost ? T48_UI_STOP : n_back ? T48_UI_GO : T48_UI_LIT;
    t48_ui_clear(s, th->bg);
    t48_ui_header(s, "Serial loopback", t48_has_touch(), lamp);

    if (fd < 0) {
        const char *why = status[0] ? status : "Plug in a USB serial adapter with TX joined to RX";
        t48_text_centre(s, s->w / 2, 200, &t48_font_normal, th->text, why);
        if (status[0] && t48_ports_ok()) t48_text_centre(s, s->w / 2, 240, &t48_font_small, th->dim, "Opens the next adapter plugged in");
        t48_text_centre(s, s->w / 2, 450, &t48_font_small, th->dim, t48_ports_ok() ? "OK: open again   X: close" : "X: close");
        t48_damage_all();
        return;
    }

    snprintf(b, sizeof b, "%s   %s   %04x:%04x   %s", port.name, port.product[0] ? port.product : "(no name)", port.vid, port.pid,
             port.driver);
    t48_text_fit(s, 24, 64, 600, &t48_font_normal, th->text, b);
    snprintf(b, sizeof b, "%d 8N1", speed);
    t48_text_right(s, s->w - 24, 64, &t48_font_normal, th->dim, b);

    t48_ui_panel(s, 16, 100, s->w - 32, 120);
    t48_text(s, 32, 110, &t48_font_small, th->dim, "Sent");
    line(32, 145, s->w - 64, sent, NULL, th->text, th->text);
    t48_ui_panel(s, 16, 232, s->w - 32, 120);
    t48_text(s, 32, 242, &t48_font_small, th->dim, "Back");
    line(32, 277, s->w - 64, back, back_bad, th->text, th->bad);

    int x = 24;
    snprintf(b, sizeof b, "Sent %lu     Back %lu     ", n_sent, n_back);
    x = t48_text(s, x, 372, &t48_font_normal, th->text, b);
    snprintf(b, sizeof b, "Wrong %lu     ", n_wrong);
    x = t48_text(s, x, 372, &t48_font_normal, n_wrong ? th->bad : th->text, b);
    snprintf(b, sizeof b, "Lost %lu     ", n_lost);
    x = t48_text(s, x, 372, &t48_font_normal, n_lost ? th->bad : th->text, b);
    snprintf(b, sizeof b, "Waiting %d", p_count);
    t48_text(s, x, 372, &t48_font_normal, th->text, b);
    if (status[0]) t48_text(s, 24, 404, &t48_font_small, th->dim, status);
    t48_text_centre(s, s->w / 2, 450, &t48_font_small, th->dim, "0 to 9, * and #: send   OK: send 0 to 9   X: close");
    t48_damage_all();
}

/* ---------- the port ---------- */

static void close_port(const char *why)
{
    if (fd < 0) return;
    t48_unwatch_fd(fd);
    close(fd);
    fd = -1;
    t48_timer(TICK, 0, 0);
    fprintf(stderr, "loopback: closed %s: %s\n", port.name, why);
    snprintf(status, sizeof status, "%s: %s", port.name, why);
}

static speed_t baud(void)
{
    int want = atoi(t48_setting("speed", "9600"));
    for (size_t i = 0; i < sizeof speeds / sizeof speeds[0]; i++)
        if (speeds[i].baud == want) { speed = want; return speeds[i].b; }
    speed = 9600;
    return B9600;
}

static void open_port(const t48_port *p)
{
    struct termios t;
    port_id = p->id;
    port = *p;
    fd = t48_port_open(p->id);
    if (fd < 0) {
        fprintf(stderr, "loopback: open %s failed: %s\n", p->name, strerror(errno));
        snprintf(status, sizeof status, "Could not open %s: %s", p->name, strerror(errno));
        return;
    }
    speed_t b = baud();
    if (tcgetattr(fd, &t) == 0) {
        cfsetispeed(&t, b);
        cfsetospeed(&t, b);
        tcsetattr(fd, TCSANOW, &t);
    }
    t48_watch_fd(fd, FD_ID);
    t48_timer(TICK, 250, 1);
    reset_counts();
    status[0] = 0;
    fprintf(stderr, "loopback: opened %s %04x:%04x at %d\n", p->name, p->vid, p->pid, speed);
}

/* open the first adapter there is, if none is open */
static void find_port(void)
{
    const t48_port *p;
    if (fd >= 0 || !t48_ports_ok()) return;
    int n = t48_ports(&p);
    if (n > 0) open_port(&p[0]);
}

static void send_bytes(const char *str)
{
    size_t n = strlen(str);
    if (fd < 0) return;
    if (write(fd, str, n) != (ssize_t)n) {
        snprintf(status, sizeof status, "Could not send: %s", strerror(errno));
        return;
    }
    long long now = t48_now_ms();
    for (size_t i = 0; i < n; i++) {
        keep(sent, NULL, str[i], 0);
        n_sent++;
        if (p_count < PENDING) {
            int at = (p_head + p_count) % PENDING;
            pending[at].c = str[i];
            pending[at].at = now;
            p_count++;
        }
    }
    fprintf(stderr, "loopback: sent \"%s\"\n", str);
}

static void tally(void)
{
    fprintf(stderr, "loopback: sent %lu, back %lu, wrong %lu, lost %lu\n", n_sent, n_back, n_wrong, n_lost);
}

static void readable(void)
{
    char b[256];
    ssize_t k = read(fd, b, sizeof b);
    if (k <= 0) {
        if (k < 0 && (errno == EAGAIN || errno == EINTR)) return;
        /* a hangup: the adapter was taken out, before the shell has noticed */
        close_port(k == 0 || errno == EIO ? "taken out" : strerror(errno));
        port_id = -1;
        return;
    }
    for (ssize_t i = 0; i < k; i++) {
        /* the next byte back should be the oldest one still waiting */
        int wrong = !p_count || pending[p_head].c != b[i];
        if (p_count) { p_head = (p_head + 1) % PENDING; p_count--; }
        if (wrong) n_wrong++; else n_back++;
        keep(back, back_bad, b[i] >= 32 && b[i] < 127 ? b[i] : '.', wrong);
    }
    tally();
}

/* bytes sent more than a second ago and not back */
static void look_for_lost(void)
{
    long long now = t48_now_ms();
    int was = p_count;
    while (p_count && now - pending[p_head].at >= LOST_MS) {
        p_head = (p_head + 1) % PENDING;
        p_count--;
        n_lost++;
    }
    if (p_count != was) { tally(); draw(); }
}

static void port_event(const t48_event *ev)
{
    if (!ev->state && ev->id == port_id) {
        close_port("taken out");
        port_id = -1;
    }
    if (ev->state && fd < 0) find_port();
}

/* ---------- keys ---------- */

static void key(int code)
{
    char one[2] = {(char)code, 0};
    if ((code >= '0' && code <= '9') || code == T48_KEY_STAR || code == T48_KEY_HASH) send_bytes(one);
    else if (code == T48_KEY_OK && fd >= 0) send_bytes("0123456789");
    else if (code == T48_KEY_OK) { port_id = -1; find_port(); }
    else return;
    draw();
}

int main(void)
{
    t48_event ev;

    if (t48_app_init() < 0) return 1;
    s = t48_screen();
    fprintf(stderr, "loopback: started, %s\n", t48_ports_ok() ? "serial ports" : "no serial ports");
    if (!t48_ports_ok()) snprintf(status, sizeof status, "This phone's software has no serial ports for apps");
    find_port();
    draw();
    while (t48_poll(&ev, -1) >= 0) {
        switch (ev.type) {
        case T48_EV_KEY:
            if (!ev.state) break;
            if (ev.key == T48_KEY_BACK) return 0;
            key(ev.key);
            break;
        case T48_EV_TOUCH:
            /* the header's way back */
            if (ev.state == T48_TOUCH_DOWN && ev.y < t48_ui_head_h() && ev.x < 130) return 0;
            break;
        case T48_EV_PORT:
            port_event(&ev);
            draw();
            break;
        case T48_EV_FD:
            if (fd >= 0) readable();
            draw();
            break;
        case T48_EV_TIMER:
            if (ev.id == TICK) look_for_lost();
            break;
        case T48_EV_PAUSE:
            t48_paused();
            break;
        case T48_EV_RESUME:
            /* frozen while away: what was waiting is not lost, just not looked for */
            p_count = 0;
            draw();
            break;
        case T48_EV_THEME:
            draw();
            break;
        case T48_EV_QUIT:
            return 0;
        }
    }
    return 0;
}
