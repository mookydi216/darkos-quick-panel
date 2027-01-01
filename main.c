/* qp daemon                the service: waits for the buttons, shows the panel, the numbers over a game, and does auto
 * power qp ACTION ...            one action, one JSON line (the Homelab Retro app can use it too) qp page ID | set ID
 * LINE VALUE    what the panel itself asks, see page.c qp fps [ms]              frame rate of whatever is on the screen
 * qp shot FILE SECONDS PAGE   test: opens the panel for some seconds and writes its picture (ppm) */
#include "conf.h"
#include "ui.h"
#include "clip.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/prctl.h>
#include <glob.h>
#include <grp.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <linux/input.h>
#define CAT(o, ...) snprintf(o, sizeof o, __VA_ARGS__)
#ifndef IDLE_S
#define IDLE_S 300
#endif
#define FROZEN "/dev/shm/quickpanel.frozen"
static qp_hw H;
static qp_screen S;
static qp_pad P;
static qp_surf big[2], small_[2];
static int bi, si, LW, LH, up_, hud_up;
static uint32_t *pan, *hudpx;
#define DOFILE "/dev/shm/quickpanel.do"
#define OPENED "/dev/shm/quickpanel.open"
static volatile sig_atomic_t bye, asked;
static int dark, was_bright, paused_pid;
static int till_done; /* the screen is off until downloads are done */
static pid_t no_sleep;
static void done_start(void);
static void done_stop(void);
static char after[200];
static int64_t after_at;

static struct {
    int donethen, hudpos, hudsize, huddark, hudg, hudc, hudr, hudn, hudb, hudt;
    int hud, autop, lock, fps, tear, tdp, tdpw, night, pause, hold, colour, remind, text, turn, swap, lowbat, clip;
    qp_want want;
    char combo[64];
} K;

static time_t conf_seen; /* the settings may be changed by the Homelab Retro app too */

/* --- questions to page.c or a plugin, each its own small program so nothing here ever waits --- */
typedef struct {
    pid_t pid;
    int fd, set;
    char page[96], id[96], buf[16384];
    size_t n;
    int64_t t;
} job;

static job J[8];

static struct {
    int on;
    char page[96], id[96], val[16];
} late;

static void as_player(void) {
    struct passwd *u = getpwnam("ark");
    if (!u)
        return;
    initgroups("ark", u->pw_gid);
    if (setgid(u->pw_gid) || setuid(u->pw_uid))
        _exit(126);
    char r[64];
    CAT(r, "/run/user/%d", (int)u->pw_uid);
    setenv("HOME", u->pw_dir, 1);
    setenv("USER", "ark", 1);
    setenv("XDG_RUNTIME_DIR", r, 1);
}

/* what a line says while it is being done; the program doing it may say more, see jobs() */
static const char *doing(const char *id) {
    static const char *const W[][2] = {
        {"up:", "Connecting…"},      {"new:", "Connecting…"},    {"on:", "Connecting…"}, {"reconnect", "Connecting…"},
        {"drop:", "Disconnecting…"}, {"off:", "Disconnecting…"}, {"scan", "Searching…"}, {"pair:", "Pairing…"}};
    for (unsigned i = 0; i < sizeof W / sizeof *W; i++)
        if (!strncmp(id, W[i][0], strlen(W[i][0])))
            return W[i][1];
    return "One moment…";
}

static void start(const char *page, const char *id, const char *val) {
    job *j = 0;
    for (int i = 0; i < 8; i++) {
        if (!J[i].pid) {
            if (!j)
                j = &J[i];
            continue;
        }
        if (!strcmp(J[i].page, page) && J[i].set == (id != 0) && (!id || !strcmp(J[i].id, id))) {
            if (id) {
                late.on = 1;
                CAT(late.page, "%s", page);
                CAT(late.id, "%s", id);
                CAT(late.val, "%s", val);
            }
            return;
        }
    }
    if (!j) {
        if (id)
            ui_say("Still busy, try again");
        return;
    }
    int p[2];
    if (pipe2(p, O_CLOEXEC))
        return;
    pid_t k = fork();
    if (!k) {
        setpgid(0, 0);
        dup2(p[1], 1);
        int z = open("/dev/null", O_RDWR);
        dup2(z, 0);
        dup2(z, 2);
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        const char *verb = id ? "set" : "page";
        if (!strncmp(page, "p:", 2) || !strncmp(page, "homelab", 7)) {
            char nm[64], run[200];
            const char *sub = "";
            if (*page == 'h') {
                strcpy(nm, "_homelab");
                const char *s = strchr(page, '/');
                if (s)
                    sub = s + 1;
            } else {
                CAT(nm, "%s", page + 2);
                char *s = strchr(nm, '/');
                if (s) {
                    *s = 0;
                    sub = strchr(page, '/') + 1;
                }
            }
            if (strchr(nm, '/') || strstr(nm, ".."))
                _exit(1);
            CAT(run, PLUGINS "/%s/run", nm);
            as_player();
            char d[200];
            CAT(d, PLUGINS "/%s", nm);
            if (chdir(d))
                _exit(1);
            setenv("QP", QPDIR "/qp", 1);
            setenv("QP_PAGE", sub, 1);
            if (id)
                setenv("QP_VALUE", val, 1);
            execl(run, run, verb, sub, id ? id : "", id ? val : "", (char *)0);
            _exit(127);
        }
        const char *self = QPDIR "/qp";
        char exe[200];
        ssize_t n = readlink("/proc/self/exe", exe, 199);
        if (n > 0) {
            exe[n] = 0;
            self = exe;
        }
        if (id && strlen(val) > 3) {
            setenv("QP_VALUE", val, 1);
            val = "";
        }
        execl(self, self, verb, page, id ? id : (char *)0, val, (char *)0);
        _exit(127);
    }
    close(p[1]);
    if (k < 0) {
        close(p[0]);
        return;
    }
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    j->pid = k;
    j->fd = p[0];
    j->set = id != 0;
    CAT(j->page, "%s", page);
    CAT(j->id, "%s", id ? id : "");
    j->n = 0;
    if (id)
        ui_busy(page, id, doing(id));
    j->t = now_us();
}

static int home;
static int64_t looked; /* home: 0 no Homelab, 1 one seen on this Wi-Fi, 2 connected to one */

static void c_ask(const char *p) {
    start(p, 0, 0);
}

static void c_set(const char *p, const char *i, const char *v) {
    start(p, i, v);
}

static const struct {
    const char *key;
    int none, *to;
} SET[] = {{"hud", 0, &K.hud},
           {"donethen", 0, &K.donethen},
           {"hudpos", 0, &K.hudpos},
           {"hudsize", 1, &K.hudsize},
           {"huddark", 1, &K.huddark},
           {"hudg", 1, &K.hudg},
           {"hudc", 1, &K.hudc},
           {"hudr", 1, &K.hudr},
           {"hudn", 1, &K.hudn},
           {"hudb", 1, &K.hudb},
           {"hudt", 1, &K.hudt},
           {"auto", 0, &K.autop},
           {"lock", -1, &K.lock},
           {"fps", 60, &K.fps},
           {"cpu", 3, &K.want.cpu},
           {"cpuman", 0, &K.want.cpuman},
           {"cpuclk", 0, &K.want.cpuclk},
           {"gpuman", 0, &K.want.gpuman},
           {"gpu", 5, &K.want.gpu},
           {"over", 0, &K.want.over},
           {"tear", 0, &K.tear},
           {"tdp", 0, &K.tdp},
           {"tdpw", 3, &K.tdpw},
           {"night", 0, &K.night},
           {"pause", 0, &K.pause},
           {"hold", 0, &K.hold},
           {"accent", 0, &K.colour},
           {"remind", 0, &K.remind},
           {"lowbat", 1, &K.lowbat},
           {"clip", 0, &K.clip},
           {"text", 0, &K.text},
           {"turn", 0, &K.turn},
           {"swap", 0, &K.swap}};

static time_t conf_time(void) {
    struct stat st;
    return stat(CONF, &st) ? 0 : st.st_mtime;
}

/* the highlight colour had another name and no "from the theme" before 2026-12-24 */
static void old_conf(void) {
    char b[8], n[8];
    old_rate(CONF);
    if (conf_get(CONF, "colour", b, sizeof b))
        return;
    CAT(n, "%d", atoi(b) + 1);
    if (atoi(b) > 0 && conf_get(CONF, "accent", b, sizeof b))
        conf_put(CONF, "accent", n);
    conf_put(CONF, "colour", 0);
}

static void load_conf(void) {
    char nm[128] = "", gf[400] = "", b[32];
    int pid, ra;
    if (now_playing(nm, sizeof nm, &pid, &ra))
        game_conf(nm, gf, sizeof gf);
    if (*gf)
        old_rate(gf);
    for (unsigned i = 0; i < sizeof SET / sizeof *SET; i++) {
        *SET[i].to = SET[i].none;
        if ((*gf && !conf_get(gf, SET[i].key, b, sizeof b)) || !conf_get(CONF, SET[i].key, b, sizeof b))
            *SET[i].to = atoi(b);
    }
    if (K.lock < 0)
        K.lock = K.autop; /* auto power needs something to hold, unless the limit was switched off */
    K.fps = K.fps < FPS_MIN || K.fps > 60 ? 60 : K.fps;
    if (conf_get(CONF, "combo", K.combo, sizeof K.combo) || pad_combo(&P, &H, K.combo)) {
        strcpy(K.combo, COMBO);
        pad_combo(&P, &H, K.combo);
    }
    conf_get(CONF, "theme", b, sizeof b);
    ui_look(b, K.colour, K.text);
    P.hold_ms = K.hold > 0 ? 200 * (K.hold > 3 ? 3 : K.hold) : 50;
    if (P.n < 2 && P.hold_ms < 400)
        P.hold_ms = 400;
    conf_seen = conf_time();
} /* a normal press of both lasts about 130 ms */

/* --- frame rate, measured beside everything else, only while someone wants it --- */
static volatile float fps_now = -1;
static volatile int fps_want;
static volatile int fps_n;
static volatile int fps_busy;

static void *fps_main(void *x) {
    (void)x;
    for (;;) {
        fps_busy = 1;
        __sync_synchronize();
        if (!fps_want || scr_halt) {
            fps_busy = 0;
            fps_now = -1;
            usleep(300000);
            continue;
        }
        float f = 0, w = 0;
        int r = scr_fps(&S, 0, 1000, &f, &w);
        fps_busy = 0;
        fps_now = r ? -1 : f;
        fps_n++;
        if (r)
            usleep(100000);
    }
    return 0;
}

/* --- numbers for the overlay --- */
static long bat_ma, bat_mv;
static float ema;

static long temp_of(const char *want) {
    glob_t g;
    long r = 0;
    if (glob("/sys/class/thermal/thermal_zone*/type", 0, 0, &g))
        return 0;
    for (size_t i = 0; i < g.gl_pathc; i++) {
        char b[48], p[120];
        rd(g.gl_pathv[i], b, sizeof b);
        if (strcasestr(b, want) || (!r && !strcmp(want, "cpu") && (strstr(b, "soc") || strstr(b, "package")))) {
            CAT(p, "%.*s/temp", (int)(strrchr(g.gl_pathv[i], '/') - g.gl_pathv[i]), g.gl_pathv[i]);
            long t = rdl(p, 0);
            if (t > 1000)
                t /= 1000;
            if (t > r)
                r = t;
        }
    }
    globfree(&g);
    return r;
}

static int cpu_use(int *core, int *n_core) {
    static long lb[9], lt[9];
    static int use[9], n;
    static int64_t at;
    if (now_us() - at > 400000) { /* two that ask at once get the same answer */
        at = now_us();
        char b[256];
        FILE *f = fopen("/proc/stat", "re");
        n = 0;
        while (f && n < 9 && fgets(b, sizeof b, f) && !strncmp(b, "cpu", 3)) {
            long v[8] = {0}, t = 0;
            sscanf(strchr(b, ' ') ? strchr(b, ' ') : "", "%ld %ld %ld %ld %ld %ld %ld %ld", v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7);
            for (int i = 0; i < 8; i++)
                t += v[i];
            long busy = t - v[3] - v[4];
            use[n] = t > lt[n] ? 100 * (busy - lb[n]) / (t - lt[n]) : 0;
            lb[n] = busy;
            lt[n++] = t;
        }
        if (f)
            fclose(f);
    }
    *n_core = n > 1 ? n - 1 : 0;
    memcpy(core, use + 1, sizeof(int) * *n_core);
    return use[0];
}

static int gpu_use(void) {
    char p[240], b[64];
    if (!H.gpu.dir[0])
        return -1;
    CAT(p, "%s/load", H.gpu.dir);
    if (rd(p, b, sizeof b) > 0)
        return atoi(b);
    CAT(p, "%s/device/utilisation", H.gpu.dir);
    return rdl(p, -1);
}

static long khz(const qp_freq *f, int cpu) {
    char p[240];
    CAT(p, "%s/%scur_freq", f->dir, cpu ? "scaling_" : "");
    return rdl(p, 0) / (cpu ? 1000 : 1000000);
}

static ui_stats HS;
static float down_kb = -1;
static int down_bars;
static int64_t play_from;

/* once a second, also while only the frame rate shows, so the picture of the last minute is ready */
static void hud_second(void) {
    static long was;
    static int64_t at;
    static int n;
    char p[120];
    int64_t t = now_us();
    if (HS.n_hist < 60)
        HS.hist[HS.n_hist++] = fps_now;
    else {
        memmove(HS.hist, HS.hist + 1, sizeof HS.hist - sizeof *HS.hist);
        HS.hist[59] = fps_now;
    }
    if (K.hud < 3 || !K.hudn)
        return;
    CAT(p, "/sys/class/net/%s/statistics/rx_bytes", H.iface);
    long b = H.iface[0] ? rdl(p, -1) : -1;
    if (b >= 0 && at && b >= was && t > at)
        down_kb = (b - was) / 1.024f / ((t - at) / 1000.f);
    was = b;
    at = t;
    if (!(n++ % 5)) {
        down_bars = wifi_bars(&H);
        if (!down_bars)
            down_kb = -1;
    }
}

static const ui_stats *hud_now(int l) {
    char p[240];
    HS.show = K.hudg * HUD_GRAPH | K.hudc * HUD_CORES | K.hudr * HUD_RAM | K.hudn * HUD_NET | K.hudb * HUD_BAT | K.hudt * HUD_TIME;
    HS.size = K.hudsize;
    HS.dark = K.huddark;
    HS.fps = fps_now;
    if (l < 2)
        return &HS;
    HS.cpu_c = temp_of("cpu");
    HS.gpu_c = temp_of("gpu");
    HS.cpu = cpu_use(HS.core, &HS.n_core);
    HS.cpu_mhz = H.n_cpu ? khz(&H.cpu[H.n_cpu - 1], 1) : 0;
    HS.gpu = H.gpu.dir[0] ? gpu_use() : -1;
    HS.gpu_mhz = H.gpu.dir[0] ? khz(&H.gpu, 0) : 0;
    long mt = 0, ma = 0;
    FILE *f = fopen("/proc/meminfo", "re");
    if (f) {
        while (fgets(p, sizeof p, f)) {
            sscanf(p, "MemTotal: %ld", &mt);
            sscanf(p, "MemAvailable: %ld", &ma);
        }
        fclose(f);
    }
    HS.ram = (mt - ma) / 1024;
    HS.ram_all = mt / 1024;
    HS.down = down_kb;
    HS.bars = down_bars;
    HS.bat = -1;
    HS.bat_left = 0;
    if (H.battery[0]) {
        HS.bat = bat_pct(&H, &HS.charging);
        HS.watt = bat_ma * bat_mv / 1000000.f;
        CAT(p, "%s/charge_full", H.battery);
        long full = rdl(p, 0);
        if (ema > 20 && full > 100000)
            HS.bat_left = (HS.charging ? 100 - HS.bat : HS.bat) / 100.f * (full / 1000.f) / ema * 60;
    }
    time_t w = time(0);
    struct tm *q = localtime(&w);
    HS.hour = q->tm_hour;
    HS.min = q->tm_min;
    HS.played = play_from ? (now_us() - play_from) / 60000000 : -1;
    return &HS;
}

static int bat_chg;
static void show_note(const char *t);
static void run_self(const char *a, const char *b, const char *c);
static void run_do(const char *what);

/* how much each game takes, for the page "Battery use": added up here, written now and then */
static struct {
    char name[128];
    int64_t at;
    double sec, mws;
} U;

static void used_write(void) {
    if (U.sec >= 1 && *U.name)
        used_add(U.name, lround(U.sec), lround(U.mws / 3600));
    U.sec = U.mws = 0;
}

static void used_tick(const char *game, long mw) {
    int64_t t = now_us();
    double s = U.at ? (t - U.at) / 1e6 : 0;
    U.at = t;
    if (strcmp(game, U.name)) {
        used_write();
        CAT(U.name, "%s", game);
        return;
    }
    if (bat_chg || mw < 100 || s > 20 || !*game) /* charging, or it slept in between */
        return;
    U.sec += s;
    U.mws += mw * s;
    if (U.sec >= 300)
        used_write();
}

static void battery_read(void) {
    char p[220];
    if (!H.battery[0])
        return;
    CAT(p, "%s/current_now", H.battery);
    bat_ma = labs(rdl(p, 0)) / 1000;
    CAT(p, "%s/voltage_now", H.battery);
    bat_mv = rdl(p, 0) / 1000;
    ema = ema ? ema * .9f + bat_ma * .1f : bat_ma;
    static int told = 100;
    static int was_c = -1, was_u = -1;
    long c = bat_keep(&H, &bat_chg);
    if (c != was_c || bat_chg != was_u) { /* every place on the screen changes together */
        if (bat_chg != was_u)
            ema = bat_ma;
        was_c = c;
        was_u = bat_chg;
        if (ui_is_open()) {
            start("status", 0, 0);
            if (!strcmp(ui_now(), "perf"))
                ui_reload();
        }
    }
    if (bat_chg)
        told = 100;
    else
        for (int i = 0; i < 3; i++) {
            int at[] = {20, 10, 5};
            if (c > 0 && c <= at[i] && told > at[i]) {
                told = at[i];
                char t[48];
                CAT(t, "Battery reached %d%%", at[i]);
                note_add(t, i ? "Save your game soon" : "");
                if (K.lowbat) {
                    long full, ma = ema;
                    char say[96];
                    CAT(p, "%s/charge_full", H.battery);
                    full = rdl(p, 0) / 1000;
                    long m = full > 100 && ma > 20 ? c * full * 60 / 100 / ma : 0;
                    if (m)
                        CAT(say, "Battery %ld%%, about %ld min left%s", c, m, i ? ". Save your game soon" : "");
                    else
                        CAT(say, "Battery %ld%%%s", c, i ? ". Save your game soon" : "");
                    show_note(say);
                }
            }
        }
}

/* --- auto power. The lock keeps the game from being faster than wanted; here the processor, the graphics chip and the
 * memory are lowered in turn, one step at a time, while the game keeps that speed. When it falls behind, the part that
 * was lowered last goes back and stays there for a while; without a clear culprit all of them go up. --- */
#define GOOD_S 5            /* seconds at full speed before the next step down */
#define BLAME_S 9           /* a drop within this time is the fault of the last step down */
#define REST_US 240000000LL /* then that part is left alone this long */

static struct {
    int at[QP_PARTS], top[QP_PARTS], floor_[QP_PARTS];
    int64_t floor_t[QP_PARTS];
    int good, bad, probe, turn, last, since;
    float natural;
    char game[128];
} A;

static int playing_ra;

/* --- power limit: the battery says how much the whole console uses; too much for a few seconds lowers one part, well
 * below it for a while gives one step back --- */
static struct {
    int cap[QP_PARTS], over, under, turn, rest, ready;
    int slow; /* clocks at the bottom and still too much: fewer pictures too, SLOWER[slow] at most */
    long told;
} PL;
static const int SLOWER[] = {60, 45, 40, 35, 30};
#define SLOW_N ((int)(sizeof SLOWER / sizeof *SLOWER))
static int lock_play; /* a game is on the screen that may have fewer pictures (no emulator) */

/* the most pictures a second right now, 0 = as many as it likes */
static int lock_rate(void) {
    int f = K.lock ? K.fps : 0;
    if (K.tdp && PL.slow && (!f || f > SLOWER[PL.slow]))
        f = SLOWER[PL.slow];
    return f;
}

static void lock_now(void) {
    lock_set(lock_play ? lock_rate() : 0, lock_play && K.tear);
}

/* for the panel's page: nothing is left to lower, and it still uses this much (0 = all is well) */
static void limit_tell(long mw) {
    if (mw == PL.told || (mw && PL.told && labs(mw - PL.told) < 100))
        return;
    PL.told = mw;
    unlink(LIMITFILE);
    int f = mw ? open(LIMITFILE, O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0644) : -1;
    if (f >= 0) {
        if (dprintf(f, "%ld %d\n", mw, lock_play ? lock_rate() : 0) < 0)
            unlink(LIMITFILE);
        close(f);
    }
}

static int heat_low(void);

static void set_power(void) {
    int autop = K.autop && *A.game, cap[QP_PARTS];
    power_extras(&H, K.want.over);
    fast_mark(&H, K.want.over);
    power_tops(&H, K.want.over, cap);
    if (K.tdp && !PL.ready) {
        memcpy(PL.cap, cap, sizeof cap);
        PL.ready = 1;
    }
    for (int i = 0; i < QP_PARTS; i++) {
        if (autop && A.at[i] < cap[i])
            cap[i] = A.at[i];
        if (K.tdp && PL.cap[i] < cap[i])
            cap[i] = PL.cap[i];
    }
    if (heat_low() || till_done) /* the very lowest: the menu may have it there already, so one step up would make it warmer */
        memset(cap, 0, sizeof cap);
    qp_want want = K.want;
    if (heat_low() || till_done)
        want.gpuman = want.cpuman = 0; /* speeds chosen by hand wait until it is cool */
    power_apply(&H, &want, autop || K.tdp || heat_low() || till_done ? cap : NULL);
}

static void limit_tick(long mw, int charging) {
    static const int step[] = TDP_STEPS;
    if (!K.tdp || charging || mw <= 0) {
        limit_tell(0);
        return;
    }
    int top[QP_PARTS], i = K.tdpw < 0 || K.tdpw > 6 ? 3 : K.tdpw;
    long most = step[i] * 100;
    power_tops(&H, K.want.over, top);
    if (!PL.ready)
        set_power();
    PL.over = mw > most ? PL.over + 1 : 0;
    PL.under = mw < most * 85 / 100 ? PL.under + 1 : 0;
    int d = PL.over >= 3 ? -1 : PL.under >= 15 + PL.rest ? 1 : 0;
    if (!d)
        return;
    if (d < 0 && PL.rest < 240)
        PL.rest += 15; /* it did not stay below it: wait longer before the next step up */
    PL.over = PL.under = 0;
    if (d > 0 && PL.slow) { /* the pictures come back first */
        PL.slow--;
        lock_now();
        limit_tell(0);
        return;
    }
    for (int n = 0; n < QP_PARTS; n++) {
        int k = PL.turn;
        PL.turn = (PL.turn + 1) % QP_PARTS;
        int to = PL.cap[k] + d;
        if (to < 0 || to > top[k])
            continue;
        PL.cap[k] = to;
        set_power();
        limit_tell(0);
        return;
    }
    if (d > 0)
        return;
    int was = lock_rate();
    while (lock_play && PL.slow < SLOW_N - 1) {
        PL.slow++;
        if (lock_rate() != was) {
            lock_now();
            return;
        }
    }
    limit_tell(mw);
}

static void auto_reset(const char *game) {
    memset(&A, 0, sizeof A);
    power_extras(&H, K.want.over);
    power_tops(&H, K.want.over, A.top);
    memcpy(A.at, A.top, sizeof A.at);
    A.last = -1;
    CAT(A.game, "%s", game);
}

static const char *const CAP[QP_PARTS] = {"cap", "gcap", "mcap"};

/* what this game needed last time: a good place to stop the next time it is played */
static void save_floor(void) {
    char f[400], v[16], own[8];
    if (!*A.game)
        return;
    game_conf(A.game, f, sizeof f);
    if (conf_get(f, "own", own, sizeof own))
        return;
    for (int i = 0; i < QP_PARTS; i++) {
        CAT(v, "%d", A.at[i]);
        conf_put(f, CAP[i], v);
    }
}

static int raise_part(int i, int by, int64_t now) {
    if (A.at[i] >= A.top[i])
        return 0;
    A.at[i] = A.at[i] + by > A.top[i] ? A.top[i] : A.at[i] + by;
    A.floor_[i] = A.at[i];
    A.floor_t[i] = now;
    return 1;
}

static void lower_next(int64_t now) {
    for (int n = 0; n < QP_PARTS; n++) {
        int i = A.turn;
        A.turn = (A.turn + 1) % QP_PARTS;
        if (now - A.floor_t[i] > REST_US)
            A.floor_[i] = 0;
        if (A.at[i] > 0 && A.at[i] - 1 >= A.floor_[i]) {
            A.at[i]--;
            A.last = i;
            A.since = 0;
            set_power();
            return;
        }
    }
}

/* once a second with the frame rate; 0 = this program does not say, then nothing is touched */
static void auto_tick(float fps) {
    if (!K.autop || !*A.game || A.top[0] + A.top[1] < 1 || fps < 8 || ui_is_open())
        return;
    int64_t now = now_us();
    if (A.probe < 4) { /* first: how fast is it with full power (a 50 Hz game never makes 60) */
        if (!A.probe && memcmp(A.at, A.top, sizeof A.at)) {
            memcpy(A.at, A.top, sizeof A.at);
            set_power();
        }
        if (++A.probe > 1 && fps > A.natural)
            A.natural = fps;
        return;
    }
    float limit_ = playing_ra || !lock_rate() ? 1000 : lock_rate(); /* an emulator with fewer pictures runs in slow motion */
    float want = A.natural < limit_ ? A.natural : limit_;
    A.since++;
    if (fps < want - 1.6f) {
        A.good = 0;
        if (++A.bad < 2)
            return;
        A.bad = 0;
        int far = fps < want * .88f ? 2 : 1, up = 0;
        if (A.last >= 0 && A.since <= BLAME_S)
            up = raise_part(A.last, 1, now);
        else
            for (int i = 0; i < QP_PARTS; i++)
                up |= raise_part(i, far, now);
        A.last = -1;
        if (up) {
            set_power();
            save_floor();
        }
        return;
    }
    A.bad = 0;
    int lowered = memcmp(A.at, A.top, sizeof A.at) != 0;
    if (fps > A.natural + 2 && lowered && A.natural < limit_ - 2) {
        A.probe = 0; /* faster than ever seen: that was a loading screen; look again at full power */
        A.good = 0;
        return;
    }
    if (fps > A.natural)
        A.natural = fps;
    if (++A.good >= GOOD_S) {
        A.good = 0;
        lower_next(now);
    }
}

static void power_now(void) {
    char nm[128] = "", f[400], b[16];
    int pid, ra = 0, play = now_playing(nm, sizeof nm, &pid, &ra);
    playing_ra = ra;
    lock_play = play && !ra;
    lock_now();
    if (!K.autop || !play)
        *A.game = 0;
    else if (strcmp(nm, A.game)) {
        auto_reset(nm);
        game_conf(nm, f, sizeof f);
        for (int i = 0; i < QP_PARTS; i++)
            if (!conf_get(f, CAP[i], b, sizeof b) && atoi(b) > 0) {
                A.floor_[i] = atoi(b) - 1;
                A.floor_t[i] = now_us();
            }
    }
    set_power();
}

/* --- heat. The kernel slows the chip down by itself (70 to 85 degrees here) and cuts the power at its last limit (115).
 * This comes in between, and only when the kernel's own brakes were not enough: first a warning, then overclocking goes
 * off, then the lowest speeds, and switching off properly only when nothing helped. One odd reading does nothing: each
 * step needs its time. --- */
#define HOT_SAY 83   /* a warning, after 20 s */
#define HOT_OVER 87  /* overclocking off, after 20 s */
#define HOT_SLOW 92  /* the lowest speeds, after 20 s, until it is below HOT_COOL */
#define HOT_COOL 75
#define HOT_OFF 98   /* after 90 s at the lowest speeds */
#define HOT_NOW 107  /* close to where the kernel cuts the power: after 10 s */
#define SAG_MV 3300  /* the battery cannot follow: overclocking off */

typedef struct {
    int say, over, slow, off, now, sag, said, slowed;
    int left; /* seconds until it switches off, 0 = no */
} heat;

enum { HEAT_NONE, HEAT_SAY, HEAT_OVER, HEAT_SLOW, HEAT_COOL, HEAT_OFF, HEAT_CANCEL, HEAT_DOWN, HEAT_SAG };

/* one reading each second; what to do now */
static int heat_step(heat *h, int t, int over, long mv, int charging) {
    if (t < 1 || t > 130) /* no sensor, or nonsense */
        return HEAT_NONE;
#define FOR(what, limit) (h->what = t >= (limit) ? h->what + 1 : 0)
    FOR(say, HOT_SAY), FOR(over, HOT_OVER), FOR(slow, HOT_SLOW), FOR(now, HOT_NOW);
    h->off = h->slowed && t >= HOT_OFF ? h->off + 1 : 0;
    h->sag = over && !charging && mv > 2500 && mv < SAG_MV ? h->sag + 1 : 0;
    if (h->left) {
        if (t < HOT_OFF - 3) {
            h->left = h->off = h->now = 0;
            return HEAT_CANCEL;
        }
        return --h->left ? HEAT_NONE : HEAT_DOWN;
    }
    if (h->now >= 10 || h->off >= 90) {
        h->left = h->now >= 10 ? 10 : 30;
        return HEAT_OFF;
    }
    if (h->slow >= 20 && !h->slowed) {
        h->slowed = h->said = 1;
        return HEAT_SLOW;
    }
    if (h->slowed && t < HOT_COOL) {
        h->slowed = 0;
        return HEAT_COOL;
    }
    if (over && h->over >= 20) {
        h->over = 0;
        h->said = 1;
        return HEAT_OVER;
    }
    if (h->sag >= 10) {
        h->sag = 0;
        return HEAT_SAG;
    }
    if (h->say >= 20 && !h->said) {
        h->said = 1;
        return HEAT_SAY;
    }
    if (t < HOT_COOL)
        h->said = 0;
    return HEAT_NONE;
}

static heat HT;
static void heat_open(void);
static void resume_game(void);

static void heat_file(int c, int stage, int over) {
    int f = open(HEATFILE ".new", O_CREAT | O_TRUNC | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (f < 0)
        return;
    int bad = dprintf(f, "%d %d %d %d\n", c, stage, HT.left, over) < 0;
    close(f);
    if (bad || rename(HEATFILE ".new", HEATFILE))
        unlink(HEATFILE ".new");
}

static int heat_low(void) { return HT.slowed; }

static void over_off(void) {
    over_off_all();
    load_conf();
    power_now();
    if (ui_is_open() && !strcmp(ui_now(), "perf"))
        ui_reload();
}

static void heat_tick(void) {
    char t[96];
    int c = temp_of("cpu"), g = temp_of("gpu");
    static int stage, had_over;
    struct stat st;
    char b[16];
    if (g > c)
        c = g;
    if (!stat(HEATFILE ".try", &st) && !st.st_uid && rd(HEATFILE ".try", b, sizeof b) > 0) /* to try it out, root only */
        c = atoi(b);
    static int64_t last;
    int64_t t_ = now_us();
    int secs = last ? (t_ - last) / 1000000 : 1, r = HEAT_NONE;
    if (secs < 1)
        return;
    last = secs > 5 ? t_ : last ? last + secs * 1000000LL : t_; /* after sleep it starts anew */
    for (int i = 0; i < secs && i < 5 && !r; i++)
        r = heat_step(&HT, c, K.want.over, bat_mv, bat_chg);
    if (r == HEAT_OVER || r == HEAT_SLOW)
        had_over = K.want.over;
    if (r == HEAT_SLOW || r == HEAT_OFF || r == HEAT_COOL || r == HEAT_CANCEL)
        stage = r;
    if (stage && (r || ui_is_open()))
        heat_file(c, stage, had_over);
    if (ui_is_open() && !strcmp(ui_now(), "heat"))
        ui_reload();
    switch (r) {
    case HEAT_SAY:
        CAT(t, "Getting hot: %d°%s", c, K.want.over ? ". Overclock goes off if it gets hotter" : ". Give it some air");
        show_note(t);
        break;
    case HEAT_OVER:
        CAT(t, "Too hot for overclock (%d°): it is off now", c);
        over_off();
        note_add("Overclock was turned off", "The console got too hot. You can turn it on again");
        show_note(t);
        break;
    case HEAT_SAG:
        over_off();
        note_add("Overclock was turned off", "The battery was too weak for it. Charge first");
        show_note("The battery is too weak for overclock: it is off now");
        break;
    case HEAT_SLOW:
        CAT(t, "Very hot (%d°): slower until it cools down", c);
        if (K.want.over)
            over_off();
        set_power();
        note_add("The console got very hot", "It ran slower for a while to cool down");
        show_note(t);
        heat_open();
        break;
    case HEAT_COOL:
        set_power();
        show_note("Cool again: back to normal speed");
        break;
    case HEAT_OFF:
        CAT(t, "DANGER: %d°. Switching off in %d seconds. Save now!", c, HT.left);
        show_note(t);
        heat_open();
        break;
    case HEAT_CANCEL:
        show_note("It cooled down: staying on");
        break;
    case HEAT_DOWN:
        note_add("Switched off because of heat", "It stayed too hot even at the lowest speed. Let it cool down before you go on");
        resume_game(); /* a stopped game could not save on its way out */
        sync();
        run_do("off");
        break;
    }
}

/* --- pictures: the panel is drawn upright in ordinary memory and turned while it is copied --- */
static void copy(const uint32_t *src, int sp, int w, int h, int X, int Y, qp_surf *d, int lw, int lh) {
    int dp = d->pitch / 4;
    for (int y = 0; y < h; y++) {
        int ly = Y + y;
        if (ly < 0 || ly >= lh)
            continue;
        int a = X < 0 ? -X : 0, b = X + w > lw ? lw - X : w;
        if (b <= a)
            continue;
        const uint32_t *s = src + y * sp;
        if (!H.rotate)
            memcpy(d->px + ly * dp + X + a, s + a, (b - a) * 4);
        else
            for (int x = a; x < b; x++) {
                int lx = X + x, px, py;
                if (H.rotate == 1) {
                    px = lh - 1 - ly;
                    py = lx;
                } else if (H.rotate == 2) {
                    px = lw - 1 - lx;
                    py = lh - 1 - ly;
                } else {
                    px = ly;
                    py = lw - 1 - lx;
                }
                d->px[py * dp + px] = s[x];
            }
    }
}

static void place(int lx, int ly, int w, int h, int *x, int *y) {
    if (H.rotate == 1) {
        *x = LH - ly - h;
        *y = lx;
    } else if (H.rotate == 2) {
        *x = LW - lx - w;
        *y = LH - ly - h;
    } else if (H.rotate == 3) {
        *x = ly;
        *y = LW - lx - w;
    } else {
        *x = lx;
        *y = ly;
    }
}

static void hud_draw(int *w, int *h) {
    const ui_stats *n = hud_now(K.hud);
    ui_hud_size(K.hud, n, w, h);
    ui_hud(hudpx, LW, K.hud, n, 0);
}

/* the chosen corner */
static void hud_at(int w, int h, int *x, int *y) {
    int off = 6 * LH / 480;
    *x = K.hudpos & 1 ? LW - w - off : off;
    *y = K.hudpos & 2 ? LH - h - off : off;
    if (w + 2 * off > LW)
        *x = 0;
    if (K.hud == 2 && *x > 0)
        *x = 0;
}

static char note_[96];
static int64_t note_end;
static void ready_layer(void);
static int lvl = -1; /* what the small pictures were made for */

static int show_hud(void) {
    if (S.fd < 0)
        return -1;
    ready_layer();
    if (!S.plane)
        return -1;
    int w, h, want;
    if (note_end) {
        ui_hud_size(0, &HS, &w, &h);
        ui_hud(hudpx, LW, 0, &HS, note_);
    } else
        hud_draw(&w, &h);
    want = w << 12 | h; /* made again when the size changes */
    if (lvl != want) {
        for (int i = 0; i < 2; i++) {
            surf_free(&S, &small_[i]);
            if (surf_make(&S, &small_[i], H.rotate & 1 ? h : w, H.rotate & 1 ? w : h))
                return -1;
        }
        lvl = want;
    }
    si ^= 1;
    copy(hudpx, LW, w, h, 0, 0, &small_[si], w, h);
    int x, y, lx = 8 * LH / 480, ly = lx;
    if (!note_end)
        hud_at(w, h, &lx, &ly);
    place(lx, ly, w, h, &x, &y);
    hud_up = 1;
    return surf_show(&S, &small_[si], x, y);
}

static int remake(void) {
    for (int i = 0; i < 2; i++) {
        surf_free(&S, &big[i]);
        if (surf_make(&S, &big[i], S.w, S.h))
            return -1;
    }
    return 0;
}

/* before anything is shown: is our layer still free? A game may have taken it, and may have given it back */
static void ready_layer(void) {
    if (S.shown || (S.plane && !scr_busy(&S)) || !S.n_cand)
        return;
    int had = S.plane != 0;
    scr_probe(&S);
    if (had != (S.plane != 0))
        remake();
}

static int show_panel(void) {
    static int hw, hh;
    static int64_t ht;
    ui_draw(pan, ui_width());
    bi ^= 1;
    qp_surf *b = &big[bi];
    memset(b->px, 0, b->size);
    if (!S.plane)
        for (size_t i = 0; i < b->size / 4; i++)
            b->px[i] = 0xff08090b;
    if (K.hud && S.plane) {
        if (now_us() - ht > 900000) {
            hud_draw(&hw, &hh);
            ht = now_us();
        }
        int hx, hy;
        hud_at(hw, hh, &hx, &hy);
        copy(hudpx, LW, hw, hh, hx, hy, b, LW, LH);
    }
    copy(pan, ui_width(), ui_width(), LH, ui_slide(), 0, b, LW, LH);
    up_ = 1;
    hud_up = 0;
    return surf_show(&S, b, 0, 0);
}

/* --- opening, closing --- */
/* The screen device is only held while something of ours is on it. When the last program lets go of it, the kernel puts
 * the picture back in order; with us still holding on that never happened: the console kills its loading picture before
 * each game, the screen stayed off, and RetroArch crashed on that. So it is let go as soon as the program we draw over
 * does. */
static int own_pid, own_fd;
static int64_t own_t, own_look;

static void rest(void) {
    if (S.fd < 0)
        return;
    scr_halt = 1;
    __sync_synchronize();
    while (fps_busy)
        usleep(1000);
    scr_hide(&S);
    for (int i = 0; i < 2; i++) {
        surf_free(&S, &big[i]);
        surf_free(&S, &small_[i]);
    }
    lvl = -1;
    hud_up = 0;
    scr_close(&S);
    own_pid = 0;
    own_t = 0;
}

static int wake(void) {
    if (S.fd >= 0)
        return 0;
    int w = S.w, h = S.h;
    uint32_t c = S.crtc;
    if (scr_open(&S, 0)) {
        S.w = w;
        S.h = h;
        S.crtc = c;
        fputs("no picture to draw over\n", stderr);
        return -1;
    }
    if (S.w != w || S.h != h || S.crtc != c) {
        fputs("the picture moved to another screen\n", stderr);
        close(S.fd);
        S.fd = -1;
        setenv("QP_OPEN", "1", 1);
        bye = 3;
        return -1;
    }
    scr_probe(&S);
    if (remake()) {
        fputs("no memory for the picture\n", stderr);
        rest();
        return -1;
    }
    scr_halt = 0;
    return 0;
}

static int loading(int pid) {
    char p[40], c[20];
    CAT(p, "/proc/%d/comm", pid);
    return rd(p, c, sizeof c) <= 0 || !strcmp(c, "ffplay") || !strcmp(c, "mpv");
}

/* numbers and messages: over a program that has had the screen for two seconds, never over a loading picture */
static void hold_screen(int64_t t) {
    int want = K.hud || K.autop || note_end;
    if (S.fd >= 0) {
        if (!want || !scr_owned(own_pid, own_fd))
            rest();
        return;
    }
    if (!want || t - own_look < 700000)
        return;
    own_look = t;
    int f = 0, p = scr_owner_at(&f);
    if (p && loading(p))
        p = 0;
    if (!p || p != own_pid || f != own_fd) {
        own_pid = p;
        own_fd = f;
        own_t = t;
        return;
    }
    if (t - own_t > 2000000 && !wake() && (K.hud || note_end))
        show_hud();
}

static void resume_game(void) {
    if (paused_pid) {
        thaw(paused_pid);
        paused_pid = 0;
        unlink(FROZEN);
    }
}

static void set_dark(int on) {
    char p[200];
    CAT(p, "%s/bl_power", H.backlight);
    if (on) {
        if (wr(p, "4")) {
            CAT(p, "%s/brightness", H.backlight);
            was_bright = rdl(p, 0);
            wr(p, "0");
        }
    } else {
        wr(p, "0");
        if (was_bright) {
            char b[16];
            CAT(b, "%d", was_bright);
            CAT(p, "%s/brightness", H.backlight);
            wr(p, b);
            was_bright = 0;
        }
    }
    dark = on;
}

static void freeze_game(void) {
    char nm[128];
    int pid, ra;
    if (paused_pid || !now_playing(nm, sizeof nm, &pid, &ra) || freeze(pid))
        return;
    paused_pid = pid;
    int f = open(FROZEN, O_CREAT | O_TRUNC | O_WRONLY | O_NOFOLLOW, 0600);
    char b[16];
    CAT(b, "%d", pid);
    if (f >= 0) {
        if (write(f, b, strlen(b)) < 0) {
        }
        close(f);
    }
}

static int must_pause; /* danger: the game stops whatever the settings say */

static void open_panel(void) {
    char game[128];
    int pid, ra;
    /* Start alone opens the console's own menu before the second button is down; Start once more closes that again */
    int e = pad_take(&P, now_playing(game, sizeof game, &pid, &ra) ? 0 : H.code[QB_START]);
    if (e) {
        fprintf(stderr, "pad busy %d\n", e);
        return;
    }
    if (wake()) {
        pad_give(&P);
        return;
    }
    own_pid = scr_owner_at(&own_fd);
    ready_layer();
    load_conf();
    if ((K.pause || must_pause) && S.plane)
        freeze_game();
    ui_open();
    start("status", 0, 0);
}

/* too hot: the game stops and the panel opens by itself where it says what is going on */
static void heat_open(void) {
    if (dark) {
        set_dark(0);
        done_stop();
    }
    must_pause = 1;
    if (!ui_is_open())
        open_panel();
    else
        freeze_game();
    must_pause = 0;
    if (ui_is_open())
        ui_goto("heat");
}

static void show_note(const char *t) {
    if (!S.plane && S.fd >= 0)
        return;
    CAT(note_, "%s", t);
    note_end = now_us() + 9000000;
    if (ui_is_open())
        ui_say(t);
    else if (!dark)
        show_hud();
}

static void run_self(const char *a, const char *b, const char *c);

static void closed(void) {
    unlink(OPENED);
    if ((K.hud || note_end) && S.plane)
        show_hud();
    else
        scr_hide(&S);
    up_ = 0;
    resume_game();
    if (!dark)
        pad_give(&P);
    run_self("sound", "note", 0);
    if (*after)
        after_at = now_us() + 120000;
}

static void quit(int s) {
    (void)s;
    bye = 1;
}

static void ask_open(int s) {
    (void)s;
    if (!ui_is_open()) /* asked while it is open, it would come back right after closing */
        asked = 1;
} /* "Quick Panel" in Tools, for when the buttons do not open it */

static pid_t kid[8];

static void born(pid_t k) {
    for (int i = 0; i < 8 && k > 0; i++)
        if (!kid[i]) {
            kid[i] = k;
            return;
        }
}

static void reap(void) {
    for (int i = 0; i < 8; i++)
        if (kid[i] && waitpid(kid[i], 0, WNOHANG) != 0)
            kid[i] = 0;
}

static void run_self(const char *a, const char *b, const char *c) {
    pid_t k = fork();
    if (k)
        born(k);
    if (!k) {
        char e[200];
        ssize_t n = readlink("/proc/self/exe", e, 199);
        if (n > 0)
            e[n] = 0;
        execl(e, e, a, b, c, (char *)0);
        _exit(127);
    }
}

static void run_do(const char *what) {
    run_self("do", what, 0);
}

static void system_do(const char *a, const char *b, const char *c) {
    pid_t k = fork();
    if (k)
        born(k);
    if (!k) {
        execlp(a, a, b, c, (char *)0);
        _exit(127);
    }
}

/* Wi-Fi and Bluetooth cost power while they look for something: off after five minutes without a connection. Only files
 * the kernel keeps are read here, so looking costs nothing. They come back with their switch on the panel (or any other
 * tool). */
static int wifi_used(void) {
    glob_t g;
    int up = 0;
    if (glob("/sys/class/net/*/wireless", 0, 0, &g))
        return 0;
    for (size_t i = 0; i < g.gl_pathc; i++) {
        char b[24], p[160];
        CAT(p, "%.*s/operstate", (int)(strrchr(g.gl_pathv[i], '/') - g.gl_pathv[i]), g.gl_pathv[i]);
        up |= rd(p, b, sizeof b) > 0 && !strcmp(b, "up");
    }
    globfree(&g);
    return up;
}

static int bt_used(void) {
    glob_t g;
    int r = !glob("/sys/class/bluetooth/hci*:*", 0, 0, &g);
    if (r)
        globfree(&g);
    return r;
}

/* --- the recorder of the last half minute runs beside a game while that is switched on (clip.c) --- */
static pid_t clip_pid;

static void clip_keep(const char *game) {
    static char of[128];
    int st;
    if (clip_pid > 0 && waitpid(clip_pid, &st, WNOHANG) == clip_pid) {
        clip_pid = 0;
        unlink(CLIP_PID);
        if (WIFEXITED(st) && WEXITSTATUS(st) == 3)
            close(open(CLIP_NOT, O_CREAT | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0644));
    }
    int want = K.clip && *game && !dark && access(CLIP_NOT, F_OK);
    if (clip_pid > 0 && (!want || strcmp(of, game))) {
        kill(clip_pid, SIGTERM);
        waitpid(clip_pid, 0, 0);
        clip_pid = 0;
        unlink(CLIP_PID);
    }
    if (!want || clip_pid > 0)
        return;
    CAT(of, "%s", game);
    clip_pid = fork();
    if (!clip_pid) {
        char e[200];
        ssize_t n = readlink("/proc/self/exe", e, 199);
        e[n > 0 ? n : 0] = 0;
        execl(e, e, "clipd", of, (char *)0);
        _exit(127);
    }
    FILE *f = fopen(CLIP_PID, "we");
    if (f) {
        fprintf(f, "%d\n", (int)clip_pid);
        fclose(f);
    }
}

static void idle_radios(int64_t t) {
    static int64_t since[2];

    static const struct {
        const char *type, *key, *say;
    } R[2] = {{"wlan", "wifiidle", "Wi-Fi was turned off"}, {"bluetooth", "btidle", "Bluetooth was turned off"}};

    for (int i = 0; i < 2; i++) {
        char v[8];
        if (!radio_on(R[i].type) || (i ? bt_used() : wifi_used()) || ui_is_open() ||
            (!conf_get(CONF, R[i].key, v, sizeof v) && !atoi(v))) {
            since[i] = 0;
            continue;
        }
        if (!since[i])
            since[i] = t;
        if (t - since[i] < IDLE_S * 1000000LL)
            continue;
        since[i] = 0;
        fprintf(stderr, "%s: nothing connected\n", R[i].say);
        note_add(R[i].say, "Nothing was connected for 5 minutes");
        run_self("radio", R[i].type, "off");
    }
}

/* the chosen strength and sleep, again after every new connection: NetworkManager and the console set their own */
static int wifi_soon; /* how many more times, once in each 5 s round */

static void wifi_keep(void) {
    static int was, rounds;
    int up = wifi_used();
    if (up && !was)
        wifi_soon = 3;
    was = up;
    char v[8];
    if (!up || (conf_get(CONF, "wifitx", v, sizeof v) && conf_get(CONF, "wifips", v, sizeof v)))
        return;
    if (wifi_soon > 0 || ++rounds >= 12) {
        wifi_soon -= wifi_soon > 0;
        rounds = 0;
        run_self("wifi", "power", 0);
    }
}

/* The RTL8723BU has two ways to an antenna and its driver takes the first. In the R36H the antenna is on the second:
   -80 dBm became -45. Measured once, kept in the settings, and set again when the driver goes back (at each scan). */
#define ANT_REG "948"
#define ANT_2ND 0x280

static int ant_io(const char *dir, int set, long val) { /* the value now, or -1 */
    char p[96], b[64];
    CAT(p, "%s/%s", dir, set ? "write_reg" : "read_reg");
    int f = open(p, O_WRONLY | O_CLOEXEC), n;
    if (f < 0)
        return -1;
    n = set ? dprintf(f, ANT_REG " %lx 4\n", val) : dprintf(f, ANT_REG " 4\n");
    close(f);
    if (n < 0 || set)
        return n < 0 ? -1 : 0;
    char *e = rd(p, b, sizeof b) > 0 ? strstr(b, ")=0x") : 0;
    return e ? (int)strtol(e + 2, 0, 16) : -1;
}

static int ant_dbm(const char *dev) { /* the middle of a few seconds, 0 = no link */
    int sum = 0, n = 0;
    sleep(4); /* the driver's own number moves slowly */
    for (int i = 0; i < 6; i++, usleep(500000)) {
        FILE *f = fopen("/proc/net/wireless", "re");
        char l[200], *c;
        float q, v;
        while (f && fgets(l, sizeof l, f))
            if ((c = strchr(l, ':')) && (*c = 0, !strcmp(l + strspn(l, " "), dev)) && sscanf(c + 1, " %*s %f %f", &q, &v) == 2 && v < 0)
                sum += v, n++;
        if (f)
            fclose(f);
    }
    return n ? sum / n : 0;
}

static void *ant_main(void *x) {
    char dir[80] = "", v[8];
    const char *dev = 0;
    int second = conf_get(CONF, "wifiant", v, sizeof v) ? -1 : atoi(v) == 2;
    (void)x;
    for (;; sleep(2)) {
        glob_t g;
        if (!*dir || access(dir, F_OK)) {
            *dir = 0;
            if (!glob("/proc/net/rtl8723bu/wlan*", 0, 0, &g)) {
                CAT(dir, "%s", g.gl_pathv[0]);
                dev = strrchr(dir, '/') + 1;
            }
            globfree(&g);
            if (!*dir) {
                sleep(20);
                continue;
            }
        }
        if (second < 0) {
            int a, b, was = ant_io(dir, 0, 0);
            if (was == ANT_2ND) { /* set by us before a restart, or by hand: measure both all the same */
                ant_io(dir, 1, 0);
                was = 0;
            }
            if (was > 0) { /* told by the driver's own settings: nothing to do */
                sleep(30);
                continue;
            }
            if (was < 0 || !(a = ant_dbm(dev))) /* no link yet */
                continue;
            ant_io(dir, 1, ANT_2ND);
            b = ant_dbm(dev);
            second = b && b > a + 8;
            if (!second)
                ant_io(dir, 1, 0);
            conf_put(CONF, "wifiant", second ? "2" : "1");
            fprintf(stderr, "wifi antenna: %d dBm on the first, %d on the second\n", a, b);
        }
        if (!second)
            return 0;
        if (ant_io(dir, 0, 0) == 0)
            ant_io(dir, 1, ANT_2ND);
    }
}

/* "off while you play": back on afterwards, but only if it was this that turned it off */
#define WIFI_GAME "/dev/shm/quickpanel.wifigame"

static void wifi_game(const char *game, int ra) {
    char v[8];
    if (*game && ra && !conf_get(CONF, "wifigame", v, sizeof v) && atoi(v) && radio_on("wlan")) {
        close(open(WIFI_GAME, O_CREAT | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0600));
        run_self("radio", "wlan", "off");
    } else if (!*game && !unlink(WIFI_GAME))
        run_self("radio", "wlan", "on");
}

/* another game: its own volumes for the game and the music (plugins/30-music, page "Mix") */
#define MIXER "/home/ark/.config/quickpanel/mixer.conf"

/* what runs, for the plugins: they are not root and cannot see a game that is (everything through Weston) */
static void game_note(const char *game) {
    int f = open("/dev/shm/quickpanel.game", O_CREAT | O_TRUNC | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (f >= 0 && write(f, game, strlen(game)) < 0)
        perror("game");
    if (f >= 0)
        close(f);
}

static void mix_game(void) {
    pid_t k = fork();
    if (k > 0)
        born(k);
    if (!k) {
        setsid();
        execlp("python3", "python3", "-B", QPDIR "/plugins/30-music/player.py", "mix", (char *)0);
        _exit(127);
    }
}

static int cap_on;
static int64_t cap_end;
static int cap_c[QP_KEYS], cap_n, cap_a[QP_KEYS], cap_an;

static int same_keys(void) {
    if (cap_an != cap_n)
        return 0;
    for (int i = 0; i < cap_n; i++) {
        int f = 0;
        for (int k = 0; k < cap_n; k++)
            f |= cap_a[k] == cap_c[i];
        if (!f)
            return 0;
    }
    return 1;
}

static void capture_step(void) {
    int c[QP_KEYS], n = 0, all = 0;
    for (int k = 0; k < 768; k++)
        if (P.down[k / 8] >> (k % 8) & 1) {
            all++;
            if (n < QP_KEYS)
                c[n++] = k;
        }
    if (all <= QP_KEYS && n > cap_n) {
        cap_n = n;
        memcpy(cap_c, c, sizeof c);
    }
    if ((cap_n && !all) || now_us() > cap_end) {
        cap_on = 0;
        if (!cap_n) {
            ui_say("Nothing was pressed, not changed");
            return;
        }
        if (!cap_an) {
            cap_an = cap_n;
            memcpy(cap_a, cap_c, sizeof cap_a);
            cap_on = 1;
            cap_n = 0;
            cap_end = now_us() + 8000000;
            ui_say("Now the same buttons once more");
            return;
        }
        if (!same_keys()) {
            ui_say("Those were different buttons, nothing was changed");
            return;
        }
        char t[64] = "";
        for (int i = 0; i < cap_n; i++) {
            const char *nm = 0;
            for (int b = 0; b < QB_N; b++)
                if (H.code[b] == cap_c[i])
                    nm = qb_name[b];
            char w[24];
            if (nm)
                CAT(w, "%s", nm);
            else
                CAT(w, "%d", cap_c[i]);
            size_t u = strlen(t);
            snprintf(t + u, sizeof t - u, "%s%s", u ? "+" : "", w);
        }
        if (cap_n == 1 && cap_c[0] != H.code[QB_FN] && cap_c[0] != H.code[QB_L3] && cap_c[0] != H.code[QB_R3]) {
            ui_say("One button alone only works with the menu or stick buttons");
            return;
        }
        conf_put(CONF, "combo", t);
        load_conf();
        char m[120];
        CAT(m, "The panel now opens with %s", t);
        ui_say(m);
        ui_reload();
    }
}

/* the screen's own colour table; it is let go again right after, see rest() */
static void night_now(void) {
    static int is = 50 << 16 | 50 << 8 | 50;
    static const char *cn[] = {"col_contrast", "col_brightness", "col_hue"};
    int v[3], want = K.night != 0;
    for (int i = 0; i < 3; i++) {
        char cv[8];
        v[i] = conf_get(CONF, cn[i], cv, sizeof cv) ? 50 : atoi(cv);
        v[i] = v[i] < 0 ? 0 : v[i] > 100 ? 100 : v[i];
        want = want << 8 | v[i];
    }
    if (is == want)
        return;
    int held = S.fd >= 0;
    if (!held && wake())
        return;
    if (scr_table(&S, K.night ? 100 : 0, v[0], v[1], v[2]))
        ui_say("This screen has no colour control");
    is = want;
    if (!held && !ui_is_open())
        rest();
}

static void new_conf(void) {
    int turn = K.turn, text = K.text;
    load_conf();
    wifi_soon = 1;
    night_now();
    limit_tell(0);
    memset(&PL, 0, sizeof PL);
    *A.game = 0; /* auto power starts again with the new wishes */
    power_now();
    fps_want = (K.hud || K.autop) && S.plane;
    if (K.text != text)
        lvl = -1; /* the numbers over the game have another size now */
    if (K.turn != turn)
        bye = 3; /* another picture size: start again */
}

static void answer(job *j) {
    j->buf[j->n] = 0;
    if (!strcmp(j->page, "status")) {
        int c, ch, e, w, nw, hl, gm = 0;
        if (sscanf(j->buf, "ST\t%d\t%d\t%d\t%d\t%d\t%d\t%d", &c, &ch, &e, &w, &nw, &hl, &gm) >= 6) {
            home = hl;
            ui_homelab(hl > 0);
            if (ui_is_open() && w && hl < 2 && (!looked || now_us() - looked > 60000000)) {
                looked = now_us();
                start("find", 0, 0);
            }
            ui_status s = {"", "", c, ch, e, w, nw, gm};
            time_t t = time(0);
            struct tm *q = localtime(&t);
            CAT(s.time, "%02d:%02d", q->tm_hour, q->tm_min);
            if (c >= 0)
                CAT(s.bat, "%d%%", c);
            ui_status_set(&s);
            static int up = -1;
            if (up >= 0 && up != (w > 0) && ui_is_open())
                ui_reload(); /* "Connecting" on the page is over now, or the connection is */
            up = w > 0;
        }
        return;
    }
    if (!strcmp(j->page, "find")) {
        start("status", 0, 0);
        return;
    }
    if (!j->set) {
        ui_fill(j->page, j->buf);
        return;
    }
    char *pg = strstr(j->buf, "PAGE\n");
    if (pg && (pg == j->buf || pg[-1] == '\n')) {
        ui_fill(j->page, pg + 5);
        return;
    }
    for (char *sv, *l = strtok_r(j->buf, "\n", &sv); l; l = strtok_r(0, "\n", &sv)) {
        if (!strncmp(l, "M\t", 2))
            ui_say(l + 2);
        else if (!strncmp(l, "B\t", 2))
            continue; /* was shown while it ran */
        else if (!strncmp(l, "P\t", 2))
            ui_goto(l + 2);
        else if (!strcmp(l, "R")) {
            if (!strcmp(ui_now(), j->page))
                ui_reload();
            start("status", 0, 0);
        } else if (!strncmp(l, "D\t", 2)) {
            CAT(after, "%s", l + 2);
            if (!strcmp(after, "nothing"))
                *after = 0;
            ui_shut();
        } else if (!strncmp(l, "Z\t", 2)) {
            const char *z = l + 2;
            if (!strcmp(z, "conf")) {
                new_conf();
            } else if (!strcmp(z, "capture")) {
                cap_on = 1;
                cap_n = cap_an = 0;
                cap_end = now_us() + 6000000;
                ui_say("Hold 1 to 3 buttons together, then let go");
            } else if (!strcmp(z, "dark") || !strcmp(z, "tilldone")) {
                dark = 1;
                ui_shut();
                set_dark(1);
                if (*z == 't')
                    done_start();
            } else if (!strcmp(z, "sleep") || !strcmp(z, "es")) {
                CAT(after, "!%s", z);
                ui_shut();
            }
        }
    }
}

static void jobs(void) {
    for (int i = 0; i < 8; i++) {
        job *j = &J[i];
        if (!j->pid)
            continue;
        for (;;) {
            char junk[512];
            int room = sizeof j->buf - 1 - j->n;
            ssize_t r = read(j->fd, room > 0 ? j->buf + j->n : junk, room > 0 ? (size_t)room : sizeof junk);
            if (r > 0) {
                if (room > 0)
                    j->n += r;
                j->buf[j->n] = 0;
                for (char *l = j->buf; j->set && (l = strstr(l, "B\t")); l++) { /* how far it is */
                    char *e = strchr(l, '\n');
                    if (!e || (l > j->buf && l[-1] != '\n'))
                        continue;
                    char now[40];
                    CAT(now, "%.*s", (int)(e - l - 2), l + 2);
                    ui_busy(j->page, j->id, now);
                }
                continue;
            }
            if (r < 0 && errno == EAGAIN) {
                if (now_us() - j->t < 150000000LL)
                    break;
                kill(-j->pid, SIGKILL);
            }
            close(j->fd);
            int st = 0;
            waitpid(j->pid, &st, 0);
            j->pid = 0;
            if (j->set)
                ui_busy(j->page, j->id, 0);
            int un = WIFEXITED(st) && WEXITSTATUS(st) == 127;
            if (un)
                ui_say("This plugin does not start");
            answer(j);
            if (late.on && j->set && !strcmp(j->page, late.page) && !strcmp(j->id, late.id)) {
                late.on = 0;
                start(late.page, late.id, late.val);
            }
            break;
        }
    }
}

static int btn(int c) {
    static const int m[][2] = {{QB_UP, UK_UP}, {QB_DOWN, UK_DOWN}, {QB_LEFT, UK_LEFT}, {QB_RIGHT, UK_RIGHT},
                               {QB_A, UK_A},   {QB_B, UK_B},       {QB_X, UK_X},       {QB_Y, UK_Y},
                               {QB_L1, UK_L},  {QB_R1, UK_R},      {QB_L2, UK_L},      {QB_R2, UK_R}};
    for (unsigned i = 0; i < sizeof m / sizeof *m; i++)
        if (H.code[m[i][0]] && H.code[m[i][0]] == c) {
            int k = m[i][1];
            if (K.swap && k >= UK_A && k <= UK_Y)
                k = k == UK_A ? UK_B : k == UK_B ? UK_A : k == UK_X ? UK_Y : UK_X;
            return k;
        }
    return -1;
}

static struct {
    int lo, mid, hi, ok;
    float v;
} AX[2];

static int hat[2];

/* "Screen off until downloads are done": lowest speeds, the game stopped, and nothing may put the console to sleep */
static void done_start(void) {
    till_done = 1;
    set_power();
    no_sleep = fork();
    if (!no_sleep) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        execlp("systemd-inhibit", "systemd-inhibit", "--what=sleep:idle:shutdown", "--who=Quick panel", "--why=Downloads", "--mode=block", "sleep", "infinity", (char *)0);
        _exit(127);
    }
}

static void done_stop(void) {
    if (!till_done)
        return;
    till_done = 0;
    if (no_sleep > 0) {
        kill(no_sleep, SIGTERM);
        waitpid(no_sleep, 0, 0);
    }
    no_sleep = 0;
    set_power();
    resume_game();
}

/* the time the console has slept so far, in seconds */
static int64_t slept(void) {
    struct timespec a, b;
    clock_gettime(CLOCK_BOOTTIME, &a);
    clock_gettime(CLOCK_MONOTONIC, &b);
    return a.tv_sec - b.tv_sec;
}

static void lit_again(void) {
    set_dark(0);
    done_stop();
    if (!ui_is_open())
        pad_give(&P);
}

/* every second while the screen is off */
static void dark_tick(void) {
    static int64_t asleep = -1, look;
    static int quiet;
    int64_t t = now_us(), s = slept();
    if (asleep >= 0 && s > asleep + 1) { /* it slept and was woken with the power button */
        asleep = s;
        lit_again();
        return;
    }
    asleep = s;
    if (!till_done) {
        quiet = 0;
        return;
    }
    freeze_game();
    if (t - look < 5000000)
        return;
    look = t;
    battery_read();
    int chg = 0, level = H.battery[0] ? bat_pct(&H, &chg) : -1, flat = !bat_chg && level >= 0 && level <= 5;
    quiet = work_now(0, 0) ? 0 : quiet + 1;
    if (quiet < 4 && !flat) /* between two games of the queue nothing runs for a moment */
        return;
    quiet = 0;
    int then = flat ? 0 : K.donethen;
    note_add(flat ? "Battery almost empty: went to sleep" : "Downloads are done", flat ? "Downloads go on when you turn it on again" : "");
    if (then == 2) {
        done_stop();
        return; /* the screen stays off, any button lights it */
    }
    done_stop();
    if (then == 1) {
        sync();
        run_do("off");
    } else
        system_do("systemctl", "suspend", 0);
}

static void inputs(void) {
    int t, c, v, r;
    while ((r = pad_event(&P, &t, &c, &v)) == 1) {
        if (dark) {
            if (t == EV_KEY && v == 1) {
                lit_again();
            }
            continue;
        }
        if (cap_on)
            continue;
        if (t == EV_KEY && c == H.code[QB_START]) { /* Start closes it again; on letting go, so the game does not get it */
            static int down;
            if (v == 1)
                down = 1;
            else if (!v && down) {
                down = 0;
                ui_shut();
            }
            continue;
        }
        if (t == EV_KEY && v < 2) {
            int k = btn(c);
            if (k >= 0)
                ui_key(k, v);
        } else if (t == EV_ABS) {
            if (c == ABS_X || c == ABS_Y) {
                int i = c == ABS_Y;
                if (AX[i].ok) {
                    AX[i].v = v > AX[i].mid ? (float)(v - AX[i].mid) / (AX[i].hi - AX[i].mid)
                                            : -(float)(AX[i].mid - v) / (AX[i].mid - AX[i].lo);
                    ui_stick(AX[0].v, AX[1].v);
                }
            } else if (c == ABS_HAT0X || c == ABS_HAT0Y) {
                int i = c == ABS_HAT0Y, o = hat[i];
                int a = i ? UK_UP : UK_LEFT, b = i ? UK_DOWN : UK_RIGHT;
                hat[i] = v;
                if (o)
                    ui_key(o < 0 ? a : b, 0);
                if (v)
                    ui_key(v < 0 ? a : b, 1);
            }
        }
    }
    if (cap_on)
        capture_step();
    if (r < 0) {
        bye = 2;
    }
}

static void ppm(const char *f) {
    FILE *o = fopen(f, "wb");
    if (!o)
        return;
    fprintf(o, "P6 %d %d 255\n", ui_width(), LH);
    for (int i = 0; i < ui_width() * LH; i++) {
        fputc(pan[i] >> 16, o);
        fputc(pan[i] >> 8, o);
        fputc(pan[i], o);
    }
    fclose(o);
}

static int daemon_main(int n, char **a) {
    int shot = n > 4 && !strcmp(a[1], "shot");
    setvbuf(stderr, 0, _IOLBF, 0);
    struct sigaction sa = {.sa_handler = quit};
    sigaction(SIGTERM, &sa, 0);
    sigaction(SIGINT, &sa, 0);
    sigaction(SIGHUP, &sa, 0);
    sa.sa_handler = ask_open;
    sigaction(SIGUSR1, &sa, 0);
    unlink(OPENED);
    signal(SIGPIPE, SIG_IGN);
    char b[32];
    if (rd(FROZEN, b, sizeof b) > 0) {
        thaw(atoi(b));
        unlink(FROZEN);
    } /* a game left paused by a crash goes on */
    for (int i = 0;; i++) {
        qp_detect(&H);
        if (H.pad[0] && !scr_open(&S, 0))
            break;
        if (S.fd >= 0)
            close(S.fd);
        S.fd = -1;
        if (i > 30 || bye) {
            fputs("no buttons or no screen found\n", stderr);
            return 1;
        }
        sleep(2);
    }
    if (!conf_get(CONF, "turn", b, sizeof b) && atoi(b) > 0)
        H.rotate = (atoi(b) - 1) & 3; /* set by hand, where the console says nothing or something wrong */
    if (S.outside)
        H.rotate = 0;
    scr_probe(&S);
    fast_check();
    power_remember(&H);
    LW = H.rotate & 1 ? S.h : S.w;
    LH = H.rotate & 1 ? S.w : S.h;
    if (pad_open(&P, H.pad)) {
        fputs("cannot read the buttons\n", stderr);
        return 1;
    }
    ui_calls c = {c_ask, c_set};
    char fd[300], e[200];
    ssize_t k = readlink("/proc/self/exe", e, 199);
    e[k > 0 ? k : 0] = 0;
    *strrchr(e, '/') = 0;
    CAT(fd, "%s/fonts", e);
    if (ui_init(LW, LH, fd, c)) {
        fputs("no font\n", stderr);
        return 1;
    }
    pan = calloc(LW * LH, 4); /* the panel is never wider than the screen */
    hudpx = calloc(LW * LH, 4);
    for (int i = 0; i < 2; i++)
        if (surf_make(&S, &big[i], S.w, S.h)) {
            fputs("no memory for the picture\n", stderr);
            return 1;
        }
    for (int i = 0; i < 2; i++) {
        AX[i].ok = !pad_abs(&P, i ? ABS_Y : ABS_X, &AX[i].lo, &AX[i].mid, &AX[i].hi);
    }
    {
        char cv[8];
        if (!conf_get(CONF, "col_saturation", cv, sizeof cv)) /* the other three go through the colour table: night_now() */
            scr_colour(&S, "saturation", atoi(cv));
    }
    for (int i = 0; i < 2; i++)
        surf_free(&S, &big[i]);
    rest();
    old_conf();
    load_conf();
    night_now();
    power_now();
    fps_want = (K.hud || K.autop) && S.plane;
    pthread_t th;
    pthread_create(&th, 0, fps_main, 0);
    if (!shot && !pthread_create(&th, 0, ant_main, 0))
        pthread_detach(th);
    fprintf(stderr, "ready: %s, %dx%d, %s, opens with %s\n", H.pad_name, LW, LH, S.why, K.combo);
    start("status", 0, 0);
    if (!shot)
        run_self("radio", "settle", 0);
    int64_t sec = 0, stat_t = 0, slow = 0, until = 0;
    int seen = 0, shown = 0;
    if (getenv("QP_OPEN")) {
        unsetenv("QP_OPEN");
        open_panel();
    }
    if (shot) {
        open_panel();
        until = now_us() + atoi(a[3]) * 1000000LL;
    }
    while (!bye) {
        int64_t t = now_us();
        if (shot) {
            if (t > until) {
                ppm(a[2]);
                break;
            }
            if (!shown && t > until - (atoi(a[3]) - 1) * 1000000LL) {
                shown = 1;
                if (strcmp(a[4], "quick"))
                    ui_goto(a[4]);
            }
        }
        if (ui_is_open()) {
            if (own_pid && !scr_owned(own_pid, own_fd)) {
                ui_shut();
                for (int i = 0; i < 60; i++)
                    ui_step(t + i * 50000);
                closed();
                rest();
                continue;
            } /* what was under the panel ended */
            inputs();
            jobs();
            int mv = ui_step(now_us());
            if (!ui_is_open()) {
                closed();
                continue;
            }
            int r = show_panel();
            if (r && S.plane) {
                scr_hide(&S);
                S.plane = 0;
                if (!remake())
                    r = show_panel();
            } /* the layer says no after all: show it over a frozen picture */
            if (r) {
                fprintf(stderr, "screen refused %d\n", r);
                ui_shut();
                for (int i = 0; i < 60; i++)
                    ui_step(now_us() + i * 50000);
                closed();
                continue;
            }
            if (!mv) {
                struct pollfd f[9] = {{P.fd, POLLIN, 0}};
                int m = 1;
                for (int i = 0; i < 8; i++)
                    if (J[i].pid)
                        f[m++] = (struct pollfd){J[i].fd, POLLIN, 0};
                poll(f, m, 100);
            } else
                scr_vsync(&S);
            if (t - stat_t > 10000000) {
                stat_t = t;
                start("status", 0, 0);
            }
        } else if (dark) {
            rest();
            struct pollfd f = {P.fd, POLLIN, 0};
            poll(&f, 1, 1000);
            inputs();
            if (dark)
                dark_tick();
        } else {
            jobs();
            if (*after && t > after_at) {
                if (!strcmp(after, "!sleep"))
                    system_do("systemctl", "suspend", 0);
                else if (!strcmp(after, "!es"))
                    system_do("systemctl", "restart", "emulationstation");
                else
                    run_do(after);
                *after = 0;
            }
            hold_screen(t);
            int w = S.fd >= 0 ? 100 : K.hud || K.autop || note_end ? 250 : 3000;
            if (*after)
                w = 60;
            int r = asked ? 1 : pad_wait(&P, w);
            if (r == 1) {
                if (asked) {
                    asked = 0;
                    int o = open(OPENED, O_CREAT | O_TRUNC | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0644);
                    if (o >= 0)
                        close(o);
                }
                open_panel();
                if (!ui_is_open())
                    unlink(OPENED);
            } else if (r < 0) {
                fputs("the buttons went away\n", stderr);
                bye = 2;
                break;
            }
        }
        t = now_us();
        if (!shot)
            heat_tick();
        if (t - sec > 1000000 && (K.hud || K.autop || K.tdp)) {
            sec = t;
            battery_read();
            limit_tick(bat_ma * bat_mv / 1000, bat_chg);
            if (K.hud)
                hud_second();
            if (fps_n != seen) {
                seen = fps_n;
                auto_tick(fps_now);
            }
            if (K.hud && S.plane && !ui_is_open() && !dark)
                show_hud();
            else if (!K.hud && !note_end && hud_up) {
                scr_hide(&S);
                hud_up = 0;
            }
        }
        {
            char nb[96];
            if (!access(BANNER, F_OK) && rd(BANNER, nb, sizeof nb) > 0) {
                unlink(BANNER);
                show_note(nb);
            }
            if (note_end && t > note_end) {
                note_end = 0;
                if (!ui_is_open() && !K.hud) {
                    scr_hide(&S);
                    hud_up = 0;
                }
            }
        }
        if (!K.hud && !note_end && hud_up && !ui_is_open()) {
            scr_hide(&S);
            hud_up = 0;
        }
        if (t - slow > 5000000) {
            slow = t;
            /* asked for by another program (the menu, over ssh) */
            struct stat ds;
            char todo[24] = "";
            if (!shot && !dark && !lstat(DOFILE, &ds) && S_ISREG(ds.st_mode) && (!ds.st_uid || ds.st_uid == 1000 || ds.st_uid == 1002)) {
                rd(DOFILE, todo, sizeof todo);
                unlink(DOFILE);
                if (!strncmp(todo, "tilldone", 8) && work_now(0, 0) && !pad_take(&P, 0)) {
                    set_dark(1);
                    done_start();
                }
            }
            if (!ui_is_open() && !dark && !shot && S.fd >= 0 && scr_moved(&S)) {
                fputs("the picture moved to another screen\n", stderr);
                bye = 3;
            }
            if (S.fd >= 0 && !S.plane && S.n_cand && !ui_is_open() && (K.hud || K.autop)) {
                ready_layer();
                fps_want = S.plane != 0;
            }
            if (!K.hud && !K.autop && !K.tdp)
                battery_read();
            reap();
            if (!shot) {
                idle_radios(t);
                wifi_keep();
            }
            if (!ui_is_open() && !shot) {
                if (conf_time() != conf_seen)
                    new_conf(); /* changed in the Homelab Retro app */
                if (radio_check())
                    run_self("radio", radio_was_cut("wlan") ? "wlan" : "bluetooth", "on");
            }
            static char last[128];
            static int64_t since;
            static int told;
            char nm[128] = "";
            int pid, ra;
            now_playing(nm, sizeof nm, &pid, &ra);
            if (!shot) {
                static unsigned sound;
                static int again;
                unsigned s = sound_sign();
                if (s != sound) /* earbuds need a moment until the sound really goes there */
                    again = sound ? 3 : 1;
                sound = s;
                if (again && again-- != 3)
                    run_self("sound", "follow", 0);
                used_tick(nm, bat_ma * bat_mv / 1000);
                if (!*nm)
                    state_pictures();
                clip_keep(nm);
            }
            if (strcmp(nm, last)) {
                if (!shot)
                    wifi_game(nm, ra);
                if (!shot) {
                    game_note(nm);
                    if (!access(MIXER, F_OK))
                        mix_game();
                }
                CAT(last, "%s", nm);
                since = t;
                play_from = *nm ? t : 0;
                HS.n_hist = 0;
                told = 0;
                if (!ui_is_open()) {
                    load_conf();
                    fps_want = (K.hud || K.autop) && S.plane;
                    power_now();
                }
            }
            static const int R[] = {0, 30, 60, 120};
            int rm = K.remind > 0 && K.remind < 4 ? R[K.remind] : 0;
            if (rm && *last && (t - since) / 60000000LL / rm > told) {
                told++;
                char m[96];
                CAT(m, "You have played %d min. Time for a break?", rm * told);
                show_note(m);
                note_add("Time for a break", last);
            }
        }
    }
    used_write();
    clip_keep("");
    ui_shut();
    resume_game();
    scr_hide(&S);
    if (dark)
        set_dark(0);
    if (P.grabbed)
        pad_give(&P);
    power_extras(&H, 0);
    power_apply(&H, &(qp_want){.cpu = 3}, NULL);
    fast_mark(&H, 0);
    lock_set(0, 0);
    unlink(LIMITFILE);
    rest();
    if (bye == 3) {
        if (!getenv("QP_OPEN"))
            sleep(2);
        char x[200];
        ssize_t q = readlink("/proc/self/exe", x, 199);
        if (q > 0) {
            x[q] = 0;
            execv(x, a);
        }
    }
    return bye >= 2;
}

int main(int n, char **a) {
    if (n > 1 && (!strcmp(a[1], "daemon") || !strcmp(a[1], "shot")))
        return daemon_main(n, a);
    if (n > 1 && !strcmp(a[1], "fps")) {
        float f, w;
        if (scr_open(&S, 0))
            return 1;
        int ms = n > 2 ? atoi(a[2]) : 2000;
        int r = scr_fps(&S, n > 3 ? (uint32_t)atoi(a[3]) : 0, ms, &f, &w);
        printf("{\"ok\":%s,\"fps\":%.1f,\"longest_ms\":%.1f,\"screen_hz\":%d}\n", r ? "false" : "true", f, w, S.hz);
        scr_close(&S);
        return !!r;
    }
    qp_detect(&H);
    if (n > 2 && !strcmp(a[1], "clipd"))
        return clip_main(&H, a[2]);
    return page_cli(&H, n - 1, a + 1);
}
