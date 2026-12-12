/*
 * wpanel.c - a variable size strip remote panel for a Behringer WING, using wapi.
 * wpanel - (c) 2026 - Patrick-Gilles Maillot
 * Windows (Win32) GUI.
 *
 *   gcc -O3 -Wall -I<wapi include dir> -o wpanel.exe wpanel.c \
 *       -L<wapi lib dir> -lwapi -lws2_32 -lgdi32 -mwindows
 *
 * Layout: 12 strips in three groups of four, modeled on the console's own
 * surface. A row of bank buttons in the top bar chooses which sources the strips
 * show: CH 1-12, CH 13-24, CH 25-36, CH 37-40, AUX 1-8, BUS 1-8, BUS 9-16, MAIN 1-4,
 *       MTX 1-8, or DCA 1-16. Each strip has:
 *   - scribble strip: number, name and color
 *   - SELECT button (click to select that source on the console), grayed out for DCA
 *   - SOLO button (click to toggle solo)
 *   - MUTE button (click to mute / un-mute; red = muted)
 *   - fader with the WING dB scale and a numeric readout: drag the handle (or
 *     click the track) to set the level, double-click it for 0 dB
 *   - name: double-click the scribble strip to rename (Enter or clicking away
 *     to apply, Esc to cancel)
 *
 * Almost everything is two-way: changes made on the WING show up here and vice versa.
 * The source currently selected on the console is highlighted and reported in
 * the top bar, whichever bank is showing. C-Link[sources] names &colors and Meters are
 * WING->wpanel only
 *
 * Finding the console: with an empty address box, Connect calls
 * wOpen(""), which searches the network, connects to the first WING found and
 * returns its IP address (shown in the box).
 *
 * Changes made on the WING are pushed to the app by the console and picked up
 * by the wapi event loop (wGetParsedEventsTimed).
 *
 * History:
 * v 0.1.0: Initial commit
 * v 0.1.1: Small syntax changes to make code more readable
 *          Set test conditions according to wapi standards
 *          Meters connection port & ID based on time rather than process ID as this would conduct at
 *            non working meters when disconnecting/reconnecting within the same process
 *          Better definitions of size & position of buttons and GUI elements
 * v 0.1.2: Increased max number of events (avoid crash if too many of them wer incoming after scene load)
 *          Better management of name changing when link/no-link
 *          Added a Clear Solo button
 *          Added coloring scheme to buttons
 *          Added scribble lighting OFF state (LED = 0) and adapted the color based on the C-LINK state
 * v 0.1.3: Parameters tweaking
 *          DCA button/panel added
 * v 0.1.4: Code cleanup
 * v 0.1.5: Removed unneeded elements
 * v 0.1.6: CPU efficiency work:
 *          - main loop sleeps in MsgWaitForMultipleObjectsEx (no busy polling, ~0% when disconnected)
 *          - meter thread: Win32 thread with a run flag, joined on disconnect / exit; never spins on
 *            errors; hands frames to the GUI thread with PostMessage (WM_METERS)
 *          - meters repaint only when what is drawn changes (LED count, bar width, CLIP state),
 *            per strip, and at most every METER_PAINT_MS
 *          - persistent back buffer; static meter and fader-scale artwork cached in sprites
 *          - repaints limited to the zone that changed (mute, solo, fader, scribble, meter)
 *          - fader drag: local feedback immediately, network writes coalesced to one per tick
 *          - O(log n) event dispatch through a sorted token table
 *          - state kept for all 92 sources, so changing bank needs (almost) no network reads
 *          - overflow handling no longer blocks the GUI; it triggers a resync instead
 *          - fixes: stale CLIP LED state after bank change, tick count wrap in CLIP hold
 * v 0.1.7: Command-line options: -i <ip address>, -p <panel> (see parse_args)
 * v 0.1.8: Pan slider on every strip but the DCAs, between the meter and MUTE (bow-tie look; drag left / right,
 *          double-click = center); read from and written to the console, both ways
 *
 * Usage: wpanel [-i <ip address>] [-p <panel>] [-h]
 *   -i  address of the WING to connect to (default: search the network)
 *   -p  strips shown at launch: ch1-12 ch13-24 ch25-36 ch37-40 ch1-16 ch17-32 ch33-40
 *       aux1-8 bus1-8 bus9-16 bus1-16 main1-4 mtx1-8 dca1-16   (default: ch1-12)
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>
#include <unistd.h>
#include <math.h>

#include "../wapi/wapi.h"
#include "../wapi/wext.h"

/* ---- configuration ------------------------------------------------------ */
#define EPSIL          0.001     /* epsilon value for float comparisons      */
#define TICK_MS        20        /* event loop period (ms) while connected   */
#define EVENT_WAIT_US  500       /* max time one tick waits for events (us)  */
#define MAX_EVENTS     1024      /* events buffer (to support scene loading) */
#define RESYNC_WAIT_US 25000     /* per-token wait during a read (us)        */
#define STALE_MS       60000     /* cached source older than this is re-read when its bank is shown */
#define S_STRINGS      24        /* size of strings arrays                   */

/* meters (wapi metering API) */
#define METER_RENEW_MS 4000      /* WING meters stop after 5 s  (ms)           */
#define METER_PAINT_MS 50        /* max one meter repaint per this many (ms)   */
#define METER_WAIT_US  50000     /* blocking wait for meter data (us)          */
#define CLIP_HOLD_MS   750       /* CLIP LED stays lit this long after a peak  */
#define CLIP_DB       (-1.0f)    /* level that counts as clipping              */

/* ---- The panel can show: CH 1..40, AUX 1..8, BUS 1..16, MAIN 1..4, MTX 1..8, DCA 1..16 ---- */
/* Source number s equals the console's own strip index (0 = CH 1 ... 39 = CH 40,
 * 40 = AUX 1 ... 47 = AUX 8, 48..63 = BUS 1..16, 64..67 = MAIN 1..4, 68..75 = MTX 1..8),
 * which is also what the selected-strip token uses. */

/* In Source below, 'name' is used to set name for un-linked channels, while 'dname'
 * is used to get $name, which truly represents what's displayed on the scribble (linked
 * or unlinked channel.Color follows the same logic: 'dcol' ($col) is what is displayed,
 * 'col' the strip's own setting. */
typedef struct {
	wtoken mute, solo, name, col, fdr, dname, dyn_on, gate_on, clink, led, dcol, pan;
} Source;
#define NSRC 92
static Source SRC[NSRC];
#define HAS_DYN(s)  ((s) < 76)       /* DCAs (76..91) have no dynamics, nor meters, nor $name/$col */
#define HAS_GATE(s) ((s) < 40)       /* only the input channels have a gate */
#define HAS_LINK(s) ((s) < 48)       /* "link to source" exists on channels and aux only */
#define HAS_PAN(s)  ((s) < 76)       /* every strip but the DCAs has a pan */

/* wapi token definitions:
 *
 * The tokens of each source family (CH, AUX, BUS, MAIN, MTX) are laid out at a
 * constant distance in wapi.h's enum: CH_2_MUTE - CH_1_MUTE is the same for every
 * channel and for every field. So each family is described by its first two
 * strips, and the table is filled in with a loop at start-up. */

#define FIELDS(P, N) {P##_##N##_MUTE, P##_##N##_$SOLO, P##_##N##_NAME, P##_##N##_COL, \
                      P##_##N##_FDR,  P##_##N##_$NAME, P##_##N##_DYN_ON, GATE_##P(N), LINK_##P(N), P##_##N##_LED, P##_##N##_$COL, P##_##N##_PAN}
/* DCA: no $name, $col, dyn, gate or link tokens. Name and colour are read from
 * their own tokens; the unused dyn_on, gate_on and clink slots are 0 (never used,
 * see HAS_DYN, HAS_GATE and HAS_LINK) */
#define FIELDS_DCA(P, N) {DCA_##N##_MUTE, DCA_##N##_$SOLO, DCA_##N##_NAME, DCA_##N##_COL, \
                       DCA_##N##_FDR,  DCA_##N##_NAME, 0, 0, 0, DCA_##N##_LED, DCA_##N##_COL, 0}
#define GATE_CH(N)     CH_##N##_GATE_ON         /* only input channels have a gate; */
#define GATE_AUX(N)   AUX_##N##_DYN_ON          /* the others reuse the DYN token   */
#define GATE_BUS(N)   BUS_##N##_DYN_ON          /* (it is never used, see HAS_GATE) */
#define GATE_MAIN(N) MAIN_##N##_DYN_ON
#define GATE_MTX(N)   MTX_##N##_DYN_ON
#define LINK_CH(N)     CH_##N##_CLINK           /* same idea for the source link:   */
#define LINK_AUX(N)   AUX_##N##_CLINK           /* only CH and AUX have it          */
#define LINK_BUS(N)   BUS_##N##_DYN_ON
#define LINK_MAIN(N) MAIN_##N##_DYN_ON
#define LINK_MTX(N)   MTX_##N##_DYN_ON

/* Fill SRC[first .. first+count-1] from the first two strips of a family. */
static void add_family(int first, int count, Source a, Source b) {
	wtoken *pa = (wtoken*) &a, *pb = (wtoken*) &b;
	int k, f;

	for (k = 0; k < count; k++) {
		wtoken *out = (wtoken*) &SRC[first + k];
		for (f = 0; f < (int) (sizeof(Source) / sizeof(wtoken)); f++)
			out[f] = (wtoken) ((int) pa[f] + k * ((int) pb[f] - (int) pa[f]));
	}
}

/* ---- token -> (source, field) table, for event dispatch ------------------ */
enum {F_MUTE, F_SOLO, F_DCOL, F_COL, F_LED, F_DYN, F_GATE, F_LINK, F_FDR, F_DNAME, F_PAN, NFIELDS};
typedef struct {
	int tok;
	int prio;           /* insertion order: first one wins when a token is shared */
	short src;
	short fld;
} TokEnt;
static TokEnt g_tt[NSRC * NFIELDS];
static int g_ntt;

static int tt_sort_cmp(const void *a, const void *b) {
	const TokEnt *x = (const TokEnt*) a, *y = (const TokEnt*) b;
	if (x->tok != y->tok) return x->tok < y->tok ? -1 : 1;
	return x->prio - y->prio;
}

static int tt_find_cmp(const void *a, const void *b) {
	int x = ((const TokEnt*) a)->tok, y = ((const TokEnt*) b)->tok;
	return x < y ? -1 : x > y ? 1 : 0;
}

static void tt_add(int *n, int tok, int s, int f) {
	if (tok == 0) return;
	g_tt[*n].tok = tok;
	g_tt[*n].prio = *n;
	g_tt[*n].src = (short) s;
	g_tt[*n].fld = (short) f;
	(*n)++;
}

/* Fields that do not exist on a source (HAS_xxx false) are left out: their slot
 * aliases another token (e.g. BUS gate/link reuse dyn_on).
 * For a DCA, col == dcol and name == dname, so the duplicate is dropped (first entry wins).
 */
static void build_token_table(void) {
	int s, n = 0, i, j;

	for (s = 0; s < NSRC; s++) {
		tt_add(&n, (int) SRC[s].mute, s, F_MUTE);
		tt_add(&n, (int) SRC[s].solo, s, F_SOLO);
		tt_add(&n, (int) SRC[s].dcol, s, F_DCOL);
		tt_add(&n, (int) SRC[s].col, s, F_COL);
		tt_add(&n, (int) SRC[s].led, s, F_LED);
		if (HAS_DYN(s))  tt_add(&n, (int) SRC[s].dyn_on, s, F_DYN);
		if (HAS_GATE(s)) tt_add(&n, (int) SRC[s].gate_on, s, F_GATE);
		if (HAS_LINK(s)) tt_add(&n, (int) SRC[s].clink, s, F_LINK);
		tt_add(&n, (int) SRC[s].fdr, s, F_FDR);
		if (HAS_PAN(s))  tt_add(&n, (int) SRC[s].pan, s, F_PAN);
		tt_add(&n, (int) SRC[s].dname, s, F_DNAME);
	}
	qsort(g_tt, (size_t) n, sizeof(TokEnt), tt_sort_cmp);
	for (i = 0, j = 0; i < n; i++)          /* drop duplicate tokens, keep the first */
		if (j == 0 || g_tt[i].tok != g_tt[j - 1].tok) g_tt[j++] = g_tt[i];
	g_ntt = j;
}

static void init_sources(void) {
#define FAMILY(F, P, FIRST, COUNT) /* F = fields macro of the family, P = its prefix */ \
    add_family(FIRST, COUNT, (Source)F(P, 1), (Source)F(P, 2))
	FAMILY(FIELDS, CH, 0, 40);     /* source 0..39  = CH 1..40  */
	FAMILY(FIELDS, AUX, 40, 8);    /*        40..47 = AUX 1..8  */
	FAMILY(FIELDS, BUS, 48, 16);   /*        48..63 = BUS 1..16 */
	FAMILY(FIELDS, MAIN, 64, 4);   /*        64..67 = MAIN 1..4 */
	FAMILY(FIELDS, MTX, 68, 8);    /*        68..75 = MTX 1..8  */
	FAMILY(FIELDS_DCA, DCA, 76, 16); /*      76..91 = DCA 1..16 */
#undef FAMILY
	build_token_table();
}

/* wapi tokens base for strip i in the current bank. */
#define TOK(i) SRC[g_base + (i)]

/* ---- banks: which sources the strips are showing ---------------------- */
typedef struct {
	const char *label;
	int base, count, mRef;
} Bank;
static const Bank BANKS[] = {
		{"CH 1-12", 0, 12, 268}, {"CH 13-24", 12, 12, 268}, {"CH 25-36", 24, 12, 268},
		{"CH 37-40", 36, 4, 92},
		{"CH 1-16", 0, 16, 356}, {"CH 17-32", 16, 16, 356}, {"CH 33-40", 32, 8, 180},
		{"AUX 1-8", 40, 8, 888},
		{"BUS 1-8", 48, 8, 180}, {"BUS 9-16", 56, 8, 180}, {"BUS 1-16", 48, 16, 356},
		{"MAIN 1-4", 64, 4, 92}, {"MTX 1-8", 68, 8, 168}, {"DCA 1-16", 76, 16, 132}};
#define NBANK ((int)(sizeof(BANKS) / sizeof(Bank)))

#define GROUP  4
#define NSTRIP (4 * GROUP) /* max number of strips shown at once (4 groups of 4) */

/* ---- layout (pixels) ----------------------------------------------------- */
#define WPANEL_VERSION "0.1.8"
#define WPANEL_TITLE   "wpanel - (c) 2026 - Patrick-Gilles Maillot - v " WPANEL_VERSION

#define STRIP_W      90
#define GROUP_GAP    9 
#define X_MARGIN     14
#define Y_MARGIN     8
#define H_BTN        28           /* button height                             */
#define S_BTN        4            /* distance between buttons in a same family */
#define F_BTN        10           /* distance between families of buttons      */
#define X_BTN        8
#define W_BTN        (STRIP_W - 2 * X_BTN)
#define LOCK_X       70           /* lock in scribble: offset from the strip x */
#define LOCK_W       10
#define LOCK_H       13
#define Y_SCRIB      48           /* scribble button Y position                */
#define H_SCRIB      60           /* scribble panel height                     */
#define Y_SEL        (Y_SCRIB + H_SCRIB + Y_MARGIN)
#define H_SEL        H_BTN        /* SEL button height                         */
#define Y_SOLO       (Y_SEL + H_SEL + Y_MARGIN)
#define H_SOLO       H_BTN        /* SOLO button height                        */
#define Y_METER      (Y_SOLO + H_SOLO + Y_MARGIN)
#define H_METER      96           /* meter panel height                        */
#define Y_PAN        (Y_METER + H_METER + 4)   /* pan slider, between the meter and MUTE */
#define PAN_SL_H     22           /* height of the pan slider                  */
#define H_PAN        PAN_SL_H
#define PAN_TRK_L    (X_BTN + 6)  /* travel of the thumb: distance from the strip edge ... */
#define PAN_TRK_W    (STRIP_W - 2 * PAN_TRK_L)   /* ... and length (the range -100 .. +100) */
#define Y_MUTE       (Y_PAN + H_PAN + 4)
#define H_MUTE       38           /* MUTE button height                        */

#define H_FDR        210          /* fader height 10 to -oo                    */
#define H_FDR_EXT    18           /* extra area top and bottom of fader 10/-oo */
#define Y_FDR_TOP    (Y_MUTE + H_MUTE + H_FDR_EXT)  /* handle center at +10 dB */
#define Y_FDR_BOT    (Y_FDR_TOP + H_FDR)            /* handle center at -oo    */
#define Y_FDR_READ   (Y_FDR_BOT + H_FDR_EXT)
#define H_FDR_READ   20           /* fader value height                        */
#define Y_STATUS     (Y_FDR_READ + H_FDR_READ + Y_MARGIN / 2)
#define H_STATUS     18           /* status line height                        */
#define STRIP_TOP    (Y_SCRIB - 6)
#define STRIP_BOT    (Y_FDR_READ + H_FDR_READ + 4)

#define BANK_W       84           /* width of the vertical bank buttons at the left */
#define STRIP_X0     (X_MARGIN + BANK_W + 14)   /* x of the first strip */
#define RIGHT_PAD    X_MARGIN     /* space right of the last strip's buttons: same as the left X_MARGIN */
#define BOTTOM_PAD   6            /* space below the status line */

/* cached artwork (sprites) geometry */
#define MTR_W        (W_BTN + 4)  /* meter panel sprite width                  */
#define GR_W         74           /* DYN / GATE row sprite width               */
#define GR_H         14           /* DYN / GATE row sprite height              */
#define SPR_H        (H_METER + 6 * GR_H)
#define FSP_X        26           /* fader scale sprite: x offset in the strip */
#define FSP_W        54
#define FSP_Y        (Y_FDR_TOP - 8)
#define FSP_H        (H_FDR + 16)

enum {
	ID_IP = 101,
	ID_CONNECT,
	ID_METERMODE,
	ID_CLEARSOLO,
	ID_STATUS,
	ID_SELLBL,
	ID_BANK0 = 300
};
#define WM_STARTUP   (WM_APP + 1)
#define WM_METERS    (WM_APP + 2)

#define C_BG        RGB(204, 201, 194)
#define C_DARK      RGB( 64,  64,  68)
#define C_LIVE      C_DARK    /* same as an inactive SOLO */
#define C_MUTED     RGB(200,  40,  40)
#define C_UNKNOWN   RGB(130, 130, 130)
#define C_SOLO      RGB(245, 205,  50)
#define C_SELECT    RGB(255, 170,  40)

/* WING color indices 1..18, taken from the colour table of the WING Remote
 * Protocols document (page 249). Index 0 is used while a colour is unknown. */
#define NCOLORS 18
static const COLORREF WCOL[NCOLORS + 1] = {
RGB(64,  64,  68),  /*  0: scribble led off */
RGB(75, 100, 207),  /*  1   */
RGB(61, 130, 255),  /*  2   */
RGB(94, 60, 255),   /*  3   */
RGB(85, 204, 209),  /*  4   */
RGB(69, 176, 58),   /*  5   */
RGB(158, 202, 0),   /*  6   */
RGB(238, 221, 0),   /*  7   */
RGB(182, 107, 33),  /*  8   */
RGB(207, 42, 67),   /*  9   */
RGB(241, 125, 123), /* 10   */
RGB(240, 68, 249),  /* 11   */
RGB(158, 64, 255),  /* 12   */
RGB(244, 185, 25),  /* 13   */
RGB(92, 196, 255),  /* 14   */
RGB(239, 94, 53),   /* 15   */
RGB(104, 228, 163), /* 16   */
RGB(112, 112, 112), /* 17   */
RGB(224, 224, 224)  /* 18   */
};

/* Fader law read off the console's scale: dB -> 0..1 handle position. */
static const double SC_DB[] = {-90, -60, -50, -40, -30, -20, -10, -5, 0, 5, 10};
static const double SC_T[] = {0, .061, .122, .183, .246, .373, .498, .622, .751, .878, 1.0};
#define NSC ((int)(sizeof SC_DB / sizeof SC_DB[0]))
static const int SCALE_LABELS[] = {10, 5, 0, -5, -10, -20, -30, -40, -50, -60};

/* ---- state -------------------------------------------------------------- */
static int Mainloop = 1;
static HWND g_metermode;
static HWND g_wnd, g_ip, g_clrsolo, g_connect, g_status, g_sellbl, g_bankbtn[NBANK];
static HFONT g_font, g_bold, g_small, g_smallbold, g_tiny;
static HBRUSH g_bg, g_br_pan_box, g_br_pan_tri, g_br_pan_val; /* pan slider: box, bow-tie, filled part */
static HPEN g_pen_pan;
static int g_connected = 0;
static int g_stat_solo = -1; /* console's "any solo active" status: -1 unknown, 0, 1 */
static int g_clr_shown = 0; /* ClrSolo button state last drawn (1 = yellow) */

static int g_bank = 0;  /* current bank                 */
static int g_base = 0;  /* source shown on strip 0      */
static int g_nvis = 12; /* strips in use in this bank   */

/* per-SOURCE values (indexed by source 0..NSRC-1): the console pushes every change,
 * so they stay current for sources that are not on screen, and a bank change
 * does not need to read them again. */
static int g_mute[NSRC], g_solo[NSRC], g_col[NSRC]; /* -1 = unknown */
static int g_led[NSRC];   /* scribble light: -1 unknown, 0 off, 1 on */
static float g_fdr[NSRC]; /* dB */
static int g_fdr_ok[NSRC];
static float g_pan[NSRC]; /* -100 .. +100 */
static int g_pan_ok[NSRC];
static char g_name[NSRC][S_STRINGS];
static int g_name_ok[NSRC];    /* g_name holds a value read from / pushed by the console */
static int g_name_dirty[NSRC]; /* re-read this name from the console */
static int g_dirty_any;        /* at least one g_name_dirty is set */
static int g_link[NSRC];       /* link to source: -1 unknown, else the clink value */
static int g_dyn_on[NSRC], g_gate_on[NSRC]; /* processor enabled: -1 unknown, 0, 1 */
static DWORD g_loaded_at[NSRC]; /* tick count of the last full read of the source, 0 = never */

/* per-STRIP meter values (only the sources on screen are metered) */
#define NO_LEVEL (-128.0f)
static int g_gate_eng[NSTRIP], g_dyn_eng[NSTRIP]; /* engaged (gating / reducing) now */
static int g_meter_post; /* 0 = PRE fader (input), 1 = POST (output) */
static int g_clip_shown[NSTRIP][2]; /* CLIP LED state last drawn */
static unsigned int g_meter_mask;   /* strips whose meter must be repainted */
static DWORD g_meter_paint_t;       /* tick count of the last meter repaint request */
static DWORD g_clip_until[NSTRIP][2]; /* tick count until which CLIP stays lit */
static float g_lvl[NSTRIP][2]; /* level in dB (left, right)       */
static float g_gate_gr[NSTRIP], g_dyn_gr[NSTRIP]; /* gain reduction in dB (>= 0)     */
static int g_meter_port_ok; /* UDP port for meter data is set  */
static int g_meter_id; /* id of the current request       */
static int g_sel = -1;     /* selected source, 0..75 (0 = CH 1) */

/* mouse interaction state */
static int g_drag = -1; /* strip whose fader is being dragged */
static int g_drag_dy; /* grab offset inside the handle (px) */
static float g_drag_last; /* last dB value computed while dragging */
static int g_drag_pend;   /* g_drag_last still has to be sent      */
static int g_pdrag = -1;  /* strip whose pan slider is being dragged */
static int g_pdrag_x0;    /* mouse X when the slider was grabbed    */
static float g_pdrag_p0;  /* pan value when the slider was grabbed  */
static float g_pdrag_last;/* last pan computed while dragging       */
static int g_pdrag_pend;  /* g_pdrag_last still has to be sent      */
static HWND g_edit; /* inline name editor, or NULL        */
static int g_edit_strip = -1;
static int g_edit_commit;
static WNDPROC g_edit_oldproc;

/* back buffer and cached artwork */
static HDC g_mem, g_spr, g_sprf;
static HBITMAP g_membmp, g_sprbmp, g_sprfbmp;
static int g_mem_w, g_mem_h;

static double fader_t(double db); /* defined with the drawing code */
static int fader_y(double t);
static void finish_edit(void);
static void refresh_name_col(int s, int name_only);
static void update_clrsolo(void);


/* ---- meter reading thread ----------------------------------------------- */
/* The thread owns the UDP meter socket. It keeps the request alive, always drains
 * the socket, and publishes at most one frame at a time (g_mlen != 0 means the
 * GUI thread has not consumed mBuf yet: newer frames are then dropped). */
static HANDLE g_mthread;
static volatile LONG g_mrun;
static volatile LONG g_mlen;      /* bytes of meter data waiting in mBuf, 0 = free */
static unsigned char mBuf[2048];

static DWORD WINAPI meter_thread(LPVOID arg) {
	unsigned char scratch[2048];
	DWORD last_renew = GetTickCount();
	(void) arg;

	while (g_mrun) {
		DWORD t0 = GetTickCount();
		int n;

		if (t0 - last_renew >= METER_RENEW_MS) { /* request lasts 5 s on the console */
			wRenewMeters(g_meter_id);
			last_renew = t0;
		}
		if (g_mlen == 0) {
			n = wGetMeters(mBuf, (int) sizeof mBuf, METER_WAIT_US);
			if (n > 0) {
				InterlockedExchange(&g_mlen, n);
				PostMessage(g_wnd, WM_METERS, 0, 0);
			}
		} else {
			n = wGetMeters(scratch, (int) sizeof scratch, METER_WAIT_US); /* keep the socket drained */
		}
		if (n <= 0 && GetTickCount() - t0 < 10) Sleep(20); /* returned at once: error, not a timeout */
	}
	return 0;
}

static void stop_meter_thread(void) {
	if (g_mthread) {
		g_mrun = 0;
		WaitForSingleObject(g_mthread, 2000);
		CloseHandle(g_mthread);
		g_mthread = NULL;
	}
	InterlockedExchange(&g_mlen, 0);
}

static void start_meter_thread(void) {
	stop_meter_thread();
	g_mrun = 1;
	g_mthread = CreateThread(NULL, 0, meter_thread, NULL, 0, NULL);
	if (!g_mthread) g_mrun = 0;
}

/* ---- small helpers ------------------------------------------------------ */
static int strip_x(int i) {
	return STRIP_X0 + i * STRIP_W + (i / GROUP) * GROUP_GAP;
}

/* Client width needed for n strips */
static int client_width(int n) {
	/* right edge of the last strip's buttons, plus a small right X_MARGIN */
	return strip_x(n > 0 ? n - 1 : 0) + X_BTN + W_BTN + RIGHT_PAD;
}

/* y of bank button k: a small gap between CH / AUX / BUS / MAIN / MTX families */
static int bank_y(int k) {
	static const int fam[6] = {4, 7, 8, 11, 12, 13}; /* first button of each group of banks */
	int j, y = Y_SCRIB + k * (H_BTN + S_BTN);
	for (j = 0; j < 6; j++)
		if (k >= fam[j]) y += F_BTN;
	return y;
}

/* Resize the window so that it fits the strips on screen. */
static void apply_layout(void) {
	DWORD style = (DWORD) GetWindowLong(g_wnd, GWL_STYLE);
	int cw = client_width(g_nvis);
	RECT rc = {0, 0, cw, Y_STATUS + H_STATUS + BOTTOM_PAD};
	AdjustWindowRect(&rc, style, FALSE);
	SetWindowPos(g_wnd, NULL, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
	SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS | SWP_NOREDRAW);
	SetWindowPos(g_status, NULL, 0, 0, cw - 2 * X_MARGIN, H_STATUS, SWP_NOMOVE | SWP_NOZORDER | SWP_NOREDRAW);
	InvalidateRect(g_wnd, NULL, FALSE);
}

static void set_status(const char *msg) {
	SetWindowTextA(g_status, msg);
}

/* ---- zones of a strip: used to repaint only what changed, and by paint() to
 * draw only what is dirty. ---------------------------------------------------- */
enum {ZV_SCRIB, ZV_SEL, ZV_SELTOP, ZV_SOLO, ZV_METER, ZV_MUTE, ZV_FDR, ZV_PAN};

static void zone_rect(int i, int zone, RECT *r) {
	int sx = strip_x(i), bx = sx + X_BTN;

	switch (zone) {
	case ZV_SCRIB:  /* scribble strip with its selection outline */
		r->left = sx + 1;  r->right = sx + STRIP_W - 1;
		r->top = Y_SCRIB - 3;  r->bottom = Y_SCRIB + H_SCRIB + 3;
		break;
	case ZV_SEL:
		r->left = bx;  r->right = bx + W_BTN;
		r->top = Y_SEL;  r->bottom = Y_SEL + H_SEL;
		break;
	case ZV_SELTOP: /* scribble + SELECT: what a change of selection touches */
		r->left = sx + 1;  r->right = sx + STRIP_W - 1;
		r->top = Y_SCRIB - 3;  r->bottom = Y_SEL + H_SEL;
		break;
	case ZV_SOLO:
		r->left = bx;  r->right = bx + W_BTN;
		r->top = Y_SOLO;  r->bottom = Y_SOLO + H_SOLO;
		break;
	case ZV_METER:
		r->left = bx - 2;  r->right = bx + W_BTN + 2;
		r->top = Y_METER;  r->bottom = Y_METER + H_METER;
		break;
	case ZV_MUTE:
		r->left = bx;  r->right = bx + W_BTN;
		r->top = Y_MUTE;  r->bottom = Y_MUTE + H_MUTE;
		break;
	case ZV_PAN:
		r->left = sx + 4;  r->right = sx + STRIP_W - 4;
		r->top = Y_PAN;  r->bottom = Y_PAN + H_PAN;
		break;
	default:        /* ZV_FDR: track, scale, handle and numeric readout */
		r->left = sx + 8;  r->right = sx + STRIP_W;
		r->top = Y_FDR_TOP - 16;  r->bottom = Y_FDR_READ + H_FDR_READ + 1;
		break;
	}
}

static void invalidate_zone_i(int i, int zone) {
	RECT r;
	zone_rect(i, zone, &r);
	InvalidateRect(g_wnd, &r, FALSE);
}

/* Repaint a zone of the strip that shows source s, if it is on screen. */
static void invalidate_zone(int s, int zone) {
	int i = s - g_base;
	if (i >= 0 && i < g_nvis) invalidate_zone_i(i, zone);
}

static void invalidate_all(void) {
	RECT r = {0, STRIP_TOP, client_width(g_nvis), STRIP_BOT + 2};
	InvalidateRect(g_wnd, &r, FALSE);
}

/* Short number shown on a strip: "1".."40" channels, "A1".. aux, "B1".. bus, "M1".. main, "MX1".. matrix. */
static void src_label(int s, char *out, size_t n) {
	if (s < 40)      snprintf(out, n, "%d", s + 1);
	else if (s < 48) snprintf(out, n, "A%d", s - 39);
	else if (s < 64) snprintf(out, n, "B%d", s - 47);
	else if (s < 68) snprintf(out, n, "M%d", s - 63);
	else if (s < 76) snprintf(out, n, "MX%d", s - 67);
	else             snprintf(out, n, "DCA%d", s - 75);
}

/* Console strip index (0..75) -> text such as "CH 5", "AUX 2", "BUS 3". */
static void index_label(int idx, char *out, size_t n) {
	if (idx < 0 || idx > 75) snprintf(out, n, "--");
	else if (idx < 40)       snprintf(out, n, "CH %d", idx + 1);
	else if (idx < 48)       snprintf(out, n, "AUX %d", idx - 39);
	else if (idx < 64)       snprintf(out, n, "BUS %d", idx - 47);
	else if (idx < 68)       snprintf(out, n, "MAIN %d", idx - 63);
	else                     snprintf(out, n, "MTX %d", idx - 67);
}

static void update_sel_label(void) {
	char lbl[32], text[96];

	if (!g_connected || g_sel < 0) {
		SetWindowTextA(g_sellbl, "Selected:\r\n--");
		return;
	}
	if (!g_name_ok[g_sel]) refresh_name_col(g_sel, 1); /* one read, only if the name was never seen */
	index_label(g_sel, lbl, sizeof lbl);
	if (g_name[g_sel][0]) snprintf(text, sizeof text, "Selected:\r\n%s (%s)", lbl, g_name[g_sel]);
	else                  snprintf(text, sizeof text, "Selected:\r\n%s", lbl);
	SetWindowTextA(g_sellbl, text);
}

/* ---- setters (repaint only what changed, only the zone concerned) --------- */
static void set_mute(int s, int v) {
	if (g_mute[s] != v) {
		g_mute[s] = v;
		invalidate_zone(s, ZV_MUTE);
	}
}
static void set_solo(int s, int v) {
	if (g_solo[s] != v) {
		g_solo[s] = v;
		invalidate_zone(s, ZV_SOLO);
	}
}
static void set_dyn_on(int s, int v) {
	if (g_dyn_on[s] != v) {
		g_dyn_on[s] = v;
		invalidate_zone(s, ZV_METER);
	}
}
static void set_gate_on(int s, int v) {
	if (g_gate_on[s] != v) {
		g_gate_on[s] = v;
		invalidate_zone(s, ZV_METER);
	}
}
static void set_link(int s, int v) {
	if (g_link[s] != v) {
		g_link[s] = v;
		invalidate_zone(s, ZV_SCRIB);
	}
}
static void set_led(int s, int v) {
	if (g_led[s] != v) {
		g_led[s] = v;
		invalidate_zone(s, ZV_SCRIB);
	}
}
static void set_col(int s, int v) {
	if (g_col[s] != v) {
		g_col[s] = v;
		invalidate_zone(s, ZV_SCRIB);
	}
}

static void set_fdr(int s, float v) {
	if (g_fdr_ok[s] && ((g_fdr[s] < v + EPSIL) && (g_fdr[s] > v - EPSIL))) return;
	g_fdr[s] = v;
	g_fdr_ok[s] = 1;
	invalidate_zone(s, ZV_FDR);
}

static void set_pan(int s, float v) {
	if (g_pan_ok[s] && ((g_pan[s] < v + EPSIL) && (g_pan[s] > v - EPSIL))) return;
	g_pan[s] = v;
	g_pan_ok[s] = 1;
	invalidate_zone(s, ZV_PAN);
}

static void set_name(int s, const char *str) {
	g_name_ok[s] = 1;
	if (strncmp(g_name[s], str, sizeof g_name[s] - 1) == 0) return;
	snprintf(g_name[s], sizeof g_name[s], "%s", str);
	invalidate_zone(s, ZV_SCRIB);
	if (g_sel == s) update_sel_label();
}

/* wapi reports the selected strip with the console's own numbering, 1..76
 * (CH 1 = 1), and wants the same numbering when setting it. Convert to the
 * 0-based index used everywhere in this program. */
static int sel_index(int v) {
	return (v >= 1 && v <= 76) ? v - 1 : -1;
}

static void set_sel(int idx) {
	int old = g_sel;
	if (idx == g_sel) return;
	g_sel = idx;
	if (old >= 0) invalidate_zone(old, ZV_SELTOP);
	if (idx >= 0) invalidate_zone(idx, ZV_SELTOP);
	update_sel_label();
}

/* Forget meter values (after switching PRE/POST, changing bank, connecting). */
static void reset_strips_meters(void) {
	for (int i = 0; i < NSTRIP; i++) {
		g_lvl[i][0] = g_lvl[i][1] = NO_LEVEL;
		g_clip_until[i][0] = g_clip_until[i][1] = 0;
		g_clip_shown[i][0] = g_clip_shown[i][1] = 0;
		g_gate_gr[i] = g_dyn_gr[i] = 0.0f;
		g_gate_eng[i] = g_dyn_eng[i] = 0;
	}
	g_meter_mask = 0;
	invalidate_all();
}

/* Forget everything known about the console. */
static void reset_data(void) {
	for (int s = 0; s < NSRC; s++) {
		g_mute[s] = g_solo[s] = g_col[s] = g_led[s] = -1;
		g_fdr_ok[s] = 0;
		g_fdr[s] = 0;
		g_pan_ok[s] = 0;
		g_pan[s] = 0;
		g_name[s][0] = '\0';
		g_name_ok[s] = 0;
		g_name_dirty[s] = 0;
		g_dyn_on[s] = g_gate_on[s] = -1;
		g_link[s] = -1;
		g_loaded_at[s] = 0;
	}
	g_dirty_any = 0;
	g_stat_solo = -1;
	g_sel = -1;
	reset_strips_meters();
}

/* ---- connection --------------------------------------------------------- */

static void disconnect(const char *why) {
	stop_meter_thread(); /* before wClose(): the thread uses the session */
	if (g_connected) wClose();
	g_connected = 0;
	g_meter_port_ok = 0;
	g_drag = -1;
	g_drag_pend = 0;
	g_pdrag = -1;
	g_pdrag_pend = 0;
	g_edit_commit = 0; /* drop any half-typed name */
	finish_edit();
	reset_data();
	SetWindowTextA(g_connect, "Connect");
	update_sel_label();
	invalidate_all();
	set_status(why);
	update_clrsolo(); /* back to grey */
}


/* Read one source's / color & name */
static void refresh_name_col(int s, int name_only) {
	char buf[S_STRINGS];
	if (wGetTokenStringTimed(SRC[s].dname, buf, RESYNC_WAIT_US) == WSUCCESS) set_name(s, buf);
	if (name_only) return;
	int v;
	if (wGetTokenIntTimed(SRC[s].dcol, &v, RESYNC_WAIT_US) == WSUCCESS) set_col(s, v);
	if (wGetTokenIntTimed(SRC[s].led, &v, RESYNC_WAIT_US) == WSUCCESS) set_led(s, v ? 1 : 0); /* no $led token exists */
}

/* Read every value of one source from the console. The wapi getters return
 * WSUCCESS (1) when the value was read, so a timeout or error (0 or negative)
 * leaves the displayed value alone. */
static void read_source(int s) {
	int v;
	float f;

	if (wGetTokenIntTimed(SRC[s].mute, &v, RESYNC_WAIT_US) == WSUCCESS) set_mute(s, v);
	if (wGetTokenIntTimed(SRC[s].solo, &v, RESYNC_WAIT_US) == WSUCCESS) set_solo(s, v ? 1 : 0);
	if (!(g_drag >= 0 && s == g_base + g_drag) /* don't fight the mouse */
			&& wGetTokenFloatTimed(SRC[s].fdr, &f, RESYNC_WAIT_US) == WSUCCESS) set_fdr(s, f);
	if (HAS_PAN(s) && !(g_pdrag >= 0 && s == g_base + g_pdrag)
			&& wGetTokenFloatTimed(SRC[s].pan, &f, RESYNC_WAIT_US) == WSUCCESS) set_pan(s, f);
	if (HAS_DYN(s) && wGetTokenIntTimed(SRC[s].dyn_on, &v, RESYNC_WAIT_US) == WSUCCESS) set_dyn_on(s, v ? 1 : 0);
	if (HAS_GATE(s) && wGetTokenIntTimed(SRC[s].gate_on, &v, RESYNC_WAIT_US) == WSUCCESS) set_gate_on(s, v ? 1 : 0);
	if (HAS_LINK(s) && wGetTokenIntTimed(SRC[s].clink, &v, RESYNC_WAIT_US) == WSUCCESS) set_link(s, v ? 1 : 0);
	refresh_name_col(s, 0);
	g_loaded_at[s] = GetTickCount();
	if (g_loaded_at[s] == 0) g_loaded_at[s] = 1;
}

/* Bring the visible strips up to date. Sources already known (and kept current by
 * the console's events) are not read again, unless their data is older than STALE_MS:
 * changing bank to a bank seen before costs no network traffic. */
static void read_all(void) {
	int i, s, v;
	DWORD now = GetTickCount();

	for (i = 0; i < g_nvis; i++) {
		s = g_base + i;
		if (g_loaded_at[s] == 0 || now - g_loaded_at[s] > STALE_MS) read_source(s);
	}
	if (g_stat_solo < 0 && wGetTokenIntTimed($STAT_SOLO, &v, RESYNC_WAIT_US) == WSUCCESS) g_stat_solo = v ? 1 : 0;
	if (g_sel < 0 && wGetTokenIntTimed($CTL_$STAT_SELIDX, &v, RESYNC_WAIT_US) == WSUCCESS) set_sel(sel_index(v));
}

/* ---- meters (wapi metering API) ------------------------------------------ */
/* Bit of the wMid request mask of the V2 meter family for source s (console
 * strip index); its records add the gate LED and the dyn state. */
static int meter_bit(int s) {
	if (s >= 76) return 80 + (s - 76); /* DCA (V1 family, bytes 10-11): in/out words only */
	/* The 30-byte table in the documentation puts the V2 families at bytes 20-29; */
	if (s < 40) return 160 + s;        /* channel V2: bytes 20-24 */
	if (s < 48) return 200 + (s - 40); /* aux V2:     byte 25     */
	if (s < 64) return 208 + (s - 48); /* bus V2:     bytes 26-27 */
	if (s < 68) return 224 + (s - 64); /* main V2:    byte 28     */
	return 232 + (s - 68);             /* matrix V2:  byte 29     */
}

/* Ask the console for the meters of the strips on screen. Called after
 * connecting and whenever the bank changes. */
static int eval_meters_bits(void) {
	unsigned char mb[30]; /* meter selection bit mask (30 bytes) */
	int i, s;

	memset(mb, 0, sizeof mb); /* only the V2 meter families are used */
	for (i = 0; i < g_nvis; i++) {
		s = meter_bit(g_base + i);
		mb[s >> 3] |= (unsigned char) (0x80 >> (s & 7));
	}
	/* meter request according to bits built above */
	if (wSetMetersRequest(g_meter_id, mb) != WSUCCESS) {
		set_status("Meters ID request refused, try reconnecting.");
		return 0;
	}
	return 1;
}

static int be16(const unsigned char *p) {
	return (short) ((p[0] << 8) | p[1]);
}

/* What a level meter shows is the number of lit LEDs (0..6): compare that, not the dB value. */
static inline int led_count(float db) {
	return (db >= -60.0f) + (db >= -30.0f) + (db >= -18.0f) + (db >= -12.0f) + (db >= -6.0f) + (db >= CLIP_DB);
}

/* Width in pixels of a gain-reduction bar (what is drawn). */
static inline int gr_px(float gr, float full) {
	int w = (int) (gr / full * 35.0f + 0.5f);
	return w > 35 ? 35 : w < 0 ? 0 : w;
}

/* Is a gain-reduction value high enough to count as "acting"? */
static inline int gr_lit(float gr) {
	return gr > 0.3f;
}

/* CLIP hold: 0 means "never set" (also safe when the tick count wraps). */
static inline int clip_active(DWORD until, DWORD now) {
	return until != 0 && (int) (until - now) > 0;
}

/* One meter datagram: <request id, 4 bytes> then, for each strip on screen in
 * order, a V2 record of 11 big-endian 16-bit words:
 *   0 input L, 1 input R, 2 output L, 3 output R   (1/256 dB)
 *   4 gate key, 5 gate gain, 6 gate LED (0/1)
 *   7 dyn key,  8 dyn gain,  9 dyn state (0/1), 10 automix gain
 * Gains: 1.0 (256) = 20 dB of reduction.
 * Strips whose drawn meter changes are flagged in g_meter_mask. */
#define V2_WORDS 11
static void parse_meters(const unsigned char *buf, int len) {
	int id, rec, i, k;
	DWORD now = GetTickCount();

	if (len < 4 || g_nvis <= 0) return;
	id = (buf[0] << 24) | (buf[1] << 16) | (buf[2] << 8) | buf[3];
	if (id != g_meter_id) return;
	rec = (len - 4) / g_nvis; /* bytes of meter data per strip */
	if (rec < (HAS_DYN(g_base) ? V2_WORDS * 2 : 8)) return; /* a DCA record is 4 words: pre L/R, post L/R */

	for (i = 0; i < g_nvis; i++) {
		const unsigned char *d = buf + 4 + i * rec;
		int s = g_base + i;
		int dyn = HAS_DYN(s), gate = HAS_GATE(s); /* DCA records stop after the four levels */
		float v[2];
		float gg = dyn ? fabsf((float) be16(d + 10)) / 256.0f * 20.0f : 0.0f;
		float dg = dyn ? fabsf((float) be16(d + 16)) / 256.0f * 20.0f : 0.0f;
		float ng, nd;
		int ge, de, changed = 0;

		if (g_meter_post) {
			v[0] = (float) be16(d + 4) / 256.0f;
			v[1] = (float) be16(d + 6) / 256.0f;
		} else {
			v[0] = (float) be16(d + 0) / 256.0f;
			v[1] = (float) be16(d + 2) / 256.0f;
		}
		for (k = 0; k < 2; k++) {
			int cl;
			if (v[k] >= CLIP_DB) g_clip_until[i][k] = now + CLIP_HOLD_MS;
			if (led_count(v[k]) != led_count(g_lvl[i][k])) changed = 1;
			cl = clip_active(g_clip_until[i][k], now); /* did the held CLIP LED change state? */
			if (cl != g_clip_shown[i][k]) {
				g_clip_shown[i][k] = cl;
				changed = 1;
			}
			g_lvl[i][k] = v[k];
		}
		ng = (gate && gg < 100.0f) ? gg : 0.0f;
		nd = dg < 100.0f ? dg : 0.0f;
		ge = gate && be16(d + 12) == 1;
		de = dyn && be16(d + 18) == 1;
		if (gr_px(ng, 20.0f) != gr_px(g_gate_gr[i], 20.0f) || gr_lit(ng) != gr_lit(g_gate_gr[i]) || ge != g_gate_eng[i]
				|| gr_px(nd, 18.0f) != gr_px(g_dyn_gr[i], 18.0f) || gr_lit(nd) != gr_lit(g_dyn_gr[i]) || de != g_dyn_eng[i])
			changed = 1;
		g_gate_gr[i] = ng;
		g_dyn_gr[i] = nd;
		g_gate_eng[i] = ge;
		g_dyn_eng[i] = de;
		if (changed) g_meter_mask |= 1u << i;
	}
}

/* Turn the flagged strips into repaints, at most one batch every METER_PAINT_MS. */
static void flush_meter_paint(void) {
	DWORD now = GetTickCount();
	int i;

	if (!g_meter_mask || now - g_meter_paint_t < METER_PAINT_MS) return;
	for (i = 0; i < g_nvis; i++)
		if (g_meter_mask & (1u << i)) invalidate_zone_i(i, ZV_METER);
	g_meter_mask = 0;
	g_meter_paint_t = now;
}

/* A frame is waiting (WM_METERS): use it, then free the buffer for the next one. */
static void meter_pump(void) {
	LONG n = g_mlen;

	if (n <= 0) return;
	if (g_connected && n == BANKS[g_bank].mRef) parse_meters(mBuf, (int) n); /* skips frames of the previous bank */
	InterlockedExchange(&g_mlen, 0);
	flush_meter_paint();
}

/* ---- connecting ---------------------------------------------------------- */
/* With an empty address, wOpen() searches the local network itself, connects to
 * the first WING that answers and writes that console's IP address into the
 * buffer we give it (so the buffer must be big enough for an address). */
static void do_connect(void) {
	char ip[S_STRINGS]; /* receives the IP when searching (an IPv4 address needs 16 bytes at most) */
	int searching;

	if (g_connected) {
		disconnect("Disconnected");
		return;
	}

	memset(ip, 0, sizeof ip);
	GetWindowTextA(g_ip, ip, sizeof ip);
	searching = (ip[0] == '\0');
	set_status( searching ? "Searching for a WING on the network..." : "Connecting...");
	UpdateWindow(g_status);

/* wOpen() returns WSUCCESS (1) on success, a negative werror code otherwise. */
	if (wOpen(ip) != WSUCCESS) {
		set_status( searching ? "No WING found. Type its IP address." : "Could not connect. Check IP and network.");
		return;
	}
	if (searching) SetWindowTextA(g_ip, ip); /* show the address that was found */
	g_connected = 1;
	SetWindowTextA(g_connect, "Disconnect");

	/* Set id and port based on time for meter requests */
	g_meter_id = (int) (time(NULL) % 5000) + 10000;
	if (wMeterUDPPort(g_meter_id) == WSUCCESS) {
		g_meter_port_ok = 1;
		if (eval_meters_bits()) start_meter_thread();
		read_all();
		update_sel_label();
		set_status("Connected.");
	} else  {
		set_status("Meters port access refused, try reconnecting.");
		return;
	}
}

/* ---- event handling ------------------------------------------------------ */
static int ev_int(const wTV *e) {
	return e->type == F32 ? (int) e->d.fdata : e->d.idata;
}

static float ev_float(const wTV *e) {
	return e->type == I32 ? (float) e->d.idata : e->d.fdata;
}

/* ClrSolo turns yellow while a solo is engaged (console status, or a visible strip). */
static void update_clrsolo(void) {
	int i, active = 0;

	if (g_connected) {
		active = (g_stat_solo == 1);
		for (i = 0; i < g_nvis; i++) if (g_solo[g_base + i] == 1) active = 1;
	}
	if (active != g_clr_shown) {
		g_clr_shown = active;
		if (g_clrsolo) InvalidateRect(g_clrsolo, NULL, FALSE);
	}
}

static void handle_event(const wTV *e) {
	TokEnt key, *t;
	int s;

	if (e->token == $CTL_$STAT_SELIDX) {
		set_sel(sel_index(ev_int(e)));
		return;
	}

	if (e->token == $STAT_SOLO) {
		g_stat_solo = ev_int(e) ? 1 : 0;
		return;
	}

	key.tok = (int) e->token;
	t = (TokEnt*) bsearch(&key, g_tt, (size_t) g_ntt, sizeof(TokEnt), tt_find_cmp);
	if (!t) return;
	s = t->src;
	switch (t->fld) {
	case F_MUTE:  set_mute(s, ev_int(e) ? 1 : 0); break;
	case F_SOLO:  set_solo(s, ev_int(e) ? 1 : 0); break;
	case F_DCOL:  set_col(s, ev_int(e)); break; /* $col: what is displayed */
	case F_COL:   g_name_dirty[s] = 1; g_dirty_any = 1; break; /* strip's own colour: re-read $col */
	case F_LED:   set_led(s, ev_int(e) ? 1 : 0); break;
	case F_DYN:   set_dyn_on(s, ev_int(e) ? 1 : 0); break;
	case F_GATE:  set_gate_on(s, ev_int(e) ? 1 : 0); break;
	case F_LINK:  set_link(s, ev_int(e) ? 1 : 0); g_name_dirty[s] = 1; g_dirty_any = 1; break;
	case F_FDR:   if (!(g_drag >= 0 && s == g_base + g_drag)) set_fdr(s, ev_float(e)); break;
	case F_PAN:   if (!(g_pdrag >= 0 && s == g_base + g_pdrag)) set_pan(s, ev_float(e)); break;
	case F_DNAME: /* $name is truly representing what's on WING scribbles */
		set_name(s, (e->type == S32 && e->d.sdata) ? e->d.sdata : "");
		break;
	default: break;
	}
}

/* Send the fader value that the mouse reached (at most once per tick while dragging). */
static void flush_drag(void) {
	if (g_drag >= 0 && g_drag_pend) {
		g_drag_pend = 0;
		if (g_connected) wSetTokenFloat(TOK(g_drag).fdr, g_drag_last);
	}
	if (g_pdrag >= 0 && g_pdrag_pend) {
		g_pdrag_pend = 0;
		if (g_connected) wSetTokenFloat(TOK(g_pdrag).pan, g_pdrag_last);
	}
}

/* One tick of the event loop: runs every TICK_MS while connected. */
static wTV g_tv[MAX_EVENTS];
static void pump_events(void) {
	int n, k, s;

	flush_drag();
	if ((n = wGetParsedEventsTimed(g_tv, MAX_EVENTS, EVENT_WAIT_US)) > 0) {
		/* parse events and update state accordingly */
		for (k = 0; k < n; k++) {
			handle_event(&g_tv[k]);
			/* free wapi storage if needed */
			if (g_tv[k].type == S32 && g_tv[k].d.sdata) free(g_tv[k].d.sdata);
		}

		if (g_dirty_any) { /* names flagged by events above */
			g_dirty_any = 0;
			for (s = 0; s < NSRC; s++)
				if (g_name_dirty[s]) {
					g_name_dirty[s] = 0;
					if ((s >= g_base && s < g_base + g_nvis) || s == g_sel) {
						refresh_name_col(s, 0);
					} else {
						g_loaded_at[s] = 0; /* not on screen: re-read when its bank is shown */
					}
				}
		}
		if (n > MAX_EVENTS - 20) { /* the buffer was full: some events may be lost, read everything again */
			set_status("Events overflow: resynchronizing.");
			for (s = 0; s < NSRC; s++) g_loaded_at[s] = 0;
			g_stat_solo = -1;
			read_all();
			{
				int v;
				if (wGetTokenIntTimed($CTL_$STAT_SELIDX, &v, RESYNC_WAIT_US) == WSUCCESS) set_sel(sel_index(v));
			}
			set_status("Connected.");
		}
		update_clrsolo();
	}
	flush_meter_paint(); /* repaints held back by METER_PAINT_MS */
}

/* ---- actions ------------------------------------------------------------ */
static void toggle_mute(int i) {
	int s = g_base + i;
	int muted = g_mute[s]; /* the state we track: the console pushes every change */
	if (muted != 0 && muted != 1) wGetTokenInt(SRC[s].mute, &muted); /* unknown: ask once */
	if (muted != 0 && muted != 1) {
		set_status("No answer from console.");
		return;
	}
	wSetTokenInt(SRC[s].mute, muted ? 0 : 1);
	set_mute(s, muted ? 0 : 1); /* instant feedback; the console confirms via an event */
}

static void select_strip(int i) {
	if (g_base + i >= 76) return; /* the console's selected-strip index has no DCA */
	wSetTokenInt($CTL_$STAT_SELIDX, g_base + i + 1); /* console numbering: CH 1 = 1 */
	set_sel(g_base + i);
}

static void toggle_dyn(int i) {
	int s = g_base + i;
	int on = (g_dyn_on[s] == 1) ? 0 : 1;
	if (!HAS_DYN(s)) return;
	wSetTokenInt(SRC[s].dyn_on, on);
	set_dyn_on(s, on);
}

static void toggle_gate(int i) {
	int s = g_base + i;
	int on = (g_gate_on[s] == 1) ? 0 : 1;
	if (!HAS_GATE(s)) return;
	wSetTokenInt(SRC[s].gate_on, on);
	set_gate_on(s, on);
}

/* Toggle "link to source". The name shown may change with it, so re-read it. */
static void toggle_link(int i) {
	int s = g_base + i;
	int clink = (g_link[s] == 1) ? 0 : 1;
	if (!HAS_LINK(s) || g_link[s] < 0) return;
	wSetTokenInt(SRC[s].clink, clink);
	set_link(s, clink);
	g_name_dirty[s] = 1;
	g_dirty_any = 1;
}

/* Clear every solo: switch off the solo of all sources (not only the strips
 * on screen) that have it on. Stops at the first token that does not answer. */
static void clear_solo(void) {
	int s;

	if (!g_connected) return;
	/* 'brute force' clear all solos */
	for (s = 0; s < NSRC; s++) {
		wSetTokenInt(SRC[s].solo, 0);
		set_solo(s, 0); /* the console confirms via an event */
	}
	update_clrsolo();
}

static void toggle_solo(int i) {
	int s = g_base + i;
	int on = (g_solo[s] == 1) ? 0 : 1;
	wSetTokenInt(SRC[s].solo, on);
	set_solo(s, on); /* the console confirms via an event */
}

/* ---- fader: mouse position <-> dB ---------------------------------------- */
static double db_from_t(double t) /* inverse of fader_t() */
{
	int k;
	if (t <= 0.012) return -144.0; /* bottom of the travel = -oo */
	if (t >= 1.0)   return 10.0;
	for (k = 1; k < NSC; k++)
		if (t <= SC_T[k])
			return SC_DB[k - 1] + (SC_DB[k] - SC_DB[k - 1]) * (t - SC_T[k - 1]) / (SC_T[k] - SC_T[k - 1]);
	return 10.0;
}

/* Immediate write (double-click to 0 dB). */
static void send_fader(int i, double db) {
	wSetTokenFloat(TOK(i).fdr, (float)db);
	set_fdr(g_base + i, (float)db);
}

/* Follow the mouse while a fader is being dragged: the display follows at once,
 * the value is sent by the next tick (flush_drag), so a fast drag costs one
 * network write per tick instead of one per mouse event. */
static void drag_fader(int y) {
	double t = (double) (Y_FDR_BOT - (y + g_drag_dy)) / (Y_FDR_BOT - Y_FDR_TOP);
	double db;

	if (g_drag < 0) return;
	if (t < 0.0) t = 0.0;
	if (t > 1.0) t = 1.0;
	db = db_from_t(t);
	if (db > -144.0) {
		db = (int) (db * 10.0 + (db >= 0 ? 0.5 : -0.5)) / 10.0; /* 0.1 dB steps */
		if (db > -0.4 && db < 0.4) db = 0.0;                    /* snap to unity */
	}
	if (((float) db > g_drag_last - EPSIL) && ((float) db < g_drag_last + EPSIL)) return; /* nothing new */
	g_drag_last = (float) db;
	g_drag_pend = 1;
	set_fdr(g_base + g_drag, (float) db);
}

/* Immediate write (double-click: pan back to center). */
static void send_pan(int i, float pan) {
	wSetTokenFloat(TOK(i).pan, pan);
	set_pan(g_base + i, pan);
}

/* Follow the mouse while a pan slider is dragged: the whole track (PAN_TRK_W pixels) is the range
 * -100 .. +100; the display follows at once, the value is sent by the next tick (flush_drag). */
static void drag_pan(int x) {
	float p;

	if (g_pdrag < 0) return;
	p = g_pdrag_p0 + (float) ((x - g_pdrag_x0) * 200.0 / PAN_TRK_W);
	if (p > 100.0f) p = 100.0f;
	if (p < -100.0f) p = -100.0f;
	p = (float) (int) (p + (p >= 0 ? 0.5f : -0.5f));
	if (p > -2.0f && p < 2.0f) p = 0.0f; /* snap to center */
	if ((p > g_pdrag_last - EPSIL) && (p < g_pdrag_last + EPSIL)) return; /* nothing new */
	g_pdrag_last = p;
	g_pdrag_pend = 1;
	set_pan(g_base + g_pdrag, p);
}

/* ---- inline name editor -------------------------------------------------- */
static LRESULT CALLBACK edit_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
	if (m == WM_KEYDOWN && (w == VK_RETURN || w == VK_ESCAPE)) {
		g_edit_commit = (w == VK_RETURN);
		SetFocus(g_wnd); /* ends editing via WM_KILLFOCUS */
		return 0;
	}
	if (m == WM_CHAR && (w == '\r' || w == 27))
		return 0; /* no beep */
	if (m == WM_KILLFOCUS && h == g_edit) {
		LRESULT r = CallWindowProcA(g_edit_oldproc, h, m, w, l);
		PostMessage(g_wnd, WM_APP, 0, 0); /* finish outside this callback */
		return r;
	}
	return CallWindowProcA(g_edit_oldproc, h, m, w, l);
}

static void finish_edit(void) {
	char buf[S_STRINGS];
	int i = g_edit_strip;
	HWND e = g_edit;

	if (!e) return;
	GetWindowTextA(e, buf, sizeof buf);
	g_edit = NULL;
	g_edit_strip = -1;
	DestroyWindow(e);

	if (g_edit_commit && g_connected && i >= 0 && i < g_nvis) {
		buf[16] = '\0'; /* WING names: 16 characters max */
		if (wSetTokenString(TOK(i).name, buf) == WSUCCESS) {
			/* Read the $name back into buf[], so the strip shows what the console scribble holds. */
			buf[0] = '\0';
			if (wGetTokenStringTimed(TOK(i).dname, buf, RESYNC_WAIT_US) == WSUCCESS) {
				buf[sizeof buf - 1] = '\0';
				set_name(g_base + i, buf);
			}
		}
	}
}

static void start_edit(int i) {
	int sx = strip_x(i);

	if (!g_connected) return;
	g_edit_commit = 1; /* leaving the box also commits */
	g_edit_strip = i;
	g_edit = CreateWindowExA(0, "EDIT", g_name[g_base + i],
	WS_CHILD | WS_VISIBLE | WS_BORDER | ES_CENTER | ES_AUTOHSCROLL, sx + 4,
			Y_SCRIB + 22, STRIP_W - 8, 28, g_wnd, NULL, GetModuleHandle(NULL), NULL);
	SendMessage(g_edit, WM_SETFONT, (WPARAM) g_font, TRUE);
	SendMessage(g_edit, EM_SETLIMITTEXT, 16, 0);
	g_edit_oldproc = (WNDPROC) SetWindowLongPtrA(g_edit, GWLP_WNDPROC, (LONG_PTR) edit_proc);
	SetFocus(g_edit);
	SendMessage(g_edit, EM_SETSEL, 0, -1);
}

/* ---- mouse hit-testing --------------------------------------------------- */
enum {Z_NONE, Z_SCRIB, Z_SEL, Z_SOLO, Z_MUTE, Z_FDR, Z_DYN, Z_GATE, Z_LINK, Z_PAN};

static int hit(int x, int y, int *zone) {
	int i;
	*zone = Z_NONE;
	for (i = 0; i < g_nvis; i++) {
		int sx = strip_x(i), bx = sx + X_BTN;
		if (x < sx || x >= sx + STRIP_W) continue;
		if (HAS_LINK(g_base + i) && x >= sx + LOCK_X - 3 && x < sx + LOCK_X + LOCK_W + 3
				&& y >= Y_SCRIB && y < Y_SCRIB + LOCK_H + 8)                       *zone = Z_LINK;
		else if (y >= Y_SCRIB && y < Y_SCRIB + H_SCRIB)                            *zone = Z_SCRIB;
		else if (x >= bx && x < bx + W_BTN && y >= Y_SEL && y < Y_SEL + H_SEL)     *zone = Z_SEL;
		else if (x >= bx && x < bx + W_BTN && y >= Y_SOLO && y < Y_SOLO + H_SOLO)  *zone = Z_SOLO;
		else if (x >= bx && x < bx + W_BTN && y >= Y_MUTE && y < Y_MUTE + H_MUTE)  *zone = Z_MUTE;
		else if (HAS_PAN(g_base + i) && x >= bx && x < bx + W_BTN && y >= Y_PAN && y < Y_PAN + H_PAN) *zone = Z_PAN;
		else if (x >= bx && x < bx + 30 && y >= Y_METER + 2 && y < Y_METER + 16 && HAS_DYN(g_base + i))   *zone = Z_DYN;
		else if (x >= bx&& x < bx + 30 && y >= Y_METER + 80 && y < Y_METER + 94 && HAS_GATE(g_base + i))  *zone = Z_GATE;
		else if (x >= sx + 11 && x < sx + 51 && y >= Y_FDR_TOP - H_FDR_EXT && y <= Y_FDR_BOT + H_FDR_EXT) *zone = Z_FDR;
		return i;
	}
	return -1;
}

/* Left button pressed. */
static void click(int x, int y) {
	int zone, i;

	SetFocus(g_wnd); /* commits a name being edited */
	if (!g_connected) return;
	i = hit(x, y, &zone);
	if (i < 0) return;

	switch (zone) {
	case Z_SEL:
		select_strip(i);
		break;
	case Z_SOLO:
		toggle_solo(i);
		break;
	case Z_MUTE:
		toggle_mute(i);
		break;
	case Z_DYN:
		toggle_dyn(i);
		break;
	case Z_GATE:
		toggle_gate(i);
		break;
	case Z_PAN: {
		int s = g_base + i;
		g_pdrag = i;
		g_pdrag_x0 = x;
		g_pdrag_p0 = g_pan_ok[s] ? g_pan[s] : 0.0f;
		g_pdrag_last = 1e30f;
		g_pdrag_pend = 0;
		SetCapture(g_wnd);
		break;
	}
	case Z_FDR: {
		int s = g_base + i;
		int cy = g_fdr_ok[s] ? fader_y(fader_t(g_fdr[s])) : 0;
		/* grabbing the handle keeps its offset; clicking the track jumps to it */
		g_drag_dy = (g_fdr_ok[s] && y >= cy - 14 && y <= cy + 14) ? cy - y : 0;
		g_drag = i;
		g_drag_last = 1e30f;
		g_drag_pend = 0;
		SetCapture(g_wnd);
		drag_fader(y);
		break;
	}
	default:
		break;
	}
}

/* Left button double-clicked: scribble strip = rename, fader = back to 0 dB, pan = center. */
static void dblclick(int x, int y) {
	int zone, i;

	if (!g_connected) return;
	i = hit(x, y, &zone);
	if (i < 0) return;
	if (zone == Z_LINK)       toggle_link(i);   /* a single click does nothing here */
	else if (zone == Z_SCRIB) start_edit(i);
	else if (zone == Z_FDR)   send_fader(i, 0.0);
	else if (zone == Z_PAN)   send_pan(i, 0.0f);
	else                      click(x, y);      /* fast double-tap on a button */
}

/* End of a fader or pan drag: the last value always reaches the console. */
static void end_drag(void) {
	if (g_drag >= 0 || g_pdrag >= 0) {
		flush_drag();
		g_drag = -1;
		g_pdrag = -1;
		if (GetCapture() == g_wnd) ReleaseCapture();
	}
}

/* ---- banks --------------------------------------------------------------- */
static void set_bank(int b) {
	g_edit_commit = 0; /* drop a half-typed name */
	finish_edit();
	end_drag();

	SendMessage(g_wnd, WM_SETREDRAW, FALSE, 0); /* no intermediate (blank) paint: */
	g_bank = b;                                  /* the new bank appears once, with its data */
	g_base = BANKS[b].base;
	g_nvis = BANKS[b].count;
	reset_strips_meters(); /* meter values belong to the old bank; per-source state is kept */
	apply_layout(); /* window width follows the strip count (still not drawing) */
	SendMessage(g_wnd, WM_SETREDRAW, TRUE, 0);
	if (g_connected) {
		read_all(); /* only sources never read, or too old */
		if (eval_meters_bits() != WSUCCESS) set_status("Meters error, try reconnecting.");
	}
	update_sel_label();
	/* invalidates the whole window and its children, bank buttons included */
	RedrawWindow(g_wnd, NULL, NULL, RDW_INVALIDATE | RDW_FRAME | RDW_UPDATENOW | RDW_ALLCHILDREN);
}

/* ---- drawing ------------------------------------------------------------ */
static void fill_rect(HDC dc, int x, int y, int w, int h, COLORREF c) {
	RECT r = {x, y, x + w, y + h};
	SetBkColor(dc, c); /* no brush objects: much cheaper */
	ExtTextOutA(dc, 0, 0, ETO_OPAQUE, &r, NULL, 0, NULL);
}

/* Text with the font selected on the spot (for occasional use). */
static void text(HDC dc, HFONT f, COLORREF c, int x, int y, int w, int h, UINT flags, const char *s) {
	RECT r = {x, y, x + w, y + h};
	HGDIOBJ old = SelectObject(dc, f);
	SetBkMode(dc, TRANSPARENT);
	SetTextColor(dc, c);
	DrawTextA(dc, s, -1, &r, flags | DT_SINGLELINE | DT_NOPREFIX);
	SelectObject(dc, old);
}

/* Text with the font already selected and transparent background already set. */
static void txt(HDC dc, COLORREF c, int x, int y, int w, int h, UINT flags, const char *s) {
	RECT r = {x, y, x + w, y + h};
	SetTextColor(dc, c);
	DrawTextA(dc, s, -1, &r, flags | DT_SINGLELINE | DT_NOPREFIX);
}

static void button(HDC dc, int x, int y, int w, int h, COLORREF fill, COLORREF txtc, const char *s) {
	RECT r = {x, y, x + w, y + h};
	fill_rect(dc, x, y, w, h, fill);
	DrawEdge(dc, &r, EDGE_RAISED, BF_RECT);
	text(dc, g_smallbold, txtc, x, y, w, h, DT_CENTER | DT_VCENTER, s);
}

/* Same, with g_smallbold already selected in dc. */
static void button_ns(HDC dc, int x, int y, int w, int h, COLORREF fill, COLORREF txtc, const char *s) {
	RECT r = {x, y, x + w, y + h};
	fill_rect(dc, x, y, w, h, fill);
	DrawEdge(dc, &r, EDGE_RAISED, BF_RECT);
	txt(dc, txtc, x, y, w, h, DT_CENTER | DT_VCENTER, s);
}

static double fader_t(double db) {
	int k;
	if (db <= SC_DB[0])       return 0.0;
	if (db >= SC_DB[NSC - 1]) return 1.0;
	for (k = 1; k < NSC; k++)
		if (db <= SC_DB[k])
			return SC_T[k - 1] + (SC_T[k] - SC_T[k - 1]) * (db - SC_DB[k - 1]) / (SC_DB[k] - SC_DB[k - 1]);
	return 1.0;
}

static int fader_y(double t) {
	return Y_FDR_BOT - (int) (t * (Y_FDR_BOT - Y_FDR_TOP) + 0.5);
}

/* ---- cached artwork -------------------------------------------------------- */
/* Everything in a meter panel and a fader scale that never changes is drawn once
 * into two off-screen bitmaps (sprites) and copied with BitBlt afterwards; text is
 * the most expensive GDI operation, and none is left in the per-frame meter drawing.
 *   g_spr : [0, H_METER)     meter panel: black, 12 unlit LEDs, six level labels
 *           then 6 rows of GR_H: DYN row (unavailable / off / on), GATE row (same).
 *   g_sprf: fader track, tick marks and dB labels. */
static void build_sprites(void) {
	static const char *lab[6] = {"CLIP", "-6", "-12", "-18", "-30", "-60"};
	static const WCHAR inf[] = {'-', 0x221E, 0};
	HDC sdc = GetDC(g_wnd);
	int k, r, v, y, y0, tx = 30;
	char buf[32];

	/* meter panel + DYN/GATE rows */
	g_spr = CreateCompatibleDC(sdc);
	g_sprbmp = CreateCompatibleBitmap(sdc, MTR_W, SPR_H);
	SelectObject(g_spr, g_sprbmp);
	fill_rect(g_spr, 0, 0, MTR_W, H_METER, RGB(0, 0, 0));
	for (k = 0; k < 6; k++) {
		y = 18 + k * 10;
		fill_rect(g_spr, 4, y, 20, 8, RGB(46, 48, 52));
		fill_rect(g_spr, 54, y, 20, 8, RGB(46, 48, 52));
		text(g_spr, g_tiny, RGB(200, 200, 200), 24, y - 2, 30, 12, DT_CENTER | DT_VCENTER, lab[k]);
	}
	for (r = 0; r < 2; r++)
		for (v = 0; v < 3; v++) {
			y0 = H_METER + (r * 3 + v) * GR_H;
			fill_rect(g_spr, 0, y0, GR_W, GR_H, RGB(0, 0, 0));
			if (v == 0) { /* processor not available on this strip: empty row */
				fill_rect(g_spr, 0, y0, 26, GR_H, RGB(26, 27, 30));
				fill_rect(g_spr, 28, y0 + 3, 44, 8, RGB(26, 27, 30));
			} else {
				fill_rect(g_spr, 0, y0, 26, GR_H, RGB(34, 35, 39));
				text(g_spr, g_tiny, v == 2 ? RGB(240, 200, 0) : RGB(120, 120, 120), 0, y0, 26, GR_H,
						DT_CENTER | DT_VCENTER, r == 0 ? "DYN" : "GATE");
				fill_rect(g_spr, 28, y0 + 3, 35, 8, RGB(30, 31, 34));  /* gain-reduction bar background */
				fill_rect(g_spr, 64, y0 + 3, 8, 8, RGB(60, 30, 32));   /* unlit LED */
			}
		}

	/* fader track, scale and labels: coordinates are strip-relative (sx = 0) */
	g_sprf = CreateCompatibleDC(sdc);
	g_sprfbmp = CreateCompatibleBitmap(sdc, FSP_W, FSP_H);
	SelectObject(g_sprf, g_sprfbmp);
	SetViewportOrgEx(g_sprf, -FSP_X, -FSP_Y, NULL);
	fill_rect(g_sprf, FSP_X, FSP_Y, FSP_W, FSP_H, C_BG);
	fill_rect(g_sprf, tx - 2, Y_FDR_TOP - 6, 4, Y_FDR_BOT - Y_FDR_TOP + 12, RGB(0, 0, 0));
	for (k = 0; k < (int) (sizeof SCALE_LABELS / sizeof SCALE_LABELS[0]); k++) {
		y = fader_y(fader_t(SCALE_LABELS[k]));
		fill_rect(g_sprf, 49, y, 5, 1, RGB(40, 40, 40));
		snprintf(buf, sizeof buf, "%d", SCALE_LABELS[k]);
		text(g_sprf, g_small, RGB(30, 30, 30), 55, y - 8, 22, 16, DT_RIGHT | DT_VCENTER, buf);
	}
	fill_rect(g_sprf, 49, Y_FDR_BOT, 5, 1, RGB(40, 40, 40));
	{
		RECT rr = {55, Y_FDR_BOT - 8, 77, Y_FDR_BOT + 8};
		HGDIOBJ old = SelectObject(g_sprf, g_small);
		SetBkMode(g_sprf, TRANSPARENT);
		SetTextColor(g_sprf, RGB(30, 30, 30));
		DrawTextW(g_sprf, inf, -1, &rr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
		SelectObject(g_sprf, old);
	}
	SetViewportOrgEx(g_sprf, 0, 0, NULL);
	ReleaseDC(g_wnd, sdc);
}

static void free_sprites(void) {
	if (g_spr) DeleteDC(g_spr);
	if (g_sprf) DeleteDC(g_sprf);
	if (g_sprbmp) DeleteObject(g_sprbmp);
	if (g_sprfbmp) DeleteObject(g_sprfbmp);
	g_spr = g_sprf = NULL;
	g_sprbmp = g_sprfbmp = NULL;
}

/* Persistent back buffer, as large as the client area: recreated only when the
 * window size changes (bank change), not on every WM_PAINT. */
static void ensure_backbuffer(void) {
	RECT cr;
	HDC sdc;
	HBITMAP nb, ob;
	int w, h;

	GetClientRect(g_wnd, &cr);
	w = cr.right - cr.left;
	h = cr.bottom - cr.top;
	if (g_mem && w == g_mem_w && h == g_mem_h) return;
	if (w < 1) w = 1;
	if (h < 1) h = 1;
	sdc = GetDC(g_wnd);
	if (!g_mem) g_mem = CreateCompatibleDC(sdc);
	nb = CreateCompatibleBitmap(sdc, w, h);
	ob = (HBITMAP) SelectObject(g_mem, nb);
	if (g_membmp) DeleteObject(ob); /* ob is our previous bitmap (not the DC's stock one) */
	g_membmp = nb;
	g_mem_w = w;
	g_mem_h = h;
	ReleaseDC(g_wnd, sdc);
}

/* DYN / GATE row dynamic part: the label colour and the empty bar and LED come from
 * the sprite; the red LED lights while the console reports the processor engaged (gate
 * closed / dynamics acting), the bar shows the gain reduction (grows from the right).
 * Nothing lights while the processor is off. */
static void gr_dyn(HDC dc, int x, int y, float gr, float full, int eng, int on) {
	int w = (on == 0) ? 0 : gr_px(gr, full);
	int lit = on != 0 && (eng || gr_lit(gr));
	if (w > 0) fill_rect(dc, x + 63 - w, y + 3, w, 8, RGB(235, 40, 40));
	if (lit) fill_rect(dc, x + 64, y + 3, 8, 8, RGB(235, 40, 40));
}

static void draw_meter(HDC dc, int i, int x) {
	static const float thr[6] = {-1.0f, -6.0f, -12.0f, -18.0f, -30.0f, -60.0f};
	static const COLORREF lit[6] = {RGB(255, 40, 40), RGB(240, 220, 0), RGB(
			240, 220, 0), RGB(240, 220, 0), RGB(40, 210, 60), RGB(40, 210, 60)};
	int s = g_base + i, k, v;
	DWORD now = GetTickCount();

	BitBlt(dc, x - 2, Y_METER, MTR_W, H_METER, g_spr, 0, 0, SRCCOPY);
	v = !HAS_DYN(s) ? 0 : (g_dyn_on[s] == 1 ? 2 : 1);
	BitBlt(dc, x, Y_METER + 2, GR_W, GR_H, g_spr, 0, H_METER + v * GR_H, SRCCOPY);
	if (HAS_DYN(s)) gr_dyn(dc, x, Y_METER + 2, g_dyn_gr[i], 18.0f, g_dyn_eng[i], g_dyn_on[s]);
	v = !HAS_GATE(s) ? 0 : (g_gate_on[s] == 1 ? 2 : 1);
	BitBlt(dc, x, Y_METER + 80, GR_W, GR_H, g_spr, 0, H_METER + (3 + v) * GR_H, SRCCOPY);
	if (HAS_GATE(s)) gr_dyn(dc, x, Y_METER + 80, g_gate_gr[i], 20.0f, g_gate_eng[i], g_gate_on[s]);

	for (k = 0; k < 6; k++) {
		int y = Y_METER + 18 + k * 10;
		int on0 = g_lvl[i][0] >= thr[k], on1 = g_lvl[i][1] >= thr[k];
		if (k == 0) {/* CLIP: held for CLIP_HOLD_MS */
			on0 = on0 || clip_active(g_clip_until[i][0], now);
			on1 = on1 || clip_active(g_clip_until[i][1], now);
		}
		if (on0) fill_rect(dc, x + 2, y, 20, 8, lit[k]);   /* unlit LEDs are already in the sprite */
		if (on1) fill_rect(dc, x + 52, y, 20, 8, lit[k]);
	}
}

/* Small lock: closed = linked to the source, open = custom (not linked). */
static void draw_lock(HDC dc, int x, int y, int linked, COLORREF c) {
	fill_rect(dc, x, y + 6, LOCK_W, 7, c);               /* body */
	fill_rect(dc, x + 2, y, 6, 2, c);                    /* shackle: top bar */
	fill_rect(dc, x + 2, y, 2, 6, c);                    /*          left post */
	if (linked) fill_rect(dc, x + 6, y, 2, 6, c);        /* closed: right post reaches the body */
	else        fill_rect(dc, x + 6, y, 2, 2, c);        /* open: right post is lifted */
}

static int zone_dirty(const RECT *dirty, int i, int zone) {
	RECT z, x;
	zone_rect(i, zone, &z);
	return IntersectRect(&x, dirty, &z);
}

/* Pan slider: a dark rounded box holding a "bow tie" (two triangles meeting at the centre, one per side).
 * The part of the bow tie between the centre and the thumb is filled in blue, the thumb is a white bar.
 * y = top of the slider (PAN_SL_H high). */
static void draw_pan(HDC dc, int sx, int y, int ok, float pan) {
	int bx = sx + X_BTN, cx = sx + STRIP_W / 2, half = PAN_TRK_W / 2, cy = y + PAN_SL_H / 2;
	int xb = cx + (int) ((ok ? pan : 0.0f) / 100.0f * half + ((ok && pan < 0.0f) ? -0.5f : 0.5f));
	int dx = xb > cx ? xb - cx : cx - xb, hh = 7;   /* hh: half height of the bow tie at its ends */
	POINT tri[3];
	HGDIOBJ op, ob;

	fill_rect(dc, sx + 4, y, STRIP_W - 8, PAN_SL_H + 1, C_BG);
	op = SelectObject(dc, g_pen_pan);
	ob = SelectObject(dc, g_br_pan_box);
	RoundRect(dc, bx, y, bx + W_BTN, y + PAN_SL_H, 6, 6);
	SelectObject(dc, GetStockObject(NULL_PEN));
	SelectObject(dc, g_br_pan_tri);
	tri[0].x = cx - half;  tri[0].y = cy - hh;  tri[1].x = cx - half;  tri[1].y = cy + hh;  tri[2].x = cx;  tri[2].y = cy;
	Polygon(dc, tri, 3);                        /* left side */
	tri[0].x = cx + half;  tri[1].x = cx + half;
	Polygon(dc, tri, 3);                        /* right side */
	if (ok && dx > 0) {                         /* filled part: from the centre to the thumb */
		SelectObject(dc, g_br_pan_val);
		tri[0].x = cx;  tri[0].y = cy;
		tri[1].x = xb;  tri[1].y = cy - hh * dx / half;
		tri[2].x = xb;  tri[2].y = cy + hh * dx / half;
		Polygon(dc, tri, 3);
	}
	SelectObject(dc, op);
	SelectObject(dc, ob);
	fill_rect(dc, xb - 2, y + 1, 4, PAN_SL_H - 2, ok ? RGB(255, 255, 255) : RGB(110, 110, 114)); /* thumb */
}

/* Draw strip i, limited to the zones that intersect the dirty rectangle. The
 * font is selected once per run of text, not once per string. */
static void draw_strip(HDC dc, int i, const RECT *dirty) {
	int s = g_base + i;
	int sx = strip_x(i), bx = sx + X_BTN, tx = sx + 30, y;
	int sel = (g_sel == s);
	COLORREF sc = (g_led[s] != 0 && g_col[s] >= 1 && g_col[s] <= NCOLORS) ? WCOL[g_col[s]] : WCOL[0]; /* light off: dark grey */
	COLORREF mc = g_mute[s] == 1 ? C_MUTED : g_mute[s] == 0 ? C_LIVE : C_UNKNOWN;
	char buf[32];
	/* dark text on light colours, white text on dark ones */
	COLORREF tc = (299 * GetRValue(sc) + 587 * GetGValue(sc) + 114 * GetBValue(sc)) / 1000 > 150 ?
			RGB(20, 20, 20) : RGB(255, 255, 255);
	HGDIOBJ oldfont = SelectObject(dc, g_bold);

	SetBkMode(dc, TRANSPARENT);

	/* scribble strip (white outline when this is the selected source) */
	if (zone_dirty(dirty, i, ZV_SCRIB)) {
		fill_rect(dc, sx + 1, Y_SCRIB - 3, STRIP_W - 2, H_SCRIB + 6, sel ? RGB(255, 255, 255) : C_BG);
		fill_rect(dc, sx + 4, Y_SCRIB, STRIP_W - 8, H_SCRIB, sc);
		src_label(s, buf, sizeof buf);
		SelectObject(dc, g_bold);
		txt(dc, tc, sx + 9, Y_SCRIB + 3, STRIP_W - 18, 20, DT_LEFT, buf);
		SelectObject(dc, g_font);
		txt(dc, tc, sx + 6, Y_SCRIB + 24, STRIP_W - 12, 32, DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS, g_name[s]);
		if (HAS_LINK(s) && g_link[s] >= 0) draw_lock(dc, sx + LOCK_X, Y_SCRIB + 4, g_link[s] != 0, tc);
	}

	/* SELECT / SOLO / MUTE */
	if (zone_dirty(dirty, i, ZV_SEL) || zone_dirty(dirty, i, ZV_SOLO) || zone_dirty(dirty, i, ZV_MUTE)) {
		SelectObject(dc, g_smallbold);
		if (zone_dirty(dirty, i, ZV_SEL)) {
			if (s >= 76) /* a DCA cannot be selected: grayed out */
				button_ns(dc, bx, Y_SEL, W_BTN, H_SEL, RGB(150, 150, 152), RGB(110, 110, 112), "SELECT");
			else
				button_ns(dc, bx, Y_SEL, W_BTN, H_SEL, sel ? C_SELECT : C_DARK, sel ? RGB(0, 0, 0) : RGB(255, 255, 255), "SELECT");
		}
		if (zone_dirty(dirty, i, ZV_SOLO))
			button_ns(dc, bx, Y_SOLO, W_BTN, H_SOLO, g_solo[s] == 1 ? C_SOLO : C_DARK, g_solo[s] == 1 ? RGB(0, 0, 0) : RGB(255, 255, 255), "SOLO");
		if (zone_dirty(dirty, i, ZV_MUTE))
			button_ns(dc, bx, Y_MUTE, W_BTN, H_MUTE, mc, RGB(255, 255, 255), "MUTE");
	}

	if (zone_dirty(dirty, i, ZV_METER)) draw_meter(dc, i, bx);
	if (HAS_PAN(s) && zone_dirty(dirty, i, ZV_PAN)) draw_pan(dc, sx, Y_PAN, g_pan_ok[s], g_pan[s]);

	/* fader track and dB scale (cached), handle and numeric readout */
	if (zone_dirty(dirty, i, ZV_FDR)) {
		BitBlt(dc, sx + FSP_X, FSP_Y, FSP_W, FSP_H, g_sprf, 0, 0, SRCCOPY);
		if (g_fdr_ok[s]) {
			RECT hr;
			y = fader_y(fader_t(g_fdr[s]));
			hr.left = tx - 17;
			hr.right = tx + 17;
			hr.top = y - 14;
			hr.bottom = y + 14;
			fill_rect(dc, hr.left, hr.top, 34, 28, RGB(58, 58, 62));
			DrawEdge(dc, &hr, EDGE_RAISED, BF_RECT);
			fill_rect(dc, hr.left + 4, y - 1, 26, 2, RGB(255, 255, 255));
		}
		fill_rect(dc, sx + 10, Y_FDR_READ, STRIP_W - 20, H_FDR_READ, RGB(30, 30, 32));
		if (!g_fdr_ok[s])          snprintf(buf, sizeof buf, "--");
		else if (g_fdr[s] <= -90)  snprintf(buf, sizeof buf, "-oo");
		else                       snprintf(buf, sizeof buf, "%.1f dB", g_fdr[s]);
		SelectObject(dc, g_font);
		txt(dc, RGB(255, 255, 255), sx + 10, Y_FDR_READ, STRIP_W - 20, H_FDR_READ, DT_CENTER | DT_VCENTER, buf);
	}
	SelectObject(dc, oldfont);
}

static int rect_hits(const RECT *a, int x, int y, int w, int h) {
	return a->left < x + w && a->right > x && a->top < y + h && a->bottom > y;
}

static void paint(HWND hwnd) {
	PAINTSTRUCT ps;
	HDC dc;
	RECT pr;
	int i, w, h;

	dc = BeginPaint(hwnd, &ps);
	pr = ps.rcPaint;
	w = pr.right - pr.left;
	h = pr.bottom - pr.top;
	if (w <= 0 || h <= 0) {
		EndPaint(hwnd, &ps);
		return;
	}

	ensure_backbuffer();
	SelectClipRgn(g_mem, NULL);
	IntersectClipRect(g_mem, pr.left, pr.top, pr.right, pr.bottom); /* draw only the dirty area */

	fill_rect(g_mem, pr.left, pr.top, w, h, C_BG);
	/* vertical line between the bank buttons and the first group of strips */
	if (rect_hits(&pr, (X_MARGIN + BANK_W + STRIP_X0 + 4) / 2 - 1, STRIP_TOP, 2, STRIP_BOT - STRIP_TOP))
		fill_rect(g_mem, (X_MARGIN + BANK_W + STRIP_X0 + 4) / 2 - 1, STRIP_TOP, 2,
		STRIP_BOT - STRIP_TOP, RGB(120, 118, 112));
	for (i = 1; i * GROUP < g_nvis; i++) { /* group dividers */
		int dx = strip_x(i * GROUP) - GROUP_GAP / 2 - 1;
		if (rect_hits(&pr, dx, STRIP_TOP, 2, STRIP_BOT - STRIP_TOP))
			fill_rect(g_mem, dx, STRIP_TOP, 2, STRIP_BOT - STRIP_TOP, RGB(120, 118, 112));
	}
	for (i = 0; i < g_nvis; i++) {
		int sx = strip_x(i);
		if (sx + STRIP_W < pr.left || sx > pr.right)
			continue; /* not in the dirty area */
		draw_strip(g_mem, i, &pr);
	}

	BitBlt(dc, pr.left, pr.top, w, h, g_mem, pr.left, pr.top, SRCCOPY);
	SelectClipRgn(g_mem, NULL);
	EndPaint(hwnd, &ps);
}

/* ---- window ------------------------------------------------------------- */
static HWND make(const char *cls, const char *txtc, DWORD style, int x, int y, int w, int h, HWND parent, int id) {
	HWND c = CreateWindowExA(0, cls, txtc, WS_CHILD | WS_VISIBLE | style, x, y,
			w, h, parent, (HMENU) (INT_PTR) id, GetModuleHandle(NULL), NULL);
	SendMessage(c, WM_SETFONT, (WPARAM) g_font, TRUE);
	return c;
}

static HFONT mkfont(int px, int weight) {
	return CreateFontA(-px, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
}

static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
	int k;

	switch (msg) {
	case WM_CREATE:
		g_wnd = hwnd;
		g_bg = CreateSolidBrush(C_BG);
		g_br_pan_box = CreateSolidBrush(RGB(30, 30, 34));
		g_br_pan_tri = CreateSolidBrush(RGB(84, 84, 90));
		g_br_pan_val = CreateSolidBrush(RGB(40, 140, 255));
		g_pen_pan = CreatePen(PS_SOLID, 1, RGB(12, 12, 14));
		g_font = mkfont(15, FW_NORMAL);
		g_bold = mkfont(17, FW_BOLD);
		g_small = mkfont(12, FW_NORMAL);
		g_smallbold = mkfont(13, FW_BOLD);
		g_tiny = mkfont(10, FW_BOLD);
		reset_data();
		build_sprites(); /* needs the fonts */

		make("STATIC", "IP", 0, X_MARGIN, 16, 20, 24, hwnd, 0);
		g_ip = make("EDIT", "", WS_BORDER | ES_AUTOHSCROLL,
		X_MARGIN + 24, 12, 136, 28, hwnd, ID_IP); /* room for 16 characters */
		g_connect = make("BUTTON", "Connect", BS_PUSHBUTTON,
		X_MARGIN + 164, 12, 80, 28, hwnd, ID_CONNECT);

		g_metermode = make("BUTTON", "Meters: PRE", BS_OWNERDRAW,
		X_MARGIN + 248, 12, 92, 28, hwnd, ID_METERMODE);
		g_clrsolo = make("BUTTON", "ClrSolo", BS_OWNERDRAW,
		X_MARGIN + 344, 12, 64, 28, hwnd, ID_CLEARSOLO);

		for (k = 0; k < NBANK; k++)
			g_bankbtn[k] = make("BUTTON", BANKS[k].label, BS_OWNERDRAW,
			X_MARGIN, bank_y(k), BANK_W, 28, hwnd, ID_BANK0 + k);

		g_sellbl = make("STATIC", "Selected:\r\n--", 0, X_MARGIN, bank_y(NBANK - 1) + 36,
				BANK_W, Y_STATUS - bank_y(NBANK - 1) - 40, hwnd, ID_SELLBL);
		SendMessage(g_sellbl, WM_SETFONT, (WPARAM) g_font, TRUE);
		g_status = make("STATIC", "Not connected", 0,
		X_MARGIN, Y_STATUS, 680, H_STATUS, hwnd, ID_STATUS);
		return 0;

	case WM_ERASEBKGND: { /* paint() draws everything; only newly exposed area (window growing) needs a fill */
		RECT er;
		GetClientRect(hwnd, &er);
		FillRect((HDC) wp, &er, g_bg);
		return 1;
	}

	case WM_CTLCOLORSTATIC:
		SetBkColor((HDC) wp, C_BG);
		return (LRESULT) g_bg;

	case WM_PAINT:
		paint(hwnd);
		return 0;

	case WM_METERS: /* the meter thread has a frame ready */
		meter_pump();
		return 0;

	case WM_LBUTTONDOWN:
		click((short) LOWORD(lp), (short) HIWORD(lp));
		return 0;

	case WM_LBUTTONDBLCLK:
		dblclick((short) LOWORD(lp), (short) HIWORD(lp));
		return 0;

	case WM_MOUSEMOVE:
		if (g_drag >= 0 && (wp & MK_LBUTTON)) drag_fader((short) HIWORD(lp));
		else if (g_pdrag >= 0 && (wp & MK_LBUTTON)) drag_pan((short) LOWORD(lp));
		return 0;

	case WM_LBUTTONUP:
	case WM_CAPTURECHANGED:
		end_drag();
		return 0;

	case WM_APP: /* name editor lost focus */
		finish_edit();
		return 0;

	case WM_STARTUP: /* look for a console at start-up (the address box is empty) */
		do_connect();
		return 0;

	case WM_DRAWITEM: {
		const DRAWITEMSTRUCT *di = (const DRAWITEMSTRUCT *) lp;
		if (di->CtlID == ID_CLEARSOLO) {
			button(di->hDC, 0, 0, di->rcItem.right, di->rcItem.bottom,
					g_clr_shown ? C_SOLO : C_DARK, g_clr_shown ? RGB(0, 0, 0) : RGB(255, 255, 255), "ClrSolo");
			return TRUE;
		}
		if (di->CtlID == ID_METERMODE) {
			button(di->hDC, 0, 0, di->rcItem.right, di->rcItem.bottom,
					g_meter_post ? RGB(190, 70, 70) : RGB(70, 150, 80), RGB(255, 255, 255),
					g_meter_post ? "Meters: POST" : "Meters: PRE");
			return TRUE;
		}
		if (di->CtlID >= ID_BANK0 && di->CtlID < ID_BANK0 + (UINT) NBANK) {
			int kk = (int) (di->CtlID - ID_BANK0), on = (kk == g_bank);
			button(di->hDC, 0, 0, di->rcItem.right, di->rcItem.bottom,
					on ? C_SOLO : C_DARK, on ? RGB(0, 0, 0) : RGB(255, 255, 255), BANKS[kk].label);
			return TRUE;
		}
		break;
	}

	case WM_COMMAND:
		if (LOWORD(wp) == ID_CONNECT)        do_connect();
		else if (LOWORD(wp) == ID_CLEARSOLO) clear_solo();
		else if (LOWORD(wp) == ID_METERMODE) {
			/* PRE fader (input) <-> POST fader (output) */
			g_meter_post = !g_meter_post;
			SetWindowTextA(g_metermode, g_meter_post ? "Meters: POST" : "Meters: PRE");
			reset_strips_meters();
		} else if (LOWORD(wp) >= ID_BANK0 && LOWORD(wp) < ID_BANK0 + NBANK && HIWORD(wp) == BN_CLICKED)
			set_bank(LOWORD(wp) - ID_BANK0);
		return 0;

	case WM_DESTROY:
		stop_meter_thread(); /* before wClose(): the thread uses the session */
		if (g_connected)
			wClose();
		g_connected = 0;
		free_sprites();
		if (g_mem) DeleteDC(g_mem);
		if (g_membmp) DeleteObject(g_membmp);
		g_mem = NULL;
		g_membmp = NULL;
		DeleteObject(g_font);
		DeleteObject(g_bold);
		DeleteObject(g_small);
		DeleteObject(g_smallbold);
		DeleteObject(g_tiny);
		DeleteObject(g_bg);
		DeleteObject(g_br_pan_box);
		DeleteObject(g_br_pan_tri);
		DeleteObject(g_br_pan_val);
		DeleteObject(g_pen_pan);
		PostQuitMessage(0);
		Mainloop = 0;
		return 0;

	default:
		break;
	}
	return DefWindowProcA(hwnd, msg, wp, lp);
}

/* ---- command line ---------------------------------------------------------- */
static char g_opt_ip[S_STRINGS]; /* -i value, empty = search the network */

static const char USAGE[] =
		"Usage: wpanel [-i <ip address>] [-p <panel>] [-h]\n\n"
		"  -i  IP address of the WING console (default: search the network)\n"
		"  -p  strips shown at launch (default: ch1-12):\n"
		"      ch1-12(ch)  ch13-24  ch25-36  ch37-40\n"
		"      ch1-16  ch17-32  ch33-40\n"
		"      aux1-8)aux)  bus1-8  bus9-16  bus1-16(bus)\n"
		"      main1-4(main)  mtx1-8(mtx)  dca1-16(dca)";

/* Lower case, without blanks: "CH 1-12" and "ch1-12" compare equal. */
static void norm_name(const char *in, char *out, size_t n) {
	size_t k = 0;
	for (; *in && k + 1 < n; in++) {
		if (*in == ' ' || *in == '_') continue;
		out[k++] = (char) ((*in >= 'A' && *in <= 'Z') ? *in + 32 : *in);
	}
	out[k] = '\0';
}

/* Panel name -> index in BANKS, or -1. Besides the button labels, a few spellings
 * for the same banks are accepted. */
static int find_bank(const char *arg) {
	static const struct {const char *name; int bank;} alias[] = {
			{"ch", 0}, {"aux", 7}, {"bus", 10}, {"main", 11}, {"mtx", 12}, {"dca", 13}};
	char a[32], b[32];
	int k;

	norm_name(arg, a, sizeof a);
	for (k = 0; k < NBANK; k++) {
		norm_name(BANKS[k].label, b, sizeof b);
		if (strcmp(a, b) == 0) return k;
	}
	for (k = 0; k < (int) (sizeof alias / sizeof alias[0]); k++)
		if (strcmp(a, alias[k].name) == 0) return alias[k].bank;
	return -1;
}

/* Returns 1 to go on, 0 to quit (help shown, or a bad option reported). */
static int parse_args(void) {
	int k, b;
	char msg[512];

	for (k = 1; k < __argc; k++) {
		const char *o = __argv[k], *v;
		char opt;

		if (o[0] != '-' && o[0] != '/') goto bad;
		opt = (char) ((o[1] >= 'A' && o[1] <= 'Z') ? o[1] + 32 : o[1]);
		if (opt == 'h' || opt == '?') {
			MessageBoxA(NULL, USAGE, "wpanel", MB_OK | MB_ICONINFORMATION);
			return 0;
		}
		if (opt != 'i' && opt != 'p') goto bad;
		if (o[2]) v = o + 2;                        /* -i192.168.1.5 */
		else if (k + 1 < __argc) v = __argv[++k];   /* -i 192.168.1.5 */
		else {
			snprintf(msg, sizeof msg, "Option %s needs a value.\n\n%s", o, USAGE);
			MessageBoxA(NULL, msg, "wpanel", MB_OK | MB_ICONERROR);
			return 0;
		}
		if (opt == 'i') {
			snprintf(g_opt_ip, sizeof g_opt_ip, "%s", v);
		} else {
			if ((b = find_bank(v)) < 0) {
				snprintf(msg, sizeof msg, "Unknown panel \"%s\".\n\n%s", v, USAGE);
				MessageBoxA(NULL, msg, "wpanel", MB_OK | MB_ICONERROR);
				return 0;
			}
			g_bank = b; /* the window is created with this bank showing */
			g_base = BANKS[b].base;
			g_nvis = BANKS[b].count;
		}
	}
	return 1;
bad:
	snprintf(msg, sizeof msg, "Unknown argument \"%s\".\n\n%s", __argv[k], USAGE);
	MessageBoxA(NULL, msg, "wpanel", MB_OK | MB_ICONERROR);
	return 0;
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show) {
	WNDCLASSA wc = {0};
	DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
	int client_w, client_h;
	RECT rc;
	HWND hwnd;
	MSG m;
	DWORD last_tick = 0;
	(void) prev;
	(void) cmd;

	if (!parse_args()) return 0;
	init_sources();
	client_w = client_width(g_nvis);
	client_h = Y_STATUS + H_STATUS + BOTTOM_PAD;
	rc.left = rc.top = 0;
	rc.right = client_w;
	rc.bottom = client_h;
	memset(&m, 0, sizeof m);

	AdjustWindowRect(&rc, style, FALSE);

	wc.style = CS_DBLCLKS;
	wc.lpfnWndProc = wndproc;
	wc.hInstance = inst;
	wc.hCursor = LoadCursor(NULL, IDC_ARROW);
	wc.lpszClassName = "wpanelWnd";
	RegisterClassA(&wc);

	FreeConsole();

	hwnd = CreateWindowExA(0, wc.lpszClassName, WPANEL_TITLE, style, CW_USEDEFAULT, CW_USEDEFAULT,
			rc.right - rc.left, rc.bottom - rc.top, NULL, NULL, inst, NULL);
	if (g_opt_ip[0]) SetWindowTextA(g_ip, g_opt_ip); /* -i: do_connect() uses the address box */
	apply_layout();
	ShowWindow(hwnd, show);
	UpdateWindow(hwnd);
	PostMessage(hwnd, WM_STARTUP, 0, 0);

	while (Mainloop) {
		/* Sleep until a message arrives (mouse, paint, meter frame...) or, while
		 * connected, until the next event tick. Disconnected: no timeout at all,
		 * the process uses no CPU until the user does something. */
		MsgWaitForMultipleObjectsEx(0, NULL, g_connected ? TICK_MS : INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
		while (PeekMessage(&m, NULL, 0, 0, PM_REMOVE)) {
			if (m.message == WM_QUIT) {
				Mainloop = 0;
				break;
			}
			TranslateMessage(&m);
			DispatchMessage(&m);
		}
		if (!Mainloop) break;

		/* application is kept subscribing to WING; run the event tick (not more than ~2 per TICK_MS) */
		if (g_connected) {
			DWORD now = GetTickCount();
			if (now - last_tick >= TICK_MS / 2) {
				last_tick = now;
				pump_events();
			}
		}
	}
	return (int) m.wParam;
}
