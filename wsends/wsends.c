/*
 * wsends.c - a "who feeds this output" mixer for a Behringer WING, using wapi.
 * wsends - (c) 2026 - Patrick-Gilles Maillot
 * Windows (Win32) GUI. Built on the same base as wpanel.
 *
 *   gcc -O3 -Wall -I<wapi include dir> -o wsends.exe wsends.c \
 *       -L<wapi lib dir> -lwapi -lws2_32 -lgdi32 -mwindows
 *
 * The right-hand strip is the OUTPUT being edited (a BUS, a MATRIX or a MAIN, chosen in the
 * top bar): scribble (name, colour), meter, DYN state, MUTE and the output fader.
 * The strips on the left are the SOURCES feeding that output. Each shows what it sends to it:
 *   - send fader (level)
 *   - ON / OFF of the send
 *   - PRE / POST / GRP (group, light blue): click cycles PRE -> POST -> GRP for channel and
 *     aux sends to a bus; the other sends only have PRE / POST
 *   - pan knob and its OFF / ON / REV selector. These exist only for channel and aux
 *     sends to a bus: for every other send the pan controls are not shown. With the selector
 *     on ON or REV the knob is grayed out and cannot be moved: it shows the pan of the channel
 *     (aux) itself, as held by the WING (mirrored for REV).
 * A column of buttons at the left chooses which sources are shown (same idea as wpanel):
 *   CH by 8, by 12, by 16, AUX 1-8, BUS 1-8, 9-16, 1-16, and MAIN 1-4 (the only sources a
 *   matrix has besides buses). Banks that cannot feed the chosen output are grayed out.
 *   When the output is a bus, that bus is left out of the bank (a bus cannot send to itself).
 *
 * What can feed what on the WING:
 *   output BUS n  : CH, AUX (with pan), other BUS
 *   output MTX n  : BUS, MAIN
 *   output MAIN n : CH, AUX, BUS
 *
 * Almost everything is two-way: changes made on the WING show up here and vice versa.
 *
 * Mouse: drag a fader or click on its track to set a level, double-click a fader for 0 dB.
 *        Drag the pan knob up or down, double-click it to center.
 *
 * History:
 * v 0.1.0: Initial version
 * v 0.1.1: Output choice lock (-l); -p renamed -s
 *          PRE -> POST -> GRP cycle on sends that have a MODE; GRP in light blue
 *          Pan knob grayed out and not editable while the pan link is ON or REV; it follows the console
 * v 0.1.2: Linked pan knob shows the channel's own pan (mirrored for REV), read from the console
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>

#include "../wapi/wapi.h"
#include "../wapi/wext.h"

/* ---- configuration ------------------------------------------------------ */
#define EPSIL          0.001     /* epsilon value for float comparisons      */
#define TICK_MS        20        /* event loop period (ms) while connected   */
#define EVENT_WAIT_US  500       /* max time one tick waits for events (us)  */
#define MAX_EVENTS     1024      /* events buffer (to support scene loading) */
#define RESYNC_WAIT_US 25000     /* per-token wait during a read (us)        */
#define STALE_MS       60000     /* cached send older than this is re-read when shown */
#define S_STRINGS      24        /* size of strings arrays                   */

#define METER_RENEW_MS 4000      /* WING meters stop after 5 s  (ms)           */
#define METER_PAINT_MS 33        /* max one meter repaint per this many (ms)   */
#define METER_WAIT_US  50000     /* blocking wait for meter data (us)          */
#define METER_SETTLE_MS 200      /* ignore meter frames this long after a new request */
#define METER_REC      26        /* datagram: request id (4) + one V2 record (22) */
#define CLIP_HOLD_MS   750       /* CLIP LED stays lit this long after a peak  */
#define CLIP_DB       (-1.0f)    /* level that counts as clipping              */

/* ---- sources and outputs -------------------------------------------------
 * Global ids (same numbering as wpanel): 0..39 = CH 1..40, 40..47 = AUX 1..8,
 * 48..63 = BUS 1..16, 64..67 = MAIN 1..4, 68..75 = MTX 1..8.
 * Sources are 0..67. An output is one of: BUS 1..16 (o = 0..15), MTX 1..8 (o = 16..23),
 * MAIN 1..4 (o = 24..27). */
#define NSRC_IN 68
#define NSRC    76
#define NOUT    28

typedef struct {
	wtoken mute, fdr, dname, dcol, led, dyn_on, col, clink, pan;
} Src;
static Src SRC[NSRC];

#define LINK_CH(N)     CH_##N##_CLINK     /* the source link exists on CH and AUX only */
#define LINK_AUX(N)   AUX_##N##_CLINK
#define LINK_BUS(N)   0
#define LINK_MAIN(N)  0
#define LINK_MTX(N)   0
#define SFIELDS(P, N) {P##_##N##_MUTE, P##_##N##_FDR, P##_##N##_$NAME, P##_##N##_$COL, \
                       P##_##N##_LED, P##_##N##_DYN_ON, P##_##N##_COL, LINK_##P(N), P##_##N##_PAN}

/* Tokens of one family sit at a constant distance in wapi.h's enum: describe the
 * first two strips, the rest follows. */
static void add_family(int first, int count, Src a, Src b) {
	wtoken *pa = (wtoken*) &a, *pb = (wtoken*) &b;
	int k, f;

	for (k = 0; k < count; k++) {
		wtoken *out = (wtoken*) &SRC[first + k];
		for (f = 0; f < (int) (sizeof(Src) / sizeof(wtoken)); f++)
			out[f] = (wtoken) ((int) pa[f] + k * ((int) pb[f] - (int) pa[f]));
	}
}

static void init_sources(void) {
#define FAMILY(P, FIRST, COUNT) add_family(FIRST, COUNT, (Src)SFIELDS(P, 1), (Src)SFIELDS(P, 2))
	FAMILY(CH, 0, 40);
	FAMILY(AUX, 40, 8);
	FAMILY(BUS, 48, 16);
	FAMILY(MAIN, 64, 4);
	FAMILY(MTX, 68, 8);
#undef FAMILY
}

/* ---- send tokens: source s -> output o ------------------------------------
 * Same trick: a token is the one of (source 0, send 0) moved by a constant distance per
 * source and per destination. */
typedef struct {
	wtoken on, lvl;
	wtoken pre;           /* PRE is a plain on/off (buses, mains)               */
	wtoken mode;          /* PRE / POST / GRP tap, channel and aux sends to a bus */
	wtoken plink, pan;    /* pan: channel and aux sends to a bus only            */
} SendTok;

#define TK(a, b, c, s, d) ((wtoken) ((int) (a) + (s) * ((int) (b) - (int) (a)) + (d) * ((int) (c) - (int) (a))))
#define SENDTK(P, F, s, d) TK(P##_1_SEND_1_##F,   P##_2_SEND_1_##F,   P##_1_SEND_2_##F,   s, d)
#define MXTK(P, F, s, d)   TK(P##_1_SEND_MX1_##F, P##_2_SEND_MX1_##F, P##_1_SEND_MX2_##F, s, d)
#define MAINTK(P, F, s, d) TK(P##_1_MAIN_1_##F,   P##_2_MAIN_1_##F,   P##_1_MAIN_2_##F,   s, d)

#define FILL_PAN(P, s, d)  do { t->on = SENDTK(P, ON, s, d); t->lvl = SENDTK(P, LVL, s, d); \
                                t->mode = SENDTK(P, MODE, s, d); t->plink = SENDTK(P, PLINK, s, d); \
                                t->pan = SENDTK(P, PAN, s, d); } while (0)
#define FILL_BUS(s, d)     do { t->on = SENDTK(BUS, ON, s, d); t->lvl = SENDTK(BUS, LVL, s, d); \
                                t->pre = SENDTK(BUS, PRE, s, d); } while (0)
#define FILL_MX(P, s, d)   do { t->on = MXTK(P, ON, s, d); t->lvl = MXTK(P, LVL, s, d); \
                                t->pre = MXTK(P, PRE, s, d); } while (0)
#define FILL_MAIN(P, s, d) do { t->on = MAINTK(P, ON, s, d); t->lvl = MAINTK(P, LVL, s, d); \
                                t->pre = MAINTK(P, PRE, s, d); } while (0)

/* 1 and the tokens in *t if source s can feed output o, else 0. */
static int send_tokens(int s, int o, SendTok *t) {
	memset(t, 0, sizeof *t);
	if (s < 0 || s >= NSRC_IN) return 0;
	if (o < 16) {                                   /* output is a BUS */
		if (s < 40)      FILL_PAN(CH, s, o);
		else if (s < 48) FILL_PAN(AUX, s - 40, o);
		else if (s < 64) { if (s - 48 == o) return 0; FILL_BUS(s - 48, o); }
		else return 0;
	} else if (o < 24) {                            /* output is a MATRIX */
		if (s >= 48 && s < 64)      FILL_MX(BUS, s - 48, o - 16);
		else if (s >= 64 && s < 68) FILL_MX(MAIN, s - 64, o - 16);
		else return 0;
	} else {                                        /* output is a MAIN */
		if (s < 40)      FILL_MAIN(CH, s, o - 24);
		else if (s < 48) FILL_MAIN(AUX, s - 40, o - 24);
		else if (s < 64) FILL_MAIN(BUS, s - 48, o - 24);
		else return 0;
	}
	return 1;
}

static int out_gid(int o) {
	return o < 16 ? 48 + o : o < 24 ? 68 + (o - 16) : 64 + (o - 24);
}

static void out_label(int o, char *out, size_t n) {
	if (o < 16)      snprintf(out, n, "BUS %d", o + 1);
	else if (o < 24) snprintf(out, n, "MTX %d", o - 15);
	else             snprintf(out, n, "MAIN %d", o - 23);
}

/* Short number shown on a source strip. */
static void src_label(int s, char *out, size_t n) {
	if (s < 40)      snprintf(out, n, "%d", s + 1);
	else if (s < 48) snprintf(out, n, "A%d", s - 39);
	else if (s < 64) snprintf(out, n, "B%d", s - 47);
	else             snprintf(out, n, "M%d", s - 63);
}

/* ---- the console's enumerated values ----------------------------------------
 * PRE/POST/GRP (MODE) and the pan selector (PLINK) can be strings or integers
 * depending on the token; both are handled, from the token's own type.
 * Internal state: mode 0 = POST, 1 = PRE, 2 = GRP; pan selector 0 = OFF, 1 = ON, 2 = REV.
 * If the console numbers them differently, change the two int tables. */
static const char *const MODE_STR[3] = {"POST", "PRE", "GRP"};
static const int MODE_INT[3] = {1, 0, 2};
static const char *const PLINK_STR[3] = {"OFF", "ON", "REV"};
static const int PLINK_INT[3] = {0, 1, 2};
static wtype g_ty_mode = I32, g_ty_plink = I32;

static int str_ieq(const char *a, const char *b) {
	for (; *a && *b; a++, b++) {
		char x = (char) ((*a >= 'a' && *a <= 'z') ? *a - 32 : *a);
		char y = (char) ((*b >= 'a' && *b <= 'z') ? *b - 32 : *b);
		if (x != y) return 0;
	}
	return *a == *b;
}

static int dec_enum(int is_str, const char *sv, int iv, const char *const *strs, const int *ints) {
	int k;
	for (k = 0; k < 3; k++)
		if (is_str ? (sv && str_ieq(sv, strs[k])) : iv == ints[k]) return k;
	return -1;
}

static int read_enum(wtoken tok, wtype ty, const char *const *strs, const int *ints) {
	char buf[S_STRINGS];
	int v;
	if (ty == S32) {
		buf[0] = '\0';
		if (wGetTokenStringTimed(tok, buf, RESYNC_WAIT_US) != WSUCCESS) return -1;
		return dec_enum(1, buf, 0, strs, ints);
	}
	if (wGetTokenIntTimed(tok, &v, RESYNC_WAIT_US) != WSUCCESS) return -1;
	return dec_enum(0, NULL, v, strs, ints);
}

static void write_enum(wtoken tok, wtype ty, int state, const char *const *strs, const int *ints) {
	char buf[S_STRINGS];
	if (ty == S32) {
		snprintf(buf, sizeof buf, "%s", strs[state]);
		wSetTokenString(tok, buf);
	} else {
		wSetTokenInt(tok, ints[state]);
	}
}

/* ---- token -> (id, field) table, for event dispatch ---------------------- */
enum {F_SON, F_SLVL, F_SPRE, F_SMODE, F_SPAN, F_SPLINK, F_CPAN, /* send fields (id = source); F_CPAN: the source's own pan */
	F_NAME, F_COL, F_LED, F_CCOL,                           /* scribble (source or output) */
	F_MUTE, F_FDR, F_DYN};                                  /* output strip                */
typedef struct {
	int tok;
	int prio;           /* insertion order: first one wins when a token is shared */
	short id;
	short fld;
} TokEnt;
static TokEnt g_tt[1280];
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

static void tt_add(int *n, wtoken tok, int id, int f) {
	if (tok == 0 || *n >= (int) (sizeof g_tt / sizeof g_tt[0])) return;
	g_tt[*n].tok = (int) tok;
	g_tt[*n].prio = *n;
	g_tt[*n].id = (short) id;
	g_tt[*n].fld = (short) f;
	(*n)++;
}

/* ---- banks: which sources the strips are showing ----------------------- */
enum {FAM_CH, FAM_AUX, FAM_BUS, FAM_MAIN};
typedef struct {
	const char *label;
	int fam, base, count;
} Bank;
static const Bank BANKS[] = {
		{"CH 1-8", FAM_CH, 0, 8}, {"CH 9-16", FAM_CH, 8, 8}, {"CH 17-24", FAM_CH, 16, 8},
		{"CH 25-32", FAM_CH, 24, 8}, {"CH 33-40", FAM_CH, 32, 8},
		{"CH 1-12", FAM_CH, 0, 12}, {"CH 13-24", FAM_CH, 12, 12}, {"CH 25-36", FAM_CH, 24, 12},
		{"CH 37-40", FAM_CH, 36, 4},
		{"CH 1-16", FAM_CH, 0, 16}, {"CH 17-32", FAM_CH, 16, 16},
		{"AUX 1-8", FAM_AUX, 40, 8},
		{"BUS 1-8", FAM_BUS, 48, 8}, {"BUS 9-16", FAM_BUS, 56, 8}, {"BUS 1-16", FAM_BUS, 48, 16},
		{"MAIN 1-4", FAM_MAIN, 64, 4}};
#define NBANK ((int)(sizeof(BANKS) / sizeof(Bank)))
#define BANK_CH12  5
#define BANK_BUS8  12

#define NSTRIP 16          /* max number of source strips shown at once */
#define GROUP  4
#define IDX_OUT NSTRIP     /* strip index of the output strip           */

/* ---- layout (pixels) ----------------------------------------------------- */
#define WSENDS_VERSION "0.1.0"
#define WSENDS_TITLE   "wsends - (c) 2026 - Patrick-Gilles Maillot - v " WSENDS_VERSION

#define STRIP_W      90
#define GROUP_GAP    9
#define OUT_GAP      28           /* space between the sources and the output strip */
#define X_MARGIN     14
#define Y_MARGIN     8
#define H_BTN        28
#define X_BTN        8
#define W_BTN        (STRIP_W - 2 * X_BTN)
#define Y_SCRIB      48
#define H_SCRIB      60
#define Y_ON         (Y_SCRIB + H_SCRIB + Y_MARGIN)
#define Y_PRE        (Y_ON + H_BTN + 4)
#define Y_PAN        (Y_PRE + H_BTN + 4)
#define H_PAN        52           /* knob (34) + value text                    */
#define KNOB_R       17
#define Y_PMODE      (Y_PAN + H_PAN + 2)
#define H_PMODE      22
/* output strip */
#define Y_OMETER     Y_ON
#define H_METER      96
#define Y_OMUTE      (Y_OMETER + H_METER + Y_MARGIN)
#define H_OMUTE      38

#define H_FDR        210          /* fader height 10 to -oo                    */
#define H_FDR_EXT    18           /* extra area top and bottom of fader 10/-oo */
#define Y_FDR_TOP    (Y_PMODE + H_PMODE + 4 + H_FDR_EXT)
#define Y_FDR_BOT    (Y_FDR_TOP + H_FDR)
#define Y_FDR_READ   (Y_FDR_BOT + H_FDR_EXT)
#define H_FDR_READ   20
#define Y_STATUS     (Y_FDR_READ + H_FDR_READ + 4)
#define H_STATUS     18
#define STRIP_TOP    (Y_SCRIB - 6)
#define STRIP_BOT    (Y_FDR_READ + H_FDR_READ + 4)

#define H_BANK       25           /* bank button pitch (button is H_BANK - 3 high) */
#define BANK_W       84
#define STRIP_X0     (X_MARGIN + BANK_W + 14)
#define RIGHT_PAD    X_MARGIN
#define BOTTOM_PAD   6

/* cached artwork (sprites) geometry */
#define MTR_W        (W_BTN + 4)
#define GR_W         74
#define GR_H         14
#define SPR_H        (H_METER + 6 * GR_H)
#define FSP_X        26
#define FSP_W        54
#define FSP_Y        (Y_FDR_TOP - 8)
#define FSP_H        (H_FDR + 16)

enum {
	ID_IP = 101,
	ID_CONNECT,
	ID_OUT,
	ID_STATUS,
	ID_BANK0 = 300
};
#define WM_STARTUP   (WM_APP + 1)
#define WM_METERS    (WM_APP + 2)

#define C_BG        RGB(204, 201, 194)
#define C_DARK      RGB( 64,  64,  68)
#define C_MUTED     RGB(200,  40,  40)
#define C_UNKNOWN   RGB(130, 130, 130)
#define C_SOLO      RGB(245, 205,  50)
#define C_ON        RGB( 60, 160,  70)
#define C_PRE       RGB(232, 140,  30)
#define C_POST      RGB( 60,  96, 168)
#define C_GRP       RGB(130, 200, 240)   /* light blue */
#define C_REV       RGB(150,  70, 170)

/* WING color indices 1..18 (WING Remote Protocols document). Index 0: scribble off / unknown. */
#define NCOLORS 18
static const COLORREF WCOL[NCOLORS + 1] = {
RGB(64,  64,  68),
RGB(75, 100, 207), RGB(61, 130, 255), RGB(94, 60, 255), RGB(85, 204, 209), RGB(69, 176, 58),
RGB(158, 202, 0),  RGB(238, 221, 0),  RGB(182, 107, 33), RGB(207, 42, 67), RGB(241, 125, 123),
RGB(240, 68, 249), RGB(158, 64, 255), RGB(244, 185, 25), RGB(92, 196, 255), RGB(239, 94, 53),
RGB(104, 228, 163), RGB(112, 112, 112), RGB(224, 224, 224)
};

/* Fader law read off the console's scale: dB -> 0..1 handle position. */
static const double SC_DB[] = {-90, -60, -50, -40, -30, -20, -10, -5, 0, 5, 10};
static const double SC_T[] = {0, .061, .122, .183, .246, .373, .498, .622, .751, .878, 1.0};
#define NSC ((int)(sizeof SC_DB / sizeof SC_DB[0]))
static const int SCALE_LABELS[] = {10, 5, 0, -5, -10, -20, -30, -40, -50, -60};

/* ---- state -------------------------------------------------------------- */
static int Mainloop = 1;
static HWND g_wnd, g_ip, g_connect, g_status, g_outcb, g_bankbtn[NBANK];
static HFONT g_font, g_bold, g_small, g_smallbold, g_tiny;
static HBRUSH g_bg, g_br_knob, g_br_knob_off;
static HPEN g_pen_knob, g_pen_ind, g_pen_ind_off; /* *_off: knob followed from the console only (pan link ON / REV) */
static int g_connected = 0;

static int g_lock = 0;           /* locked [1] or open [0] output choice       */
static int g_out = 0;            /* output: 0..15 BUS, 16..23 MTX, 24..27 MAIN */
static int g_bank = BANK_CH12;   /* current bank                               */
static int g_vis[NSTRIP];        /* source id on each strip                    */
static int g_vpan[NSTRIP];       /* the strip has pan controls                 */
static int g_nvis = 0;           /* strips in use                              */

/* per-id values (id = global id 0..75): sources and the output strip */
static int g_mute[NSRC], g_col[NSRC], g_led[NSRC], g_dyn_on[NSRC];  /* -1 = unknown */
static float g_fdr[NSRC];
static int g_fdr_ok[NSRC];
static char g_name[NSRC][S_STRINGS];
static int g_name_ok[NSRC];
static int g_name_dirty[NSRC];
static int g_dirty_any;

/* per-source values of the sends to the current output */
static int g_son[NSRC_IN];       /* -1 unknown, 0, 1                        */
static int g_spre[NSRC_IN];      /* -1 unknown, 0 POST, 1 PRE, 2 GRP        */
static int g_splink[NSRC_IN];    /* -1 unknown, 0 OFF, 1 ON, 2 REV          */
static float g_slvl[NSRC_IN], g_span[NSRC_IN];
static int g_slvl_ok[NSRC_IN], g_span_ok[NSRC_IN];
static DWORD g_sk_at[NSRC_IN];   /* tick count of the last full read, 0 = never */
static int g_pan_dirty[NSRC_IN]; /* pan value to be read again (its link mode changed) */
static int g_dirty_pan;          /* at least one g_pan_dirty is set */
static float g_cpan[NSRC_IN];    /* the source's own (channel / aux) pan, followed by the send when linked */
static int g_cpan_ok[NSRC_IN];

/* With pan link ON or REV the console drives the send pan from the channel pan: the knob
 * is grayed out, it only follows the console. */
static int pan_locked(int s) {
	return g_splink[s] == 1 || g_splink[s] == 2;
}

/* Pan shown by the knob of source s, and whether it is known. Linked ON: the channel's pan;
 * linked REV: the same, mirrored (set PAN_REV_MIRROR to 0 if the console does not mirror it). */
#define PAN_REV_MIRROR 1
static int knob_value(int s, float *pan) {
	if (pan_locked(s) && g_cpan_ok[s]) {
		*pan = (g_splink[s] == 2 && PAN_REV_MIRROR) ? -g_cpan[s] : g_cpan[s];
		return 1;
	}
	*pan = g_span[s];
	return g_span_ok[s];
}

/* output strip meter */
#define NO_LEVEL (-128.0f)
static float g_lvl[2];
static float g_dyn_gr;
static int g_dyn_eng;
static int g_clip_shown[2];
static DWORD g_clip_until[2];
static int g_meter_dirty;
static DWORD g_meter_paint_t, g_meter_settle;
static int g_meter_port_ok;
static int g_meter_id;

/* mouse interaction state */
enum {DRAG_NONE, DRAG_FDR, DRAG_KNOB};
static int g_drag = DRAG_NONE;
static int g_drag_idx = -1;      /* strip being dragged (IDX_OUT for the output fader) */
static int g_drag_dy, g_drag_y0;
static float g_drag_p0;          /* pan value when the knob was grabbed */
static float g_drag_last;
static int g_drag_pend;

static HDC g_mem, g_spr, g_sprf;
static HBITMAP g_membmp, g_sprbmp, g_sprfbmp;
static int g_mem_w, g_mem_h;

static double fader_t(double db);
static int fader_y(double t);

/* ---- meter reading thread ----------------------------------------------- */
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

/* ---- geometry ------------------------------------------------------------ */
static int src_x(int i) {
	return STRIP_X0 + i * STRIP_W + (i / GROUP) * GROUP_GAP;
}

static int out_x(void) {
	int n = g_nvis > 0 ? g_nvis : 1;
	return src_x(n - 1) + STRIP_W + OUT_GAP;
}

static int strip_x(int i) {
	return i == IDX_OUT ? out_x() : src_x(i);
}

static int client_width(void) {
	return out_x() + X_BTN + W_BTN + RIGHT_PAD;
}

/* y of bank button k, with a gap between the groups of buttons */
static int bank_y(int k) {
	static const int grp[5] = {5, 9, 11, 12, 15}; /* first button of each group */
	int j, y = Y_SCRIB + k * H_BANK;
	for (j = 0; j < 5; j++)
		if (k >= grp[j]) y += 8;
	return y;
}

static void apply_layout(void) {
	DWORD style = (DWORD) GetWindowLong(g_wnd, GWL_STYLE);
	int cw = client_width();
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

/* ---- zones: repaint only what changed ----------------------------------- */
enum {ZV_SCRIB, ZV_ON, ZV_PRE, ZV_PAN, ZV_PMODE, ZV_FDR, ZV_METER, ZV_MUTE};

static void zone_rect(int i, int zone, RECT *r) {
	int sx = strip_x(i), bx = sx + X_BTN;

	switch (zone) {
	case ZV_SCRIB:
		r->left = sx + 1;  r->right = sx + STRIP_W - 1;
		r->top = Y_SCRIB - 3;  r->bottom = Y_SCRIB + H_SCRIB + 3;
		break;
	case ZV_ON:
		r->left = bx;  r->right = bx + W_BTN;
		r->top = Y_ON;  r->bottom = Y_ON + H_BTN;
		break;
	case ZV_PRE:
		r->left = bx;  r->right = bx + W_BTN;
		r->top = Y_PRE;  r->bottom = Y_PRE + H_BTN;
		break;
	case ZV_PAN:
		r->left = sx + 4;  r->right = sx + STRIP_W - 4;
		r->top = Y_PAN;  r->bottom = Y_PAN + H_PAN;
		break;
	case ZV_PMODE:
		r->left = bx;  r->right = bx + W_BTN;
		r->top = Y_PMODE;  r->bottom = Y_PMODE + H_PMODE;
		break;
	case ZV_METER:
		r->left = bx - 2;  r->right = bx + W_BTN + 2;
		r->top = Y_OMETER;  r->bottom = Y_OMETER + H_METER;
		break;
	case ZV_MUTE:
		r->left = bx;  r->right = bx + W_BTN;
		r->top = Y_OMUTE;  r->bottom = Y_OMUTE + H_OMUTE;
		break;
	default: /* ZV_FDR: track, scale, handle and numeric readout */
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

/* strip index showing global id g (a visible source, or the output), -1 if none */
static int idx_of(int g) {
	int i;
	if (g == out_gid(g_out)) return IDX_OUT;
	for (i = 0; i < g_nvis; i++)
		if (g_vis[i] == g) return i;
	return -1;
}

static void inv_gid(int g, int zone) {
	int i = idx_of(g);
	if (i >= 0) invalidate_zone_i(i, zone);
}

static void invalidate_all(void) {
	RECT r = {0, STRIP_TOP, client_width(), STRIP_BOT + 2};
	InvalidateRect(g_wnd, &r, FALSE);
}

/* ---- setters (repaint only what changed, only the zone concerned) --------- */
static void set_mute(int g, int v) {
	if (g_mute[g] != v) { g_mute[g] = v; inv_gid(g, ZV_MUTE); }
}
static void set_dyn_on(int g, int v) {
	if (g_dyn_on[g] != v) { g_dyn_on[g] = v; inv_gid(g, ZV_METER); }
}
static void set_led(int g, int v) {
	if (g_led[g] != v) { g_led[g] = v; inv_gid(g, ZV_SCRIB); }
}
static void set_col(int g, int v) {
	if (g_col[g] != v) { g_col[g] = v; inv_gid(g, ZV_SCRIB); }
}
static void set_fdr(int g, float v) {
	if (g_fdr_ok[g] && ((g_fdr[g] < v + EPSIL) && (g_fdr[g] > v - EPSIL))) return;
	g_fdr[g] = v;
	g_fdr_ok[g] = 1;
	inv_gid(g, ZV_FDR);
}
static void set_name(int g, const char *str) {
	g_name_ok[g] = 1;
	if (strncmp(g_name[g], str, sizeof g_name[g] - 1) == 0) return;
	snprintf(g_name[g], sizeof g_name[g], "%s", str);
	inv_gid(g, ZV_SCRIB);
}

static void set_son(int s, int v) {
	if (g_son[s] != v) { g_son[s] = v; inv_gid(s, ZV_ON); }
}
static void set_spre(int s, int v) {
	if (g_spre[s] != v) { g_spre[s] = v; inv_gid(s, ZV_PRE); }
}
static void set_splink(int s, int v) {
	if (g_splink[s] != v) {
		g_splink[s] = v;
		inv_gid(s, ZV_PMODE);
		inv_gid(s, ZV_PAN); /* the knob is grayed out / released with the link */
	}
}
static void set_slvl(int s, float v) {
	if (g_slvl_ok[s] && ((g_slvl[s] < v + EPSIL) && (g_slvl[s] > v - EPSIL))) return;
	g_slvl[s] = v;
	g_slvl_ok[s] = 1;
	inv_gid(s, ZV_FDR);
}
static void set_span(int s, float v) {
	if (g_span_ok[s] && ((g_span[s] < v + EPSIL) && (g_span[s] > v - EPSIL))) return;
	g_span[s] = v;
	g_span_ok[s] = 1;
	inv_gid(s, ZV_PAN);
}
static void set_cpan(int s, float v) {
	if (g_cpan_ok[s] && ((g_cpan[s] < v + EPSIL) && (g_cpan[s] > v - EPSIL))) return;
	g_cpan[s] = v;
	g_cpan_ok[s] = 1;
	if (pan_locked(s)) inv_gid(s, ZV_PAN); /* only shown while the link is ON / REV */
}

/* Forget the meter values (new output, connecting). */
static void reset_meters(void) {
	g_lvl[0] = g_lvl[1] = NO_LEVEL;
	g_clip_until[0] = g_clip_until[1] = 0;
	g_clip_shown[0] = g_clip_shown[1] = 0;
	g_dyn_gr = 0.0f;
	g_dyn_eng = 0;
	g_meter_dirty = 0;
	invalidate_all();
}

/* Forget the sends (the output changed, or we disconnected). */
static void reset_sends(void) {
	int s;
	for (s = 0; s < NSRC_IN; s++) {
		g_son[s] = g_spre[s] = g_splink[s] = -1;
		g_slvl_ok[s] = g_span_ok[s] = 0;
		g_slvl[s] = g_span[s] = 0;
		g_sk_at[s] = 0;
		g_pan_dirty[s] = 0;
		g_cpan_ok[s] = 0;
		g_cpan[s] = 0;
	}
	g_dirty_pan = 0;
}

/* Forget everything known about the console. */
static void reset_data(void) {
	int g;
	for (g = 0; g < NSRC; g++) {
		g_mute[g] = g_col[g] = g_led[g] = g_dyn_on[g] = -1;
		g_fdr_ok[g] = 0;
		g_fdr[g] = 0;
		g_name[g][0] = '\0';
		g_name_ok[g] = 0;
		g_name_dirty[g] = 0;
	}
	g_dirty_any = 0;
	reset_sends();
	reset_meters();
}

/* ---- which sources are shown ---------------------------------------------- */
static int bank_valid(int b, int o) {
	SendTok t;
	int k;
	for (k = 0; k < BANKS[b].count; k++)
		if (send_tokens(BANKS[b].base + k, o, &t)) return 1;
	return 0;
}

static void rebuild_vis(void) {
	SendTok t;
	int k;

	g_nvis = 0;
	for (k = 0; k < BANKS[g_bank].count && g_nvis < NSTRIP; k++) {
		int s = BANKS[g_bank].base + k;
		if (!send_tokens(s, g_out, &t)) continue; /* e.g. the output bus itself */
		g_vis[g_nvis] = s;
		g_vpan[g_nvis] = t.pan != 0;
		g_nvis++;
	}
}

static void pick_valid_bank(void) {
	int k;
	if (bank_valid(g_bank, g_out)) return;
	g_bank = (g_out >= 16 && g_out < 24) ? BANK_BUS8 : BANK_CH12;
	if (bank_valid(g_bank, g_out)) return;
	for (k = 0; k < NBANK; k++)
		if (bank_valid(k, g_out)) { g_bank = k; return; }
}

static void update_bank_buttons(void) {
	int k;
	for (k = 0; k < NBANK; k++)
		if (g_bankbtn[k]) {
			EnableWindow(g_bankbtn[k], bank_valid(k, g_out));
			InvalidateRect(g_bankbtn[k], NULL, FALSE);
		}
}

static void build_token_table(void) {
	int s, n = 0, i, j, og = out_gid(g_out);
	SendTok t;

	/* output strip first: it wins when a token is shared */
	tt_add(&n, SRC[og].mute, og, F_MUTE);
	tt_add(&n, SRC[og].fdr, og, F_FDR);
	tt_add(&n, SRC[og].dyn_on, og, F_DYN);
	tt_add(&n, SRC[og].dname, og, F_NAME);
	tt_add(&n, SRC[og].dcol, og, F_COL);
	tt_add(&n, SRC[og].led, og, F_LED);
	tt_add(&n, SRC[og].col, og, F_CCOL);
	for (s = 0; s < NSRC_IN; s++) {
		if (!send_tokens(s, g_out, &t)) continue;
		tt_add(&n, t.on, s, F_SON);
		tt_add(&n, t.lvl, s, F_SLVL);
		tt_add(&n, t.pre, s, F_SPRE);
		tt_add(&n, t.mode, s, F_SMODE);
		tt_add(&n, t.pan, s, F_SPAN);
		tt_add(&n, t.plink, s, F_SPLINK);
		if (t.pan) tt_add(&n, SRC[s].pan, s, F_CPAN); /* the channel's own pan, for the linked knob */
		tt_add(&n, SRC[s].dname, s, F_NAME);
		tt_add(&n, SRC[s].dcol, s, F_COL);
		tt_add(&n, SRC[s].led, s, F_LED);
		tt_add(&n, SRC[s].col, s, F_CCOL);
		tt_add(&n, SRC[s].clink, s, F_CCOL);
	}
	qsort(g_tt, (size_t) n, sizeof(TokEnt), tt_sort_cmp);
	for (i = 0, j = 0; i < n; i++)          /* drop duplicate tokens, keep the first */
		if (j == 0 || g_tt[i].tok != g_tt[j - 1].tok) g_tt[j++] = g_tt[i];
	g_ntt = j;
}

/* ---- connection --------------------------------------------------------- */
static void disconnect(const char *why) {
	stop_meter_thread(); /* before wClose(): the thread uses the session */
	if (g_connected) wClose();
	g_connected = 0;
	g_meter_port_ok = 0;
	g_drag = DRAG_NONE;
	g_drag_pend = 0;
	reset_data();
	SetWindowTextA(g_connect, "Connect");
	invalidate_all();
	set_status(why);
}

static void refresh_col(int g) {
	int v;
	if (wGetTokenIntTimed(SRC[g].dcol, &v, RESYNC_WAIT_US) == WSUCCESS) set_col(g, v);
	if (wGetTokenIntTimed(SRC[g].led, &v, RESYNC_WAIT_US) == WSUCCESS) set_led(g, v ? 1 : 0);
}

static void refresh_name(int g) {
	char buf[S_STRINGS];
	if (wGetTokenStringTimed(SRC[g].dname, buf, RESYNC_WAIT_US) == WSUCCESS) set_name(g, buf);
}

/* Name and colour of what a strip shows: read once, then kept current by events. */
static void read_scribble(int g) {
	if (g_name_ok[g]) return;
	refresh_name(g);
	refresh_col(g);
}

static void read_output(void) {
	int og = out_gid(g_out), v;
	float f;

	if (wGetTokenIntTimed(SRC[og].mute, &v, RESYNC_WAIT_US) == WSUCCESS) set_mute(og, v);
	if (!(g_drag == DRAG_FDR && g_drag_idx == IDX_OUT)
			&& wGetTokenFloatTimed(SRC[og].fdr, &f, RESYNC_WAIT_US) == WSUCCESS) set_fdr(og, f);
	if (wGetTokenIntTimed(SRC[og].dyn_on, &v, RESYNC_WAIT_US) == WSUCCESS) set_dyn_on(og, v ? 1 : 0);
	g_name_ok[og] = 0;
	read_scribble(og);
}

/* Read the send of source s to the current output. */
static void read_send(int s) {
	SendTok t;
	int v;
	float f;

	if (!send_tokens(s, g_out, &t)) return;
	if (wGetTokenIntTimed(t.on, &v, RESYNC_WAIT_US) == WSUCCESS) set_son(s, v ? 1 : 0);
	if (!(g_drag == DRAG_FDR && g_drag_idx >= 0 && g_drag_idx < IDX_OUT && g_vis[g_drag_idx] == s)
			&& wGetTokenFloatTimed(t.lvl, &f, RESYNC_WAIT_US) == WSUCCESS) set_slvl(s, f);
	if (t.mode) {
		v = read_enum(t.mode, g_ty_mode, MODE_STR, MODE_INT);
		if (v >= 0) set_spre(s, v);
	} else if (t.pre && wGetTokenIntTimed(t.pre, &v, RESYNC_WAIT_US) == WSUCCESS) {
		set_spre(s, v ? 1 : 0);
	}
	if (t.pan) {
		if (wGetTokenFloatTimed(t.pan, &f, RESYNC_WAIT_US) == WSUCCESS) set_span(s, f);
		if (wGetTokenFloatTimed(SRC[s].pan, &f, RESYNC_WAIT_US) == WSUCCESS) set_cpan(s, f);
		v = read_enum(t.plink, g_ty_plink, PLINK_STR, PLINK_INT);
		if (v >= 0) set_splink(s, v);
	}
	g_sk_at[s] = GetTickCount();
	if (g_sk_at[s] == 0) g_sk_at[s] = 1;
}

/* Bring the visible strips up to date. What is known (and kept current by the
 * console's events) is not read again, unless older than STALE_MS. */
static void read_visible(void) {
	int i, s;
	DWORD now = GetTickCount();

	for (i = 0; i < g_nvis; i++) {
		s = g_vis[i];
		read_scribble(s);
		if (g_sk_at[s] == 0 || now - g_sk_at[s] > STALE_MS) read_send(s);
	}
}

/* ---- meters (wapi metering API) ------------------------------------------ */
/* Bit of the wMid request mask of the V2 meter family for global id s. */
static int meter_bit(int s) {
	if (s < 40) return 160 + s;        /* channel V2: bytes 20-24 */
	if (s < 48) return 200 + (s - 40); /* aux V2:     byte 25     */
	if (s < 64) return 208 + (s - 48); /* bus V2:     bytes 26-27 */
	if (s < 68) return 224 + (s - 64); /* main V2:    byte 28     */
	return 232 + (s - 68);             /* matrix V2:  byte 29     */
}

/* Ask the console for the meter of the output strip. Called after connecting and
 * whenever the output changes. */
static int eval_meters_bits(void) {
	unsigned char mb[30];
	int b = meter_bit(out_gid(g_out));

	memset(mb, 0, sizeof mb);
	mb[b >> 3] |= (unsigned char) (0x80 >> (b & 7));
	if (wSetMetersRequest(g_meter_id, mb) != WSUCCESS) {
		set_status("Meters ID request refused, try reconnecting.");
		return 0;
	}
	g_meter_settle = GetTickCount() + METER_SETTLE_MS; /* frames of the previous request may still arrive */
	return 1;
}

static int be16(const unsigned char *p) {
	return (short) ((p[0] << 8) | p[1]);
}

static inline int led_count(float db) {
	return (db >= -60.0f) + (db >= -30.0f) + (db >= -18.0f) + (db >= -12.0f) + (db >= -6.0f) + (db >= CLIP_DB);
}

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

/* One meter datagram: <request id, 4 bytes> then one V2 record of 11 big-endian
 * 16-bit words (1/256 dB): 0 input L, 1 input R, 2 output L, 3 output R, 4..6 gate,
 * 7 dyn key, 8 dyn gain, 9 dyn state, 10 automix gain. The output strip shows the
 * output (post) level. */
static void parse_meters(const unsigned char *buf, int len) {
	int id, k, de, changed = 0;
	DWORD now = GetTickCount();
	const unsigned char *d = buf + 4;
	float v[2], dg, nd;

	if (len < METER_REC) return;
	id = (buf[0] << 24) | (buf[1] << 16) | (buf[2] << 8) | buf[3];
	if (id != g_meter_id) return;
	if ((int) (g_meter_settle - now) > 0) return;

	v[0] = (float) be16(d + 4) / 256.0f;
	v[1] = (float) be16(d + 6) / 256.0f;
	for (k = 0; k < 2; k++) {
		int cl;
		if (v[k] >= CLIP_DB) g_clip_until[k] = now + CLIP_HOLD_MS;
		if (led_count(v[k]) != led_count(g_lvl[k])) changed = 1;
		cl = clip_active(g_clip_until[k], now);
		if (cl != g_clip_shown[k]) {
			g_clip_shown[k] = cl;
			changed = 1;
		}
		g_lvl[k] = v[k];
	}
	dg = fabsf((float) be16(d + 16)) / 256.0f * 20.0f;
	nd = dg < 100.0f ? dg : 0.0f;
	de = be16(d + 18) == 1;
	if (gr_px(nd, 18.0f) != gr_px(g_dyn_gr, 18.0f) || gr_lit(nd) != gr_lit(g_dyn_gr) || de != g_dyn_eng) changed = 1;
	g_dyn_gr = nd;
	g_dyn_eng = de;
	if (changed) g_meter_dirty = 1;
}

/* At most one meter repaint every METER_PAINT_MS. */
static void flush_meter_paint(void) {
	DWORD now = GetTickCount();

	if (!g_meter_dirty || now - g_meter_paint_t < METER_PAINT_MS) return;
	invalidate_zone_i(IDX_OUT, ZV_METER);
	g_meter_dirty = 0;
	g_meter_paint_t = now;
}

/* A frame is waiting (WM_METERS): use it, then free the buffer for the next one. */
static void meter_pump(void) {
	LONG n = g_mlen;

	if (n <= 0) return;
	if (g_connected && n == METER_REC) parse_meters(mBuf, (int) n);
	InterlockedExchange(&g_mlen, 0);
	flush_meter_paint();
}

/* ---- connecting ---------------------------------------------------------- */
static void do_connect(void) {
	char ip[S_STRINGS];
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

	if (wOpen(ip) != WSUCCESS) {
		set_status( searching ? "No WING found. Type its IP address." : "Could not connect. Check IP and network.");
		return;
	}
	if (searching) SetWindowTextA(g_ip, ip);
	g_connected = 1;
	SetWindowTextA(g_connect, "Disconnect");
	g_ty_mode = wGetType(CH_1_SEND_1_MODE);
	g_ty_plink = wGetType(CH_1_SEND_1_PLINK);

	g_meter_id = (int) (time(NULL) % 5000) + 10000;
	if (wMeterUDPPort(g_meter_id) == WSUCCESS) {
		g_meter_port_ok = 1;
		if (eval_meters_bits()) start_meter_thread();
		read_output();
		read_visible();
		set_status("Connected.");
	} else {
		set_status("Meters port access refused, try reconnecting.");
	}
}

/* ---- event handling ------------------------------------------------------ */
static int ev_int(const wTV *e) {
	return e->type == F32 ? (int) e->d.fdata : e->d.idata;
}

static float ev_float(const wTV *e) {
	return e->type == I32 ? (float) e->d.idata : e->d.fdata;
}

static int ev_enum(const wTV *e, const char *const *strs, const int *ints) {
	return e->type == S32 ? dec_enum(1, e->d.sdata, 0, strs, ints) : dec_enum(0, NULL, ev_int(e), strs, ints);
}

static void handle_event(const wTV *e) {
	TokEnt key, *t;
	int s, v;

	key.tok = (int) e->token;
	t = (TokEnt*) bsearch(&key, g_tt, (size_t) g_ntt, sizeof(TokEnt), tt_find_cmp);
	if (!t) return;
	s = t->id;
	switch (t->fld) {
	case F_SON:   set_son(s, ev_int(e) ? 1 : 0); break;
	case F_SLVL:  if (!(g_drag == DRAG_FDR && g_drag_idx >= 0 && g_drag_idx < IDX_OUT && g_vis[g_drag_idx] == s))
	                  set_slvl(s, ev_float(e));
	              break;
	case F_SPRE:  set_spre(s, ev_int(e) ? 1 : 0); break;
	case F_SMODE: v = ev_enum(e, MODE_STR, MODE_INT); if (v >= 0) set_spre(s, v); break;
	case F_SPAN:  if (!(g_drag == DRAG_KNOB && g_drag_idx >= 0 && g_vis[g_drag_idx] == s))
	                  set_span(s, ev_float(e));
	              break;
	case F_CPAN:  set_cpan(s, ev_float(e)); break;
	case F_SPLINK: v = ev_enum(e, PLINK_STR, PLINK_INT);
	              if (v >= 0) {
	                  set_splink(s, v);
	                  g_pan_dirty[s] = 1; /* the console may have moved the pan with the link */
	                  g_dirty_pan = 1;
	              }
	              break;
	case F_NAME:  set_name(s, (e->type == S32 && e->d.sdata) ? e->d.sdata : ""); break;
	case F_COL:   set_col(s, ev_int(e)); break;
	case F_LED:   set_led(s, ev_int(e) ? 1 : 0); break;
	case F_CCOL:  g_name_dirty[s] = 1; g_dirty_any = 1; break; /* strip colour / source link: re-read $name, $col */
	case F_MUTE:  set_mute(s, ev_int(e) ? 1 : 0); break;
	case F_FDR:   if (!(g_drag == DRAG_FDR && g_drag_idx == IDX_OUT)) set_fdr(s, ev_float(e)); break;
	case F_DYN:   set_dyn_on(s, ev_int(e) ? 1 : 0); break;
	default: break;
	}
}

/* Send the value that the mouse reached (at most once per tick while dragging). */
static void flush_drag(void) {
	SendTok t;

	if (g_drag == DRAG_NONE || !g_drag_pend || !g_connected) return;
	g_drag_pend = 0;
	if (g_drag_idx == IDX_OUT) {
		wSetTokenFloat(SRC[out_gid(g_out)].fdr, g_drag_last);
	} else if (g_drag_idx >= 0 && g_drag_idx < g_nvis && send_tokens(g_vis[g_drag_idx], g_out, &t)) {
		wSetTokenFloat(g_drag == DRAG_KNOB ? t.pan : t.lvl, g_drag_last);
	}
}

static wTV g_tv[MAX_EVENTS];
static void pump_events(void) {
	int n, k, g, i;

	flush_drag();
	if ((n = wGetParsedEventsTimed(g_tv, MAX_EVENTS, EVENT_WAIT_US)) > 0) {
		for (k = 0; k < n; k++) {
			handle_event(&g_tv[k]);
			if (g_tv[k].type == S32 && g_tv[k].d.sdata) free(g_tv[k].d.sdata);
		}

		if (g_dirty_any) { /* names / colours flagged by the events above */
			g_dirty_any = 0;
			for (g = 0; g < NSRC; g++)
				if (g_name_dirty[g]) {
					g_name_dirty[g] = 0;
					if (idx_of(g) >= 0) {
						refresh_name(g);
						refresh_col(g);
					} else {
						g_name_ok[g] = 0; /* not on screen: read when shown */
					}
				}
		}
		if (n > MAX_EVENTS - 20) { /* the buffer was full: some events may be lost, read everything again */
			set_status("Events overflow: resynchronizing.");
			for (i = 0; i < NSRC_IN; i++) g_sk_at[i] = 0;
			for (g = 0; g < NSRC; g++) g_name_ok[g] = 0;
			read_output();
			read_visible();
			set_status("Connected.");
		}
	}
	if (g_dirty_pan) { /* pan of sends whose link mode changed: take the value the console now holds */
		g_dirty_pan = 0;
		for (i = 0; i < g_nvis; i++) {
			int s = g_vis[i];
			if (g_pan_dirty[s]) {
				SendTok t;
				float f;
				g_pan_dirty[s] = 0;
				if (send_tokens(s, g_out, &t) && t.pan) {
					if (!(g_drag == DRAG_KNOB && g_drag_idx == i)
							&& wGetTokenFloatTimed(t.pan, &f, RESYNC_WAIT_US) == WSUCCESS) set_span(s, f);
					if (wGetTokenFloatTimed(SRC[s].pan, &f, RESYNC_WAIT_US) == WSUCCESS) set_cpan(s, f);
				}
			}
		}
	}
	flush_meter_paint();
}

/* ---- actions ------------------------------------------------------------ */
static void toggle_mute(void) {
	int og = out_gid(g_out);
	int muted = g_mute[og];
	if (muted != 0 && muted != 1) wGetTokenInt(SRC[og].mute, &muted);
	if (muted != 0 && muted != 1) {
		set_status("No answer from console.");
		return;
	}
	wSetTokenInt(SRC[og].mute, muted ? 0 : 1);
	set_mute(og, muted ? 0 : 1);
}

static void toggle_dyn(void) {
	int og = out_gid(g_out);
	int on = (g_dyn_on[og] == 1) ? 0 : 1;
	wSetTokenInt(SRC[og].dyn_on, on);
	set_dyn_on(og, on);
}

static void toggle_send_on(int i) {
	SendTok t;
	int s = g_vis[i], on = (g_son[s] == 1) ? 0 : 1;
	if (!send_tokens(s, g_out, &t)) return;
	wSetTokenInt(t.on, on);
	set_son(s, on);
}

/* Sends that have a MODE (channel and aux to a bus) cycle PRE -> POST -> GRP -> PRE.
 * The others only have a PRE on/off: PRE <-> POST. From an unknown state go to PRE. */
static void toggle_pre(int i) {
	SendTok t;
	int s = g_vis[i], next;
	if (!send_tokens(s, g_out, &t)) return;
	if (t.mode) next = (g_spre[s] == 1) ? 0 : (g_spre[s] == 0) ? 2 : 1;
	else        next = (g_spre[s] == 1) ? 0 : 1;
	if (t.mode) write_enum(t.mode, g_ty_mode, next, MODE_STR, MODE_INT);
	else        wSetTokenInt(t.pre, next);
	set_spre(s, next);
}

/* pan selector: OFF -> ON -> REV -> OFF */
static void cycle_plink(int i) {
	SendTok t;
	int s = g_vis[i], next = (g_splink[s] >= 0 && g_splink[s] < 2) ? g_splink[s] + 1 : (g_splink[s] == 2 ? 0 : 1);
	if (!send_tokens(s, g_out, &t) || !t.plink) return;
	write_enum(t.plink, g_ty_plink, next, PLINK_STR, PLINK_INT);
	set_splink(s, next);
	g_pan_dirty[s] = 1; /* the pan value may change with the link: read it at the next tick */
	g_dirty_pan = 1;
}

/* ---- fader and knob: mouse position <-> value ------------------------------ */
static double db_from_t(double t) {
	int k;
	if (t <= 0.012) return -144.0;
	if (t >= 1.0)   return 10.0;
	for (k = 1; k < NSC; k++)
		if (t <= SC_T[k])
			return SC_DB[k - 1] + (SC_DB[k] - SC_DB[k - 1]) * (t - SC_T[k - 1]) / (SC_T[k] - SC_T[k - 1]);
	return 10.0;
}

/* Value of the fader shown on strip i (output or source), and whether it is known. */
static int strip_fader(int i, float *db) {
	if (i == IDX_OUT) {
		*db = g_fdr[out_gid(g_out)];
		return g_fdr_ok[out_gid(g_out)];
	}
	*db = g_slvl[g_vis[i]];
	return g_slvl_ok[g_vis[i]];
}

static void apply_fader(int i, float db) {
	if (i == IDX_OUT) set_fdr(out_gid(g_out), db);
	else              set_slvl(g_vis[i], db);
}

/* Immediate write (double-click to 0 dB). */
static void send_fader(int i, double db) {
	SendTok t;
	if (i == IDX_OUT) {
		wSetTokenFloat(SRC[out_gid(g_out)].fdr, (float) db);
	} else {
		if (!send_tokens(g_vis[i], g_out, &t)) return;
		wSetTokenFloat(t.lvl, (float) db);
	}
	apply_fader(i, (float) db);
}

static void send_pan(int i, float pan) {
	SendTok t;
	if (!send_tokens(g_vis[i], g_out, &t) || !t.pan) return;
	wSetTokenFloat(t.pan, pan);
	set_span(g_vis[i], pan);
}

/* Follow the mouse while a fader is dragged: the display follows at once, the value
 * is sent by the next tick (flush_drag). */
static void drag_fader(int y) {
	double t = (double) (Y_FDR_BOT - (y + g_drag_dy)) / (Y_FDR_BOT - Y_FDR_TOP);
	double db;

	if (g_drag != DRAG_FDR) return;
	if (t < 0.0) t = 0.0;
	if (t > 1.0) t = 1.0;
	db = db_from_t(t);
	if (db > -144.0) {
		db = (int) (db * 10.0 + (db >= 0 ? 0.5 : -0.5)) / 10.0; /* 0.1 dB steps */
		if (db > -0.4 && db < 0.4) db = 0.0;                    /* snap to unity */
	}
	if (((float) db > g_drag_last - EPSIL) && ((float) db < g_drag_last + EPSIL)) return;
	g_drag_last = (float) db;
	g_drag_pend = 1;
	apply_fader(g_drag_idx, (float) db);
}

/* Knob: one pixel up = one pan step. */
static void drag_knob(int y) {
	float p;

	if (g_drag != DRAG_KNOB || pan_locked(g_vis[g_drag_idx])) return; /* the link took over the pan */
	p = g_drag_p0 + (float) (g_drag_y0 - y);
	if (p > 100.0f) p = 100.0f;
	if (p < -100.0f) p = -100.0f;
	p = (float) (int) (p + (p >= 0 ? 0.5f : -0.5f));
	if (p > -2.0f && p < 2.0f) p = 0.0f; /* snap to center */
	if ((p > g_drag_last - EPSIL) && (p < g_drag_last + EPSIL)) return;
	g_drag_last = p;
	g_drag_pend = 1;
	set_span(g_vis[g_drag_idx], p);
}

/* ---- mouse hit-testing --------------------------------------------------- */
enum {Z_NONE, Z_ON, Z_PRE, Z_KNOB, Z_PMODE, Z_FDR, Z_OMUTE, Z_ODYN};

static int hit(int x, int y, int *zone) {
	int n, i;
	*zone = Z_NONE;
	for (n = 0; n <= g_nvis; n++) {
		int sx, bx;
		i = (n == g_nvis) ? IDX_OUT : n;
		sx = strip_x(i);
		bx = sx + X_BTN;
		if (x < sx || x >= sx + STRIP_W) continue;
		if (x >= sx + 11 && x < sx + 51 && y >= Y_FDR_TOP - H_FDR_EXT && y <= Y_FDR_BOT + H_FDR_EXT) {
			*zone = Z_FDR;
		} else if (i == IDX_OUT) {
			if (x >= bx && x < bx + W_BTN && y >= Y_OMUTE && y < Y_OMUTE + H_OMUTE)  *zone = Z_OMUTE;
			else if (x >= bx && x < bx + 30 && y >= Y_OMETER + 2 && y < Y_OMETER + 16) *zone = Z_ODYN;
		} else {
			if (x >= bx && x < bx + W_BTN && y >= Y_ON && y < Y_ON + H_BTN)          *zone = Z_ON;
			else if (x >= bx && x < bx + W_BTN && y >= Y_PRE && y < Y_PRE + H_BTN)   *zone = Z_PRE;
			else if (g_vpan[i] && !pan_locked(g_vis[i]) && x >= sx + 8 && x < sx + STRIP_W - 8 && y >= Y_PAN && y < Y_PAN + H_PAN) *zone = Z_KNOB;
			else if (g_vpan[i] && x >= bx && x < bx + W_BTN && y >= Y_PMODE && y < Y_PMODE + H_PMODE)     *zone = Z_PMODE;
		}
		return i;
	}
	return -1;
}

static void click(int x, int y) {
	int zone, i;

	SetFocus(g_wnd);
	if (!g_connected) return;
	i = hit(x, y, &zone);
	if (i < 0) return;

	switch (zone) {
	case Z_ON:    toggle_send_on(i); break;
	case Z_PRE:   toggle_pre(i); break;
	case Z_PMODE: cycle_plink(i); break;
	case Z_OMUTE: toggle_mute(); break;
	case Z_ODYN:  toggle_dyn(); break;
	case Z_KNOB: {
		int s = g_vis[i];
		g_drag = DRAG_KNOB;
		g_drag_idx = i;
		g_drag_y0 = y;
		g_drag_p0 = g_span_ok[s] ? g_span[s] : 0.0f;
		g_drag_last = 1e30f;
		g_drag_pend = 0;
		SetCapture(g_wnd);
		break;
	}
	case Z_FDR: {
		float db;
		int ok = strip_fader(i, &db);
		int cy = ok ? fader_y(fader_t(db)) : 0;
		/* grabbing the handle keeps its offset; clicking the track jumps to it */
		g_drag_dy = (ok && y >= cy - 14 && y <= cy + 14) ? cy - y : 0;
		g_drag = DRAG_FDR;
		g_drag_idx = i;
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

/* Double-click: fader = 0 dB, knob = center. */
static void dblclick(int x, int y) {
	int zone, i;

	if (!g_connected) return;
	i = hit(x, y, &zone);
	if (i < 0) return;
	if (zone == Z_FDR)       send_fader(i, 0.0);
	else if (zone == Z_KNOB) send_pan(i, 0.0f);
	else                     click(x, y); /* fast double-tap on a button */
}

static void end_drag(void) {
	if (g_drag != DRAG_NONE) {
		flush_drag();
		g_drag = DRAG_NONE;
		g_drag_idx = -1;
		if (GetCapture() == g_wnd) ReleaseCapture();
	}
}

/* ---- bank and output selection ------------------------------------------- */
static void refresh_view(void) {
	rebuild_vis();
	reset_meters();
	SendMessage(g_wnd, WM_SETREDRAW, FALSE, 0); /* no intermediate (blank) paint */
	apply_layout();
	SendMessage(g_wnd, WM_SETREDRAW, TRUE, 0);
}

static void set_bank(int b) {
	end_drag();
	g_bank = b;
	refresh_view();
	if (g_connected) read_visible();
	RedrawWindow(g_wnd, NULL, NULL, RDW_INVALIDATE | RDW_FRAME | RDW_UPDATENOW | RDW_ALLCHILDREN);
	update_bank_buttons();
}

static void set_output(int o) {
	end_drag();
	g_out = o;
	if (g_outcb) SendMessage(g_outcb, CB_SETCURSEL, (WPARAM) o, 0);
	reset_sends();
	build_token_table();
	pick_valid_bank();
	update_bank_buttons();
	refresh_view();
	if (g_connected) {
		read_output();
		read_visible();
		if (g_meter_port_ok && !eval_meters_bits()) set_status("Meters error, try reconnecting.");
	}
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
 * into two off-screen bitmaps (sprites) and copied with BitBlt afterwards.
 *   g_spr : [0, H_METER)  meter panel: black, 12 unlit LEDs, six level labels, then
 *           6 rows of GR_H: DYN row (unavailable / off / on), GATE row (same).
 *   g_sprf: fader track, tick marks and dB labels. */
static void build_sprites(void) {
	static const char *lab[6] = {"CLIP", "-6", "-12", "-18", "-30", "-60"};
	static const WCHAR inf[] = {'-', 0x221E, 0};
	HDC sdc = GetDC(g_wnd);
	int k, r, v, y, y0, tx = 30;
	char buf[32];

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
			if (v == 0) { /* processor not available: empty row */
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

/* Persistent back buffer, as large as the client area: recreated only when the window size changes. */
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
	if (g_membmp) DeleteObject(ob);
	g_membmp = nb;
	g_mem_w = w;
	g_mem_h = h;
	ReleaseDC(g_wnd, sdc);
}

/* DYN row dynamic part: the bar shows the gain reduction (grows from the right), the
 * red LED lights while the processor is acting. Nothing lights while it is off. */
static void gr_dyn(HDC dc, int x, int y, float gr, float full, int eng, int on) {
	int w = (on == 0) ? 0 : gr_px(gr, full);
	int lit = on != 0 && (eng || gr_lit(gr));
	if (w > 0) fill_rect(dc, x + 63 - w, y + 3, w, 8, RGB(235, 40, 40));
	if (lit) fill_rect(dc, x + 64, y + 3, 8, 8, RGB(235, 40, 40));
}

static void draw_meter(HDC dc, int x) {
	static const float thr[6] = {-1.0f, -6.0f, -12.0f, -18.0f, -30.0f, -60.0f};
	static const COLORREF lit[6] = {RGB(255, 40, 40), RGB(240, 220, 0), RGB(240, 220, 0), RGB(240, 220, 0),
			RGB(40, 210, 60), RGB(40, 210, 60)};
	int og = out_gid(g_out), k, v;
	DWORD now = GetTickCount();

	BitBlt(dc, x - 2, Y_OMETER, MTR_W, H_METER, g_spr, 0, 0, SRCCOPY);
	v = (g_dyn_on[og] == 1 ? 2 : 1);
	BitBlt(dc, x, Y_OMETER + 2, GR_W, GR_H, g_spr, 0, H_METER + v * GR_H, SRCCOPY);
	gr_dyn(dc, x, Y_OMETER + 2, g_dyn_gr, 18.0f, g_dyn_eng, g_dyn_on[og]);
	BitBlt(dc, x, Y_OMETER + 80, GR_W, GR_H, g_spr, 0, H_METER + 3 * GR_H, SRCCOPY); /* no gate: empty row */

	for (k = 0; k < 6; k++) {
		int y = Y_OMETER + 18 + k * 10;
		int on0 = g_lvl[0] >= thr[k], on1 = g_lvl[1] >= thr[k];
		if (k == 0) { /* CLIP: held for CLIP_HOLD_MS */
			on0 = on0 || clip_active(g_clip_until[0], now);
			on1 = on1 || clip_active(g_clip_until[1], now);
		}
		if (on0) fill_rect(dc, x + 2, y, 20, 8, lit[k]);   /* unlit LEDs are already in the sprite */
		if (on1) fill_rect(dc, x + 52, y, 20, 8, lit[k]);
	}
}

static int zone_dirty(const RECT *dirty, int i, int zone) {
	RECT z, x;
	zone_rect(i, zone, &z);
	return IntersectRect(&x, dirty, &z);
}

/* Scribble strip: number (label), name and colour. */
static void draw_scribble(HDC dc, int sx, int g, const char *label) {
	COLORREF sc = (g_led[g] != 0 && g_col[g] >= 1 && g_col[g] <= NCOLORS) ? WCOL[g_col[g]] : WCOL[0];
	COLORREF tc = (299 * GetRValue(sc) + 587 * GetGValue(sc) + 114 * GetBValue(sc)) / 1000 > 150 ?
			RGB(20, 20, 20) : RGB(255, 255, 255);

	fill_rect(dc, sx + 1, Y_SCRIB - 3, STRIP_W - 2, H_SCRIB + 6, C_BG);
	fill_rect(dc, sx + 4, Y_SCRIB, STRIP_W - 8, H_SCRIB, sc);
	SelectObject(dc, g_bold);
	txt(dc, tc, sx + 9, Y_SCRIB + 3, STRIP_W - 18, 20, DT_LEFT, label);
	SelectObject(dc, g_font);
	txt(dc, tc, sx + 6, Y_SCRIB + 24, STRIP_W - 12, 32, DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS, g_name[g]);
}

/* Fader track and dB scale (cached), handle and numeric readout. */
static void draw_fader(HDC dc, int sx, int ok, float db) {
	char buf[32];
	int tx = sx + 30;

	BitBlt(dc, sx + FSP_X, FSP_Y, FSP_W, FSP_H, g_sprf, 0, 0, SRCCOPY);
	if (ok) {
		RECT hr;
		int y = fader_y(fader_t(db));
		hr.left = tx - 17;
		hr.right = tx + 17;
		hr.top = y - 14;
		hr.bottom = y + 14;
		fill_rect(dc, hr.left, hr.top, 34, 28, RGB(58, 58, 62));
		DrawEdge(dc, &hr, EDGE_RAISED, BF_RECT);
		fill_rect(dc, hr.left + 4, y - 1, 26, 2, RGB(255, 255, 255));
	}
	fill_rect(dc, sx + 10, Y_FDR_READ, STRIP_W - 20, H_FDR_READ, RGB(30, 30, 32));
	if (!ok)          snprintf(buf, sizeof buf, "--");
	else if (db <= -90) snprintf(buf, sizeof buf, "-oo");
	else              snprintf(buf, sizeof buf, "%.1f dB", db);
	SelectObject(dc, g_font);
	txt(dc, RGB(255, 255, 255), sx + 10, Y_FDR_READ, STRIP_W - 20, H_FDR_READ, DT_CENTER | DT_VCENTER, buf);
}

/* Pan knob (needle from -135 to +135 degrees) and its value. */
static void draw_knob(HDC dc, int sx, int ok, float pan, int locked) {
	int cx = sx + STRIP_W / 2, cy = Y_PAN + KNOB_R + 1;
	double a = (ok ? pan : 0.0) / 100.0 * 135.0 * 3.14159265358979 / 180.0;
	HGDIOBJ op, ob;
	char buf[16];

	fill_rect(dc, sx + 4, Y_PAN, STRIP_W - 8, H_PAN, C_BG);
	op = SelectObject(dc, g_pen_knob);
	ob = SelectObject(dc, locked ? g_br_knob_off : g_br_knob);
	Ellipse(dc, cx - KNOB_R, cy - KNOB_R, cx + KNOB_R + 1, cy + KNOB_R + 1);
	SelectObject(dc, locked ? g_pen_ind_off : g_pen_ind);
	MoveToEx(dc, cx, cy, NULL);
	LineTo(dc, cx + (int) (sin(a) * (KNOB_R - 4) + (sin(a) >= 0 ? 0.5 : -0.5)),
			cy - (int) (cos(a) * (KNOB_R - 4) + 0.5));
	SelectObject(dc, op);
	SelectObject(dc, ob);
	if (!ok)               snprintf(buf, sizeof buf, "--");
	else if (pan < -0.5f)  snprintf(buf, sizeof buf, "L%d", (int) (-pan + 0.5f));
	else if (pan > 0.5f)   snprintf(buf, sizeof buf, "R%d", (int) (pan + 0.5f));
	else                   snprintf(buf, sizeof buf, "C");
	SelectObject(dc, g_small);
	txt(dc, locked ? RGB(110, 110, 112) : RGB(20, 20, 20), sx + 4, Y_PAN + 2 * KNOB_R + 3, STRIP_W - 8, 14, DT_CENTER | DT_VCENTER, buf);
}

/* Source strip i, limited to the zones that intersect the dirty rectangle. */
static void draw_source(HDC dc, int i, const RECT *dirty) {
	int s = g_vis[i];
	int sx = strip_x(i), bx = sx + X_BTN;
	char buf[32];
	HGDIOBJ oldfont = SelectObject(dc, g_bold);

	SetBkMode(dc, TRANSPARENT);
	if (zone_dirty(dirty, i, ZV_SCRIB)) {
		src_label(s, buf, sizeof buf);
		draw_scribble(dc, sx, s, buf);
	}

	if (zone_dirty(dirty, i, ZV_ON) || zone_dirty(dirty, i, ZV_PRE) || zone_dirty(dirty, i, ZV_PMODE)) {
		SelectObject(dc, g_smallbold);
		if (zone_dirty(dirty, i, ZV_ON))
			button_ns(dc, bx, Y_ON, W_BTN, H_BTN, g_son[s] == 1 ? C_ON : g_son[s] == 0 ? C_DARK : C_UNKNOWN,
					RGB(255, 255, 255), g_son[s] == 1 ? "ON" : g_son[s] == 0 ? "OFF" : "--");
		if (zone_dirty(dirty, i, ZV_PRE)) {
			int p = g_spre[s];
			button_ns(dc, bx, Y_PRE, W_BTN, H_BTN, p == 1 ? C_PRE : p == 0 ? C_POST : p == 2 ? C_GRP : C_UNKNOWN,
					(p == 1 || p == 2) ? RGB(0, 0, 0) : RGB(255, 255, 255), p == 1 ? "PRE" : p == 0 ? "POST" : p == 2 ? "GRP" : "--");
		}
		if (g_vpan[i] && zone_dirty(dirty, i, ZV_PMODE)) {
			int m = g_splink[s];
			button_ns(dc, bx, Y_PMODE, W_BTN, H_PMODE, m == 1 ? C_ON : m == 2 ? C_REV : m == 0 ? C_DARK : C_UNKNOWN,
					RGB(255, 255, 255), m == 0 ? "OFF" : m == 1 ? "ON" : m == 2 ? "REV" : "--");
		}
	}
	if (g_vpan[i] && zone_dirty(dirty, i, ZV_PAN)) {
		float kp;
		int kok = knob_value(s, &kp);
		draw_knob(dc, sx, kok, kp, pan_locked(s));
	}
	if (zone_dirty(dirty, i, ZV_FDR)) draw_fader(dc, sx, g_slvl_ok[s], g_slvl[s]);
	SelectObject(dc, oldfont);
}

/* The output strip. */
static void draw_output(HDC dc, const RECT *dirty) {
	int og = out_gid(g_out);
	int sx = strip_x(IDX_OUT), bx = sx + X_BTN;
	char buf[32];
	HGDIOBJ oldfont = SelectObject(dc, g_bold);

	SetBkMode(dc, TRANSPARENT);
	if (zone_dirty(dirty, IDX_OUT, ZV_SCRIB)) {
		out_label(g_out, buf, sizeof buf);
		draw_scribble(dc, sx, og, buf);
	}
	if (zone_dirty(dirty, IDX_OUT, ZV_METER)) draw_meter(dc, bx);
	if (zone_dirty(dirty, IDX_OUT, ZV_MUTE)) {
		SelectObject(dc, g_smallbold);
		button_ns(dc, bx, Y_OMUTE, W_BTN, H_OMUTE, g_mute[og] == 1 ? C_MUTED : g_mute[og] == 0 ? C_DARK : C_UNKNOWN,
				RGB(255, 255, 255), "MUTE");
	}
	if (zone_dirty(dirty, IDX_OUT, ZV_FDR)) draw_fader(dc, sx, g_fdr_ok[og], g_fdr[og]);
	SelectObject(dc, oldfont);
}

static int rect_hits(const RECT *a, int x, int y, int w, int h) {
	return a->left < x + w && a->right > x && a->top < y + h && a->bottom > y;
}

static void paint(HWND hwnd) {
	PAINTSTRUCT ps;
	HDC dc;
	RECT pr;
	int i, w, h, lx;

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
	IntersectClipRect(g_mem, pr.left, pr.top, pr.right, pr.bottom);

	fill_rect(g_mem, pr.left, pr.top, w, h, C_BG);
	lx = (X_MARGIN + BANK_W + STRIP_X0 + 4) / 2 - 1; /* between the bank buttons and the first strip */
	if (rect_hits(&pr, lx, STRIP_TOP, 2, STRIP_BOT - STRIP_TOP))
		fill_rect(g_mem, lx, STRIP_TOP, 2, STRIP_BOT - STRIP_TOP, RGB(120, 118, 112));
	for (i = 1; i * GROUP < g_nvis; i++) { /* group dividers */
		int dx = src_x(i * GROUP) - GROUP_GAP / 2 - 1;
		if (rect_hits(&pr, dx, STRIP_TOP, 2, STRIP_BOT - STRIP_TOP))
			fill_rect(g_mem, dx, STRIP_TOP, 2, STRIP_BOT - STRIP_TOP, RGB(120, 118, 112));
	}
	lx = out_x() - OUT_GAP / 2 - 1; /* sources | output */
	if (rect_hits(&pr, lx, STRIP_TOP, 3, STRIP_BOT - STRIP_TOP))
		fill_rect(g_mem, lx, STRIP_TOP, 3, STRIP_BOT - STRIP_TOP, RGB(90, 88, 84));

	for (i = 0; i < g_nvis; i++) {
		int sx = src_x(i);
		if (sx + STRIP_W < pr.left || sx > pr.right) continue;
		draw_source(g_mem, i, &pr);
	}
	if (out_x() + STRIP_W >= pr.left && out_x() <= pr.right) draw_output(g_mem, &pr);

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
		g_br_knob = CreateSolidBrush(RGB(58, 58, 62));
		g_pen_knob = CreatePen(PS_SOLID, 1, RGB(20, 20, 22));
		g_pen_ind = CreatePen(PS_SOLID, 3, RGB(255, 255, 255));
		g_br_knob_off = CreateSolidBrush(RGB(150, 150, 152)); /* knob driven by the console (pan link ON / REV) */
		g_pen_ind_off = CreatePen(PS_SOLID, 3, RGB(205, 205, 207));
		g_font = mkfont(15, FW_NORMAL);
		g_bold = mkfont(17, FW_BOLD);
		g_small = mkfont(12, FW_NORMAL);
		g_smallbold = mkfont(13, FW_BOLD);
		g_tiny = mkfont(10, FW_BOLD);
		reset_data();
		build_sprites(); /* needs the fonts */

		make("STATIC", "IP", 0, X_MARGIN, 16, 20, 24, hwnd, 0);
		g_ip = make("EDIT", "", WS_BORDER | ES_AUTOHSCROLL, X_MARGIN + 24, 12, 136, 28, hwnd, ID_IP);
		g_connect = make("BUTTON", "Connect", BS_PUSHBUTTON, X_MARGIN + 164, 12, 80, 28, hwnd, ID_CONNECT);
		make("STATIC", "Output", 0, X_MARGIN + 262, 16, 48, 24, hwnd, 0);
		g_outcb = make("COMBOBOX", "", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, X_MARGIN + 312, 12, 120, 420,
				hwnd, ID_OUT);
		for (k = 0; k < NOUT; k++) {
			char lbl[16];
			out_label(k, lbl, sizeof lbl);
			SendMessageA(g_outcb, CB_ADDSTRING, 0, (LPARAM) lbl);
		}
		SendMessage(g_outcb, CB_SETCURSEL, (WPARAM) g_out, 0);

		for (k = 0; k < NBANK; k++)
			g_bankbtn[k] = make("BUTTON", BANKS[k].label, BS_OWNERDRAW, X_MARGIN, bank_y(k), BANK_W,
					H_BANK - 3, hwnd, ID_BANK0 + k);
		update_bank_buttons();

		g_status = make("STATIC", "Not connected", 0, X_MARGIN, Y_STATUS, 680, H_STATUS, hwnd, ID_STATUS);
		return 0;

	case WM_ERASEBKGND: {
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

	case WM_METERS:
		meter_pump();
		return 0;

	case WM_LBUTTONDOWN:
		click((short) LOWORD(lp), (short) HIWORD(lp));
		return 0;

	case WM_LBUTTONDBLCLK:
		dblclick((short) LOWORD(lp), (short) HIWORD(lp));
		return 0;

	case WM_MOUSEMOVE:
		if (g_drag != DRAG_NONE && (wp & MK_LBUTTON)) {
			if (g_drag == DRAG_FDR) drag_fader((short) HIWORD(lp));
			else                    drag_knob((short) HIWORD(lp));
		}
		return 0;

	case WM_LBUTTONUP:
	case WM_CAPTURECHANGED:
		end_drag();
		return 0;

	case WM_STARTUP: /* connect at start-up (to -i, or to the first console found) */
		do_connect();
		return 0;

	case WM_DRAWITEM: {
		const DRAWITEMSTRUCT *di = (const DRAWITEMSTRUCT *) lp;
		if (di->CtlID >= ID_BANK0 && di->CtlID < ID_BANK0 + (UINT) NBANK) {
			int kk = (int) (di->CtlID - ID_BANK0), on = (kk == g_bank);
			int off = (di->itemState & ODS_DISABLED) != 0;
			button(di->hDC, 0, 0, di->rcItem.right, di->rcItem.bottom,
					off ? RGB(176, 174, 168) : on ? C_SOLO : C_DARK,
					off ? RGB(130, 128, 124) : on ? RGB(0, 0, 0) : RGB(255, 255, 255), BANKS[kk].label);
			return TRUE;
		}
		break;
	}

	case WM_COMMAND:
		if (LOWORD(wp) == ID_CONNECT) {
			do_connect();
		} else if (LOWORD(wp) >= ID_BANK0 && LOWORD(wp) < ID_BANK0 + NBANK && HIWORD(wp) == BN_CLICKED) {
			set_bank(LOWORD(wp) - ID_BANK0);
		} else if (LOWORD(wp) == ID_OUT && HIWORD(wp) == CBN_SELCHANGE) {
	        if (g_lock) {
	        		/* if locked, ensure correct output choice re-established */
	    			SendMessage(g_outcb, CB_SETCURSEL, (WPARAM) g_out, 0);
	        } else {
				int o = (int) SendMessage(g_outcb, CB_GETCURSEL, 0, 0);
				if (o >= 0 && o < NOUT && o != g_out) set_output(o);
				SetFocus(hwnd);
	        }
		}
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
		DeleteObject(g_br_knob);
		DeleteObject(g_pen_knob);
		DeleteObject(g_pen_ind);
		DeleteObject(g_br_knob_off);
		DeleteObject(g_pen_ind_off);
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
		"Usage: wsends [-i <ip address>] [-p <sources>] [-o <output>] [-l <0/1>] [-h]\n\n"
		"  -i  IP address of the WING (default: search the network)\n"
		"  -s  sources shown at launch (default: ch1-12):\n"
		"        ch1-8  ch9-16  ch17-24  ch25-32  ch33-40\n"
		"        ch1-12  ch13-24  ch25-36  ch37-40\n"
		"        ch1-16  ch17-32  aux1-8\n"
		"        bus1-8  bus9-16  bus1-16  main1-4\n"
		"  -o  output at launch (default: bus1):\n"
		"        bus1..bus16  mtx1..mtx8  main1..main4\n"
		"  -l  0/1: output user choice unlocked/locked";

/* Lower case, without blanks: "CH 1-12" and "ch1-12" compare equal. */
static void norm_name(const char *in, char *out, size_t n) {
	size_t k = 0;
	for (; *in && k + 1 < n; in++) {
		if (*in == ' ' || *in == '_') continue;
		out[k++] = (char) ((*in >= 'A' && *in <= 'Z') ? *in + 32 : *in);
	}
	out[k] = '\0';
}

static int find_bank(const char *arg) {
	char a[32], b[32];
	int k;

	norm_name(arg, a, sizeof a);
	for (k = 0; k < NBANK; k++) {
		norm_name(BANKS[k].label, b, sizeof b);
		if (strcmp(a, b) == 0) return k;
	}
	return -1;
}

/* "bus3", "mtx2", "main1" -> output index, or -1. */
static int find_output(const char *arg) {
	static const struct {const char *pre; int base, max;} fam[] = {{"bus", 0, 16}, {"mtx", 16, 8}, {"main", 24, 4}};
	char a[32], *end;
	int k;

	norm_name(arg, a, sizeof a);
	for (k = 0; k < 3; k++) {
		size_t l = strlen(fam[k].pre);
		if (strncmp(a, fam[k].pre, l) == 0) {
			long n = strtol(a + l, &end, 10);
			if (end != a + l && *end == '\0' && n >= 1 && n <= fam[k].max) return fam[k].base + (int) n - 1;
		}
	}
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
			MessageBoxA(NULL, USAGE, "wsends", MB_OK | MB_ICONINFORMATION);
			return 0;
		}
		if (opt != 'i' && opt != 's' && opt != 'l' && opt != 'o') goto bad;
		if (o[2]) v = o + 2;                        /* -i192.168.1.5 */
		else if (k + 1 < __argc) v = __argv[++k];   /* -i 192.168.1.5 */
		else {
			snprintf(msg, sizeof msg, "Option %s needs a value.\n\n%s", o, USAGE);
			MessageBoxA(NULL, msg, "wsends", MB_OK | MB_ICONERROR);
			return 0;
		}
		if (opt == 'i') {
			snprintf(g_opt_ip, sizeof g_opt_ip, "%s", v);
		} else if (opt == 's') {
			if ((b = find_bank(v)) < 0) {
				snprintf(msg, sizeof msg, "Unknown sources \"%s\".\n\n%s", v, USAGE);
				MessageBoxA(NULL, msg, "wsends", MB_OK | MB_ICONERROR);
				return 0;
			}
			g_bank = b;
		} else if (opt == 'l') {
			int k = (*v - '0');
			if (k != 0 && k != 1) {
				snprintf(msg, sizeof msg, "Invalid lock: %d\n\n%s", k, USAGE);
				MessageBoxA(NULL, msg, "wsends", MB_OK | MB_ICONERROR);
				return 0;
			}
			g_lock = k;
		} else {
			if ((b = find_output(v)) < 0) {
				snprintf(msg, sizeof msg, "Unknown output \"%s\".\n\n%s", v, USAGE);
				MessageBoxA(NULL, msg, "wsends", MB_OK | MB_ICONERROR);
				return 0;
			}
			g_out = b;
		}
	}
	return 1;
bad:
	snprintf(msg, sizeof msg, "Unknown argument \"%s\".\n\n%s", __argv[k], USAGE);
	MessageBoxA(NULL, msg, "wsends", MB_OK | MB_ICONERROR);
	return 0;
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show) {
	WNDCLASSA wc = {0};
	DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
	RECT rc;
	HWND hwnd;
	MSG m;
	DWORD last_tick = 0;
	(void) prev;
	(void) cmd;

	if (!parse_args()) return 0;
	init_sources();
	build_token_table();
	pick_valid_bank();   /* a bank that cannot feed the output (-o with -p) gives way */
	rebuild_vis();
	rc.left = rc.top = 0;
	rc.right = client_width();
	rc.bottom = Y_STATUS + H_STATUS + BOTTOM_PAD;
	memset(&m, 0, sizeof m);

	AdjustWindowRect(&rc, style, FALSE);

	wc.style = CS_DBLCLKS;
	wc.lpfnWndProc = wndproc;
	wc.hInstance = inst;
	wc.hCursor = LoadCursor(NULL, IDC_ARROW);
	wc.lpszClassName = "wsendsWnd";
	RegisterClassA(&wc);

	//FreeConsole();

	hwnd = CreateWindowExA(0, wc.lpszClassName, WSENDS_TITLE, style, CW_USEDEFAULT, CW_USEDEFAULT,
			rc.right - rc.left, rc.bottom - rc.top, NULL, NULL, inst, NULL);
	if (g_opt_ip[0]) SetWindowTextA(g_ip, g_opt_ip); /* -i: do_connect() uses the address box */
	apply_layout();
	ShowWindow(hwnd, show);
	UpdateWindow(hwnd);
	PostMessage(hwnd, WM_STARTUP, 0, 0);

	while (Mainloop) {
		/* Sleep until a message arrives or, while connected, until the next event tick.
		 * Disconnected: no timeout at all, no CPU use until the user does something. */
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
