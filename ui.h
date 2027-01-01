/* The panel's looks and movement, nothing about the hardware. main.c feeds it buttons and page text and shows its
 * picture. A page is plain text, one row a line, tab between parts (plugins print exactly the same): H title small
 * heading            I label right note          a line that only tells something S id label 0-100 icon note   slider
 * W id label 0/1 note         switch T id label index a,b,c note  slider with named steps  C id label index a,b,c note
 * choice A id label right note        something to do          G page label right note     opens another page B page
 * label icon right      big button to a page     K id label right note       asks for text, then does it
 * P id title artist place,length,state,mixed,repeat picture   a music player (seconds; state 0 waits 1 plays 2 fetches; repeat
 * 0 off 1 all 2 this song); it answers toggle, prev, next, shuffle or repeat
 * V id label right note picture      something to do, with a small picture (a file of UI_PIC_W x UI_PIC_H x 4 bytes) */
#ifndef UI_H
#define UI_H
#include <stdint.h>
#include <stddef.h>
#define UI_ROWS 96
#define UI_PAGES 40
#define UI_TABS 8
#define UI_PIC_W 128 /* the small pictures of V lines */
#define UI_PIC_H 96

typedef struct {
    char k, id[96], name[100], val[72], note[200], icon[8], pic[64];
    int v, n;
    char opt[12][28];
    float av;
    int y, h;
    int64_t at; /* P: when it was told where the song is */
} ui_row;

typedef struct {
    char id[96], title[64], text[16384];
    ui_row r[UI_ROWS];
    int n, sel;
    float off, offw;
    int loaded;
    int64_t asked;
} ui_page;

typedef struct {
    char time[8], bat[8];
    int pct, charging, ear, wifi, news, game;
} ui_status;

enum { UK_UP, UK_DOWN, UK_LEFT, UK_RIGHT, UK_A, UK_B, UK_X, UK_Y, UK_L, UK_R, UK_N };

/* what the panel wants from main.c */
typedef struct {
    void (*ask)(const char *page);
    void (*set)(const char *page, const char *id, const char *val);
} ui_calls;

int ui_init(int w, int h, const char *fontdir, ui_calls c);
void ui_open(void);
void ui_shut(void);
int ui_is_open(void); /* starts the slide in / out */
void ui_key(int k, int down);
void ui_stick(float x, float y);                  /* stick: -1..1 */
void ui_fill(const char *page, const char *text); /* page text arrived */
void ui_say(const char *msg);
void ui_busy(const char *page, const char *id, const char *what); /* this line is being done; what NULL = finished */
void ui_goto(const char *page);
void ui_reload(void);
const char *ui_now(void);
void ui_status_set(const ui_status *s);
void ui_homelab(int on); /* the Homelab icon: hidden until there is a server */
void ui_look(const char *theme, int accent, int size);
int ui_step(int64_t now); /* 1 = something moves: draw again */
int ui_slide(void);       /* panel's left edge in pixels of the screen */
int ui_width(void);
int ui_busy_input(void);
void ui_draw(uint32_t *px, int pitch);       /* the panel, ui_width() wide, whole height, premultiplied */
enum { HUD_GRAPH = 1, HUD_CORES = 2, HUD_RAM = 4, HUD_NET = 8, HUD_BAT = 16, HUD_TIME = 32 };
typedef struct { /* what the performance overlay shows; -1 = not known */
    int show, size, dark;                    /* HUD_…; 0 small 1 medium 2 large; 0 clear 1 half 2 dark */
    float fps, hist[60];                     /* the last minute, oldest first */
    int n_hist;
    int cpu, core[8], n_core, cpu_c;         /* percent, degrees */
    int gpu, gpu_c;
    long cpu_mhz, gpu_mhz, ram, ram_all;     /* MB */
    float down;                              /* KB/s, -1 = no Wi-Fi */
    int bars;
    int bat, charging, bat_left;             /* percent, yes/no, minutes */
    float watt;
    int hour, min, played;                   /* minutes in this game */
} ui_stats;
void ui_hud_size(int level, const ui_stats *s, int *w, int *h); /* 0 a message, 1 the frame rate, 2 one line, 3 all of it */
void ui_hud(uint32_t *px, int pitch, int level, const ui_stats *s, const char *msg);
#endif
