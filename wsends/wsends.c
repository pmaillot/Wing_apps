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
 * OUTPUT view (button in the top bar, or -v output): the sources give way to the EQ of the
 * output, 8 bands of the STD EQ model (L, 1..6, H): graph with draggable band handles, band
 * selection, gain / Q / frequency readouts and sliders, shelf / cut type for the L and H bands,
 * TILT, MIX (0..125), EQ ON and BAND SOLO. Other EQ models: ON, model, MIX and solos only.
 * The mouse wheel changes the Q of the selected band; double-click a handle for 0 dB.
 *
 * OUTPUT DYN view: the dynamics of the output (WING compressor COMP and expander EXP): ON, model, GAIN,
 * MIX, key (side chain) source, filter (type, frequency, Q) and solo; the static curve (threshold handle at
 * its right edge) with the signal moving along it and a LED-like level meter at its left; the ENVELOPE
 * (attack, hold, release handles), DETECTOR (PEAK / RMS), AUTO ENV, THRESHOLD, RATIO, KNEE, ATTACK, HOLD, RELEASE.
 * The view is chosen from the button of the top bar (-v mixer, eq or dyn).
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
 * v 0.2.0: MIXER / OUTPUT view button, EQ panel (STD model) for the output; -v option
 * v 0.2.1: EQ MIX 0..125 (curve scaled by the mix), graph +/-20 dB, tilt direction, no Q for shelves,
 *          BAND SOLO uses $SOLO (EQ SOLO button and $SOLOBD removed), new slider layout
 * v 0.3.0: OUTPUT DYN view (COMP / EXP); the view button opens a menu
 * v 0.4.0: -l 1 also grays out and disables the output list
 *          BDX 160 Compressor/Limiter model (B160): faceplate with 3 knobs, BELOW/ABOVE LEDs, POWER and a gain-reduction VU meter;
 *          the DYN model is read again each time the DYN view is opened and after a model change
 *          pan: the rotary knob is now a bow-tie slider (drag left / right), no value text, a thin line under PRE/POST/GRP;
 *          the output strip has its own pan slider between the meter and MUTE (read and written on the console, both ways);
 *          the meter lost its unused GATE row
 * v 0.4.1: More room around the pan slider (separation line centered), link button as tall as PRE/POST/GRP
 *          and labeled Lnk OFF / Lnk ON / Lnk REV; no background erase on repaint; lighter BDX 160 drawing
 *
 * Code map (top to bottom): configuration and token families (Src, SFIELDS) - token table and
 * event dispatch - layout and zones - state setters (set_*) - EQ state / read / flush - DYN state /
 * read / flush - connection, reading, meters - actions and mouse - drawing and sprites - EQ panel -
 * DYN panel - paint, window procedure, command line, WinMain.
 * Conventions: g_* are globals; each value has a g_*_ok flag telling it has been read; changes go
 * through set_* (store + invalidate the smallest zone); drags are coalesced and sent once per 20 ms tick.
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
	wtoken eq_on, eq_mdl, eq_mix, eq_solo, eq1; /* output EQ (BUS, MAIN, MTX only) */
	wtoken dyn_mdl, dyn_mix, dyn_gain, dyn1, dsc_type, dsc_f, dsc_q, dsc_src, dsc_solo; /* output dynamics and its key */
} Src;
static Src SRC[NSRC];

#define LINK_CH(N)     CH_##N##_CLINK     /* the source link exists on CH and AUX only */
#define LINK_AUX(N)   AUX_##N##_CLINK
#define LINK_BUS(N)   0
#define LINK_MAIN(N)  0
#define LINK_MTX(N)   0
/* EQ tokens exist for the outputs (BUS, MAIN, MTX); channels and aux are never an output */
#define EQT_CH(N, F)   0
#define EQT_AUX(N, F)  0
#define EQT_BUS(N, F)  BUS_##N##_EQ_##F
#define EQT_MAIN(N, F) MAIN_##N##_EQ_##F
#define EQT_MTX(N, F)  MTX_##N##_EQ_##F
#define DYT_CH(N, F)   0
#define DYT_AUX(N, F)  0
#define DYT_BUS(N, F)  BUS_##N##_##F
#define DYT_MAIN(N, F) MAIN_##N##_##F
#define DYT_MTX(N, F)  MTX_##N##_##F
#define SFIELDS(P, N) {P##_##N##_MUTE, P##_##N##_FDR, P##_##N##_$NAME, P##_##N##_$COL, \
                       P##_##N##_LED, P##_##N##_DYN_ON, P##_##N##_COL, LINK_##P(N), P##_##N##_PAN, \
                       EQT_##P(N, ON), EQT_##P(N, MDL), EQT_##P(N, MIX), EQT_##P(N, $SOLO), \
                       EQT_##P(N, 1), \
                       DYT_##P(N, DYN_MDL), DYT_##P(N, DYN_MIX), DYT_##P(N, DYN_GAIN), DYT_##P(N, DYN_1), \
                       DYT_##P(N, DYNSC_TYPE), DYT_##P(N, DYNSC_F), DYT_##P(N, DYNSC_Q), DYT_##P(N, DYNSC_SRC), \
                       DYT_##P(N, DYNSC_$SOLO)}

/* Tokens of one family sit at a constant distance in wapi.h's enum: describe the
 * first two strips, the rest follows.
 * Example: if CH_1_MUTE is token 1000 and CH_2_MUTE is 1040, the stride is 40 and CH_n_MUTE = 1000 + (n-1)*40.
 * a and b hold, field by field, the tokens of strip 1 and strip 2 (built by SFIELDS); the loop computes
 * first + k * (second - first) for each field of Src (all fields are wtoken, so Src is walked as an array).
 * Fields that do not exist for a family (e.g. EQ of a channel) are 0 in both, so they stay 0. */
static void add_family(int first, int count, Src a, Src b) {
	wtoken *pa = (wtoken*) &a, *pb = (wtoken*) &b;
	int k, f;

	for (k = 0; k < count; k++) {
		wtoken *out = (wtoken*) &SRC[first + k];
		for (f = 0; f < (int) (sizeof(Src) / sizeof(wtoken)); f++)
			out[f] = (wtoken) ((int) pa[f] + k * ((int) pb[f] - (int) pa[f]));
	}
}

/* Fill the SRC[] table: for every global id (CH, AUX, BUS, MAIN, MTX) the first token of each
 * token family, derived from the wapi enum by constant strides (see add_family). */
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

/* Token of (source s, destination d): a = (src 0, dst 0), b = (src 1, dst 0), c = (src 0, dst 1); the token moves
 * by (b - a) per source and by (c - a) per destination. */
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

/* Output number o (0-15 BUS, 16-23 MTX, 24-27 MAIN) -> global id used to index SRC[] and the g_* state arrays. */
static int out_gid(int o) {
	return o < 16 ? 48 + o : o < 24 ? 68 + (o - 16) : 64 + (o - 24);
}

/* Text shown for output o in the output list ("BUS 3", "MTX 2", "MAIN 1"). */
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

/* Case-insensitive string equality (ASCII only). */
static int str_ieq(const char *a, const char *b) {
	for (; *a && *b; a++, b++) {
		char x = (char) ((*a >= 'a' && *a <= 'z') ? *a - 32 : *a);
		char y = (char) ((*b >= 'a' && *b <= 'z') ? *b - 32 : *b);
		if (x != y) return 0;
	}
	return *a == *b;
}

/* Decode a 3-value enum that the console may report as a string or as an int; returns its index or -1. */
static int dec_enum(int is_str, const char *sv, int iv, const char *const *strs, const int *ints) {
	int k;
	for (k = 0; k < 3; k++)
		if (is_str ? (sv && str_ieq(sv, strs[k])) : iv == ints[k]) return k;
	return -1;
}

/* Read an enum token (string or int, depending on its type) and return its index in strs[]/ints[]. */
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

/* Write index k of an enum token in the form (string or int) the token expects. */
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
	F_MUTE, F_FDR, F_DYN, F_OPAN,                           /* output strip (F_OPAN: its pan) */
	F_EQON, F_EQMDL, F_EQMIX, F_EQSOLO, F_EQP,  /* output EQ (F_EQP: id = parameter number) */
	F_DYMDL, F_DYMIX, F_DYGAIN, F_DYP, F_DSC};              /* output dynamics (F_DYP: id = DYN_n, F_DSC: id = key item) */
typedef struct {
	int tok;
	int prio;           /* insertion order: first one wins when a token is shared */
	short id;
	short fld;
} TokEnt;
static TokEnt g_tt[1280];
static int g_ntt;

/* qsort comparator for the token table: ascending token number. */
static int tt_sort_cmp(const void *a, const void *b) {
	const TokEnt *x = (const TokEnt*) a, *y = (const TokEnt*) b;
	if (x->tok != y->tok) return x->tok < y->tok ? -1 : 1;
	return x->prio - y->prio;
}

/* bsearch comparator for the token table: finds an incoming event token. */
static int tt_find_cmp(const void *a, const void *b) {
	int x = ((const TokEnt*) a)->tok, y = ((const TokEnt*) b)->tok;
	return x < y ? -1 : x > y ? 1 : 0;
}

/* Append (token, kind, id) to the dispatch table; handle_event() looks events up in it. */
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
#define WSENDS_VERSION "0.4.1"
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
#define Y_PANSEP     (Y_PRE + H_BTN + 7)   /* thin separation line between PRE/POST/GRP and the pan slider */
#define Y_PAN        (Y_PANSEP + 1 + 7)   /* 7 px above and 7 px below the 1 px line */
#define PAN_SL_H     22           /* height of the pan slider                   */
#define H_PAN        PAN_SL_H
#define PAN_TRK_L    (X_BTN + 6)  /* travel of the thumb: distance from the strip edge ... */
#define PAN_TRK_W    (STRIP_W - 2 * PAN_TRK_L)    /* ... and length (the range -100 .. +100) */
#define Y_PMODE      (Y_PAN + H_PAN + 3)
#define H_PMODE      H_BTN   /* same height as the PRE/POST/GRP button */
/* output strip */
#define Y_OMETER     Y_ON
#define H_METER      80
#define Y_OPAN       (Y_OMETER + H_METER + 4)     /* output pan: between the meter and MUTE */
#define H_OPAN       PAN_SL_H
#define Y_OMUTE      (Y_OPAN + H_OPAN + 4)
#define H_OMUTE      34

#define H_FDR        210          /* fader height 10 to -oo                    */
#define H_FDR_EXT    18           /* extra area top and bottom of fader 10/-oo */
#define Y_SRC_BOT    (Y_PMODE + H_PMODE + 4)      /* bottom of the controls of a source strip ... */
#define Y_OUT_BOT    (Y_OMUTE + H_OMUTE + 4)      /* ... and of the output strip: the fader starts under the lower one */
#define Y_FDR_TOP    ((Y_SRC_BOT > Y_OUT_BOT ? Y_SRC_BOT : Y_OUT_BOT) + H_FDR_EXT)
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

/* EQ panel (OUTPUT view): replaces the sources, left of the output strip */
#define EQ_X         X_MARGIN
#define EQ_W         820
#define EQ_Y         (STRIP_TOP + 4)
#define EQ_HEAD_H    40
#define EQ_BANDW     100
#define EQ_BH        34
#define EQ_BPITCH    38
#define EQ_RH        56                       /* readouts row (type, gain, Q, freq) */
#define EQ_RY        (STRIP_BOT - 2 - EQ_RH)
#define EQ_GX        EQ_X
#define EQ_GY        (EQ_Y + EQ_HEAD_H + 6)
#define EQ_GW        (EQ_W - EQ_BANDW - 8)
#define EQ_GH        (EQ_RY - 8 - EQ_GY)
#define EQ_BX        (EQ_GX + EQ_GW + 8)
#define EQ_PX0       (EQ_GX + 10)
#define EQ_PX1       (EQ_GX + EQ_GW - 10)
#define EQ_PY0       (EQ_GY + 20)
#define EQ_PY1       (EQ_GY + EQ_GH - 18)
#define C_EQBG       RGB(36, 36, 40)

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
	ID_VIEW,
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
static HWND g_wnd, g_ip, g_connect, g_status, g_outcb, g_viewbtn, g_bankbtn[NBANK];
enum {VIEW_MIXER, VIEW_EQ, VIEW_DYN};
#define PANEL_VIEW() (g_view != VIEW_MIXER) /* EQ or DYN panel in place of the sources */
static int g_view = VIEW_MIXER;
static HFONT g_font, g_bold, g_small, g_smallbold, g_tiny;
static HBRUSH g_bg, g_br_pan_box, g_br_pan_tri, g_br_pan_val, g_br_pan_val_off; /* pan slider: box, bow-tie, filled part (_off: followed from the console only, pan link ON / REV) */
static HPEN g_pen_pan;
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
static float g_opan;                    /* pan of the output strip (-100 .. +100) */
static int g_opan_ok;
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
/* Pan to show on a send knob: the channel's own pan when the link is ON/REV (mirrored for REV), else the send pan. */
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
static float g_dyn_key = NO_LEVEL;   /* level seen by the dynamics (key), dB */
/* Key level calibration. The key word of the meter record is not in dB / 256 like the levels: measured on a console with a 1 kHz sine,
 * the word / 256 reads -96.2, -56.2, -28.2, -16.4 for sources at -40, -20, -6, 0 dB, where the console's own
 * DYN meter shows -48, -27, -15, -8 dB: the level in dB is half of what the word / 256 gives. */
#define DY_KEY_CAL(m) ((m) * 0.5f)
static float g_dy_lo = NO_LEVEL, g_dy_hi = NO_LEVEL; /* range of the key level over the last window (yellow part of the curve) */
static float g_kw_min = 1e9f, g_kw_max = -1e9f;      /* window being collected */
static DWORD g_kw_t;
static int g_dy_dirty;
static int g_clip_shown[2];
static DWORD g_clip_until[2];
static int g_meter_dirty;
static DWORD g_meter_paint_t, g_meter_settle;
static int g_meter_port_ok;
static int g_meter_id;

/* mouse interaction state */
enum {DRAG_NONE, DRAG_FDR, DRAG_KNOB, DRAG_EQH, DRAG_EQS, DRAG_DYS, DRAG_DYT, DRAG_DYE, DRAG_B160};
static int g_drag = DRAG_NONE;
static int g_drag_idx = -1;      /* strip being dragged (IDX_OUT for the output fader) */
static int g_drag_dy, g_drag_x0;
static float g_drag_p0;          /* pan value when the slider was grabbed */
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

/* Background thread: receives the UDP meter datagrams and posts WM_METERS to the UI thread.
 * It only copies the frame into mBuf; all parsing and drawing happen on the UI thread. */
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

/* Ask the meter thread to stop and wait for it. */
static void stop_meter_thread(void) {
	if (g_mthread) {
		g_mrun = 0;
		WaitForSingleObject(g_mthread, 2000);
		CloseHandle(g_mthread);
		g_mthread = NULL;
	}
	InterlockedExchange(&g_mlen, 0);
}

/* Start the meter thread (once the console accepted our meter UDP port). */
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

/* X of the output strip: right of the EQ/DYN panel in panel views, right of the last source otherwise. */
static int out_x(void) {
	int n = g_nvis > 0 ? g_nvis : 1;
	if (PANEL_VIEW()) return EQ_X + EQ_W + OUT_GAP;
	return src_x(n - 1) + STRIP_W + OUT_GAP;
}

/* X of strip i (a source index, or IDX_OUT for the output strip). */
static int strip_x(int i) {
	return i == IDX_OUT ? out_x() : src_x(i);
}

/* Width of the client area needed by the current view. */
static int client_width(void) {
	int w = out_x() + X_BTN + W_BTN + RIGHT_PAD;
	return w < X_MARGIN + 450 + 160 + RIGHT_PAD ? X_MARGIN + 450 + 160 + RIGHT_PAD : w; /* room for the top bar */
}

/* y of bank button k, with a gap between the groups of buttons */
static int bank_y(int k) {
	static const int grp[5] = {5, 9, 11, 12, 15}; /* first button of each group */
	int j, y = Y_SCRIB + k * H_BANK;
	for (j = 0; j < 5; j++)
		if (k >= grp[j]) y += 8;
	return y;
}

/* Resize the window to the current view and move/show/hide the child controls (bank buttons...). */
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

/* Show a message in the status bar. */
static void set_status(const char *msg) {
	SetWindowTextA(g_status, msg);
}

/* ---- zones: repaint only what changed ----------------------------------- */
enum {ZV_SCRIB, ZV_ON, ZV_PRE, ZV_PAN, ZV_PMODE, ZV_FDR, ZV_METER, ZV_MUTE, ZV_OPAN};

/* Rectangle of a zone (ZV_*) of strip i: scribble, meter, buttons, fader... Used for painting and invalidation. */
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
		r->top = Y_PANSEP;  r->bottom = Y_PAN + H_PAN; /* includes the separation line */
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
	case ZV_OPAN:
		r->left = sx + 4;  r->right = sx + STRIP_W - 4;
		r->top = Y_OPAN;  r->bottom = Y_OPAN + H_OPAN;
		break;
	default: /* ZV_FDR: track, scale, handle and numeric readout */
		r->left = sx + 8;  r->right = sx + STRIP_W;
		r->top = Y_FDR_TOP - 16;  r->bottom = Y_FDR_READ + H_FDR_READ + 1;
		break;
	}
}

/* Ask Windows to repaint only one zone of one strip (zone invalidation keeps repaints cheap). */
static void invalidate_zone_i(int i, int zone) {
	RECT r;
	zone_rect(i, zone, &r);
	InvalidateRect(g_wnd, &r, FALSE);
}

/* strip index showing global id g (a visible source, or the output), -1 if none */
static int idx_of(int g) {
	int i;
	if (g == out_gid(g_out)) return IDX_OUT;
	if (PANEL_VIEW()) return -1;
	for (i = 0; i < g_nvis; i++)
		if (g_vis[i] == g) return i;
	return -1;
}

/* Same, from a global id; does nothing if that source is not on screen. */
static void inv_gid(int g, int zone) {
	int i = idx_of(g);
	if (i >= 0) invalidate_zone_i(i, zone);
}

/* Repaint the whole client area. */
static void invalidate_all(void) {
	RECT r = {0, STRIP_TOP, client_width(), STRIP_BOT + 2};
	InvalidateRect(g_wnd, &r, FALSE);
}

/* ---- setters (repaint only what changed, only the zone concerned) --------- */
static void set_mute(int g, int v) {
	if (g_mute[g] != v) { g_mute[g] = v; inv_gid(g, ZV_MUTE); }
}
static void inv_dyn(int zones);
/* State setters (set_*): store the value in the g_* mirror and invalidate the zone only if it changed.
 * Every update, from the user or from a console event, goes through one of them. */
static void set_dyn_on(int g, int v) {
	if (g_dyn_on[g] != v) { g_dyn_on[g] = v; inv_gid(g, ZV_METER); inv_dyn(3 /* DZ_HEAD | DZ_GRAPH */); }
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
/* Pan of the output strip. */
static void set_opan(float v) {
	if (g_opan_ok && ((g_opan < v + EPSIL) && (g_opan > v - EPSIL))) return;
	g_opan = v;
	g_opan_ok = 1;
	invalidate_zone_i(IDX_OUT, ZV_OPAN);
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
	g_dyn_key = NO_LEVEL;
	g_dy_lo = g_dy_hi = NO_LEVEL;
	g_kw_min = 1e9f;
	g_kw_max = -1e9f;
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
	g_opan_ok = 0;
	g_opan = 0;
}

/* ---- output EQ (STD model) ------------------------------------------------
 * The numbered EQ_1 .. EQ_27 tokens follow the order of the STD model in the WING remote
 * protocols document: 1..4 = low gain, frequency, Q, type; then bands 1..6, three each
 * (gain, frequency, Q); 23..26 = high gain, frequency, Q, type; 27 = tilt.
 * With another EQ model the numbers mean something else: the panel then only offers
 * ON, MODEL, MIX and the solo buttons. */
#define EQ_NP    27
#define EQ_MIXMAX 125.0                     /* MIX range 0 .. 125 % */
/* Display only. The bell is drawn with the usual biquad (RBJ peaking filter) whose width is set by Q.
 * The WING draws wider, more relaxed bells for the same Q: the Q used for drawing a PEQ band is the
 * Q of the console times EQ_QDISP. 1.0 = textbook bell; smaller = wider bell. Adjust to taste. */
#define EQ_QDISP  0.40
#define EQ_YDB    20.0                      /* graph scale +/- dB */
#define EQ_MIXB  0                          /* bit of the mix in the pending / drag masks */
static const char *const EQ_MODELS[7] = {"STD", "SOUL", "E88", "E84", "F110", "PULSAR", "PIA"};
static const char *const EQ_TYPES[13] = {"PEQ", "SHV", "CUT", "BW6", "BW12", "BS12", "LR12",
		"BW18", "BW24", "BS24", "LR24", "BW48", "LR48"};
static int g_eq_on = -1, g_eq_solo = -1; /* -1 unknown; solo: band solo ($SOLO; $SOLOBD is read-only, WING internal, unused) */
static int g_eq_mdl = -1;                   /* index in EQ_MODELS, -1 unknown       */
static float g_eq_mix;
static int g_eq_mix_ok;
static float g_eqv[EQ_NP + 1];              /* parameters, indexed 1..27 (not the two types) */
static int g_eqv_ok[EQ_NP + 1];
static int g_eqt[2] = {-1, -1};             /* low / high band type, index in EQ_TYPES */
static int g_eq_loaded;                     /* the EQ of the current output was read */
static int g_eq_reread;                     /* read it again at the next tick (model changed) */
static int g_eq_band = 1;                   /* selected band 0 (L), 1..6, 7 (H)      */
static unsigned g_eq_pend, g_eq_dragmask;   /* parameters to send / being dragged    */

enum {EZ_HEAD = 1, EZ_GRAPH = 2, EZ_BANDS = 4, EZ_READ = 8};

/* Rectangle of a zone (EZ_*) of the EQ panel. */
static void eq_zone_rect(int z, RECT *r) {
	switch (z) {
	case EZ_HEAD:  SetRect(r, EQ_X, EQ_Y, EQ_X + EQ_W, EQ_Y + EQ_HEAD_H); break;
	case EZ_GRAPH: SetRect(r, EQ_GX, EQ_GY, EQ_GX + EQ_GW, EQ_GY + EQ_GH); break;
	case EZ_BANDS: SetRect(r, EQ_BX, EQ_GY, EQ_BX + EQ_BANDW, EQ_GY + 8 * EQ_BPITCH + 44); break;
	default:       SetRect(r, EQ_X, EQ_RY, EQ_X + EQ_W, EQ_RY + EQ_RH); break;
	}
}

/* Repaint parts of the EQ panel (only while it is the view on screen). */
static void inv_eq(int zones) {
	RECT r;
	int z;
	if (g_view != VIEW_EQ || !g_wnd) return;
	for (z = 1; z <= EZ_READ; z <<= 1)
		if (zones & z) {
			eq_zone_rect(z, &r);
			InvalidateRect(g_wnd, &r, FALSE);
		}
}

/* 1 when the output EQ is in the STD model (the only one with the 8-band editor). */
static int eq_std(void) {
	return g_eq_mdl == 0;
}

/* Token of EQ parameter k (1..27) of the current output: first EQ token + k - 1 (constant stride). */
static wtoken eq_tok(int k) {
	return (wtoken) ((int) SRC[out_gid(g_out)].eq1 + k - 1);
}

/* EQ state setters: store + invalidate only when the value changed. */
static void set_eq_on(int v) {
	if (g_eq_on != v) { g_eq_on = v; inv_eq(EZ_HEAD | EZ_GRAPH); }
}
static void set_eq_solo(int v) {
	if (g_eq_solo != v) { g_eq_solo = v; inv_eq(EZ_BANDS); }
}
static void set_eq_mdl(int v) {
	if (g_eq_mdl != v) { g_eq_mdl = v; inv_eq(EZ_HEAD | EZ_GRAPH | EZ_BANDS | EZ_READ); }
}
static void set_eq_mix(float v) {
	if (g_eq_mix_ok && ((g_eq_mix < v + EPSIL) && (g_eq_mix > v - EPSIL))) return;
	g_eq_mix = v;
	g_eq_mix_ok = 1;
	inv_eq(EZ_HEAD | EZ_GRAPH); /* the curve follows the mix */
}
static void set_eqp(int k, float v) {
	if (g_eqv_ok[k] && ((g_eqv[k] < v + EPSIL) && (g_eqv[k] > v - EPSIL))) return;
	g_eqv[k] = v;
	g_eqv_ok[k] = 1;
	inv_eq(EZ_GRAPH | EZ_READ | (k == EQ_NP ? EZ_HEAD : 0));
}
static void set_eqt(int side, int v) {
	if (g_eqt[side] != v) { g_eqt[side] = v; inv_eq(EZ_GRAPH | EZ_BANDS | EZ_READ); }
}

/* Forget all EQ parameters (output changed or disconnected). */
static void eq_clear_params(void) {
	int k;
	for (k = 0; k <= EQ_NP; k++) { g_eqv_ok[k] = 0; g_eqv[k] = 0; }
	g_eqt[0] = g_eqt[1] = -1;
	g_eq_pend = g_eq_dragmask = 0;
}

/* Forget the EQ (new output, disconnecting). */
static void reset_eq(void) {
	eq_clear_params();
	g_eq_on = g_eq_solo = g_eq_mdl = -1;
	g_eq_mix = 0;
	g_eq_mix_ok = 0;
	g_eq_loaded = 0;
	g_eq_reread = 0;
	inv_eq(EZ_HEAD | EZ_GRAPH | EZ_BANDS | EZ_READ);
}

/* ---- reading and sending the output EQ ------------------------------------ */
static int eq_type_from_str(const char *s) {
	int k;
	for (k = 0; k < 13; k++)
		if (s && str_ieq(s, EQ_TYPES[k])) return k;
	return -1;
}

/* EQ model name from the console ("STD", "SOUL"...) -> index in EQ_MODELS, or -1. */
static int eq_model_from_str(const char *s) {
	int k;
	for (k = 0; k < 7; k++)
		if (s && str_ieq(s, EQ_MODELS[k])) return k;
	return -1;
}

/* Read the whole EQ (node tokens, then the 27 STD parameters) of the current output from the console. */
static void read_eq(void) {
	int og = out_gid(g_out), v, k;
	float f;
	char buf[S_STRINGS];

	g_eq_loaded = 1;
	if (wGetTokenIntTimed(SRC[og].eq_on, &v, RESYNC_WAIT_US) == WSUCCESS) set_eq_on(v ? 1 : 0);
	if (wGetTokenIntTimed(SRC[og].eq_solo, &v, RESYNC_WAIT_US) == WSUCCESS) set_eq_solo(v ? 1 : 0);
	if (!(g_drag == DRAG_EQS && g_eq_dragmask & 1u)
			&& wGetTokenFloatTimed(SRC[og].eq_mix, &f, RESYNC_WAIT_US) == WSUCCESS) set_eq_mix(f);
	buf[0] = '\0';
	if (wGetTokenStringTimed(SRC[og].eq_mdl, buf, RESYNC_WAIT_US) == WSUCCESS) set_eq_mdl(eq_model_from_str(buf));
	if (!eq_std()) return;
	for (k = 1; k <= EQ_NP; k++) {
		if (k == 4 || k == 26) { /* band types are strings */
			buf[0] = '\0';
			if (wGetTokenStringTimed(eq_tok(k), buf, RESYNC_WAIT_US) == WSUCCESS) {
				v = eq_type_from_str(buf);
				if (v >= 0) set_eqt(k == 4 ? 0 : 1, v);
			}
		} else if (!(g_eq_dragmask & (1u << k))
				&& wGetTokenFloatTimed(eq_tok(k), &f, RESYNC_WAIT_US) == WSUCCESS) {
			set_eqp(k, f);
		}
	}
}

/* Send the parameters the mouse has changed (at most once per tick while dragging). */
static void flush_eq(void) {
	unsigned m = g_eq_pend;
	int k;

	g_eq_pend = 0;
	if (!m || !g_connected) return;
	for (k = 0; k <= EQ_NP; k++)
		if (m & (1u << k)) {
			if (k == EQ_MIXB) wSetTokenFloat(SRC[out_gid(g_out)].eq_mix, g_eq_mix);
			else              wSetTokenFloat(eq_tok(k), g_eqv[k]);
		}
}

/* ---- output dynamics: WING compressor (COMP) and expander (EXP) -----------------
 * wapi gives names to the first parameters of the dynamics slot (ON, MDL, MIX, GAIN); the next
 * ones are anonymous: DYN_1 .. DYN_9 are the parameters 3..11 of the COMP / EXP tables of the
 * WING remote protocols document: 1 threshold, 2 ratio, 3 knee, 4 detector (PEAK / RMS), 5 attack,
 * 6 hold, 7 release, 8 envelope (LIN / LOG), 9 auto. Other dynamics models are not editable here.
 * The key (side chain) is described by DYNSC_*: type (OFF = FLAT, LP12, HP12, BP, NOTCH), frequency,
 * Q, source and solo. */
#define DY_COMP   13                       /* index of COMP, EXP in DY_MODELS */
#define DY_EXP    14
#define DY_B160   15                       /* index of B160 (BDX 160 Compressor/Limiter) in DY_MODELS */
#define DY_MIXK   10                       /* indexes of the other values in g_dyv; 1..9 = DYN_1..9 */
#define DY_GAINK  11
#define DY_SCFK   12
#define DY_SCQK   13
#define DY_NK     13
static const char *const DY_MODELS[32] = {
	"GATE", "DUCK", "E88", "9000G", "D241G", "DS902", "DEQ", "DEQ2",
	"WAVE", "PSE", "CMB", "RIDE", "WARM", "COMP", "EXP", "B160",
	"B560", "D241C", "ECL33", "9000C", "SBUS", "RED3", "76LA", "LA",
	"F670", "BLISS", "NSTR", "2250", "L100", "E88C", "LMT", "ONEC"
};
static const char *const DSC_SRCS[37] = {
	"SELF", "BUS.1", "BUS.2", "BUS.3", "BUS.4", "BUS.5", "BUS.6", "BUS.7",
	"BUS.8", "BUS.9", "BUS.10", "BUS.11", "BUS.12", "BUS.13", "BUS.14", "BUS.15",
	"BUS.16", "MAIN.1", "MAIN.2", "MAIN.3", "MAIN.4", "MTX.1", "MTX.2", "MTX.3",
	"MTX.4", "MTX.5", "MTX.6", "MTX.7", "MTX.8", "AUX.1", "AUX.2", "AUX.3",
	"AUX.4", "AUX.5", "AUX.6", "AUX.7", "AUX.8"
};
static const char *const DSC_TYPES[5] = {"FLAT", "LP12", "HP12", "BP", "NOTCH"}; /* FLAT is sent as OFF */
static const float DY_RATIOS[17] = {1.1f, 1.2f, 1.3f, 1.5f, 1.7f, 2.0f, 2.5f, 3.0f, 3.5f, 4.0f, 5.0f, 6.0f,
		8.0f, 10.0f, 20.0f, 50.0f, 100.0f};

static int g_dy_mdl = -1;                  /* index in DY_MODELS, -1 unknown */
static float g_dyv[DY_NK + 1];
static int g_dyv_ok[DY_NK + 1];
static int g_dy_det = -1, g_dy_env = -1;   /* 0 PEAK / LIN, 1 RMS / LOG */
static int g_dsc_type = -1, g_dsc_src = -1, g_dsc_solo = -1;
static int g_dy_loaded, g_dy_reread;
static DWORD g_dy_reread_t;                /* tick before which g_dy_reread waits (the console is busy loading a model) */
#define DY_SETTLE_MS 20                    /* 0 crashes (reading while the console loads the model), 20 is enough */
static int g_dy_retry;                     /* failed reads of the model in a row (read_dyn tries again, up to 10 times) */
static unsigned g_dy_pend, g_dy_dragmask;  /* values to send / being dragged, bit k = g_dyv[k] */

enum {DZ_HEAD = 1, DZ_GRAPH = 2, DZ_ENV = 4, DZ_BTN = 8, DZ_READ = 16};

/* ---- BDX 160 Compressor/Limiter (model "B160"): hooks of the generic DYN code ----------------------------
 * Everything specific to this model (faceplate, knobs, VU meter, mouse) is in the "BDX 160" block further down,
 * between dy_send_str() and dyn_click(). The generic DYN code only calls the few hooks declared here, each
 * time behind a dy_b160() test, so that COMP / EXP are not affected by it.
 * Parameters (WING remote protocols, "BDX 160 Compressor/Limiter"): MIX, GAIN (-6..12 dB), THR (in volts,
 * logarithmic 0.01 .. 5, 65 values) and RATIO (1.1 .. 50, 16 values). They use the tokens DYN_MIX, DYN_GAIN,
 * DYN_1 (threshold) and DYN_2 (ratio): g_dyv[DY_MIXK], g_dyv[DY_GAINK], g_dyv[1] and g_dyv[2].
 * The VU needle and the BELOW / ABOVE LEDs only show what the console reports (gain reduction), never what is sent. */
static float g_b160_vu = -20.0f;           /* smoothed VU needle, dB (-20 .. +10 scale) */
static int g_b160_ab = -1;                 /* ABOVE / BELOW LEDs: 1 above threshold, 0 below, -1 unknown */

static inline int dy_b160(void) {
	return g_dy_mdl == DY_B160;
}

/* the whole faceplate (the body of the panel, under the header) */
static void b160_face_rect(RECT *r) {
	SetRect(r, EQ_X, EQ_Y + 90, EQ_X + EQ_W, STRIP_BOT - 2);
}

/* VU meter window and the BELOW / ABOVE LEDs: the parts redrawn at every meter update */
static void b160_vu_rect(RECT *r) {
	RECT f;
	b160_face_rect(&f);
	SetRect(r, f.right - 260, f.top + 20, f.right - 20, f.top + 210);
}

static void b160_led_rect(RECT *r) {
	RECT f;
	b160_face_rect(&f);
	SetRect(r, f.left + 70, f.top + 38, f.left + 260, f.top + 66);
}

/* BELOW / ABOVE LEDs: the signal is above the threshold exactly when the console reduces the gain, so the
 * LEDs follow the gain reduction it reports (no calibration needed). 1 above, 0 below, -1 while DYN is off. */
static int b160_above(void) {
	if (g_dyn_on[out_gid(g_out)] != 1) return -1;
	return g_dyn_gr > 0.05f ? 1 : 0;
}

/* Called for every meter frame: smooth the VU needle (it shows the gain reduction, as the console does:
 * 0 dB when nothing is compressed, -20 dB for 20 dB of reduction) and raise g_dy_dirty when what is shown has visibly changed. */
static void b160_meter_update(void) {
	float tgt;
	int ab, old = (int) (g_b160_vu * 2.0f);

	if (!dy_b160() || g_view != VIEW_DYN) return;
	tgt = -g_dyn_gr; /* the meter of the console shows the gain reduction: 0 dB when nothing is compressed */
	if (tgt < -22.0f) tgt = -22.0f;
	if (tgt > 12.0f) tgt = 12.0f;
	g_b160_vu += (tgt - g_b160_vu) * 0.35f;
	if ((int) (g_b160_vu * 2.0f) != old) g_dy_dirty = 1;
	ab = b160_above();
	if (ab != g_b160_ab) {
		g_b160_ab = ab;
		g_dy_dirty = 1;
	}
}

/* Repaint only the VU meter and the LEDs (meter updates). */
static void b160_inv_meter(void) {
	RECT r;
	if (g_view != VIEW_DYN || !g_wnd) return;
	b160_vu_rect(&r);
	InvalidateRect(g_wnd, &r, FALSE);
	b160_led_rect(&r);
	InvalidateRect(g_wnd, &r, FALSE);
}

static void b160_read(void);
static void b160_draw(HDC dc);
static int  b160_click(int x, int y);
static int  b160_dblclick(int x, int y);
static void b160_drag(int y);

/* geometry */
#define DY_HEAD_H  84
#define DY_BY      (EQ_Y + DY_HEAD_H + 6)       /* top of the body */
#define DY_BH      (EQ_RY - 8 - DY_BY)
#define DY_GW      400                          /* curve panel width */
#define DY_PX0     (EQ_X + 42)                  /* plot area of the curve */
#define DY_PX1     (EQ_X + DY_GW - 32)
#define DY_PY0     (DY_BY + 10)
#define DY_PY1     (DY_BY + DY_BH - 16)
#define DY_EX      (EQ_X + DY_GW + 8)           /* envelope panel */
#define DY_EW      (EQ_W - DY_GW - 8)
#define DY_ENVH    196

/* Rectangle of a zone (DZ_*) of the DYN panel. */
static void dy_zone_rect(int z, RECT *r) {
	switch (z) {
	case DZ_HEAD:  SetRect(r, EQ_X, EQ_Y, EQ_X + EQ_W, EQ_Y + DY_HEAD_H); break;
	case DZ_GRAPH: SetRect(r, EQ_X, DY_BY, EQ_X + DY_GW, DY_BY + DY_BH); break;
	case DZ_ENV:   SetRect(r, DY_EX, DY_BY, DY_EX + DY_EW, DY_BY + 34 + DY_ENVH); break;
	case DZ_BTN:   SetRect(r, DY_EX, DY_BY + 34 + DY_ENVH + 8, DY_EX + DY_EW, DY_BY + DY_BH); break;
	default:       SetRect(r, EQ_X, EQ_RY, EQ_X + EQ_W, EQ_RY + EQ_RH); break;
	}
}

/* Invalidate zones (DZ_* mask) of the DYN panel. */
static void inv_dyn(int zones) {
	RECT r;
	int z;
	if (g_view != VIEW_DYN || !g_wnd) return;
	if (dy_b160()) { /* header + one faceplate instead of the graph / envelope / readout zones */
		if (zones & DZ_HEAD) {
			dy_zone_rect(DZ_HEAD, &r);
			InvalidateRect(g_wnd, &r, FALSE);
		}
		if (zones & ~DZ_HEAD) {
			b160_face_rect(&r);
			InvalidateRect(g_wnd, &r, FALSE);
		}
		return;
	}
	for (z = 1; z <= DZ_READ; z <<= 1)
		if (zones & z) {
			dy_zone_rect(z, &r);
			InvalidateRect(g_wnd, &r, FALSE);
		}
}

/* 1 when the dynamics model is COMP or EXP (the models with the curve / envelope panel; the BDX 160 has its
 * own faceplate, see dy_b160). */
static int dy_comp(void) {
	return g_dy_mdl == DY_COMP || g_dy_mdl == DY_EXP;
}

/* 1 when the model is the expander. */
static int dy_is_exp(void) {
	return g_dy_mdl == DY_EXP;
}

/* Token of dynamics parameter k (1..9) of the current output: first DYN token + k - 1. */
static wtoken dy_tok(int k) {
	return (wtoken) ((int) SRC[out_gid(g_out)].dyn1 + k - 1);
}

/* DYN state setters: store + invalidate only when the value changed. */
static void set_dy_mdl(int v) {
	if (g_dy_mdl != v) { g_dy_mdl = v; inv_dyn(DZ_HEAD | DZ_GRAPH | DZ_ENV | DZ_BTN | DZ_READ); }
}

static void set_dyp(int k, float v) {
	int z;
	if (g_dyv_ok[k] && ((g_dyv[k] < v + EPSIL) && (g_dyv[k] > v - EPSIL))) return;
	g_dyv[k] = v;
	g_dyv_ok[k] = 1;
	switch (k) {
	case 1: case 2: case 3: z = DZ_GRAPH | DZ_READ; break;
	case 5: case 6: case 7: z = DZ_ENV | DZ_READ; break;
	case 9:                 z = DZ_ENV | DZ_BTN; break;
	case DY_MIXK: case DY_GAINK: z = DZ_HEAD | DZ_GRAPH; break;
	default:                z = DZ_HEAD; break;
	}
	inv_dyn(z);
}

static void set_dy_det(int v) {
	if (g_dy_det != v) { g_dy_det = v; inv_dyn(DZ_BTN); }
}
static void set_dy_env(int v) {
	if (g_dy_env != v) { g_dy_env = v; inv_dyn(DZ_BTN); }
}
static void set_dsc_type(int v) {
	if (g_dsc_type != v) { g_dsc_type = v; inv_dyn(DZ_HEAD); }
}
static void set_dsc_src(int v) {
	if (g_dsc_src != v) { g_dsc_src = v; inv_dyn(DZ_HEAD); }
}
static void set_dsc_solo(int v) {
	if (g_dsc_solo != v) { g_dsc_solo = v; inv_dyn(DZ_HEAD); }
}

/* Forget all DYN parameters (output changed or disconnected). */
static void dy_clear_params(void) {
	int k;
	for (k = 0; k <= DY_NK; k++) { g_dyv_ok[k] = 0; g_dyv[k] = 0; }
	g_dy_det = g_dy_env = -1;
	g_dy_pend = g_dy_dragmask = 0;
}

/* Reset the DYN state when the output changes. */
static void reset_dyn(void) {
	dy_clear_params();
	g_dy_mdl = g_dsc_type = g_dsc_src = g_dsc_solo = -1;
	g_dy_loaded = 0;
	g_dy_reread = 0;
	inv_dyn(DZ_HEAD | DZ_GRAPH | DZ_ENV | DZ_BTN | DZ_READ);
}

/* Index of string s in a table of names (case-insensitive), or -1. */
static int name_index(const char *const *tab, int n, const char *s) {
	int k;
	for (k = 0; k < n; k++)
		if (s && str_ieq(s, tab[k])) return k;
	return -1;
}

/* DYN model name from the console -> internal model index, or -1. */
static int dy_model_from_str(const char *s) {
	return name_index(DY_MODELS, 32, s);
}

/* Side-chain filter type name from the console -> index, or -1. */
static int dsc_type_from_str(const char *s) {
	if (s && str_ieq(s, "OFF")) return 0;
	return name_index(DSC_TYPES, 5, s);
}

/* knee and auto are integers on the console; depending on the token table of wapi they may be typed as
 * floats: read and write them with the type wapi gives to the token. */
static int dy_get_num(wtoken t, float *f) {
	int v;
	if (wGetType(t) == F32) return wGetTokenFloatTimed(t, f, RESYNC_WAIT_US) == WSUCCESS;
	if (wGetTokenIntTimed(t, &v, RESYNC_WAIT_US) != WSUCCESS) return 0;
	*f = (float) v;
	return 1;
}

/* Write a numeric parameter: float for float tokens, rounded int for integer tokens. */
static void dy_set_num(wtoken t, float f) {
	if (wGetType(t) == F32) wSetTokenFloat(t, f);
	else                    wSetTokenInt(t, (int) (f + 0.5f));
}

/* Read the dynamics of the current output (and its key). */
/* Read the dynamics model of the output, trying up to 3 times (the first answer after a change of view can be
 * late). Returns 1 when the console answered. */
static int read_dy_model(void) {
	char buf[S_STRINGS];
	int tr;

	for (tr = 0; tr < 3; tr++) {
		buf[0] = '\0';
		if (wGetTokenStringTimed(SRC[out_gid(g_out)].dyn_mdl, buf, RESYNC_WAIT_US) == WSUCCESS) {
			set_dy_mdl(dy_model_from_str(buf));
			return 1;
		}
	}
	return 0;
}

static void read_dyn(void) {
	int k, v;
	float f;
	char buf[S_STRINGS];
	const Src *o = &SRC[out_gid(g_out)];

	g_dy_loaded = 1;
	if (read_dy_model()) {
		g_dy_retry = 0;
	} else if (g_dy_retry++ < 10) { /* model unknown: try again shortly rather than showing "--" for good */
		g_dy_reread = 1;
		g_dy_reread_t = GetTickCount() + 100;
	}
	buf[0] = '\0';
	if (wGetTokenStringTimed(o->dsc_type, buf, RESYNC_WAIT_US) == WSUCCESS) {
		v = dsc_type_from_str(buf);
		if (v >= 0) set_dsc_type(v);
	}
	buf[0] = '\0';
	if (wGetTokenStringTimed(o->dsc_src, buf, RESYNC_WAIT_US) == WSUCCESS) {
		v = name_index(DSC_SRCS, 37, buf);
		if (v >= 0) set_dsc_src(v);
	}
	if (wGetTokenIntTimed(o->dsc_solo, &v, RESYNC_WAIT_US) == WSUCCESS) set_dsc_solo(v ? 1 : 0);
	if (!(g_dy_dragmask & (1u << DY_SCFK)) && wGetTokenFloatTimed(o->dsc_f, &f, RESYNC_WAIT_US) == WSUCCESS)
		set_dyp(DY_SCFK, f);
	if (!(g_dy_dragmask & (1u << DY_SCQK)) && wGetTokenFloatTimed(o->dsc_q, &f, RESYNC_WAIT_US) == WSUCCESS)
		set_dyp(DY_SCQK, f);
	if (dy_b160()) {
		b160_read();
		return;
	}
	if (!dy_comp()) return;
	if (!(g_dy_dragmask & (1u << DY_MIXK)) && wGetTokenFloatTimed(o->dyn_mix, &f, RESYNC_WAIT_US) == WSUCCESS)
		set_dyp(DY_MIXK, f);
	if (!(g_dy_dragmask & (1u << DY_GAINK)) && wGetTokenFloatTimed(o->dyn_gain, &f, RESYNC_WAIT_US) == WSUCCESS)
		set_dyp(DY_GAINK, f);
	for (k = 1; k <= 9; k++) {
		if (k == 4 || k == 8) { /* detector, envelope: strings */
			buf[0] = '\0';
			if (wGetTokenStringTimed(dy_tok(k), buf, RESYNC_WAIT_US) == WSUCCESS) {
				v = str_ieq(buf, k == 4 ? "RMS" : "LOG") ? 1 : 0;
				if (k == 4) set_dy_det(v);
				else        set_dy_env(v);
			}
		} else if (k == 3 || k == 9) { /* knee, auto: integers */
			if (dy_get_num(dy_tok(k), &f)) set_dyp(k, f);
		} else if (!(g_dy_dragmask & (1u << k)) && wGetTokenFloatTimed(dy_tok(k), &f, RESYNC_WAIT_US) == WSUCCESS) {
			set_dyp(k, f);
		}
	}
}

/* Send the values the mouse has changed (at most once per tick while dragging). */
static void flush_dyn(void) {
	unsigned m = g_dy_pend;
	const Src *o = &SRC[out_gid(g_out)];
	int k;

	g_dy_pend = 0;
	if (!m || !g_connected) return;
	for (k = 1; k <= DY_NK; k++) {
		if (!(m & (1u << k))) continue;
		if (k == 3 || k == 9)    dy_set_num(dy_tok(k), g_dyv[k]);
		else if (k <= 9)         wSetTokenFloat(dy_tok(k), g_dyv[k]);
		else if (k == DY_MIXK)   wSetTokenFloat(o->dyn_mix, g_dyv[k]);
		else if (k == DY_GAINK)  wSetTokenFloat(o->dyn_gain, g_dyv[k]);
		else if (k == DY_SCFK)   wSetTokenFloat(o->dsc_f, g_dyv[k]);
		else                     wSetTokenFloat(o->dsc_q, g_dyv[k]);
	}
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
	reset_eq();
	reset_dyn();
}

/* ---- which sources are shown ---------------------------------------------- */
static int bank_valid(int b, int o) {
	SendTok t;
	int k;
	for (k = 0; k < BANKS[b].count; k++)
		if (send_tokens(BANKS[b].base + k, o, &t)) return 1;
	return 0;
}

/* Rebuild g_vis[]: the sources of the current bank that can feed the current output. */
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

/* If the current bank cannot feed the new output, switch to the first one that can. */
static void pick_valid_bank(void) {
	int k;
	if (bank_valid(g_bank, g_out)) return;
	g_bank = (g_out >= 16 && g_out < 24) ? BANK_BUS8 : BANK_CH12;
	if (bank_valid(g_bank, g_out)) return;
	for (k = 0; k < NBANK; k++)
		if (bank_valid(k, g_out)) { g_bank = k; return; }
}

/* Enable/gray/check the bank buttons according to the output and bank. */
static void update_bank_buttons(void) {
	int k;
	for (k = 0; k < NBANK; k++)
		if (g_bankbtn[k]) {
			EnableWindow(g_bankbtn[k], bank_valid(k, g_out));
			InvalidateRect(g_bankbtn[k], NULL, FALSE);
		}
}

/* Build the sorted token table that maps incoming events to what they update
 * (source field, output field, EQ/DYN parameter). Rebuilt whenever the output changes. */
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
	tt_add(&n, SRC[og].eq_on, og, F_EQON);
	tt_add(&n, SRC[og].eq_mdl, og, F_EQMDL);
	tt_add(&n, SRC[og].eq_mix, og, F_EQMIX);
	tt_add(&n, SRC[og].eq_solo, og, F_EQSOLO);
	for (s = 1; s <= EQ_NP; s++) tt_add(&n, eq_tok(s), s, F_EQP);
	tt_add(&n, SRC[og].dyn_mdl, og, F_DYMDL);
	tt_add(&n, SRC[og].dyn_mix, og, F_DYMIX);
	tt_add(&n, SRC[og].dyn_gain, og, F_DYGAIN);
	for (s = 1; s <= 9; s++) tt_add(&n, dy_tok(s), s, F_DYP);
	tt_add(&n, SRC[og].dsc_type, 0, F_DSC);
	tt_add(&n, SRC[og].dsc_f, 1, F_DSC);
	tt_add(&n, SRC[og].dsc_q, 2, F_DSC);
	tt_add(&n, SRC[og].dsc_src, 3, F_DSC);
	tt_add(&n, SRC[og].dsc_solo, 4, F_DSC);
	tt_add(&n, SRC[og].pan, 0, F_OPAN);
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

/* Read the colour of source g from the console. */
static void refresh_col(int g) {
	int v;
	if (wGetTokenIntTimed(SRC[g].dcol, &v, RESYNC_WAIT_US) == WSUCCESS) set_col(g, v);
	if (wGetTokenIntTimed(SRC[g].led, &v, RESYNC_WAIT_US) == WSUCCESS) set_led(g, v ? 1 : 0);
}

/* Read the name of source g from the console. */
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

/* Read everything about the output strip (name, colour, fader, mute, DYN state) from the console. */
static void read_output(void) {
	int og = out_gid(g_out), v;
	float f;

	if (wGetTokenIntTimed(SRC[og].mute, &v, RESYNC_WAIT_US) == WSUCCESS) set_mute(og, v);
	if (!(g_drag == DRAG_FDR && g_drag_idx == IDX_OUT)
			&& wGetTokenFloatTimed(SRC[og].fdr, &f, RESYNC_WAIT_US) == WSUCCESS) set_fdr(og, f);
	if (wGetTokenIntTimed(SRC[og].dyn_on, &v, RESYNC_WAIT_US) == WSUCCESS) set_dyn_on(og, v ? 1 : 0);
	if (!(g_drag == DRAG_KNOB && g_drag_idx == IDX_OUT)
			&& wGetTokenFloatTimed(SRC[og].pan, &f, RESYNC_WAIT_US) == WSUCCESS) set_opan(f);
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

	if (PANEL_VIEW()) return; /* no source strip on screen */

	for (i = 0; i < g_nvis; i++) {
		s = g_vis[i];
		read_scribble(s);
		if (g_sk_at[s] == 0 || now - g_sk_at[s] > STALE_MS) read_send(s);
	}
}

/* Read what the view on screen shows (the sources, the EQ or the dynamics of the output). */
static void read_view(void) {
	if (g_view == VIEW_EQ) {
		if (!g_eq_loaded) read_eq();
	} else if (g_view == VIEW_DYN) {
		read_dyn(); /* always: the console may have changed model while another view was shown */
	} else {
		read_visible();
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

/* Signed big-endian 16-bit value from a meter datagram. */
static int be16(const unsigned char *p) {
	return (short) ((p[0] << 8) | p[1]);
}

/* Number of lit LEDs for a level in dB (thresholds -60,-30,-18,-12,-6,clip). */
static inline int led_count(float db) {
	return (db >= -60.0f) + (db >= -30.0f) + (db >= -18.0f) + (db >= -12.0f) + (db >= -6.0f) + (db >= CLIP_DB);
}

/* Width in pixels (0..35) of the gain-reduction bar for gr dB, full scale = "full" dB. */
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
	float v[2], dg, nd, kv;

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
	if ((int) (nd * 0.5f) != (int) (g_dyn_gr * 0.5f)) g_dy_dirty = 1; /* LED rows of the DYN panel */
	g_dyn_gr = nd;
	g_dyn_eng = de;
	kv = (float) be16(d + 14) / 256.0f; /* the level the dynamics works on */
	g_dyn_key = kv;
	b160_meter_update();
	if (kv > NO_LEVEL + 1.0f) { /* collect the range of the key level, published every 150 ms */
		if (DY_KEY_CAL(kv) < g_kw_min) g_kw_min = DY_KEY_CAL(kv);
		if (DY_KEY_CAL(kv) > g_kw_max) g_kw_max = DY_KEY_CAL(kv);
	}
	if (now - g_kw_t >= 150) {
		float lo = g_kw_max > -1e8f ? g_kw_min : NO_LEVEL, hi = g_kw_max > -1e8f ? g_kw_max : NO_LEVEL;
		g_kw_t = now;
		if ((int) lo != (int) g_dy_lo || (int) hi != (int) g_dy_hi) g_dy_dirty = 1;
		g_dy_lo = lo;
		g_dy_hi = hi;
		g_kw_min = 1e9f;
		g_kw_max = -1e9f;
	}
	if (changed) g_meter_dirty = 1;
}

/* At most one meter repaint every METER_PAINT_MS. */
static void flush_meter_paint(void) {
	DWORD now = GetTickCount();

	if ((!g_meter_dirty && !g_dy_dirty) || now - g_meter_paint_t < METER_PAINT_MS) return;
	if (g_dy_dirty) {
		g_dy_dirty = 0;
		if (dy_b160()) b160_inv_meter();
		else           inv_dyn(DZ_GRAPH);
	}
	if (!g_meter_dirty) {
		g_meter_paint_t = now;
		return;
	}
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
		read_view();
		set_status("Connected.");
	} else {
		set_status("Meters port access refused, try reconnecting.");
	}
}

/* ---- event handling ------------------------------------------------------ */
static int ev_int(const wTV *e) {
	return e->type == F32 ? (int) e->d.fdata : e->d.idata;
}

/* Event value as float, whatever its wire type. */
static float ev_float(const wTV *e) {
	return e->type == I32 ? (float) e->d.idata : e->d.fdata;
}

/* Event value as enum index (string or int on the wire). */
static int ev_enum(const wTV *e, const char *const *strs, const int *ints) {
	return e->type == S32 ? dec_enum(1, e->d.sdata, 0, strs, ints) : dec_enum(0, NULL, ev_int(e), strs, ints);
}

/* Apply one console event: look the token up in the table and update the matching state.
 * Event tokens never cause a write back, so no feedback loop. */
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
	case F_OPAN:  if (!(g_drag == DRAG_KNOB && g_drag_idx == IDX_OUT)) set_opan(ev_float(e)); break;
	case F_SPAN:  if (!(g_drag == DRAG_KNOB && g_drag_idx >= 0 && g_drag_idx < IDX_OUT && g_vis[g_drag_idx] == s))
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
	case F_EQON:  set_eq_on(ev_int(e) ? 1 : 0); break;
	case F_EQSOLO:   set_eq_solo(ev_int(e) ? 1 : 0); break;
	case F_EQMIX: if (!(g_drag == DRAG_EQS && (g_eq_dragmask & 1u))) set_eq_mix(ev_float(e)); break;
	case F_EQMDL:
		if (e->type == S32 && e->d.sdata) {
			v = eq_model_from_str(e->d.sdata);
			if (v != g_eq_mdl) {
				eq_clear_params(); /* the numbered parameters mean something else with another model */
				set_eq_mdl(v);
				g_eq_reread = 1;
			}
		}
		break;
	case F_EQP:
		if (!eq_std()) break;
		if (s == 4 || s == 26) {
			if (e->type == S32 && e->d.sdata && (v = eq_type_from_str(e->d.sdata)) >= 0) set_eqt(s == 4 ? 0 : 1, v);
		} else if (!(g_eq_dragmask & (1u << s))) {
			set_eqp(s, ev_float(e));
		}
		break;
	case F_DYMDL:
		if (e->type == S32 && e->d.sdata) {
			v = dy_model_from_str(e->d.sdata);
			if (v != g_dy_mdl) {
				dy_clear_params();
				set_dy_mdl(v);
			}
			/* always read again, once the console has loaded the model: the values read earlier (or events received
			 * before this one) may be those of the previous model */
			g_dy_reread = 1;
			g_dy_reread_t = GetTickCount() + DY_SETTLE_MS;
		}
		break;
	case F_DYMIX:  if (!(g_dy_dragmask & (1u << DY_MIXK)))  set_dyp(DY_MIXK, ev_float(e)); break;
	case F_DYGAIN: if (!(g_dy_dragmask & (1u << DY_GAINK))) set_dyp(DY_GAINK, ev_float(e)); break;
	case F_DYP:
		if (!dy_comp() && !(dy_b160() && s <= 2)) break; /* BDX 160: threshold and ratio only */
		if (s == 4 || s == 8) {
			if (e->type == S32 && e->d.sdata) {
				v = str_ieq(e->d.sdata, s == 4 ? "RMS" : "LOG") ? 1 : 0;
				if (s == 4) set_dy_det(v);
				else        set_dy_env(v);
			}
		} else if (!(g_dy_dragmask & (1u << s))) {
			set_dyp(s, ev_float(e));
		}
		break;
	case F_DSC:
		if (s == 0 || s == 3) {
			if (e->type == S32 && e->d.sdata) {
				v = (s == 0) ? dsc_type_from_str(e->d.sdata) : name_index(DSC_SRCS, 37, e->d.sdata);
				if (v >= 0) { if (s == 0) set_dsc_type(v); else set_dsc_src(v); }
			}
		} else if (s == 4) {
			set_dsc_solo(ev_int(e) ? 1 : 0);
		} else if (!(g_dy_dragmask & (1u << (s == 1 ? DY_SCFK : DY_SCQK)))) {
			set_dyp(s == 1 ? DY_SCFK : DY_SCQK, ev_float(e));
		}
		break;
	default: break;
	}
}

/* Send the value that the mouse reached (at most once per tick while dragging). */
static void flush_drag(void) {
	SendTok t;

	if (g_drag == DRAG_NONE || !g_drag_pend || !g_connected) return;
	g_drag_pend = 0;
	if (g_drag_idx == IDX_OUT) {
		wSetTokenFloat(g_drag == DRAG_KNOB ? SRC[out_gid(g_out)].pan : SRC[out_gid(g_out)].fdr, g_drag_last);
	} else if (g_drag_idx >= 0 && g_drag_idx < g_nvis && send_tokens(g_vis[g_drag_idx], g_out, &t)) {
		wSetTokenFloat(g_drag == DRAG_KNOB ? t.pan : t.lvl, g_drag_last);
	}
}

static wTV g_tv[MAX_EVENTS];
/* Run once per tick of the main loop: flush coalesced drag writes (fader, EQ, DYN), re-read if asked,
 * fetch and handle console events, resynchronize on overflow, and refresh the meters. */
static void pump_events(void) {
	int n, k, g, i;

	flush_drag();
	flush_eq();
	if (g_eq_reread) {
		g_eq_reread = 0;
		if (g_view == VIEW_EQ) read_eq();
		else                   g_eq_loaded = 0;
	}
	flush_dyn();
	if (g_dy_reread && (int) (GetTickCount() - g_dy_reread_t) >= 0) {
		g_dy_reread = 0;
		if (g_view == VIEW_DYN) read_dyn();
		else                    g_dy_loaded = 0;
	}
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
			g_eq_reread = 1;
			g_dy_reread = 1;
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

/* Toggle the output DYN on/off (also sent to the console). */
static void toggle_dyn(void) {
	int og = out_gid(g_out);
	int on = (g_dyn_on[og] == 1) ? 0 : 1;
	wSetTokenInt(SRC[og].dyn_on, on);
	set_dyn_on(og, on);
}

/* Toggle the ON state of the send shown on strip i. */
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

/* Update the displayed fader of strip i (not sent). */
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

/* Immediately send and display a pan value (used for double-click = center). */
static void send_pan(int i, float pan) {
	SendTok t;
	if (i == IDX_OUT) { /* pan of the output strip */
		wSetTokenFloat(SRC[out_gid(g_out)].pan, pan);
		set_opan(pan);
		return;
	}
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

/* Pan slider (a source strip or the output strip): the value follows the mouse horizontally, the whole
 * track (PAN_TRK_W pixels) being the range -100 .. +100. The value is sent by the next tick (flush_drag). */
static void drag_pan(int x) {
	float p;
	int out = g_drag_idx == IDX_OUT;

	if (g_drag != DRAG_KNOB) return;
	if (!out && pan_locked(g_vis[g_drag_idx])) return; /* the link took over the pan */
	p = g_drag_p0 + (float) ((x - g_drag_x0) * 200.0 / PAN_TRK_W);
	if (p > 100.0f) p = 100.0f;
	if (p < -100.0f) p = -100.0f;
	p = (float) (int) (p + (p >= 0 ? 0.5f : -0.5f));
	if (p > -2.0f && p < 2.0f) p = 0.0f; /* snap to center */
	if ((p > g_drag_last - EPSIL) && (p < g_drag_last + EPSIL)) return;
	g_drag_last = p;
	g_drag_pend = 1;
	if (out) set_opan(p);
	else     set_span(g_vis[g_drag_idx], p);
}

static void eq_click(int x, int y);
static void eq_dblclick(int x, int y);
static void eq_wheel(int x, int y, int delta);
static void eq_drag(int x, int y);
static void dyn_click(int x, int y);
static void dyn_dblclick(int x, int y);
static void dy_drag(int x, int y);

/* ---- mouse hit-testing --------------------------------------------------- */
enum {Z_NONE, Z_ON, Z_PRE, Z_KNOB, Z_PMODE, Z_FDR, Z_OMUTE, Z_ODYN};

/* Which strip and which control (Z_*) is under the mouse pointer; returns the strip index or -1. */
static int hit(int x, int y, int *zone) {
	int n, i;
	*zone = Z_NONE;
	for (n = (PANEL_VIEW() ? g_nvis : 0); n <= g_nvis; n++) {
		int sx, bx;
		i = (n == g_nvis) ? IDX_OUT : n;
		sx = strip_x(i);
		bx = sx + X_BTN;
		if (x < sx || x >= sx + STRIP_W) continue;
		if (x >= sx + 11 && x < sx + 51 && y >= Y_FDR_TOP - H_FDR_EXT && y <= Y_FDR_BOT + H_FDR_EXT) {
			*zone = Z_FDR;
		} else if (i == IDX_OUT) {
			if (x >= bx && x < bx + W_BTN && y >= Y_OMUTE && y < Y_OMUTE + H_OMUTE)  *zone = Z_OMUTE;
			else if (x >= sx + 8 && x < sx + STRIP_W - 8 && y >= Y_OPAN && y < Y_OPAN + H_OPAN) *zone = Z_KNOB;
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

/* Left button down: route to the panel (EQ/DYN) or act on the control under the mouse;
 * fader and knob start a drag with the mouse captured. */
static void click(int x, int y) {
	int zone, i;

	SetFocus(g_wnd);
	if (!g_connected) return;
	if (PANEL_VIEW() && x < EQ_X + EQ_W + OUT_GAP / 2) {
		if (g_view == VIEW_DYN) dyn_click(x, y);
		else                    eq_click(x, y);
		return;
	}
	i = hit(x, y, &zone);
	if (i < 0) return;

	switch (zone) {
	case Z_ON:    toggle_send_on(i); break;
	case Z_PRE:   toggle_pre(i); break;
	case Z_PMODE: cycle_plink(i); break;
	case Z_OMUTE: toggle_mute(); break;
	case Z_ODYN:  toggle_dyn(); break;
	case Z_KNOB: {
		int s = i == IDX_OUT ? 0 : g_vis[i];
		g_drag = DRAG_KNOB;
		g_drag_idx = i;
		g_drag_x0 = x;
		g_drag_p0 = i == IDX_OUT ? (g_opan_ok ? g_opan : 0.0f) : (g_span_ok[s] ? g_span[s] : 0.0f);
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

/* Double-click: fader = 0 dB, pan slider = center. */
static void dblclick(int x, int y) {
	int zone, i;

	if (!g_connected) return;
	if (PANEL_VIEW() && x < EQ_X + EQ_W + OUT_GAP / 2) {
		if (g_view == VIEW_DYN) dyn_dblclick(x, y);
		else                    eq_dblclick(x, y);
		return;
	}
	i = hit(x, y, &zone);
	if (i < 0) return;
	if (zone == Z_FDR)       send_fader(i, 0.0);
	else if (zone == Z_KNOB) send_pan(i, 0.0f);
	else                     click(x, y); /* fast double-tap on a button */
}

/* Finish any drag: flush pending values and release the mouse capture. */
static void end_drag(void) {
	if (g_drag != DRAG_NONE) {
		flush_drag();
		flush_eq();
		g_eq_dragmask = 0;
		flush_dyn();
		g_dy_dragmask = 0;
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

/* Show another bank of sources. */
static void set_bank(int b) {
	end_drag();
	g_bank = b;
	refresh_view();
	if (g_connected) read_visible();
	RedrawWindow(g_wnd, NULL, NULL, RDW_INVALIDATE | RDW_FRAME | RDW_UPDATENOW | RDW_ALLCHILDREN);
	update_bank_buttons();
}

/* Select another output: reset all per-output state, rebuild the token table and re-read the console. */
static void set_output(int o) {
	end_drag();
	g_out = o;
	if (g_outcb) SendMessage(g_outcb, CB_SETCURSEL, (WPARAM) o, 0);
	reset_sends();
	reset_eq();
	reset_dyn();
	build_token_table();
	pick_valid_bank();
	update_bank_buttons();
	refresh_view();
	if (g_connected) {
		read_output();
		read_view();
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

/* Draw a raised button with a centred label (selects the font itself). */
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

/* Fader position 0..1 for a dB value (piecewise-linear WING scale SC_DB/SC_T). */
static double fader_t(double db) {
	int k;
	if (db <= SC_DB[0])       return 0.0;
	if (db >= SC_DB[NSC - 1]) return 1.0;
	for (k = 1; k < NSC; k++)
		if (db <= SC_DB[k])
			return SC_T[k - 1] + (SC_T[k] - SC_T[k - 1]) * (db - SC_DB[k - 1]) / (SC_DB[k] - SC_DB[k - 1]);
	return 1.0;
}

/* Pixel row of the fader handle for position t. */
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

/* Release the cached bitmaps. */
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

/* Draw the output meter: LEDs, clip, and the DYN / gain-reduction rows (copied from sprites). */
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

/* 1 when a zone of strip i intersects the dirty rectangle being painted. */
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

/* Pan slider: a dark rounded box holding a "bow tie" (two triangles meeting at the centre, one per side).
 * The part of the bow tie between the centre and the thumb is filled in blue, the thumb is a white bar.
 * y = top of the slider (PAN_SL_H high); sep: also draw the thin line above it (source strips).
 * locked: the value follows the console only (pan link ON / REV), the slider is grayed out. */
static void draw_pan(HDC dc, int sx, int y, int ok, float pan, int locked, int sep) {
	int bx = sx + X_BTN, cx = sx + STRIP_W / 2, half = PAN_TRK_W / 2, cy = y + PAN_SL_H / 2;
	int xb = cx + (int) ((ok ? pan : 0.0f) / 100.0f * half + ((ok && pan < 0.0f) ? -0.5f : 0.5f));
	int dx = xb > cx ? xb - cx : cx - xb, hh = 7;   /* hh: half height of the bow tie at its ends */
	POINT tri[3];
	HGDIOBJ op, ob;

	fill_rect(dc, sx + 4, sep ? Y_PANSEP : y, STRIP_W - 8, y + PAN_SL_H - (sep ? Y_PANSEP : y) + 1, C_BG);
	if (sep) fill_rect(dc, bx, Y_PANSEP, W_BTN, 1, RGB(140, 137, 130));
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
		SelectObject(dc, locked ? g_br_pan_val_off : g_br_pan_val);
		tri[0].x = cx;  tri[0].y = cy;
		tri[1].x = xb;  tri[1].y = cy - hh * dx / half;
		tri[2].x = xb;  tri[2].y = cy + hh * dx / half;
		Polygon(dc, tri, 3);
	}
	SelectObject(dc, op);
	SelectObject(dc, ob);
	fill_rect(dc, xb - 2, y + 1, 4, PAN_SL_H - 2, !ok ? RGB(110, 110, 114) : locked ? RGB(200, 200, 205) : RGB(255, 255, 255)); /* thumb */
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
					RGB(255, 255, 255), m == 0 ? "Lnk OFF" : m == 1 ? "Lnk ON" : m == 2 ? "Lnk REV" : "Lnk --");
		}
	}
	if (g_vpan[i] && zone_dirty(dirty, i, ZV_PAN)) {
		float kp;
		int kok = knob_value(s, &kp);
		draw_pan(dc, sx, Y_PAN, kok, kp, pan_locked(s), 1);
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
	if (zone_dirty(dirty, IDX_OUT, ZV_OPAN)) draw_pan(dc, sx, Y_OPAN, g_opan_ok, g_opan, 0, 0);
	if (zone_dirty(dirty, IDX_OUT, ZV_MUTE)) {
		SelectObject(dc, g_smallbold);
		button_ns(dc, bx, Y_OMUTE, W_BTN, H_OMUTE, g_mute[og] == 1 ? C_MUTED : g_mute[og] == 0 ? C_DARK : C_UNKNOWN,
				RGB(255, 255, 255), "MUTE");
	}
	if (zone_dirty(dirty, IDX_OUT, ZV_FDR)) draw_fader(dc, sx, g_fdr_ok[og], g_fdr[og]);
	SelectObject(dc, oldfont);
}

/* 1 when rectangle a intersects the rectangle x,y,w,h. */
static int rect_hits(const RECT *a, int x, int y, int w, int h) {
	return a->left < x + w && a->right > x && a->top < y + h && a->bottom > y;
}

/* ---- EQ panel (OUTPUT view) ------------------------------------------------ */
#define EQ_PI 3.14159265358979
static const char *const BAND_LBL[8] = {"L", "1", "2", "3", "4", "5", "6", "H"};
enum {SL_GAIN, SL_Q, SL_FREQ, SL_MIX, SL_TILT};
enum {EH_NONE, EH_ON, EH_MODEL, EH_SLIDER, EH_BAND, EH_BSOLO, EH_TYPE, EH_HANDLE};
static HPEN g_pen_curve, g_pen_curve_off, g_pen_hdl;
static int g_eq_slider;                     /* slider being dragged */

/* ---- parameter grids -------------------------------------------------------
 * The numeric parameters of the console take their values on a grid: the range lo..hi is cut into n intervals
 * of equal size (linear) or of equal ratio (logarithmic), that is n + 1 values. "301 steps" in the protocol
 * document means n = 300. A slider position (0..1) and a value are converted with these functions, so that
 * what is sent is always a value of the console's grid. */
typedef struct {double lo, hi; int n; int is_log;} Grid;

static double grid_frac(const Grid *g, double v) { /* value -> position 0..1 */
	if (v < g->lo) v = g->lo;
	if (v > g->hi) v = g->hi;
	return g->is_log ? log(v / g->lo) / log(g->hi / g->lo) : (v - g->lo) / (g->hi - g->lo);
}

static double grid_val(const Grid *g, double f) { /* position 0..1 -> value of the nearest grid point */
	int i;
	if (f < 0.0) f = 0.0;
	if (f > 1.0) f = 1.0;
	i = (int) (f * g->n + 0.5); /* grid point 0 .. n */
	f = (double) i / g->n;
	return g->is_log ? g->lo * pow(g->hi / g->lo, f) : g->lo + (g->hi - g->lo) * f;
}

static double grid_snap(const Grid *g, double v) { /* the value of the grid nearest to v */
	return grid_val(g, grid_frac(g, v));
}

static const Grid G_EQ_GAIN = {-15.0, 15.0, 300, 0};
static const Grid G_EQ_Q    = {0.44, 10.0, 180, 1};
static const Grid G_EQ_FLOW = {20.0, 2000.0, 640, 1};   /* low band frequency */
static const Grid G_EQ_FMID = {20.0, 20000.0, 960, 1};  /* bands 1..6 */
static const Grid G_EQ_FHIGH = {50.0, 20000.0, 832, 1}; /* high band */
static const Grid G_EQ_TILT = {-6.0, 6.0, 48, 0};
static const Grid G_EQ_MIX  = {0.0, EQ_MIXMAX, 125, 0};

/* Frequency Grid (range and quantization) of band b: low shelf, mid bands or high shelf. */
static const Grid *eq_fgrid(int b) {
	return b == 0 ? &G_EQ_FLOW : b == 7 ? &G_EQ_FHIGH : &G_EQ_FMID;
}

/* parameter index (gain) of band b; frequency is +1, Q is +2 */
static int band_g(int b) {
	return b == 0 ? 1 : b == 7 ? 23 : 5 + 3 * (b - 1);
}

/* Filter type of band b: L/H bands can be shelf or cut; mid bands are always bells (0). */
static int eq_btype(int b) {
	return b == 0 ? g_eqt[0] : b == 7 ? g_eqt[1] : 0;
}

/* PEQ and SHV bands have a gain; the CUT / BW / BS / LR types do not */
static int eq_has_gain(int b) {
	return eq_btype(b) < 2;
}

/* Frequency (Hz) -> X pixel on the log axis 20 Hz..20 kHz. */
static int eq_fx(double f) {
	if (f < 20.0) f = 20.0;
	if (f > 20000.0) f = 20000.0;
	return EQ_PX0 + (int) (log(f / 20.0) / log(1000.0) * (EQ_PX1 - EQ_PX0) + 0.5);
}

/* X pixel -> frequency (Hz), inverse of eq_fx. */
static double eq_xf(int x) {
	double t = (double) (x - EQ_PX0) / (EQ_PX1 - EQ_PX0);
	if (t < 0.0) t = 0.0;
	if (t > 1.0) t = 1.0;
	return 20.0 * pow(1000.0, t);
}

#define EQ_PMID   ((EQ_PY0 + EQ_PY1) / 2)
#define EQ_PHALF  ((EQ_PY1 - EQ_PY0) / 2 - 8)
/* Gain (dB) -> Y pixel of the graph. */
static int eq_gy(double g) {
	return EQ_PMID - (int) (g / EQ_YDB * EQ_PHALF + (g >= 0 ? 0.5 : -0.5));
}

/* Y pixel -> gain (dB), inverse of eq_gy. */
static double eq_yg(int y) {
	return (double) (EQ_PMID - y) / EQ_PHALF * EQ_YDB;
}

/* Format a frequency ("850", "1.2k"). */
static void fmt_freq(double f, char *b, size_t n) {
	if (f >= 1000.0) {
		int k = (int) (f / 1000.0), r = (int) ((f - k * 1000.0) / 10.0 + 0.5);
		if (r >= 100) { k++; r = 0; }
		snprintf(b, n, "%dk%02d Hz", k, r);
	} else {
		snprintf(b, n, "%.1f Hz", f);
	}
}

/* ---- frequency response (display only: RBJ biquads at 48 kHz; the CUT types as
 * Butterworth / Linkwitz-Riley magnitudes, Bessel taken as Butterworth) ------- */
typedef struct {
	int kind;                       /* 0 none, 1 biquad, 2 cut */
	double b0, b1, b2, a0, a1, a2;
	double fc;
	int n, lr, hp;
} EqBand;

/* Precompute what is needed to evaluate the response of band bd (biquad or cascade of sections). */
static void eq_prepare(EqBand *bd) {
	/* CUT .. LR48: order (n) and whether it is a Linkwitz-Riley (squared Butterworth of half the order) */
	static const int cut_n[13]  = {0, 0, 2, 1, 2, 2, 1, 3, 4, 4, 2, 8, 4};
	static const int cut_lr[13] = {0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0, 1};
	int b;

	for (b = 0; b < 8; b++) {
		int gi = band_g(b), ty = eq_btype(b);
		double g = g_eqv[gi], f = g_eqv[gi + 1], q = g_eqv[gi + 2], A, w0, cw, sw, al, sq;
		EqBand *e = &bd[b];

		memset(e, 0, sizeof *e);
		if (!g_eqv_ok[gi + 1] || f < 1.0) continue;
		if (!g_eqv_ok[gi + 2] || q < 0.1) q = 1.0;
		if (ty >= 2) {
			e->kind = 2;
			e->fc = f;
			e->n = cut_n[ty];
			e->lr = cut_lr[ty];
			e->hp = (b == 0);
			continue;
		}
		if (!g_eqv_ok[gi] || fabs(g) < 0.005) continue;
		A = pow(10.0, g / 40.0);
		w0 = 2.0 * EQ_PI * f / 48000.0;
		cw = cos(w0);
		sw = sin(w0);
		if (ty == 0) q *= EQ_QDISP; /* bells: display width calibration, see EQ_QDISP */
		al = sw / (2.0 * q);
		e->kind = 1;
		if (ty == 1 && b == 0) {        /* low shelf */
			sq = 2.0 * sqrt(A) * al;
			e->b0 = A * ((A + 1) - (A - 1) * cw + sq);
			e->b1 = 2 * A * ((A - 1) - (A + 1) * cw);
			e->b2 = A * ((A + 1) - (A - 1) * cw - sq);
			e->a0 = (A + 1) + (A - 1) * cw + sq;
			e->a1 = -2 * ((A - 1) + (A + 1) * cw);
			e->a2 = (A + 1) + (A - 1) * cw - sq;
		} else if (ty == 1) {           /* high shelf */
			sq = 2.0 * sqrt(A) * al;
			e->b0 = A * ((A + 1) + (A - 1) * cw + sq);
			e->b1 = -2 * A * ((A - 1) + (A + 1) * cw);
			e->b2 = A * ((A + 1) + (A - 1) * cw - sq);
			e->a0 = (A + 1) - (A - 1) * cw + sq;
			e->a1 = 2 * ((A - 1) - (A + 1) * cw);
			e->a2 = (A + 1) - (A - 1) * cw - sq;
		} else {                        /* peaking */
			e->b0 = 1 + al * A;
			e->b1 = -2 * cw;
			e->b2 = 1 - al * A;
			e->a0 = 1 + al / A;
			e->a1 = -2 * cw;
			e->a2 = 1 - al / A;
		}
	}
}

/* Response in dB at f (Hz) of all the bands, plus the tilt. */
static double eq_eval_db(const EqBand *bd, double f, double tilt) {
	double w = 2.0 * EQ_PI * f / 48000.0, cw = cos(w), c2 = cos(2.0 * w), db = 0.0;
	int b;

	for (b = 0; b < 8; b++) {
		const EqBand *e = &bd[b];
		if (e->kind == 1) {
			double nu = e->b0 * e->b0 + e->b1 * e->b1 + e->b2 * e->b2 + 2 * (e->b0 * e->b1 + e->b1 * e->b2) * cw
					+ 2 * e->b0 * e->b2 * c2;
			double de = e->a0 * e->a0 + e->a1 * e->a1 + e->a2 * e->a2 + 2 * (e->a0 * e->a1 + e->a1 * e->a2) * cw
					+ 2 * e->a0 * e->a2 * c2;
			if (nu > 0 && de > 0) db += 10.0 * log10(nu / de);
		} else if (e->kind == 2) {
			double x = e->hp ? e->fc / f : f / e->fc;
			double m2 = 1.0 / (1.0 + pow(x, 2.0 * e->n));
			if (e->lr) m2 *= m2;
			db += 10.0 * log10(m2);
		}
	}
	return db + tilt * tanh(1.2 * log10(f / 1000.0)); /* tilt: approximation */
}

/* ---- geometry of the controls ---------------------------------------------- */
static void eq_slider_rect(int w, RECT *r) {
	switch (w) {
	case SL_GAIN: SetRect(r, EQ_X + 104, EQ_RY, EQ_X + 274, EQ_RY + EQ_RH); break;
	case SL_Q:    SetRect(r, EQ_X + 340, EQ_RY, EQ_X + 510, EQ_RY + EQ_RH); break;
	case SL_FREQ: SetRect(r, EQ_X + 576, EQ_RY, EQ_X + 756, EQ_RY + EQ_RH); break;
	case SL_MIX:  SetRect(r, EQ_X + 382, EQ_Y + 2, EQ_X + 507, EQ_Y + EQ_HEAD_H - 2); break;
	default:      SetRect(r, EQ_X + 586, EQ_Y + 2, EQ_X + 766, EQ_Y + EQ_HEAD_H - 2); break;
	}
}

/* shelves have no Q control */
static int eq_has_q(int b) {
	return eq_btype(b) != 1;
}

/* Rectangle of the selection button of band b. */
static void eq_band_rect(int b, RECT *r) {
	SetRect(r, EQ_BX, EQ_GY + b * EQ_BPITCH, EQ_BX + EQ_BANDW, EQ_GY + b * EQ_BPITCH + EQ_BH);
}

/* Rectangle of the BAND SOLO button. */
static void eq_bsolo_rect(RECT *r) {
	SetRect(r, EQ_BX, EQ_GY + 8 * EQ_BPITCH + 6, EQ_BX + EQ_BANDW, EQ_GY + 8 * EQ_BPITCH + 40);
}

/* Rectangle of the type button (shelf/cut) of the L or H band. */
static void eq_type_rect(RECT *r) {
	SetRect(r, EQ_X, EQ_RY + 16, EQ_X + 92, EQ_RY + 46);
}

/* Rectangles of the EQ header controls (ON, model, MIX, TILT...). */
static void eq_head_rects(RECT *on, RECT *mdl) {
	SetRect(on, EQ_X, EQ_Y + 4, EQ_X + 70, EQ_Y + 36);
	SetRect(mdl, EQ_X + 82, EQ_Y + 2, EQ_X + 312, EQ_Y + 38);
}

/* ---- drawing --------------------------------------------------------------- */
static void eq_draw_slider(HDC dc, const RECT *r, const char *label, const char *val, COLORREF vc, double frac,
		int centered, int enabled) {
	int w = r->right - r->left, by = r->bottom - 12, pos;
	COLORREF fc = enabled ? vc : RGB(110, 110, 112);

	if (frac < 0.0) frac = 0.0;
	if (frac > 1.0) frac = 1.0;
	pos = r->left + (int) (frac * w + 0.5);
	text(dc, g_small, RGB(175, 175, 180), r->left, r->top, w / 2, 18, DT_LEFT | DT_VCENTER, label);
	text(dc, g_bold, enabled ? vc : RGB(110, 110, 112), r->left + w / 2, r->top - 2, w - w / 2, 22,
			DT_RIGHT | DT_VCENTER, val);
	fill_rect(dc, r->left, by, w, 4, RGB(72, 72, 76));
	if (centered) {
		int mid = r->left + w / 2;
		fill_rect(dc, pos < mid ? pos : mid, by, pos < mid ? mid - pos : pos - mid, 4, fc);
	} else {
		fill_rect(dc, r->left, by, pos - r->left, 4, fc);
	}
	fill_rect(dc, pos - 1, by - 4, 3, 12, enabled ? RGB(255, 255, 255) : RGB(140, 140, 142));
}

/* Draw the EQ header (ON, model, MIX...). */
static void draw_eq_head(HDC dc) {
	RECT on, mdl, r;
	char buf[48];
	int k, std = eq_std();

	eq_head_rects(&on, &mdl);
	fill_rect(dc, EQ_X, EQ_Y, EQ_W, EQ_HEAD_H, C_EQBG);
	button(dc, on.left, on.top, on.right - on.left, on.bottom - on.top, g_eq_on == 1 ? C_SOLO : C_DARK,
			g_eq_on == 1 ? RGB(0, 0, 0) : RGB(255, 255, 255), "ON");

	fill_rect(dc, mdl.left, mdl.top, mdl.right - mdl.left, mdl.bottom - mdl.top, RGB(48, 48, 52));
	text(dc, g_small, RGB(175, 175, 180), mdl.left + 10, mdl.top + 2, 120, 14, DT_LEFT, "EQ MODEL");
	text(dc, g_bold, RGB(255, 255, 255), mdl.left + 10, mdl.top + 15, 170, 20, DT_LEFT | DT_VCENTER,
			g_eq_mdl >= 0 ? EQ_MODELS[g_eq_mdl] : "--");
	for (k = 0; k < 5; k++) /* little triangle */
		fill_rect(dc, mdl.right - 26 + k, mdl.top + 14 + k, 13 - 2 * k, 1, RGB(200, 200, 205));

	eq_slider_rect(SL_MIX, &r);
	snprintf(buf, sizeof buf, g_eq_mix_ok ? "%.0f %%" : "--", g_eq_mix);
	eq_draw_slider(dc, &r, "MIX", buf, RGB(255, 255, 255), grid_frac(&G_EQ_MIX, g_eq_mix), 0, 1);

	eq_slider_rect(SL_TILT, &r);
	snprintf(buf, sizeof buf, (std && g_eqv_ok[EQ_NP]) ? "%+.2f dB" : "--", g_eqv[EQ_NP]);
	eq_draw_slider(dc, &r, "TILT", buf, RGB(255, 255, 255), grid_frac(&G_EQ_TILT, g_eqv[EQ_NP]), 1, std);
}

/* Draw the band selection buttons. */
static void draw_eq_bands(HDC dc) {
	RECT r;
	int b, std = eq_std();
	char buf[16];

	fill_rect(dc, EQ_BX, EQ_GY, EQ_BANDW, 8 * EQ_BPITCH + 44, C_EQBG);
	for (b = 0; b < 8; b++) {
		int sel = std && b == g_eq_band, t = eq_btype(b);
		eq_band_rect(b, &r);
		fill_rect(dc, r.left, r.top, r.right - r.left, r.bottom - r.top,
				sel ? RGB(52, 108, 200) : std ? RGB(56, 56, 61) : RGB(44, 44, 48));
		DrawEdge(dc, &r, EDGE_RAISED, BF_RECT);
		text(dc, g_bold, std ? RGB(255, 255, 255) : RGB(120, 120, 124), r.left + 10, r.top, 24, EQ_BH,
				DT_LEFT | DT_VCENTER, BAND_LBL[b]);
		snprintf(buf, sizeof buf, "%s", (b == 0 || b == 7) ? (t >= 0 ? EQ_TYPES[t] : "--") : "PEQ");
		text(dc, g_smallbold, std ? RGB(225, 225, 230) : RGB(120, 120, 124), r.left + 38, r.top, 58, EQ_BH,
				DT_LEFT | DT_VCENTER, buf);
	}
	eq_bsolo_rect(&r);
	button(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, g_eq_solo == 1 ? C_SOLO : C_DARK,
			g_eq_solo == 1 ? RGB(0, 0, 0) : RGB(255, 255, 255), "BAND SOLO");
}

/* Draw the readout (gain, frequency, Q) and sliders of the selected band. */
static void draw_eq_read(HDC dc) {
	RECT r;
	char lab[24], val[32];
	int b = g_eq_band, gi = band_g(b), t;

	fill_rect(dc, EQ_X, EQ_RY, EQ_W, EQ_RH, C_EQBG);
	if (!eq_std()) return;
	if (b == 0 || b == 7) {
		t = eq_btype(b);
		eq_type_rect(&r);
		text(dc, g_small, RGB(175, 175, 180), EQ_X, EQ_RY, 92, 16, DT_LEFT | DT_VCENTER, "TYPE");
		button(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, RGB(64, 64, 68), RGB(255, 255, 255),
				t >= 0 ? EQ_TYPES[t] : "--");
	}

	eq_slider_rect(SL_GAIN, &r);
	snprintf(lab, sizeof lab, "GAIN %s", BAND_LBL[b]);
	snprintf(val, sizeof val, g_eqv_ok[gi] ? "%.1f dB" : "--", g_eqv[gi]);
	eq_draw_slider(dc, &r, lab, val, RGB(255, 255, 255), grid_frac(&G_EQ_GAIN, g_eqv[gi]), 1, eq_has_gain(b));

	if (eq_has_q(b)) {
		eq_slider_rect(SL_Q, &r);
		snprintf(lab, sizeof lab, "Q %s", BAND_LBL[b]);
		snprintf(val, sizeof val, g_eqv_ok[gi + 2] ? "%.2f" : "--", g_eqv[gi + 2]);
		eq_draw_slider(dc, &r, lab, val, RGB(60, 220, 100), grid_frac(&G_EQ_Q, g_eqv[gi + 2]), 0, 1);
	}

	eq_slider_rect(SL_FREQ, &r);
	snprintf(lab, sizeof lab, "FREQ %s", BAND_LBL[b]);
	if (g_eqv_ok[gi + 1]) fmt_freq(g_eqv[gi + 1], val, sizeof val);
	else                  snprintf(val, sizeof val, "--");
	eq_draw_slider(dc, &r, lab, val, RGB(70, 140, 255), grid_frac(eq_fgrid(b), g_eqv[gi + 1]), 0, 1);
}

/* Draw the response graph: grid, per-band curves, total curve scaled by MIX, and band handles. */
static void draw_eq_graph(HDC dc) {
	static const int flab[] = {20, 40, 60, 100, 200, 400, 600, 1000, 2000, 3000, 4000, 6000, 10000, 20000};
	static POINT pts[420];
	EqBand bd[8];
	char buf[16];
	int k, d, m, x, y, np = 0, y0 = eq_gy(0.0), std = eq_std();
	HGDIOBJ op, ob;

	fill_rect(dc, EQ_GX, EQ_GY, EQ_GW, EQ_GH, RGB(0, 0, 0));
	for (k = -20; k <= 20; k += 5) /* gain grid */
		fill_rect(dc, EQ_PX0, eq_gy(k), EQ_PX1 - EQ_PX0, 1, k == 0 ? RGB(88, 88, 94) : RGB(46, 46, 50));
	for (d = 10; d <= 10000; d *= 10) /* frequency grid */
		for (m = 1; m <= 9; m++) {
			int f = m * d;
			if (f < 20 || f > 20000) continue;
			fill_rect(dc, eq_fx(f), EQ_PY0, 1, EQ_PY1 - EQ_PY0, m == 1 ? RGB(80, 80, 86) : RGB(44, 44, 48));
		}
	fill_rect(dc, EQ_PX1 - 1, EQ_PY0, 1, EQ_PY1 - EQ_PY0, RGB(80, 80, 86));
	SelectObject(dc, g_small);
	SetBkMode(dc, TRANSPARENT);
	SetTextColor(dc, RGB(150, 150, 156));
	for (k = 0; k < (int) (sizeof flab / sizeof flab[0]); k++) {
		RECT r;
		x = eq_fx(flab[k]);
		if (flab[k] >= 1000) snprintf(buf, sizeof buf, "%dK", flab[k] / 1000);
		else                 snprintf(buf, sizeof buf, "%d", flab[k]);
		SetRect(&r, x - 16, EQ_PY1 + 2, x + 16, EQ_PY1 + 16);
		DrawTextA(dc, buf, -1, &r, DT_CENTER | DT_SINGLELINE | DT_NOPREFIX);
	}

	if (!std) {
		RECT r;
		SetRect(&r, EQ_GX, EQ_GY, EQ_GX + EQ_GW, EQ_GY + EQ_GH);
		SetTextColor(dc, RGB(200, 200, 205));
		snprintf(buf, sizeof buf, "%s", g_eq_mdl >= 0 ? EQ_MODELS[g_eq_mdl] : "--");
		{
			char msg[96];
			snprintf(msg, sizeof msg, "EQ model %s: only the STD model bands are shown here", buf);
			DrawTextA(dc, msg, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		}
		return;
	}

	eq_prepare(bd);
	{
		double tilt = g_eqv_ok[EQ_NP] ? g_eqv[EQ_NP] : 0.0;
		double mixf = g_eq_mix_ok ? g_eq_mix / 100.0 : 1.0; /* 0: flat, 100: the EQ as set, 125: 1.25 times it */
		for (x = EQ_PX0; x <= EQ_PX1 && np < 418; x += 3) {
			double db = mixf * eq_eval_db(bd, eq_xf(x), -tilt);
			y = eq_gy(db);
			if (y < EQ_PY0 + 1) y = EQ_PY0 + 1;
			if (y > EQ_PY1 - 1) y = EQ_PY1 - 1;
			pts[np].x = x;
			pts[np].y = y;
			np++;
			fill_rect(dc, x, y < y0 ? y : y0, 3, (y < y0 ? y0 - y : y - y0) + 1,
					g_eq_on == 1 ? RGB(52, 36, 14) : RGB(36, 36, 38));
		}
	}
	for (k = 0; k < 8; k++) { /* band lines and labels */
		int gi = band_g(k), sel = (k == g_eq_band);
		if (!g_eqv_ok[gi + 1]) continue;
		x = eq_fx(g_eqv[gi + 1]);
		fill_rect(dc, x, EQ_PY0, sel ? 2 : 1, EQ_PY1 - EQ_PY0, sel ? RGB(61, 130, 255) : RGB(78, 78, 84));
		SelectObject(dc, g_smallbold);
		SetTextColor(dc, sel ? RGB(255, 255, 255) : RGB(160, 160, 166));
		{
			RECT r;
			SetRect(&r, x - 12, EQ_GY + 2, x + 12, EQ_GY + 18);
			DrawTextA(dc, BAND_LBL[k], -1, &r, DT_CENTER | DT_SINGLELINE | DT_NOPREFIX);
		}
	}
	op = SelectObject(dc, g_eq_on == 1 ? g_pen_curve : g_pen_curve_off);
	if (np > 1) Polyline(dc, pts, np);
	SelectObject(dc, g_pen_hdl);
	ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
	for (k = 0; k < 8; k++) { /* handles */
		int gi = band_g(k);
		if (!g_eqv_ok[gi + 1]) continue;
		x = eq_fx(g_eqv[gi + 1]);
		y = (eq_has_gain(k) && g_eqv_ok[gi]) ? eq_gy(g_eqv[gi]) : y0;
		if (y < EQ_PY0) y = EQ_PY0;
		if (y > EQ_PY1) y = EQ_PY1;
		Ellipse(dc, x - 8, y - 8, x + 9, y + 9);
	}
	SelectObject(dc, op);
	SelectObject(dc, ob);
}

/* Draw the whole EQ panel (only the zones that intersect the dirty rectangle). */
static void draw_eq(HDC dc, const RECT *dirty) {
	RECT z, x;

	fill_rect(dc, EQ_X - 6, EQ_Y - 4, EQ_W + 12, STRIP_BOT - EQ_Y + 4, C_EQBG);
	SetBkMode(dc, TRANSPARENT);
	eq_zone_rect(EZ_HEAD, &z);
	if (IntersectRect(&x, dirty, &z)) draw_eq_head(dc);
	eq_zone_rect(EZ_GRAPH, &z);
	if (IntersectRect(&x, dirty, &z)) draw_eq_graph(dc);
	eq_zone_rect(EZ_BANDS, &z);
	if (IntersectRect(&x, dirty, &z)) draw_eq_bands(dc);
	eq_zone_rect(EZ_READ, &z);
	if (IntersectRect(&x, dirty, &z)) draw_eq_read(dc);
}

/* ---- mouse ----------------------------------------------------------------- */
static int eq_hit(int x, int y, int *idx) {
	RECT r, on, mdl;
	POINT p;
	int b, best = -1, bd2 = 15 * 15, std = eq_std();

	p.x = x;
	p.y = y;
	*idx = 0;
	eq_head_rects(&on, &mdl);
	if (PtInRect(&on, p)) return EH_ON;
	if (PtInRect(&mdl, p)) return EH_MODEL;
	for (b = SL_MIX; b <= SL_TILT; b++) {
		eq_slider_rect(b, &r);
		if (PtInRect(&r, p)) { *idx = b; return EH_SLIDER; }
	}
	eq_bsolo_rect(&r);
	if (PtInRect(&r, p)) return EH_BSOLO;
	if (!std) return EH_NONE;
	for (b = 0; b < 8; b++) {
		eq_band_rect(b, &r);
		if (PtInRect(&r, p)) { *idx = b; return EH_BAND; }
	}
	if (g_eq_band == 0 || g_eq_band == 7) {
		eq_type_rect(&r);
		if (PtInRect(&r, p)) return EH_TYPE;
	}
	for (b = SL_GAIN; b <= SL_FREQ; b++) {
		if (b == SL_Q && !eq_has_q(g_eq_band)) continue;
		eq_slider_rect(b, &r);
		if (PtInRect(&r, p)) { *idx = b; return EH_SLIDER; }
	}
	for (b = 0; b < 8; b++) { /* the band handles in the graph */
		int gi = band_g(b), hx, hy, dx, dy;
		if (!g_eqv_ok[gi + 1]) continue;
		hx = eq_fx(g_eqv[gi + 1]);
		hy = (eq_has_gain(b) && g_eqv_ok[gi]) ? eq_gy(g_eqv[gi]) : eq_gy(0.0);
		dx = x - hx;
		dy = y - hy;
		if (dx * dx + dy * dy <= bd2) { bd2 = dx * dx + dy * dy; best = b; }
	}
	if (best >= 0) { *idx = best; return EH_HANDLE; }
	return EH_NONE;
}

/* A choice from a menu at (x, y) of the window: index, or -1. */
static int popup_pick(const char *const *items, int n, int cur, int x, int y) {
	HMENU m = CreatePopupMenu();
	POINT p;
	int k, r;

	for (k = 0; k < n; k++)
		AppendMenuA(m, MF_STRING | (k == cur ? MF_CHECKED : 0), (UINT_PTR) (1000 + k), items[k]);
	p.x = x;
	p.y = y;
	ClientToScreen(g_wnd, &p);
	r = (int) TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, p.x, p.y, 0, g_wnd, NULL);
	DestroyMenu(m);
	return r ? r - 1000 : -1;
}

/* Select band b. */
static void set_eq_band(int b) {
	if (b != g_eq_band) {
		g_eq_band = b;
		inv_eq(EZ_GRAPH | EZ_BANDS | EZ_READ);
	}
}

/* change a parameter while the mouse is dragging: shown at once, sent by the next tick */
static void eq_put(int k, float v) {
	set_eqp(k, v);
	g_eq_pend |= 1u << k;
	g_eq_dragmask |= 1u << k;
}

/* Set MIX from the UI: update the display and queue the value to be sent at the next tick. */
static void eq_put_mix(float v) {
	set_eq_mix(v);
	g_eq_pend |= 1u << EQ_MIXB;
	g_eq_dragmask |= 1u << EQ_MIXB;
}

/* change a parameter and send it right away (double-click) */
static void eq_set_now(int k, float v) {
	set_eqp(k, v);
	wSetTokenFloat(eq_tok(k), v);
}

/* Toggle an on/off EQ node token and update the display. */
static void eq_toggle(wtoken tok, int cur, void (*setter)(int)) {
	int v = (cur == 1) ? 0 : 1;
	wSetTokenInt(tok, v);
	setter(v);
}

/* Change the EQ model (sent to the console, then re-read). */
static void eq_set_model(int i) {
	char buf[S_STRINGS];

	if (i < 0 || i > 6 || i == g_eq_mdl) return;
	snprintf(buf, sizeof buf, "%s", EQ_MODELS[i]);
	wSetTokenString(SRC[out_gid(g_out)].eq_mdl, buf);
	eq_clear_params(); /* the numbered parameters mean something else with another model */
	set_eq_mdl(i);
	g_eq_reread = 1;
	inv_eq(EZ_GRAPH | EZ_BANDS | EZ_READ);
}

/* Change the shelf/cut type of the L or H band. */
static void eq_set_type(int side, int ti) {
	char buf[S_STRINGS];

	if (ti < 0 || ti > 12) return;
	snprintf(buf, sizeof buf, "%s", EQ_TYPES[ti]);
	wSetTokenString(eq_tok(side == 0 ? 4 : 26), buf);
	set_eqt(side, ti);
}

/* Mouse drag in the EQ panel: moves a handle (frequency and gain) or a slider; quantized with the Grid helpers
 * and sent through the coalescing mask. */
static void eq_drag(int x, int y) {
	int b = g_eq_band, gi = band_g(b);
	double g, frac;
	RECT r;

	if (g_drag == DRAG_EQH) { /* band handle: frequency and gain */
		eq_put(gi + 1, (float) grid_snap(eq_fgrid(b), eq_xf(x)));
		if (eq_has_gain(b)) {
			g = grid_snap(&G_EQ_GAIN, eq_yg(y));
			if (g > -0.3 && g < 0.3) g = 0.0; /* a little sticky at 0 dB */
			eq_put(gi, (float) g);
		}
	} else if (g_drag == DRAG_EQS) {
		eq_slider_rect(g_eq_slider, &r);
		frac = (double) (x - r.left) / (r.right - r.left);
		switch (g_eq_slider) {
		case SL_GAIN:
			g = grid_val(&G_EQ_GAIN, frac);
			if (g > -0.3 && g < 0.3) g = 0.0;
			eq_put(gi, (float) g);
			break;
		case SL_Q:
			eq_put(gi + 2, (float) grid_val(&G_EQ_Q, frac));
			break;
		case SL_FREQ:
			eq_put(gi + 1, (float) grid_val(eq_fgrid(b), frac));
			break;
		case SL_MIX:
			eq_put_mix((float) grid_val(&G_EQ_MIX, frac));
			break;
		default:
			g = grid_val(&G_EQ_TILT, frac);
			if (g > -0.2 && g < 0.2) g = 0.0;
			eq_put(EQ_NP, (float) g);
			break;
		}
	}
}

/* a click in the EQ panel */
static void eq_click(int x, int y) {
	int what, idx, k;
	RECT r, on, mdl;
	int std = eq_std();

	what = eq_hit(x, y, &idx);
	eq_head_rects(&on, &mdl);
	switch (what) {
	case EH_ON:    eq_toggle(SRC[out_gid(g_out)].eq_on, g_eq_on, set_eq_on); break;
	case EH_BSOLO: eq_toggle(SRC[out_gid(g_out)].eq_solo, g_eq_solo, set_eq_solo); break;
	case EH_MODEL:
		k = popup_pick(EQ_MODELS, 7, g_eq_mdl, mdl.left, mdl.bottom);
		eq_set_model(k);
		break;
	case EH_BAND:  set_eq_band(idx); break;
	case EH_TYPE:
		eq_type_rect(&r);
		k = popup_pick(EQ_TYPES, 13, eq_btype(g_eq_band), r.left, r.bottom);
		eq_set_type(g_eq_band == 0 ? 0 : 1, k);
		break;
	case EH_SLIDER:
		if (idx == SL_GAIN && !eq_has_gain(g_eq_band)) break;
		if ((idx == SL_TILT || idx < SL_MIX) && !std) break;
		g_drag = DRAG_EQS;
		g_eq_slider = idx;
		SetCapture(g_wnd);
		eq_drag(x, y);
		break;
	case EH_HANDLE:
		set_eq_band(idx);
		g_drag = DRAG_EQH;
		SetCapture(g_wnd);
		break;
	default:
		break;
	}
}

/* double-click: gain, tilt to 0 dB, mix to 100 % (the range goes to 125 %) */
static void eq_dblclick(int x, int y) {
	int what, idx, gi = band_g(g_eq_band);

	what = eq_hit(x, y, &idx);
	if (what == EH_HANDLE) {
		set_eq_band(idx);
		if (eq_has_gain(idx)) eq_set_now(band_g(idx), 0.0f);
	} else if (what == EH_SLIDER && idx == SL_GAIN) {
		if (eq_has_gain(g_eq_band)) eq_set_now(gi, 0.0f);
	} else if (what == EH_SLIDER && idx == SL_TILT) {
		if (eq_std()) eq_set_now(EQ_NP, 0.0f);
	} else if (what == EH_SLIDER && idx == SL_MIX) {
		set_eq_mix(100.0f);
		wSetTokenFloat(SRC[out_gid(g_out)].eq_mix, 100.0f);
	} else {
		eq_click(x, y); /* fast double-tap on a button */
	}
}

/* the wheel over the graph or the readouts changes the Q of the selected band */
static void eq_wheel(int x, int y, int delta) {
	int gi = band_g(g_eq_band);
	double q;

	if (g_view != VIEW_EQ || !g_connected || !eq_std() || !g_eqv_ok[gi + 2] || !eq_has_q(g_eq_band)) return;
	if (x < EQ_X || x >= EQ_X + EQ_GW || y < EQ_GY || y >= EQ_RY + EQ_RH) return;
	q = grid_snap(&G_EQ_Q, g_eqv[gi + 2] * pow(1.12, delta / 120.0));
	set_eqp(gi + 2, (float) q);
	g_eq_pend |= 1u << (gi + 2);
}

/* ---- MIXER / OUTPUT view -------------------------------------------------- */
static void set_view(int v) {
	int k;

	if (v < 0 || v == g_view) return;
	end_drag();
	g_view = v;
	for (k = 0; k < NBANK; k++)
		if (g_bankbtn[k]) ShowWindow(g_bankbtn[k], v == VIEW_MIXER ? SW_SHOW : SW_HIDE);
	refresh_view();
	if (g_connected) read_view();
	if (g_viewbtn) InvalidateRect(g_viewbtn, NULL, FALSE);
	RedrawWindow(g_wnd, NULL, NULL, RDW_INVALIDATE | RDW_FRAME | RDW_UPDATENOW | RDW_ALLCHILDREN);
}

/* ---- DYN panel (OUTPUT DYN view) ------------------------------------------- */
enum {DS_THR, DS_RATIO, DS_KNEE, DS_ATT, DS_HLD, DS_REL, DS_GAIN, DS_MIX, DS_KF, DS_KQ, DS_N};
enum {DH_NONE, DH_ON, DH_MODEL, DH_KSRC, DH_KFILT, DH_KSOLO, DH_SLIDER, DH_DET, DH_AUTO, DH_THR, DH_ENV, DH_ENVSW};
static const char *const DS_LBL[DS_N] = {"THRESHOLD", "RATIO", "KNEE", "ATTACK", "HOLD", "RELEASE", "GAIN", "MIX",
		"KEY FREQ", "KEY Q"};
/* list: the values are those of DY_RATIOS (the grid is then the index in the list, 0..16) */
typedef struct {int k, list; Grid g;} DySl;
static const DySl DY_SL[DS_N] = {
	{1, 0, {-60.0, 0.0, 120, 0}}, {2, 1, {0.0, 16.0, 16, 0}}, {3, 0, {0.0, 5.0, 5, 0}},
	{5, 0, {0.0, 120.0, 120, 0}}, {6, 0, {1.0, 200.0, 199, 0}}, {7, 0, {4.0, 4000.0, 120, 1}},
	{DY_GAINK, 0, {-6.0, 12.0, 36, 0}}, {DY_MIXK, 0, {0.0, 100.0, 100, 0}},
	{DY_SCFK, 0, {20.0, 20000.0, 900, 1}}, {DY_SCQK, 0, {0.44, 10.0, 180, 1}}};
static int g_dy_slider, g_dy_envh;          /* slider / envelope handle being dragged */
static HPEN g_pen_dyc, g_pen_dyc_off, g_pen_env, g_pen_envg, g_pen_ylw;
static HBRUSH g_br_envg;

#define DY_ATT_PX  110.0                    /* envelope drawing: pixels per full-scale value */
#define DY_HLD_PX  70.0
#define DY_REL_PX  160.0

/* the grid of a slider; the hold of the expander goes up to 1000 ms (121 points) */
static Grid dy_grid(int id) {
	Grid g = DY_SL[id].g;
	if (id == DS_HLD && dy_is_exp()) {
		g.hi = 1000.0;
		g.n = 120;
	}
	return g;
}

/* Upper bound of the parameter grid id. */
static double dy_hi(int id) {
	return dy_grid(id).hi;
}

/* Parameter value -> slider fraction 0..1 (through the Grid, or the ratio list). */
static double dy_val2frac(int id, double v) {
	Grid g = dy_grid(id);
	int k, best = 0;

	if (!DY_SL[id].list) return grid_frac(&g, v);
	for (k = 1; k < 17; k++)
		if (fabs(DY_RATIOS[k] - v) < fabs(DY_RATIOS[best] - v)) best = k;
	return best / 16.0;
}

/* Slider fraction 0..1 -> quantized parameter value. */
static double dy_frac2val(int id, double f) {
	Grid g = dy_grid(id);

	if (!DY_SL[id].list) return grid_val(&g, f);
	return DY_RATIOS[(int) (grid_val(&g, f) + 0.5)];
}

/* Format a parameter value with its unit for display. */
static void dy_fmt(int id, double v, char *b, size_t n) {
	switch (id) {
	case DS_THR:   snprintf(b, n, "%.1f dB", v); break;
	case DS_RATIO: snprintf(b, n, "%g:1", v); break;
	case DS_KNEE:  snprintf(b, n, "%d", (int) (v + 0.5)); break;
	case DS_GAIN:  snprintf(b, n, "%+.1f dB", v); break;
	case DS_MIX:   snprintf(b, n, "%.0f %%", v); break;
	case DS_KF:    fmt_freq(v, b, n); break;
	case DS_KQ:    snprintf(b, n, "%.2f", v); break;
	default:       snprintf(b, n, "%.0f ms", v); break;
	}
}

/* Rectangle of slider id. */
static void dy_slider_rect(int id, RECT *r) {
	switch (id) {
	case DS_GAIN: SetRect(r, EQ_X + 290, EQ_Y + 2, EQ_X + 470, EQ_Y + 38); break;
	case DS_MIX:  SetRect(r, EQ_X + 490, EQ_Y + 2, EQ_X + 640, EQ_Y + 38); break;
	case DS_KF:   SetRect(r, EQ_X + 356, EQ_Y + 44, EQ_X + 496, EQ_Y + 80); break;
	case DS_KQ:   SetRect(r, EQ_X + 512, EQ_Y + 44, EQ_X + 642, EQ_Y + 80); break;
	default: {
		int x = EQ_X + id * 138;
		SetRect(r, x, EQ_RY, x + 130, EQ_RY + EQ_RH);
		break;
	}
	}
}

/* Rectangles of the DYN header controls. */
static void dy_head_rects(RECT *on, RECT *mdl, RECT *ks, RECT *kf, RECT *kso) {
	SetRect(on, EQ_X, EQ_Y + 4, EQ_X + 70, EQ_Y + 36);
	SetRect(mdl, EQ_X + 82, EQ_Y + 2, EQ_X + 272, EQ_Y + 38);
	SetRect(ks, EQ_X, EQ_Y + 44, EQ_X + 170, EQ_Y + 80);
	SetRect(kf, EQ_X + 182, EQ_Y + 44, EQ_X + 344, EQ_Y + 80);
	SetRect(kso, EQ_X + EQ_W - 110, EQ_Y + 46, EQ_X + EQ_W, EQ_Y + 78);
}

/* AUTO ENV is OFF (the envelope is set by hand: ENVELOPE LIN / LOG is then available) */
static int dy_auto_off(void) {
	return g_dyv_ok[9] && g_dyv[9] < 0.5f;
}

/* DETECTOR PEAK / RMS (0, 1), AUTO ENV OFF / ON (2, 3), ENVELOPE LIN / LOG (4, 5; only with AUTO ENV OFF) */
static void dy_btn_rect(int i, RECT *r) {
	int y = DY_BY + 34 + DY_ENVH + 8 + 34, x;
	if (i < 2)       x = DY_EX + 14 + i * 58;
	else if (i < 4)  x = DY_EX + DY_EW - 14 - 114 + (i - 2) * 58;
	else             x = DY_EX + DY_EW / 2 - 57 + (i - 4) * 58;
	SetRect(r, x, y, x + 56, y + 36);
}

#define DY_DBMIN (-60.0)                      /* scale of the curve: DY_DBMIN .. 0 dB, as on the console */

static int dy_x(double db) {
	if (db < DY_DBMIN) db = DY_DBMIN;
	if (db > 0.0) db = 0.0;
	return DY_PX0 + (int) ((db - DY_DBMIN) / -DY_DBMIN * (DY_PX1 - DY_PX0) + 0.5);
}

/* Level (dB) -> Y pixel of the curve graph. */
static int dy_y(double db) {
	if (db < DY_DBMIN) db = DY_DBMIN;
	if (db > 0.0) db = 0.0;
	return DY_PY1 - (int) ((db - DY_DBMIN) / -DY_DBMIN * (DY_PY1 - DY_PY0) + 0.5);
}

/* Value of DYN parameter k, or def while it is not known yet. */
static double dy_getv(int k, double def) {
	return g_dyv_ok[k] ? g_dyv[k] : def;
}

/* Output level (dB) for an input level x (dB): the static curve of the compressor (soft knee) or expander,
 * then the gain, then the mix of dry and processed. The knee width is 4 dB per knee step (display only). */
static double dy_out_db(double x) {
	double thr = dy_getv(1, 0.0), ratio = dy_getv(2, 1.1), w = 4.0 * dy_getv(3, 0.0), gain = dy_getv(DY_GAINK, 0.0);
	double mix = dy_getv(DY_MIXK, 100.0) / 100.0, y, d, lin;

	if (w < 0.01) w = 0.01;
	if (!dy_is_exp()) {
		if (2.0 * (x - thr) < -w) {
			y = x;
		} else if (2.0 * (x - thr) > w) {
			y = thr + (x - thr) / ratio;
		} else {
			d = x - thr + w / 2.0;
			y = x + (1.0 / ratio - 1.0) * d * d / (2.0 * w);
		}
	} else {
		if (2.0 * (x - thr) > w) {
			y = x;
		} else if (2.0 * (x - thr) < -w) {
			y = x - (ratio - 1.0) * (thr - x);
		} else {
			d = thr - x + w / 2.0;
			y = x - (ratio - 1.0) * d * d / (2.0 * w);
		}
	}
	lin = (1.0 - mix) + mix * pow(10.0, (y + gain - x) / 20.0);
	return lin > 1e-6 ? x + 20.0 * log10(lin) : x - 120.0;
}

/* envelope drawing: the points of the shape */
static void dy_env_pts(int *xa, int *xp, int *xh, int *xr, int *yt, int *yb) {
	double att = dy_getv(5, 0.0), hld = dy_getv(6, 1.0), rel = dy_getv(7, 4.0), hmax = dy_hi(DS_HLD);
	double frac = (rel > 4.0) ? log(rel / 4.0) / log(1000.0) : 0.0;

	*xp = DY_EX + 150;
	*xa = *xp - (int) (att / 120.0 * DY_ATT_PX + 0.5);
	*xh = *xp + (int) (hld / hmax * DY_HLD_PX + 0.5);
	*xr = *xh + (int) (frac * DY_REL_PX + 0.5);
	*yt = DY_BY + 34 + 26;
	*yb = DY_BY + 34 + DY_ENVH - 18;
}

/* ---- drawing --------------------------------------------------------------- */
static void dy_dropbox(HDC dc, const RECT *r, const char *label, const char *val, int enabled) {
	int k, w = r->right - r->left;

	fill_rect(dc, r->left, r->top, w, r->bottom - r->top, RGB(48, 48, 52));
	text(dc, g_small, RGB(175, 175, 180), r->left + 10, r->top + 2, w - 30, 14, DT_LEFT, label);
	text(dc, g_bold, enabled ? RGB(255, 255, 255) : RGB(120, 120, 124), r->left + 10, r->top + 15, w - 36, 20,
			DT_LEFT | DT_VCENTER, val);
	for (k = 0; k < 5; k++)
		fill_rect(dc, r->right - 26 + k, r->top + 14 + k, 13 - 2 * k, 1, RGB(200, 200, 205));
}

/* Draw one slider with its name, value and handle. */
static void dy_slider(HDC dc, int id, COLORREF c, int enabled) {
	RECT r;
	char val[32];
	double v = g_dyv_ok[DY_SL[id].k] ? g_dyv[DY_SL[id].k] : DY_SL[id].g.lo;

	dy_slider_rect(id, &r);
	if (g_dyv_ok[DY_SL[id].k]) dy_fmt(id, v, val, sizeof val);
	else                       snprintf(val, sizeof val, "--");
	eq_draw_slider(dc, &r, DS_LBL[id], val, c, dy_val2frac(id, v), 0, enabled);
}

/* Draw the DYN header (ON, model, GAIN, MIX, key source, filter, solo). */
static void draw_dy_head(HDC dc) {
	RECT on, mdl, ks, kf, kso;
	int og = out_gid(g_out), comp = dy_comp();
	const char *s;

	dy_head_rects(&on, &mdl, &ks, &kf, &kso);
	fill_rect(dc, EQ_X, EQ_Y, EQ_W, DY_HEAD_H, C_EQBG);
	button(dc, on.left, on.top, on.right - on.left, on.bottom - on.top, g_dyn_on[og] == 1 ? C_SOLO : C_DARK,
			g_dyn_on[og] == 1 ? RGB(0, 0, 0) : RGB(255, 255, 255), "ON");
	dy_dropbox(dc, &mdl, "DYN MODEL", g_dy_mdl >= 0 ? DY_MODELS[g_dy_mdl] : "--", 1);
	if (comp) dy_slider(dc, DS_GAIN, RGB(255, 255, 255), 1);
	if (comp || dy_b160()) dy_slider(dc, DS_MIX, RGB(255, 255, 255), 1); /* BDX 160: GAIN is a knob of its faceplate */
	dy_dropbox(dc, &ks, "KEY SOURCE", g_dsc_src >= 0 ? DSC_SRCS[g_dsc_src] : "--", 1);
	s = g_dsc_type >= 0 ? DSC_TYPES[g_dsc_type] : "--";
	dy_dropbox(dc, &kf, "KEY FILTER", s, 1);
	if (g_dsc_type > 0) {
		dy_slider(dc, DS_KF, RGB(70, 140, 255), 1);
		dy_slider(dc, DS_KQ, RGB(60, 220, 100), 1);
	}
	button(dc, kso.left, kso.top, kso.right - kso.left, kso.bottom - kso.top, g_dsc_solo == 1 ? C_SOLO : C_DARK,
			g_dsc_solo == 1 ? RGB(0, 0, 0) : RGB(255, 255, 255), "KEY SOLO");
}

/* Draw the transfer curve for the input levels lo .. hi (dB) with the current pen, clipped to the plot area:
 * the parts whose output lies outside DY_DBMIN .. 0 dB are left out (the expander would otherwise draw a flat
 * line along the bottom edge), and the line is cut where it crosses the edge. */
static void dy_draw_curve(HDC dc, double lo, double hi, double step) {
	POINT p[200];
	int n = 0, first = 1, pin = 0;
	double xi = lo, px = lo, py = 0.0;

	for (;;) {
		double yo = dy_out_db(xi);
		int inside = (yo >= DY_DBMIN && yo <= 0.0);

		if (!first && inside != pin) { /* the curve crosses an edge between the previous sample and this one */
			double outv = inside ? py : yo;                /* the sample that is outside */
			double yb = outv < DY_DBMIN ? DY_DBMIN : 0.0;  /* the edge it is beyond */
			double t = (yb - py) / (yo - py);
			if (n < 198) {
				p[n].x = dy_x(px + t * (xi - px));
				p[n].y = dy_y(yb);
				n++;
			}
			if (!inside) { /* leaving the plot area: draw what we have */
				if (n > 1) Polyline(dc, p, n);
				n = 0;
			}
		}
		if (inside && n < 198) {
			p[n].x = dy_x(xi);
			p[n].y = dy_y(yo);
			n++;
		}
		pin = inside;
		px = xi;
		py = yo;
		first = 0;
		if (xi >= hi) break;
		xi += step;
		if (xi > hi) xi = hi;
	}
	if (n > 1) Polyline(dc, p, n);
}

/* Draw the static curve, the threshold handle, the yellow signal range and the LED meters. */
static void draw_dy_graph(HDC dc) {
	int db, y, og = out_gid(g_out);
	char b[16];
	HGDIOBJ op, ob;

	fill_rect(dc, EQ_X, DY_BY, DY_GW, DY_BH, C_EQBG);
	fill_rect(dc, DY_PX0, DY_PY0, DY_PX1 - DY_PX0 + 1, DY_PY1 - DY_PY0 + 1, RGB(0, 0, 0));
	SelectObject(dc, g_small);
	SetBkMode(dc, TRANSPARENT);
	SetTextColor(dc, RGB(150, 150, 156));
	for (db = -60; db <= 0; db += 10) { /* grid and scales */
		RECT r;
		COLORREF c = db == 0 ? RGB(88, 88, 94) : RGB(46, 46, 50);
		fill_rect(dc, DY_PX0, dy_y(db), DY_PX1 - DY_PX0 + 1, 1, c);
		fill_rect(dc, dy_x(db), DY_PY0, 1, DY_PY1 - DY_PY0 + 1, c);
		snprintf(b, sizeof b, "%d", db);
		SetRect(&r, EQ_X + 16, dy_y(db) - 7, DY_PX0 - 3, dy_y(db) + 7);
		DrawTextA(dc, b, -1, &r, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		SetRect(&r, dy_x(db) - 14, DY_PY1 + 2, dy_x(db) + 14, DY_PY1 + 16);
		DrawTextA(dc, b, -1, &r, DT_CENTER | DT_SINGLELINE | DT_NOPREFIX);
	}
	for (db = 0; db > -40; db -= 2) { /* LED-like meter: gain reduction, from the top down (same scale as the curve) */
		int y0 = dy_y(db), h = dy_y(db - 2) - y0 - 1;
		int lit = g_dyn_on[og] == 1 && g_dyn_gr > 0.3f && g_dyn_gr > (float) (-db);
		fill_rect(dc, EQ_X + 4, y0, 10, h, lit ? RGB(235, 40, 40) : RGB(70, 26, 26));
	}
	if (!dy_comp()) {
		RECT r;
		char msg[96];
		SetRect(&r, DY_PX0, DY_PY0, DY_PX1, DY_PY1);
		SetTextColor(dc, RGB(200, 200, 205));
		snprintf(msg, sizeof msg, "Model %s: only COMP, EXP and B160 are shown here", g_dy_mdl >= 0 ? DY_MODELS[g_dy_mdl] : "--");
		DrawTextA(dc, msg, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		return;
	}
	op = SelectObject(dc, g_dyn_on[og] == 1 ? g_pen_dyc : g_pen_dyc_off);
	dy_draw_curve(dc, DY_DBMIN, 0.0, 0.5);
	if (g_dyn_on[og] == 1 && g_dy_hi > DY_DBMIN + 1.0) { /* the signal along the curve: yellow part, as on the console */
		double lo = g_dy_lo, hi = g_dy_hi;
		if (hi - lo < 3.0) lo = hi - 3.0;
		if (lo < DY_DBMIN) lo = DY_DBMIN;
		SelectObject(dc, g_pen_ylw);
		dy_draw_curve(dc, lo, hi, 1.0);
	}
	if (g_dyn_on[og] == 1 && g_dyn_key > NO_LEVEL + 1.0f) { /* raw reading of the meter and level drawn, to calibrate */
		char kb[40];
		RECT kr;
		snprintf(kb, sizeof kb, "key %.1f dB", DY_KEY_CAL(g_dyn_key));
		SetRect(&kr, DY_PX1 - 110, DY_PY1 - 18, DY_PX1 - 4, DY_PY1 - 3);
		SelectObject(dc, g_small);
		SetTextColor(dc, RGB(150, 150, 156));
		DrawTextA(dc, kb, -1, &kr, DT_RIGHT | DT_SINGLELINE | DT_NOPREFIX);
	}
	y = dy_y(dy_getv(1, 0.0)); /* threshold line and its handle */
	fill_rect(dc, DY_PX0, y, DY_PX1 - DY_PX0 + 1, 1, RGB(200, 200, 205));
	SelectObject(dc, g_pen_hdl);
	ob = SelectObject(dc, GetStockObject(WHITE_BRUSH));
	Ellipse(dc, DY_PX1 + 5, y - 11, DY_PX1 + 27, y + 11);
	fill_rect(dc, DY_PX1 + 10, y - 5, 12, 2, RGB(0, 0, 0));
	fill_rect(dc, DY_PX1 + 10, y - 1, 12, 2, RGB(0, 0, 0));
	fill_rect(dc, DY_PX1 + 10, y + 3, 12, 2, RGB(0, 0, 0));
	SelectObject(dc, op);
	SelectObject(dc, ob);
}

/* Draw the envelope area (attack, hold, release handles; green when AUTO ENV is OFF). */
static void draw_dy_env(HDC dc) {
	POINT p[4];
	int xa, xp, xh, xr, yt, yb, k, manual = dy_auto_off(); /* green and filled when set by hand */
	HGDIOBJ op, ob;

	fill_rect(dc, DY_EX, DY_BY, DY_EW, 30, RGB(48, 48, 52));
	text(dc, g_bold, RGB(255, 255, 255), DY_EX, DY_BY, DY_EW, 30, DT_CENTER | DT_VCENTER, "ENVELOPE");
	fill_rect(dc, DY_EX, DY_BY + 34, DY_EW, DY_ENVH, RGB(0, 0, 0));
	if (!dy_comp()) return;
	for (k = 1; k < 8; k++)
		fill_rect(dc, DY_EX + k * DY_EW / 8, DY_BY + 34, 1, DY_ENVH, RGB(36, 36, 40));
	dy_env_pts(&xa, &xp, &xh, &xr, &yt, &yb);
	p[0].x = xa; p[0].y = yb;
	p[1].x = xp; p[1].y = yt;
	p[2].x = xh; p[2].y = yt;
	p[3].x = xr; p[3].y = yb;
	op = SelectObject(dc, GetStockObject(NULL_PEN));
	ob = SelectObject(dc, g_br_envg);
	if (manual) Polygon(dc, p, 4);
	SelectObject(dc, manual ? g_pen_envg : g_pen_env);
	SelectObject(dc, GetStockObject(NULL_BRUSH));
	Polyline(dc, p, 4);
	fill_rect(dc, xp, DY_BY + 34, 1, DY_ENVH, RGB(150, 150, 156)); /* hold extent: full height, in front */
	fill_rect(dc, xh, DY_BY + 34, 1, DY_ENVH, RGB(150, 150, 156));
	SelectObject(dc, manual ? g_pen_hdl : g_pen_dyc_off);
	Ellipse(dc, xa - 9, yb - 9, xa + 10, yb + 10);
	Ellipse(dc, xh - 9, yt - 9, xh + 10, yt + 10);
	Ellipse(dc, xr - 9, yb - 9, xr + 10, yb + 10);
	SelectObject(dc, op);
	SelectObject(dc, ob);
}

/* Draw the DETECTOR, AUTO ENV and ENVELOPE buttons. */
static void draw_dy_btns(HDC dc) {
	static const char *const lab[6] = {"PEAK", "RMS", "OFF", "ON", "LIN", "LOG"};
	RECT r;
	int k, sel;

	fill_rect(dc, DY_EX, DY_BY + 34 + DY_ENVH + 8, DY_EW, DY_BH - 34 - DY_ENVH - 8, C_EQBG);
	if (!dy_comp()) return;
	text(dc, g_font, RGB(200, 200, 205), DY_EX + 11, DY_BY + 34 + DY_ENVH + 8 + 8, 120, 20, DT_CENTER, "DETECTOR");
	text(dc, g_font, RGB(200, 200, 205), DY_EX + DY_EW - 14 - 57 - 75, DY_BY + 34 + DY_ENVH + 8 + 8, 150, 20,
			DT_CENTER, "AUTO ENV");
	if (dy_auto_off())
		text(dc, g_font, RGB(200, 200, 205), DY_EX + DY_EW / 2 - 75, DY_BY + 34 + DY_ENVH + 8 + 8, 150, 20,
				DT_CENTER, "ENVELOPE");
	for (k = 0; k < 6; k++) {
		if (k >= 4 && !dy_auto_off()) break;
		dy_btn_rect(k, &r);
		sel = (k < 2) ? (g_dy_det == k) : (k < 4) ? (g_dyv_ok[9] && (int) (g_dyv[9] + 0.5f) == k - 2) : (g_dy_env == k - 4);
		button(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, sel ? RGB(55, 105, 205) : RGB(64, 64, 68),
				RGB(255, 255, 255), lab[k]);
	}
}

/* Draw the sliders area (threshold, ratio, knee, attack, hold, release). */
static void draw_dy_read(HDC dc) {
	COLORREF org = RGB(255, 190, 40), grn = RGB(60, 220, 100);

	fill_rect(dc, EQ_X, EQ_RY, EQ_W, EQ_RH, C_EQBG);
	if (!dy_comp()) return;
	dy_slider(dc, DS_THR, RGB(255, 255, 255), 1);
	dy_slider(dc, DS_RATIO, org, 1);
	dy_slider(dc, DS_KNEE, org, 1);
	dy_slider(dc, DS_ATT, grn, 1);
	dy_slider(dc, DS_HLD, grn, 1);
	dy_slider(dc, DS_REL, grn, 1);
}

/* Draw the whole DYN panel. */
static void draw_dyn(HDC dc, const RECT *dirty) {
	RECT z, x;

	fill_rect(dc, EQ_X - 6, EQ_Y - 4, EQ_W + 12, STRIP_BOT - EQ_Y + 4, C_EQBG);
	SetBkMode(dc, TRANSPARENT);
	dy_zone_rect(DZ_HEAD, &z);
	if (IntersectRect(&x, dirty, &z)) draw_dy_head(dc);
	if (dy_b160()) { /* faceplate of the BDX 160 instead of curve + envelope */
		b160_face_rect(&z);
		if (IntersectRect(&x, dirty, &z)) b160_draw(dc);
		return;
	}
	dy_zone_rect(DZ_GRAPH, &z);
	if (IntersectRect(&x, dirty, &z)) draw_dy_graph(dc);
	dy_zone_rect(DZ_ENV, &z);
	if (IntersectRect(&x, dirty, &z)) draw_dy_env(dc);
	dy_zone_rect(DZ_BTN, &z);
	if (IntersectRect(&x, dirty, &z)) draw_dy_btns(dc);
	dy_zone_rect(DZ_READ, &z);
	if (IntersectRect(&x, dirty, &z)) draw_dy_read(dc);
}

/* ---- mouse ----------------------------------------------------------------- */
static int dy_slider_ok(int id) {
	if (id == DS_KF || id == DS_KQ) return g_dsc_type > 0;
	if (dy_b160()) return id == DS_MIX; /* the other values are knobs of the faceplate */
	return dy_comp();
}

/* Which DYN control is under the mouse; returns a DRAG_* kind and sets *idx. */
static int dy_hit(int x, int y, int *idx) {
	RECT r, on, mdl, ks, kf, kso;
	POINT p;
	int k, xa, xp, xh, xr, yt, yb, ex[3], ey[3];

	p.x = x;
	p.y = y;
	*idx = 0;
	dy_head_rects(&on, &mdl, &ks, &kf, &kso);
	if (PtInRect(&on, p)) return DH_ON;
	if (PtInRect(&mdl, p)) return DH_MODEL;
	if (PtInRect(&ks, p)) return DH_KSRC;
	if (PtInRect(&kf, p)) return DH_KFILT;
	if (PtInRect(&kso, p)) return DH_KSOLO;
	for (k = 0; k < DS_N; k++) {
		if (!dy_slider_ok(k)) continue;
		dy_slider_rect(k, &r);
		if (PtInRect(&r, p)) { *idx = k; return DH_SLIDER; }
	}
	if (!dy_comp()) return DH_NONE;
	for (k = 0; k < 6; k++) {
		if (k >= 4 && !dy_auto_off()) break;
		dy_btn_rect(k, &r);
		if (PtInRect(&r, p)) { *idx = k & 1; return k < 2 ? DH_DET : k < 4 ? DH_AUTO : DH_ENVSW; }
	}
	{
		int dx = x - (DY_PX1 + 16), dy = y - dy_y(dy_getv(1, 0.0));
		if (dx * dx + dy * dy <= 15 * 15) return DH_THR;
	}
	dy_env_pts(&xa, &xp, &xh, &xr, &yt, &yb);
	ex[0] = xa; ey[0] = yb;
	ex[1] = xh; ey[1] = yt;
	ex[2] = xr; ey[2] = yb;
	for (k = 2; k >= 0; k--) { /* the last (release) first: it sits on top when the shape is flat */
		int dx = x - ex[k], dy = y - ey[k];
		if (dx * dx + dy * dy <= 13 * 13) { *idx = k; return DH_ENV; }
	}
	return DH_NONE;
}

/* Set a DYN parameter from the UI: update the display and queue it for the next tick. */
static void dy_put(int k, double v) {
	set_dyp(k, (float) v);
	g_dy_pend |= 1u << k;
	g_dy_dragmask |= 1u << k;
}

/* Mouse drag in the DYN panel: handles of the curve/envelope and sliders. */
static void dy_drag(int x, int y) {
	RECT r;
	int xa, xp, xh, xr, yt, yb;
	Grid gh = dy_grid(DS_HLD);

	if (g_drag == DRAG_B160) {
		b160_drag(y);
		return;
	}
	if (g_drag == DRAG_DYT) {
		double v = DY_DBMIN + (double) (DY_PY1 - y) * -DY_DBMIN / (DY_PY1 - DY_PY0);
		dy_put(1, grid_snap(&DY_SL[DS_THR].g, v));
	} else if (g_drag == DRAG_DYS) {
		dy_slider_rect(g_dy_slider, &r);
		dy_put(DY_SL[g_dy_slider].k, dy_frac2val(g_dy_slider, (double) (x - r.left) / (r.right - r.left)));
	} else if (g_drag == DRAG_DYE) {
		dy_env_pts(&xa, &xp, &xh, &xr, &yt, &yb);
		if (g_dy_envh == 0) {
			dy_put(5, dy_frac2val(DS_ATT, (double) (xp - x) / DY_ATT_PX));
		} else if (g_dy_envh == 1) {
			dy_put(6, grid_snap(&gh, (double) (x - xp) / DY_HLD_PX * gh.hi));
		} else {
			dy_put(7, dy_frac2val(DS_REL, (double) (x - xh) / DY_REL_PX));
		}
	}
}

/* Toggle the side-chain filter solo. */
static void dy_toggle_solo(void) {
	int v = (g_dsc_solo == 1) ? 0 : 1;
	wSetTokenInt(SRC[out_gid(g_out)].dsc_solo, v);
	set_dsc_solo(v);
}

/* Write a string token (copied to a buffer of the size wapi expects). */
static void dy_send_str(wtoken t, const char *str) {
	char b[S_STRINGS];
	snprintf(b, sizeof b, "%s", str);
	wSetTokenString(t, b);
}

/* ---- BDX 160 Compressor/Limiter -------------------------------------------
 * Faceplate of the DBX 160 emulation (model "B160"): three knobs (THRESHOLD, COMPRESSION, OUTPUT GAIN), the
 * BELOW / ABOVE threshold LEDs, a POWER lamp (the DYN on/off) and a VU meter. The header of the panel (ON,
 * model, MIX, key source / filter / solo) is the generic one.
 * The knobs are turned with the mouse like the pan knob of the mixer: drag up = clockwise. A knob works on the
 * same Grid / value tables as the console, so only values of the console are sent. Double-click on OUTPUT GAIN
 * resets it to 0 dB. */
static const Grid G_B160_THR  = {0.01, 5.0, 64, 1};   /* volts: 65 values, logarithmic */
static const Grid G_B160_GAIN = {-6.0, 12.0, 36, 0};  /* dB: 37 values */
enum {BK_THR, BK_RATIO, BK_GAIN, BK_N};
#define B160_KR     50                     /* knob radius */
#define B160_SWEEP  135.0                  /* the pointer moves from -135 to +135 degrees around 12 o'clock */
#define B160_NRAT   16                     /* ratios 1.1 .. 50: the first 16 of DY_RATIOS (100 is not on the BDX 160) */
#define B160_PI     3.14159265358979

/* index in g_dyv of the parameter of knob k */
static int b160_param(int k) {
	return k == BK_THR ? 1 : k == BK_RATIO ? 2 : DY_GAINK;
}

/* centre of knob k */
static void b160_knob_c(int k, int *cx, int *cy) {
	RECT f;
	b160_face_rect(&f);
	*cx = f.left + 110 + k * 170;
	*cy = f.top + 170;
}

/* Pointer position 0..1 -> angle in radians (0 = straight up, clockwise positive). */
static double b160_ang(double frac) {
	return (-B160_SWEEP + 2.0 * B160_SWEEP * frac) * B160_PI / 180.0;
}

/* Position 0..1 of a ratio in the list of the BDX 160. */
static double b160_rat_frac(double v) {
	int k, best = 0;
	for (k = 1; k < B160_NRAT; k++)
		if (fabs(DY_RATIOS[k] - v) < fabs(DY_RATIOS[best] - v)) best = k;
	return (double) best / (B160_NRAT - 1);
}

/* Value -> pointer position of knob k (0 while the value is not known). */
static double b160_frac(int k) {
	int p = b160_param(k);
	if (!g_dyv_ok[p]) return 0.0;
	if (k == BK_THR)   return grid_frac(&G_B160_THR, g_dyv[p]);
	if (k == BK_GAIN)  return grid_frac(&G_B160_GAIN, g_dyv[p]);
	return b160_rat_frac(g_dyv[p]);
}

/* Pointer position -> value of the console's grid. */
static double b160_val(int k, double f) {
	if (f < 0.0) f = 0.0;
	if (f > 1.0) f = 1.0;
	if (k == BK_THR)  return grid_val(&G_B160_THR, f);
	if (k == BK_GAIN) return grid_val(&G_B160_GAIN, f);
	return DY_RATIOS[(int) (f * (B160_NRAT - 1) + 0.5)];
}

/* Text of the value under knob k. */
static void b160_fmt(int k, char *b, size_t n) {
	int p = b160_param(k);
	if (!g_dyv_ok[p]) snprintf(b, n, "--");
	else if (k == BK_THR)  snprintf(b, n, "%.3g V", g_dyv[p]);
	else if (k == BK_GAIN) snprintf(b, n, "%+.1f dB", g_dyv[p]);
	else                   snprintf(b, n, "1:%g", g_dyv[p]);
}

/* Read what the BDX 160 has: mix, gain, threshold and ratio (the other tokens of the slot are unused). */
static void b160_read(void) {
	const Src *o = &SRC[out_gid(g_out)];
	float f;
	int k;

	if (!(g_dy_dragmask & (1u << DY_MIXK)) && wGetTokenFloatTimed(o->dyn_mix, &f, RESYNC_WAIT_US) == WSUCCESS)
		set_dyp(DY_MIXK, f);
	if (!(g_dy_dragmask & (1u << DY_GAINK)) && wGetTokenFloatTimed(o->dyn_gain, &f, RESYNC_WAIT_US) == WSUCCESS)
		set_dyp(DY_GAINK, f);
	for (k = 1; k <= 2; k++)
		if (!(g_dy_dragmask & (1u << k)) && wGetTokenFloatTimed(dy_tok(k), &f, RESYNC_WAIT_US) == WSUCCESS)
			set_dyp(k, f);
}

/* ---- drawing ---- */
/* Disc with a 1 px edge. Uses the stock DC brush / pen (colors set on the DC): nothing to create or delete. */
static void b160_disc(HDC dc, int cx, int cy, int r, COLORREF fill, COLORREF edge) {
	HGDIOBJ ob = SelectObject(dc, GetStockObject(DC_BRUSH)), op = SelectObject(dc, GetStockObject(DC_PEN));
	SetDCBrushColor(dc, fill);
	SetDCPenColor(dc, edge);
	Ellipse(dc, cx - r, cy - r, cx + r + 1, cy + r + 1);
	SelectObject(dc, ob);
	SelectObject(dc, op);
}

/* Line of width w; 1 px lines use the stock DC pen, wider ones need a pen of their own. */
static void b160_line(HDC dc, int w, COLORREF c, int x0, int y0, int x1, int y1) {
	HPEN pn = w <= 1 ? (HPEN) GetStockObject(DC_PEN) : CreatePen(PS_SOLID, w, c);
	HGDIOBJ op = SelectObject(dc, pn);
	if (w <= 1) SetDCPenColor(dc, c);
	MoveToEx(dc, x0, y0, NULL);
	LineTo(dc, x1, y1);
	SelectObject(dc, op);
	if (w > 1) DeleteObject(pn);
}

/* One knob: serrated ring, brushed cap, pointer; ticks and labels around it at the given positions (0..1). */
static void b160_draw_knob(HDC dc, int k, int cx, int cy, const double *pos, const char *const *lab, int n) {
	char buf[32];
	double a;
	int i;

	for (i = 0; i < n; i++) { /* ticks (long ones carry a label) and labels, outside the knob */
		a = b160_ang(pos[i]);
		b160_line(dc, 2, RGB(215, 215, 210), cx + (int) ((B160_KR + 8) * sin(a)), cy - (int) ((B160_KR + 8) * cos(a)),
				cx + (int) ((B160_KR + (lab[i] ? 17 : 13)) * sin(a)), cy - (int) ((B160_KR + (lab[i] ? 17 : 13)) * cos(a)));
		if (lab[i])
			text(dc, g_tiny, RGB(225, 225, 220), cx + (int) ((B160_KR + 32) * sin(a)) - 22, cy - (int) ((B160_KR + 32) * cos(a)) - 7,
					44, 14, DT_CENTER | DT_VCENTER, lab[i]);
	}
	b160_disc(dc, cx, cy, B160_KR + 4, RGB(16, 16, 16), RGB(60, 60, 60));
	for (i = 0; i < 40; i++) { /* serrated rim */
		a = i * 2.0 * B160_PI / 40.0;
		b160_line(dc, 1, RGB(90, 90, 92), cx + (int) ((B160_KR - 3) * sin(a)), cy - (int) ((B160_KR - 3) * cos(a)),
				cx + (int) ((B160_KR + 2) * sin(a)), cy - (int) ((B160_KR + 2) * cos(a)));
	}
	b160_disc(dc, cx, cy, B160_KR - 5, RGB(170, 170, 175), RGB(40, 40, 40));
	b160_disc(dc, cx, cy, B160_KR - 12, RGB(214, 214, 218), RGB(120, 120, 125));
	b160_disc(dc, cx - 6, cy - 6, B160_KR - 30, RGB(240, 240, 244), RGB(200, 200, 205)); /* highlight */
	a = b160_ang(b160_frac(k));
	b160_line(dc, 4, RGB(12, 12, 12), cx + (int) (8 * sin(a)), cy - (int) (8 * cos(a)),
			cx + (int) ((B160_KR - 8) * sin(a)), cy - (int) ((B160_KR - 8) * cos(a)));
	b160_fmt(k, buf, sizeof buf);
	text(dc, g_smallbold, RGB(255, 255, 255), cx - 45, cy + B160_KR + 40, 90, 18, DT_CENTER | DT_VCENTER, buf);
}

/* POWER button (it is the DYN ON switch) */
static void b160_power_rect(RECT *r) {
	RECT f;
	b160_face_rect(&f);
	SetRect(r, f.left + 60, f.top + 336, f.left + 120, f.top + 362);
}

static void b160_draw_led(HDC dc, int cx, int cy, int on, COLORREF c) {
	b160_disc(dc, cx, cy, 7, on ? c : RGB(50, 50, 50), RGB(15, 15, 15));
	if (on) b160_disc(dc, cx - 2, cy - 2, 2, RGB(255, 235, 235), c);
}

/* Value (dB, -20 .. +10) -> angle of the VU needle in radians */
static double b160_vu_ang(double v) {
	return (-40.0 + 80.0 * (v + 20.0) / 30.0) * B160_PI / 180.0;
}

/* VU meter: amber window, arc scale -20 .. +10 with the 0..+10 part in red, needle moving with the output level. */
static void b160_draw_vu(HDC dc) {
	RECT r;
	POINT pt[61];
	int w, h, px, py, R, y, v, i, sv;
	double a, vu = g_b160_vu;
	char b[8];

	b160_vu_rect(&r);
	w = r.right - r.left;
	h = r.bottom - r.top;
	fill_rect(dc, r.left - 8, r.top - 8, w + 16, h + 16, RGB(95, 95, 100)); /* bezel */
	fill_rect(dc, r.left - 4, r.top - 4, w + 8, h + 8, RGB(20, 20, 22));
	for (y = 0; y < h; y++) /* window: vertical amber gradient */
		fill_rect(dc, r.left, r.top + y, w, 1, RGB(255 - 15 * y / h, 236 - 96 * y / h, 160 - 150 * y / h));
	sv = SaveDC(dc);
	IntersectClipRect(dc, r.left, r.top, r.right, r.bottom);
	px = (r.left + r.right) / 2;
	py = r.bottom + 30;
	R = h * 85 / 100;
	for (i = 0; i <= 60; i++) { /* the arc */
		a = b160_vu_ang(-20.0 + i * 0.5);
		pt[i].x = px + (int) (R * sin(a));
		pt[i].y = py - (int) (R * cos(a));
	}
	{
		HPEN dk = CreatePen(PS_SOLID, 1, RGB(70, 45, 10)), rd = CreatePen(PS_SOLID, 3, RGB(200, 35, 25));
		HGDIOBJ op = SelectObject(dc, dk);
		Polyline(dc, pt, 41); /* -20 .. 0 */
		SelectObject(dc, rd);
		Polyline(dc, pt + 40, 21); /* 0 .. +10 */
		for (v = -20; v <= 10; v++) { /* ticks: long every 5 dB, with a label */
			int len = (v % 5 == 0) ? 10 : 5;
			a = b160_vu_ang(v);
			SelectObject(dc, v >= 0 ? rd : dk);
			MoveToEx(dc, px + (int) (R * sin(a)), py - (int) (R * cos(a)), NULL);
			LineTo(dc, px + (int) ((R - len) * sin(a)), py - (int) ((R - len) * cos(a)));
			if (v % 5 == 0) {
				snprintf(b, sizeof b, v > 0 ? "+%d" : "%d", v);
				text(dc, g_tiny, v >= 0 ? RGB(170, 30, 20) : RGB(70, 45, 10), px + (int) ((R + 14) * sin(a)) - 18,
						py - (int) ((R + 14) * cos(a)) - 6, 36, 12, DT_CENTER | DT_VCENTER, b);
			}
		}
		SelectObject(dc, op);
		DeleteObject(dk);
		DeleteObject(rd);
	}
	text(dc, g_smallbold, RGB(150, 40, 20), r.left, r.bottom - 40, w, 14, DT_CENTER | DT_VCENTER, "DECIBELS");
	if (vu < -22.0) vu = -22.0;
	if (vu > 11.0) vu = 11.0;
	a = b160_vu_ang(vu);
	b160_line(dc, 2, RGB(30, 20, 10), px, py, px + (int) ((R + 12) * sin(a)), py - (int) ((R + 12) * cos(a)));
	RestoreDC(dc, sv);
}

/* The whole faceplate. */
static void b160_draw(HDC dc) {
	static const char *const thr_l[6] = {"0.01", "0.05", "0.1", "0.5", "1", "5"};
	static const double thr_v[6] = {0.01, 0.05, 0.1, 0.5, 1.0, 5.0};
	static const double gain_p[7] = {0.0, 1.0 / 6, 2.0 / 6, 3.0 / 6, 4.0 / 6, 5.0 / 6, 1.0}; /* -6 .. +12 every 3 dB */
	static const char *const gain_l[7] = {"-6", "-3", "0", "+3", "+6", "+9", "+12"};
	static const char *const rat_l[B160_NRAT] = {"1:1.1", NULL, NULL, NULL, NULL, "1:2", NULL, NULL, NULL, "1:4",
			NULL, NULL, NULL, "1:10", NULL, "1:50"};
	double rat_p[B160_NRAT], tp[6];
	RECT f, r, led;
	int k, cx, cy, og = out_gid(g_out), on = g_dyn_on[og] == 1;
	static const char *const title[BK_N] = {"THRESHOLD", "COMPRESSION", "OUTPUT GAIN"};

	b160_face_rect(&f);
	fill_rect(dc, f.left, f.top, f.right - f.left, f.bottom - f.top, RGB(46, 48, 46)); /* panel */
	fill_rect(dc, f.left, f.top, 12, f.bottom - f.top, RGB(112, 72, 42));                /* wooden cheeks */
	fill_rect(dc, f.right - 12, f.top, 12, f.bottom - f.top, RGB(112, 72, 42));
	SetBkMode(dc, TRANSPARENT);
	for (k = 0; k < B160_NRAT; k++) rat_p[k] = (double) k / (B160_NRAT - 1);
	for (k = 0; k < 6; k++) tp[k] = grid_frac(&G_B160_THR, thr_v[k]);
	for (k = 0; k < BK_N; k++) {
		b160_knob_c(k, &cx, &cy);
		text(dc, g_bold, RGB(235, 235, 230), cx - 80, f.top + 12, 160, 22, DT_CENTER | DT_VCENTER, title[k]);
		if (k == BK_THR)        b160_draw_knob(dc, k, cx, cy, tp, thr_l, 6);
		else if (k == BK_RATIO) b160_draw_knob(dc, k, cx, cy, rat_p, rat_l, B160_NRAT);
		else                    b160_draw_knob(dc, k, cx, cy, gain_p, gain_l, 7);
	}
	b160_led_rect(&led);
	b160_knob_c(BK_THR, &cx, &cy);
	text(dc, g_tiny, RGB(225, 225, 220), cx - 100, led.top + 7, 66, 14, DT_RIGHT | DT_VCENTER, "BELOW");
	b160_draw_led(dc, cx - 26, led.top + 14, g_b160_ab == 0, RGB(255, 40, 30));
	b160_draw_led(dc, cx + 26, led.top + 14, g_b160_ab == 1, RGB(255, 40, 30));
	text(dc, g_tiny, RGB(225, 225, 220), cx + 36, led.top + 7, 66, 14, DT_LEFT | DT_VCENTER, "ABOVE");
	b160_power_rect(&r);
	text(dc, g_smallbold, RGB(235, 235, 230), r.left - 10, r.top - 20, r.right - r.left + 20, 16, DT_CENTER | DT_VCENTER, "POWER");
	fill_rect(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, on ? RGB(255, 190, 40) : RGB(95, 70, 15));
	DrawEdge(dc, &r, EDGE_SUNKEN, BF_RECT);
	b160_draw_vu(dc);
	b160_vu_rect(&r);
	text(dc, g_bold, RGB(210, 45, 38), r.left, r.bottom + 28, 44, 24, DT_LEFT | DT_VCENTER, "bdx");
	text(dc, g_bold, RGB(245, 245, 240), r.left + 44, r.bottom + 28, 60, 24, DT_LEFT | DT_VCENTER, "160");
	text(dc, g_small, RGB(235, 235, 230), r.left, r.bottom + 52, 200, 16, DT_LEFT | DT_VCENTER, "Compressor/Limiter");
}

/* ---- mouse ---- */
static int g_b160_k;                       /* knob being turned */
static int g_b160_y0;                      /* mouse Y at the start of the drag */
static double g_b160_f0;                   /* pointer position at the start of the drag */

/* Click on a knob (starts a drag) or on POWER (toggles the dynamics); returns 1 when it was used. */
static int b160_click(int x, int y) {
	RECT r;
	POINT p;
	int k, cx, cy;

	p.x = x;
	p.y = y;
	b160_power_rect(&r);
	if (PtInRect(&r, p)) {
		toggle_dyn();
		return 1;
	}
	for (k = 0; k < BK_N; k++) {
		b160_knob_c(k, &cx, &cy);
		if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= (B160_KR + 6) * (B160_KR + 6)) {
			g_drag = DRAG_B160;
			g_b160_k = k;
			g_b160_y0 = y;
			g_b160_f0 = b160_frac(k);
			SetCapture(g_wnd);
			return 1;
		}
	}
	return 0;
}

/* Double-click on OUTPUT GAIN: 0 dB. The other knobs are left to the click (a double-click can start a drag). */
static int b160_dblclick(int x, int y) {
	int cx, cy;

	b160_knob_c(BK_GAIN, &cx, &cy);
	if ((x - cx) * (x - cx) + (y - cy) * (y - cy) > (B160_KR + 6) * (B160_KR + 6)) return 0;
	set_dyp(DY_GAINK, 0.0f);
	wSetTokenFloat(SRC[out_gid(g_out)].dyn_gain, 0.0f);
	return 1;
}

/* Knob drag: 150 pixels of mouse travel = the whole range. The value is sent at the next tick (dy_put). */
static void b160_drag(int y) {
	dy_put(b160_param(g_b160_k), b160_val(g_b160_k, g_b160_f0 + (double) (g_b160_y0 - y) / 150.0));
}

/* Click in the DYN panel: buttons and menus act at once, handles and sliders start a drag. */
static void dyn_click(int x, int y) {
	int what, idx, k;
	RECT on, mdl, ks, kf, kso;
	const Src *o = &SRC[out_gid(g_out)];

	what = dy_hit(x, y, &idx);
	if (dy_b160() && what == DH_NONE && b160_click(x, y)) return; /* knobs and POWER of the faceplate */
	dy_head_rects(&on, &mdl, &ks, &kf, &kso);
	switch (what) {
	case DH_ON:
		toggle_dyn();
		break;
	case DH_MODEL:
		k = popup_pick(DY_MODELS, 32, g_dy_mdl, mdl.left, mdl.bottom);
		if (k >= 0 && k != g_dy_mdl) {
			dy_send_str(o->dyn_mdl, DY_MODELS[k]);
			dy_clear_params(); /* the numbered parameters mean something else with another model */
			set_dy_mdl(k);
			g_dy_reread = 1;
			g_dy_reread_t = GetTickCount() + DY_SETTLE_MS; /* let the console load the model first */
		}
		break;
	case DH_KSRC:
		k = popup_pick(DSC_SRCS, 37, g_dsc_src, ks.left, ks.bottom);
		if (k >= 0) {
			dy_send_str(o->dsc_src, DSC_SRCS[k]);
			set_dsc_src(k);
		}
		break;
	case DH_KFILT:
		k = popup_pick(DSC_TYPES, 5, g_dsc_type, kf.left, kf.bottom);
		if (k >= 0) {
			dy_send_str(o->dsc_type, k == 0 ? "OFF" : DSC_TYPES[k]);
			set_dsc_type(k);
		}
		break;
	case DH_KSOLO:
		dy_toggle_solo();
		break;
	case DH_DET:
		wSetTokenString(dy_tok(4), idx ? "RMS" : "PEAK");
		set_dy_det(idx);
		break;
	case DH_ENVSW:
		dy_send_str(dy_tok(8), idx ? "LOG" : "LIN");
		set_dy_env(idx);
		break;
	case DH_AUTO:
		dy_set_num(dy_tok(9), (float) idx);
		set_dyp(9, (float) idx);
		break;
	case DH_SLIDER:
		g_drag = DRAG_DYS;
		g_dy_slider = idx;
		SetCapture(g_wnd);
		dy_drag(x, y);
		break;
	case DH_THR:
		g_drag = DRAG_DYT;
		SetCapture(g_wnd);
		break;
	case DH_ENV:
		g_drag = DRAG_DYE;
		g_dy_envh = idx;
		SetCapture(g_wnd);
		break;
	default:
		break;
	}
}

/* double-click: gain to 0 dB, mix to 100 % */
static void dyn_dblclick(int x, int y) {
	int what, idx;
	const Src *o = &SRC[out_gid(g_out)];

	what = dy_hit(x, y, &idx);
	if (dy_b160() && what == DH_NONE && b160_dblclick(x, y)) return;
	if (what == DH_SLIDER && idx == DS_GAIN) {
		set_dyp(DY_GAINK, 0.0f);
		wSetTokenFloat(o->dyn_gain, 0.0f);
	} else if (what == DH_SLIDER && idx == DS_MIX) {
		set_dyp(DY_MIXK, 100.0f);
		wSetTokenFloat(o->dyn_mix, 100.0f);
	} else {
		dyn_click(x, y); /* fast double-tap on a button */
	}
}

/* ---- MIXER / OUTPUT EQ / OUTPUT DYN view ----------------------------------- */
static const char *const VIEW_LBL[3] = {"VIEW: MIXER", "VIEW: OUTPUT EQ", "VIEW: OUTPUT DYN"};
static const char *const VIEW_MENU[3] = {"MIXER", "OUTPUT EQ", "OUTPUT DYN"};

/* WM_PAINT: draw into the back buffer for the dirty rectangle only, then copy it to the screen. */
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
	if (g_view == VIEW_MIXER) {
		lx = (X_MARGIN + BANK_W + STRIP_X0 + 4) / 2 - 1; /* between the bank buttons and the first strip */
		if (rect_hits(&pr, lx, STRIP_TOP, 2, STRIP_BOT - STRIP_TOP))
			fill_rect(g_mem, lx, STRIP_TOP, 2, STRIP_BOT - STRIP_TOP, RGB(120, 118, 112));
		for (i = 1; i * GROUP < g_nvis; i++) { /* group dividers */
			int dx = src_x(i * GROUP) - GROUP_GAP / 2 - 1;
			if (rect_hits(&pr, dx, STRIP_TOP, 2, STRIP_BOT - STRIP_TOP))
				fill_rect(g_mem, dx, STRIP_TOP, 2, STRIP_BOT - STRIP_TOP, RGB(120, 118, 112));
		}
	}
	lx = out_x() - OUT_GAP / 2 - 1; /* sources (or EQ) | output */
	if (rect_hits(&pr, lx, STRIP_TOP, 3, STRIP_BOT - STRIP_TOP))
		fill_rect(g_mem, lx, STRIP_TOP, 3, STRIP_BOT - STRIP_TOP, RGB(90, 88, 84));

	if (g_view == VIEW_EQ) {
		draw_eq(g_mem, &pr);
	} else if (g_view == VIEW_DYN) {
		draw_dyn(g_mem, &pr);
	} else {
		for (i = 0; i < g_nvis; i++) {
			int sx = src_x(i);
			if (sx + STRIP_W < pr.left || sx > pr.right) continue;
			draw_source(g_mem, i, &pr);
		}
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

/* Create a font. */
static HFONT mkfont(int px, int weight) {
	return CreateFontA(-px, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
}

/* Main window procedure: creation of the controls, painting, mouse, commands, timer and meter messages. */
static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
	int k;

	switch (msg) {
	case WM_CREATE:
		g_wnd = hwnd;
		g_bg = CreateSolidBrush(C_BG);
		g_br_pan_box = CreateSolidBrush(RGB(30, 30, 34));
		g_br_pan_tri = CreateSolidBrush(RGB(84, 84, 90));
		g_br_pan_val = CreateSolidBrush(RGB(40, 140, 255));
		g_br_pan_val_off = CreateSolidBrush(RGB(125, 132, 145)); /* slider driven by the console (pan link ON / REV) */
		g_pen_pan = CreatePen(PS_SOLID, 1, RGB(12, 12, 14));
		g_pen_curve = CreatePen(PS_SOLID, 2, RGB(255, 150, 20));
		g_pen_curve_off = CreatePen(PS_SOLID, 2, RGB(120, 120, 124));
		g_pen_hdl = CreatePen(PS_SOLID, 2, RGB(240, 240, 245));
		g_pen_dyc = CreatePen(PS_SOLID, 2, RGB(140, 195, 255));
		g_pen_dyc_off = CreatePen(PS_SOLID, 2, RGB(120, 120, 124));
		g_pen_env = CreatePen(PS_SOLID, 2, RGB(150, 150, 156));
		g_pen_envg = CreatePen(PS_SOLID, 3, RGB(40, 225, 90));
		g_pen_ylw = CreatePen(PS_SOLID, 4, RGB(240, 190, 30));
		g_br_envg = CreateSolidBrush(RGB(18, 70, 36));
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
		if (g_lock) EnableWindow(g_outcb, FALSE); /* -l 1: the output cannot be changed: list grayed and inactive */
		g_viewbtn = make("BUTTON", "", BS_OWNERDRAW, X_MARGIN + 450, 12, 160, 28, hwnd, ID_VIEW);
		for (k = 0; k < NBANK; k++)
			g_bankbtn[k] = make("BUTTON", BANKS[k].label, BS_OWNERDRAW, X_MARGIN, bank_y(k), BANK_W,
					H_BANK - 3, hwnd, ID_BANK0 + k);
		update_bank_buttons();
		if (PANEL_VIEW())
			for (k = 0; k < NBANK; k++) ShowWindow(g_bankbtn[k], SW_HIDE);

		g_status = make("STATIC", "Not connected", 0, X_MARGIN, Y_STATUS, 680, H_STATUS, hwnd, ID_STATUS);
		return 0;

	case WM_ERASEBKGND:
		return 1; /* paint() fills the whole dirty area in the back buffer and copies it: no flicker, no double fill */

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
			if (g_drag == DRAG_FDR)       drag_fader((short) HIWORD(lp));
			else if (g_drag == DRAG_KNOB) drag_pan((short) LOWORD(lp));
			else if (g_drag == DRAG_EQH || g_drag == DRAG_EQS) eq_drag((short) LOWORD(lp), (short) HIWORD(lp));
			else                          dy_drag((short) LOWORD(lp), (short) HIWORD(lp));
		}
		return 0;

	case WM_MOUSEWHEEL: {
		POINT pt;
		pt.x = (short) LOWORD(lp);
		pt.y = (short) HIWORD(lp);
		ScreenToClient(hwnd, &pt);
		eq_wheel(pt.x, pt.y, (short) HIWORD(wp));
		return 0;
	}

	case WM_LBUTTONUP:
	case WM_CAPTURECHANGED:
		end_drag();
		return 0;

	case WM_STARTUP: /* connect at start-up (to -i, or to the first console found) */
		do_connect();
		return 0;

	case WM_DRAWITEM: {
		const DRAWITEMSTRUCT *di = (const DRAWITEMSTRUCT *) lp;
		if (di->CtlID == ID_VIEW) {
			int o = PANEL_VIEW();
			button(di->hDC, 0, 0, di->rcItem.right, di->rcItem.bottom, o ? C_SOLO : C_DARK,
					o ? RGB(0, 0, 0) : RGB(255, 255, 255), VIEW_LBL[g_view]);
			return TRUE;
		}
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
		} else if (LOWORD(wp) == ID_VIEW && HIWORD(wp) == BN_CLICKED) {
			set_view(popup_pick(VIEW_MENU, 3, g_view, X_MARGIN + 450, 40)); /* -1: menu dismissed */
			SetFocus(hwnd);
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
		DeleteObject(g_br_pan_box);
		DeleteObject(g_br_pan_tri);
		DeleteObject(g_br_pan_val);
		DeleteObject(g_br_pan_val_off);
		DeleteObject(g_pen_pan);
		DeleteObject(g_pen_curve);
		DeleteObject(g_pen_curve_off);
		DeleteObject(g_pen_hdl);
		DeleteObject(g_pen_dyc);
		DeleteObject(g_pen_dyc_off);
		DeleteObject(g_pen_env);
		DeleteObject(g_pen_envg);
		DeleteObject(g_pen_ylw);
		DeleteObject(g_br_envg);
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
		"Usage: wsends [-i <ip address>] [-s <sources>] [-o <output>] [-l <0/1>] [-v <view>] [-h]\n\n"
		"  -i  IP address of the WING (default: search the network)\n"
		"  -s  sources shown at launch (default: ch1-12):\n"
		"        ch1-8  ch9-16  ch17-24  ch25-32  ch33-40\n"
		"        ch1-12  ch13-24  ch25-36  ch37-40\n"
		"        ch1-16  ch17-32  aux1-8\n"
		"        bus1-8  bus9-16  bus1-16  main1-4\n"
		"  -o  output at launch (default: bus1):\n"
		"        bus1..bus16  mtx1..mtx8  main1..main4\n"
		"  -l  0/1: output user choice unlocked/locked\n"
		"  -v  view at launch: mixer (default), eq (EQ of the output) or dyn (dynamics of the output)";

/* Lower case, without blanks: "CH 1-12" and "ch1-12" compare equal. */
static void norm_name(const char *in, char *out, size_t n) {
	size_t k = 0;
	for (; *in && k + 1 < n; in++) {
		if (*in == ' ' || *in == '_') continue;
		out[k++] = (char) ((*in >= 'A' && *in <= 'Z') ? *in + 32 : *in);
	}
	out[k] = '\0';
}

/* Bank index from a name given on the command line. */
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
	char msg[2048]; /* USAGE (about 700 bytes) + a user string cut to 64 */

	for (k = 1; k < __argc; k++) {
		const char *o = __argv[k], *v;
		char opt;

		if (o[0] != '-' && o[0] != '/') goto bad;
		opt = (char) ((o[1] >= 'A' && o[1] <= 'Z') ? o[1] + 32 : o[1]);
		if (opt == 'h' || opt == '?') {
			MessageBoxA(NULL, USAGE, "wsends", MB_OK | MB_ICONINFORMATION);
			return 0;
		}
		if (opt != 'i' && opt != 's' && opt != 'l' && opt != 'o' && opt != 'v') goto bad;
		if (o[2]) v = o + 2;                        /* -i192.168.1.5 */
		else if (k + 1 < __argc) v = __argv[++k];   /* -i 192.168.1.5 */
		else {
			snprintf(msg, sizeof msg, "Option %.64s needs a value.\n\n%s", o, USAGE);
			MessageBoxA(NULL, msg, "wsends", MB_OK | MB_ICONERROR);
			return 0;
		}
		if (opt == 'i') {
			snprintf(g_opt_ip, sizeof g_opt_ip, "%s", v);
		} else if (opt == 's') {
			if ((b = find_bank(v)) < 0) {
				snprintf(msg, sizeof msg, "Unknown sources \"%.64s\".\n\n%s", v, USAGE);
				MessageBoxA(NULL, msg, "wsends", MB_OK | MB_ICONERROR);
				return 0;
			}
			g_bank = b;
		} else if (opt == 'l') {
			int lk = (*v - '0');
			if (lk != 0 && lk != 1) {
				snprintf(msg, sizeof msg, "Invalid lock: %d\n\n%s", lk, USAGE);
				MessageBoxA(NULL, msg, "wsends", MB_OK | MB_ICONERROR);
				return 0;
			}
			g_lock = lk;
		} else if (opt == 'v') {
			char a[16];
			norm_name(v, a, sizeof a);
			if (strcmp(a, "mixer") == 0)       g_view = VIEW_MIXER;
			else if (strcmp(a, "eq") == 0 || strcmp(a, "output") == 0) g_view = VIEW_EQ;
			else if (strcmp(a, "dyn") == 0)    g_view = VIEW_DYN;
			else {
				snprintf(msg, sizeof msg, "Unknown view \"%.64s\".\n\n%s", v, USAGE);
				MessageBoxA(NULL, msg, "wsends", MB_OK | MB_ICONERROR);
				return 0;
			}
		} else {
			if ((b = find_output(v)) < 0) {
				snprintf(msg, sizeof msg, "Unknown output \"%.64s\".\n\n%s", v, USAGE);
				MessageBoxA(NULL, msg, "wsends", MB_OK | MB_ICONERROR);
				return 0;
			}
			g_out = b;
		}
	}
	return 1;
bad:
	snprintf(msg, sizeof msg, "Unknown argument \"%.64s\".\n\n%s", __argv[k], USAGE);
	MessageBoxA(NULL, msg, "wsends", MB_OK | MB_ICONERROR);
	return 0;
}

/* Program entry: parse options, create window and controls, then run the loop:
 * wait up to 20 ms for messages or events (MsgWaitForMultipleObjectsEx), dispatch, pump_events(). */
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

	FreeConsole();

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
