#include "qp.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <stdio.h>
#include <glob.h>
#define ON(p, c) ((p)->down[(c) / 8] >> ((c) % 8) & 1)

static void put(int fd, int type, int code, int val) {
    struct input_event e[2] = {{.type = type, .code = code, .value = val}, {.type = EV_SYN}};
    if (write(fd, e, sizeof e) < 0) {
    }
}

int pad_open(qp_pad *p, const char *dev) {
    int hold = p->hold_ms;
    p->fd = open(dev, O_RDWR | O_CLOEXEC | O_NONBLOCK);
    p->grabbed = p->armed = 0;
    p->hold_ms = hold ? hold : 400;
    memset(p->down, 0, 96);
    if (p->fd < 0)
        return -errno;
    ioctl(p->fd, EVIOCGKEY(96), p->down);
    return 0;
}

int pad_combo(qp_pad *p, const qp_hw *h, const char *text) {
    char b[96];
    strncpy(b, text, 95);
    b[95] = 0;
    int c[QP_KEYS], n = 0;
    for (char *t = strtok(b, "+ "); t; t = strtok(0, "+ ")) {
        int k = 0;
        if (*t >= '0' && *t <= '9')
            k = atoi(t);
        else
            for (int i = 0; i < QB_N; i++)
                if (!strcasecmp(t, qb_name[i]))
                    k = h->code[i];
        if (k <= 0 || k >= KEY_MAX || n == QP_KEYS)
            return -EINVAL;
        for (int i = 0; i < n; i++)
            if (c[i] == k)
                return -EINVAL;
        c[n++] = k;
    }
    if (!n)
        return -EINVAL;
    memcpy(p->combo, c, sizeof c);
    p->n = n;
    return 0;
}

/* only the combo, nothing else: Select + X + another button stays the game's own shortcut */
static int held(qp_pad *p) {
    int all = 1, n = 0;
    for (int i = 0; i < p->n; i++)
        all &= ON(p, p->combo[i]);
    for (int i = 0; i < 96; i++)
        n += __builtin_popcount(p->down[i]);
    return all && n == p->n;
}

static int feed(qp_pad *p) {
    struct input_event e[16];
    ssize_t r;
    while ((r = read(p->fd, e, sizeof e)) > 0)
        for (size_t i = 0; i < r / sizeof *e; i++) {
            if (e[i].type == EV_SYN && e[i].code == SYN_DROPPED)
                ioctl(p->fd, EVIOCGKEY(96), p->down);
            if (e[i].type == EV_KEY && e[i].code < 768) {
                if (e[i].value)
                    p->down[e[i].code / 8] |= 1 << e[i].code % 8;
                else
                    p->down[e[i].code / 8] &= ~(1 << e[i].code % 8);
            }
        }
    return r < 0 && errno != EAGAIN ? -errno : 0;
}

int pad_wait(qp_pad *p, int timeout) {
    if (!p->armed && feed(p) >= 0)
        ioctl(p->fd, EVIOCGKEY(96),
              p->down); /* a release seen by somebody else only (they had grabbed the pad) must not block the combo */
    int64_t end = timeout < 0 ? 0 : now_us() + timeout * 1000LL;
    for (;;) {
        int64_t n = now_us();
        int w = -1;
        if (held(p)) {
            if (!p->armed) {
                p->armed = 1;
                p->since = n;
            }
            int64_t left = p->since + p->hold_ms * 1000LL - n;
            if (left <= 0 && p->armed == 1) {
                p->armed = 2;
                return 1;
            }
            if (p->armed == 1)
                w = left / 1000 + 1;
        } else
            p->armed = 0;
        if (end) {
            int e = (end - n) / 1000;
            if (e <= 0)
                return 0;
            if (w < 0 || e < w)
                w = e;
        }
        struct pollfd f = {p->fd, POLLIN, 0};
        if (poll(&f, 1, w) < 0 && errno != EINTR)
            return -errno;
        if (f.revents & (POLLERR | POLLHUP))
            return -ENODEV;
        int r = feed(p);
        if (r < 0)
            return r;
    }
}

int pad_take(
    qp_pad *p,
    int undo) { /* the game must not think the combo is still held: tell it the buttons went up, then take the pad */
    uint8_t k[96] = {0};
    ioctl(p->fd, EVIOCGKEY(96), k);
    for (int c = 0; c < 768; c++)
        if (k[c / 8] >> (c % 8) & 1)
            put(p->fd, EV_KEY, c, 0);
    /* only when it really is down: opened by a menu or an app instead, one more press would ask for the panel again */
    if (undo > 0 && k[undo / 8] >> (undo % 8) & 1) {
        usleep(30000);
        put(p->fd, EV_KEY, undo, 1);
        usleep(40000);
        put(p->fd, EV_KEY, undo, 0);
    }
    if (ioctl(p->fd, EVIOCGRAB, 1))
        return -errno;
    p->grabbed = 1;
    feed(p);
    return 0;
}

int pad_give(qp_pad *p) {
    if (!p->grabbed)
        return 0;
    uint8_t k[96]; /* wait for the closing button to come up, so the game never sees it */
    for (int i = 0; i < 100; i++) {
        int any = 0;
        memset(k, 0, 96);
        ioctl(p->fd, EVIOCGKEY(96), k);
        for (int j = 0; j < 96; j++)
            any |= k[j];
        if (!any)
            break;
        usleep(10000);
    }
    p->grabbed = 0;
    p->armed = 0;
    int r = ioctl(p->fd, EVIOCGRAB, 0) ? -errno : 0;
    feed(p);
    memset(p->down, 0, 96);
    ioctl(p->fd, EVIOCGKEY(96), p->down);
    return r;
}

int pad_next(qp_pad *p, int timeout, int *code, int *val) {
    int64_t end = now_us() + timeout * 1000LL;
    for (;;) {
        struct input_event e;
        while (read(p->fd, &e, sizeof e) == sizeof e)
            if (e.type == EV_KEY) {
                *code = e.code;
                *val = e.value;
                return 1;
            }
        int w = (end - now_us()) / 1000;
        if (w <= 0)
            return 0;
        struct pollfd f = {p->fd, POLLIN, 0};
        poll(&f, 1, w);
        if (f.revents & (POLLERR | POLLHUP))
            return -ENODEV;
    }
}

/* press buttons for the running game (RetroArch's own Select shortcuts need no setting changed) */
int pad_send(const char *dev, const int *c, int n, int ms) {
    int f = open(dev, O_RDWR | O_CLOEXEC);
    if (f < 0)
        return -errno;
    for (int i = 0; i < n; i++) {
        put(f, EV_KEY, c[i], 1);
        usleep(40000);
    }
    usleep(ms * 1000);
    for (int i = n; i--;) {
        put(f, EV_KEY, c[i], 0);
        usleep(20000);
    }
    close(f);
    return 0;
}

/* text for the running game, as if typed on a US keyboard. PortMaster's button helper already is a keyboard the game
 * listens to; without one a keyboard is made for the moment */
static int kb_there(void) {
    glob_t g;
    int fd = -1;
    if (glob("/dev/input/event*", 0, 0, &g))
        return -1;
    for (size_t i = 0; i < g.gl_pathc && fd < 0; i++) {
        uint8_t k[96] = {0};
        int f = open(g.gl_pathv[i], O_RDWR | O_CLOEXEC | O_NONBLOCK), ok = f >= 0 && ioctl(f, EVIOCGBIT(EV_KEY, 96), k) > 0;
        for (int c = KEY_1; ok && c <= KEY_SPACE; c++)
            if (c != KEY_LEFTCTRL && c != KEY_LEFTALT && c != KEY_KPASTERISK && c != KEY_RIGHTSHIFT)
                ok = k[c / 8] >> (c % 8) & 1;
        if (ok)
            fd = f;
        else if (f >= 0)
            close(f);
    }
    globfree(&g);
    return fd;
}

int pad_type(const char *s) {
    static const char *const rows[] = {"1234567890-=\b", "qwertyuiop[]\n", "asdfghjkl;'`", "\\zxcvbnm,./"},
                             *const up[] = {"!@#$%^&*()_+", "QWERTYUIOP{}", "ASDFGHJKL:\"~", "|ZXCVBNM<>?"};
    static const int first[] = {KEY_1, KEY_Q, KEY_A, KEY_BACKSLASH};
    int own = 0, fd = kb_there();
    if (fd < 0) {
        fd = open("/dev/uinput", O_WRONLY | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0)
            return -errno;
        struct uinput_user_dev u = {.name = "Quick Panel keyboard", .id = {BUS_USB, 0x1209, 0x5150, 1}};
        ioctl(fd, UI_SET_EVBIT, EV_KEY);
        for (int c = KEY_ESC; c <= KEY_F10; c++)
            ioctl(fd, UI_SET_KEYBIT, c);
        if (write(fd, &u, sizeof u) != sizeof u || ioctl(fd, UI_DEV_CREATE)) {
            close(fd);
            return -EIO;
        }
        own = 1;
        usleep(1500000); /* the game has to notice it first */
    }
    for (; *s; s++) {
        int code = *s == ' ' ? KEY_SPACE : 0, shift = 0;
        for (int r = 0; r < 4 && !code; r++) {
            const char *a = strchr(rows[r], *s), *b = strchr(up[r], *s);
            if (a)
                code = first[r] + (a - rows[r]);
            else if (b)
                code = first[r] + (b - up[r]), shift = 1;
        }
        if (!code)
            continue;
        if (shift)
            put(fd, EV_KEY, KEY_LEFTSHIFT, 1), usleep(25000);
        put(fd, EV_KEY, code, 1);
        usleep(45000); /* a slow game looks at the keys once a frame */
        put(fd, EV_KEY, code, 0);
        if (shift)
            usleep(15000), put(fd, EV_KEY, KEY_LEFTSHIFT, 0);
        usleep(45000);
    }
    if (own) {
        usleep(300000);
        ioctl(fd, UI_DEV_DESTROY);
    }
    close(fd);
    return 0;
}

int pad_bits(int fd, uint8_t *k) {
    return ioctl(fd, EVIOCGBIT(EV_KEY, 96), k);
}

/* one event without waiting: 1 = got it. Sticks and hats come through as they are; main.c makes sense of them. */
int pad_event(qp_pad *p, int *type, int *code, int *val) {
    struct input_event e;
    while (read(p->fd, &e, sizeof e) == sizeof e) {
        if (e.type == EV_KEY && e.code < 768) {
            if (e.value)
                p->down[e.code / 8] |= 1 << e.code % 8;
            else
                p->down[e.code / 8] &= ~(1 << e.code % 8);
        }
        if (e.type == EV_KEY || e.type == EV_ABS) {
            *type = e.type;
            *code = e.code;
            *val = e.value;
            return 1;
        }
    }
    return errno == EAGAIN || errno == EINTR ? 0 : -errno;
}

int pad_abs(qp_pad *p, int axis, int *lo, int *mid, int *hi) {
    struct input_absinfo a;
    if (ioctl(p->fd, EVIOCGABS(axis), &a) || a.maximum <= a.minimum)
        return -1;
    *lo = a.minimum;
    *hi = a.maximum;
    *mid = a.minimum < 0 ? 0 : (a.minimum + a.maximum) / 2;
    return 0;
}
