/*
 * wtap.c
 *
 *  Created on: Dec 6, 2021
 *      Author: Patrick-Gilles Maillot
 *
 *
 * History
 *  ver 0.1: initial release
 *  ver 0.2: Increased event buffer size
 *  ver 0.3: Now supporting delay types: "DEL/REV", "ST-DL", "TAP-DL", "TAPE-DL", "OILCAN", "BBD-DL"
 *  ver 0.4: Fixed Global mode issues
 *  ver 0.5: Added message and delay on connection errors
 *  ver 0.6: Added accepting ctrl-t from keyboard as tap option
 *  ver 0.7: Added -i optional arg at launch time to force IP
 *  ver 0.8: updated to 3.0.5 and new meters
 *  ver 1.0: Added MIDI Clock (Beat) support & lots of cleanup
 *  ver 1.1: Added option to set/force IP from GUI
 *  ver 1.2: Modernized GUI: dark theme, flat rounded owner-drawn buttons, large delay read-out,
 *           toggle buttons showing their state, double-buffered painting, dark title bar.
 *           ctrl-t is now only handled once per key press.
 *  ver 1.3: Startup: no more console flash (build with -mwindows), window is shown once fully built,
 *           connection to WING is attempted after the window is visible.
 *           TAP: taps on mouse-DOWN (not on release) and no longer drops double-click events, so tapping
 *           faster than the system double-click time (500ms) works. Sub-millisecond timer (QPC).
 *           MIDI clock is now handled through PostMessage (no cross-thread GUI calls, no close deadlock).
 *           Message loop drains all pending messages and no longer uses Sleep() (15ms granularity).
 *           wapi communication errors now show a message instead of terminating the program.
 *
 * BUILD NOTE: link with -mwindows (and -lwinmm). Without -mwindows the program is a console application
 * and Windows briefly creates a console window at startup, before the code can hide it.
 */
//
#define MAXEVENTS 1024
//
#include "wtapicon.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <math.h>
#include "../wapi/wapi.h"
#include "../wapi/wext.h"
//
// ---------------------------------------------------------------------------------------
// GUI theme (dark, flat, rounded)
// ---------------------------------------------------------------------------------------
#define CBG		RGB(55, 55, 60)		// window background
#define CCARD	RGB(24, 26, 35)		// "now playing" card
#define CBORD	RGB(44, 47, 62)		// thin borders
#define CIN		RGB(31, 33, 44)		// input fields
#define CTEXT	RGB(255, 255, 255)
#define CMUTED	RGB(200, 200, 220)
#define CACC		RGB(124, 92, 255)	// accent (violet)
#define CACC2	RGB(190, 172, 255)
#define CGREEN	RGB(52, 211, 153)
#define CBTN		RGB(36, 39, 53)		// button idle
#define CGNT		RGB(22, 70, 58)		// tints used for "active" buttons
#define CACT		RGB(52, 44, 104)
//
// Window geometry (client area, pixels)
#define WCW			520
#define WCH			476
#define WSTYLE		(WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN)
//
// Control IDs that need special treatment
#define WID_TAP		3
//
// Private window messages
#define WM_WMIDI	(WM_APP + 1)		// a MIDI beat delta is available (posted by the MIDI callback)
#define WM_WCONNECT	(WM_APP + 2)		// connect to WING once the window is visible
//
// Windows Declarations
LRESULT 		CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
HINSTANCE		hInstance = 0;
HWND 			hwndMain, hwndipaddr, hwndconx, hwnddelslot, hwndprog, hwndTAP, hwndcheck;
HWND 			hwndauto, hwndsens, hwndchnl, hwndbpmvalue, hwndbpm, hwnbpnv, hwndavg, hwndmul, hwndglb;
HWND				hd_InMidiPort;
HWND				hHover = NULL;			// button currently under the mouse
HFONT			fTitle, fSub, fBody, fBtn, fCap, fBig;
HBRUSH			hbrBG, hbrCard, hbrIn;
HDC				hdc;
PAINTSTRUCT		ps;
HBITMAP			hBmp;
MSG				wMsg;
ICONINFO 		WIconInfo;
HICON			WIcon;
WNDPROC			WOrigBtnProc;
int				wTapDown = 0;			// 1 while a mouse press on TAP has already been used as a tap
//
#define MSIZE	64								// MIDI device and other buffer size
//
// MIDI related data
HMIDIIN			MidiInDevice;    				// MIDI device interface for reading MIDI input
MIDIHDR			MidiInHdr = {0};
char				wMidiInBuffer[MSIZE];			// MIDI IN buffer
char				**XInMidiNames;					// List of Midi IN devices (limit 32 chars names)
int				wMidiInNumDevices;				// Number of IN devices
int				wMidiInPort;					// MIDI in port
volatile float	wMidiDelta = 0.;				// Last MIDI beat delta (ms), written by MIDI callback
double			wMidiLast = 0.;					// Time (ms) of the previous MIDI beat
//
// Wing IP & Meter data
int				keep_running = 1;				// mainloop control
int				wConnected = 0;					// Ready flag after connect OK
char				wingip[64] = "";				// Let wapi tell us our IP
int				M_id = 3;						// Meters request ID
int				M_port = 10026;					// Meters UDP port
//
// Application global variables
int				wAveragingFlag = 0;				// When 1, we calculate a delay average on the 5 rolling values
int				wChannelStrip = 0;				// Current Channel Strip for FX
float			wBPMValue = 0.;					// User or MIDI defined BPM
int				wBeatQuantize = 4;				// MIDI BPM divider (1, 2, 3, 4, 5, 6, 7, 8)
int				wQuantizeNoteCounter = 0;
float			wChannelGAteSensitivity = 0.5;	// Gate sensitivity
float			wFxDelayMultiplier = 1.;		// Fx Delay multiplier... 1/4, 1/2, 1, 2, 4
float 			wDelayValue;					// Delta tap value between two consecutive taps
char				WTmpStr[32] = "";				// Temporary string (GUI thread only)
float			wAverageDTimeValuesTable[5];	// Holds average tempo values
int				wAverageDTimeTableIndex = 0;	// Index in table above
//
int				wAutoFlag = 0;					// Automatic mode flag: when ON, tempo is set by ch/sensitivity signal
int				wGlobalTapFlag = 0;				// Global mode flag; When ON, Delay is valid for all models
//
LARGE_INTEGER	wQPCFreq;						// High resolution timer frequency
double			wLastTap = 0.;					// Time (ms) of the previous tap
time_t			now, before = 0;				// Metering Timers
//
unsigned char	mbits[29] = {0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	                            0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                0, 0, 0, 0, 0, 0, 0, 0, 0};
//
//
char*	wWingDelayFXStrings[] = {"DEL/REV", "ST-DL", "TAP-DL", "TAPE-DL", "OILCAN", "BBD-DL"};
int		wWingFxDelayTimeSlot[] = {0, 0, 0, 0, 0, 0};
float	wWingFxDelayMaxTimeValueTable[] = {3000., 3000., 2000., 650., 10., 100.};
int		wWingDelayFXStringsTableSize = sizeof(wWingDelayFXStrings) / sizeof(char*);
//
char* wFXDelayMultiplierTable[] = {"1", "x2", "/2", "x3", "/3", "x4", "/4"};
float xval[] = {1., 2., .5, 3, .333, 4., .25};
int XMULsz = sizeof(wFXDelayMultiplierTable) /sizeof(char*);
int		wMulIndex = 0;				// Current index in the multiplier table
int		wDelayFxSlot;
int		wWingFxIndex = -1; 			//keeps current number/index in wWingFxIndex
float	wWingFxMaxTimeValue = 0.; 	//keeps current time value in wWingFxMaxTimeValue
wtoken	wDelayToken = 0;
wtoken	wFxSlotToken = 0;
wtoken	wGateP1Token = 0;
int		IgnoreDelaySetting= 0;		// Flag to prevent overwriting delay data when in Global mode
int		events;						// number of events (or error code)
wTV		TV[MAXEVENTS];				// we should get less than MAXEVENTS events every 500us
//
//
void 	WAutoTap();
float 	WSetTapValue(float f);
float 	WComputeDelayAverage(float f);
float	WComputeDeltaTime();
int		Wcheckdly(int slot);
int		WchckFX(char* tmpstr);
int 		WFXisDLY(char* buf,  char** d, int dlen);
//
void 	CALLBACK WReceiveMidi(HMIDIIN hMidiIn, UINT uMsg, DWORD_PTR dwInstance, DWORD_PTR dwParam1, DWORD_PTR dwParam2);
int 		WMidiIn_Connect();
int  	WListMidiInDevices();
void		WCloseMidiIn();
//
//
// ---------------------------------------------------------------------------------------
// Timing and tap helpers
// ---------------------------------------------------------------------------------------
//
// Report a failed wapi request. The program keeps running: the caller just skips what it could not get/set.
// Not re-entrant (the message box runs a message loop) and rate-limited, so typing in a field while the
// connection is down does not stack up dialogs.
void WApiError(const char *what) {
	static int busy = 0;
	static DWORD last = 0;
	char s[128];
	if (busy || (last && (GetTickCount() - last) < 2000)) return;
	busy = 1;
	sprintf(s, "Error getting wapi data from WING: %s", what);
	MessageBox(hwndMain, s, "wtap", MB_OK | MB_ICONERROR);
	last = GetTickCount();
	busy = 0;
}
//
// Monotonic, high resolution time in milliseconds (QueryPerformanceCounter). Safe from any thread.
double WNowMs(void) {
	LARGE_INTEGER c;
	if (wQPCFreq.QuadPart == 0) QueryPerformanceFrequency(&wQPCFreq);
	QueryPerformanceCounter(&c);
	return (double) c.QuadPart * 1000.0 / (double) wQPCFreq.QuadPart;
}
//
// A tap can only be used once connected and once a delay effect has been found with "Check"
int WTapReady(void) {
	return (wConnected && (wWingFxIndex >= 0));
}
//
// Send a measured delta to WING and display the resulting delay
void WTapApply(float delta) {
	char s[32];
	wDelayValue = delta;
	sprintf(s, "%.2f", WSetTapValue(delta));
	SetWindowText(hwndprog, (LPSTR) s);
}
//
void WTap(void) {
	if (WTapReady()) WTapApply(WComputeDeltaTime());
}
//
//
// ---------------------------------------------------------------------------------------
// GUI helpers
// ---------------------------------------------------------------------------------------
//
// Dark title bar / caption colours (Windows 10 1809+ / 11). Loaded dynamically: no extra link flags,
// silently ignored on older systems.
void WDarkTitleBar(HWND h) {
	typedef HRESULT (WINAPI *DwmSetFn)(HWND, DWORD, LPCVOID, DWORD);
	HMODULE dwm = LoadLibraryA("dwmapi.dll");
	DwmSetFn fn;
	BOOL on = TRUE;
	COLORREF cap = CBG, txt = CTEXT;
	DWORD corner = 2;						// DWMWCP_ROUND
	if (!dwm) return;
	fn = (DwmSetFn) GetProcAddress(dwm, "DwmSetWindowAttribute");
	if (fn) {
		fn(h, 20, &on, sizeof(on));			// DWMWA_USE_IMMERSIVE_DARK_MODE
		fn(h, 19, &on, sizeof(on));			// same, pre-20H1 builds
		fn(h, 35, &cap, sizeof(cap));		// DWMWA_CAPTION_COLOR
		fn(h, 36, &txt, sizeof(txt));		// DWMWA_TEXT_COLOR
		fn(h, 33, &corner, sizeof(corner));	// DWMWA_WINDOW_CORNER_PREFERENCE
	}
}
//
// Dark visual style for a combobox (Windows 10 1809+; ignored elsewhere)
void WDarkCombo(HWND h) {
	typedef HRESULT (WINAPI *ThemeFn)(HWND, LPCWSTR, LPCWSTR);
	HMODULE ux = LoadLibraryA("uxtheme.dll");
	ThemeFn fn;
	if (!ux) return;
	fn = (ThemeFn) GetProcAddress(ux, "SetWindowTheme");
	if (fn) fn(h, L"DarkMode_CFD", L"ComboBox");
}
//
HFONT WFont(int px, int weight, const char *face) {
	return CreateFontA(-px, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
			CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
}
//
int WClamp255(int v) {
	if (v < 0) return 0;
	if (v > 255) return 255;
	return v;
}
//
COLORREF WAdj(COLORREF c, int d) {
	return RGB(WClamp255(GetRValue(c) + d), WClamp255(GetGValue(c) + d), WClamp255(GetBValue(c) + d));
}
//
void WText(HDC dc, int x, int y, const char *s) {
	TextOutA(dc, x, y, s, (int) strlen(s));
}
//
void WFillRound(HDC dc, int l, int t, int r, int b, int rad, COLORREF fill, COLORREF border) {
	HPEN pen = CreatePen(PS_SOLID, 1, border);
	HBRUSH br = CreateSolidBrush(fill);
	HGDIOBJ op = SelectObject(dc, pen);
	HGDIOBJ ob = SelectObject(dc, br);
	RoundRect(dc, l, t, r, b, rad, rad);
	SelectObject(dc, op);
	SelectObject(dc, ob);
	DeleteObject(pen);
	DeleteObject(br);
}
//
// Owner-draw rendering of every button (double-buffered)
void WDrawButton(const DRAWITEMSTRUCT *d) {
	int id = (int) d->CtlID;
	int w = d->rcItem.right - d->rcItem.left;
	int h = d->rcItem.bottom - d->rcItem.top;
	char txt[64];
	BOOL pressed = (d->itemState & ODS_SELECTED) != 0;
	BOOL hover = (d->hwndItem == hHover);
	COLORREF bg = CBTN, fg = CTEXT, border = CBORD;
	HFONT f = fBtn;
	int rad = 16;
	RECT r;
	HDC m;
	HBITMAP bm;
	HGDIOBJ ob;
	HBRUSH hb;
	//
	GetWindowTextA(d->hwndItem, txt, sizeof(txt));
	switch (id) {
	case 1:			// Connect
		if (wConnected) { bg = CGNT; fg = CGREEN; border = CGREEN; }
		else            { bg = CACC; fg = RGB(255, 255, 255); border = CACC; }
		break;
	case 2:			// Check (shows the detected delay model)
		if (wWingFxIndex >= 0) { bg = CGNT; fg = CGREEN; border = CGREEN; }
		break;
	case WID_TAP:	// TAP
		bg = CACC; fg = RGB(255, 255, 255); border = CACC;
		f = fBig;
		rad = 28;
		break;
	case 4:			// Auto
		if (wAutoFlag) { bg = CACT; fg = CACC2; border = CACC; }
		break;
	case 6:			// Averaging
		if (wAveragingFlag) { bg = CACT; fg = CACC2; border = CACC; }
		break;
	case 7:			// Global
		if (wGlobalTapFlag) { bg = CACT; fg = CACC2; border = CACC; }
		break;
	default:
		break;
	}
	if (pressed) bg = WAdj(bg, -10);
	else if (hover) bg = WAdj(bg, 20);
	//
	m = CreateCompatibleDC(d->hDC);
	bm = CreateCompatibleBitmap(d->hDC, w, h);
	ob = SelectObject(m, bm);
	r.left = 0; r.top = 0; r.right = w; r.bottom = h;
	hb = CreateSolidBrush(CBG);
	FillRect(m, &r, hb);
	DeleteObject(hb);
	WFillRound(m, 0, 0, w, h, rad, bg, border);
	SetBkMode(m, TRANSPARENT);
	SelectObject(m, f);
	SetTextColor(m, fg);
	if (pressed) OffsetRect(&r, 0, 1);
	DrawTextA(m, txt, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
	BitBlt(d->hDC, d->rcItem.left, d->rcItem.top, w, h, m, 0, 0, SRCCOPY);
	SelectObject(m, ob);
	DeleteObject(bm);
	DeleteDC(m);
}
//
// Button subclass: hover tracking, hand cursor, no background erase (no flicker), and the fast TAP path.
//
// Why TAP is handled here and not on BN_CLICKED:
//  - BN_CLICKED is only sent when the mouse button is RELEASED, adding the (variable) press duration
//    between the physical tap and the moment it is measured.
//  - For BS_OWNERDRAW buttons, a second click within the system double-click time (500ms by default)
//    is delivered as WM_LBUTTONDBLCLK -> BN_DOUBLECLICKED, NOT as a click. The old code ignored it, so
//    every other tap faster than 500ms was lost.
LRESULT CALLBACK WBtnProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
	LRESULT r;
	switch (msg) {
	case WM_LBUTTONDBLCLK:
		msg = WM_LBUTTONDOWN;			// a double-click is just two presses for us
		/* fall through */
	case WM_LBUTTONDOWN:
		if (GetDlgCtrlID(h) == WID_TAP) {
			int ready = WTapReady();
			float dl = 0.;
			if (ready) dl = WComputeDeltaTime();		// timestamp as early as possible
			r = CallWindowProc(WOrigBtnProc, h, msg, wp, lp);	// pressed look...
			UpdateWindow(h);										// ...shown immediately
			if (ready) WTapApply(dl);							// then talk to WING
			wTapDown = 1;
			return r;
		}
		break;
	case WM_LBUTTONUP:
		if (GetDlgCtrlID(h) == WID_TAP) {
			r = CallWindowProc(WOrigBtnProc, h, msg, wp, lp);	// BN_CLICKED is sent from in here
			wTapDown = 0;
			return r;
		}
		break;
	case WM_MOUSEMOVE:
		if (hHover != h) {
			TRACKMOUSEEVENT t;
			HWND old = hHover;
			hHover = h;
			t.cbSize = sizeof(t);
			t.dwFlags = TME_LEAVE;
			t.hwndTrack = h;
			t.dwHoverTime = 0;
			TrackMouseEvent(&t);
			InvalidateRect(h, NULL, FALSE);
			if (old) InvalidateRect(old, NULL, FALSE);
		}
		break;
	case WM_MOUSELEAVE:
		if (hHover == h) {
			hHover = NULL;
			InvalidateRect(h, NULL, FALSE);
		}
		break;
	case WM_SETCURSOR:
		SetCursor(LoadCursor(NULL, IDC_HAND));
		return TRUE;
	case WM_ERASEBKGND:
		return 1;
	default:
		break;
	}
	return CallWindowProc(WOrigBtnProc, h, msg, wp, lp);
}
//
HWND WMkBtn(HWND parent, const char *txt, int x, int y, int w, int h, int id) {
	HWND b = CreateWindowA("button", txt, WS_VISIBLE | WS_CHILD | BS_OWNERDRAW,
			x, y, w, h, parent, (HMENU)(INT_PTR) id, NULL, NULL);
	SendMessage(b, WM_SETFONT, (WPARAM) fBtn, TRUE);
	WOrigBtnProc = (WNDPROC) SetWindowLongPtr(b, GWLP_WNDPROC, (LONG_PTR) WBtnProc);
	return b;
}
//
HWND WMkEdit(HWND parent, int x, int y, int w, int h) {
	HWND e = CreateWindowA("edit", NULL, WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
			x, y, w, h, parent, (HMENU) 0, NULL, NULL);
	SendMessage(e, WM_SETFONT, (WPARAM) fBody, TRUE);
	return e;
}
//
HWND WMkStatic(HWND parent, int x, int y, int w, int h, DWORD style, HFONT f) {
	HWND s = CreateWindowA("Static", "", WS_CHILD | WS_VISIBLE | SS_NOPREFIX | SS_ENDELLIPSIS | SS_CENTERIMAGE | style,
			x, y, w, h, parent, (HMENU) 0, NULL, NULL);
	SendMessage(s, WM_SETFONT, (WPARAM) f, TRUE);
	return s;
}
//
// Paint the static parts of the window (header, panels, captions) into an off-screen DC
void WPaintMain(HDC m, const RECT *rc) {
	RECT r = *rc, s;
	HBRUSH hb;
	HDC src;
	HGDIOBJ o;
	//
	hb = CreateSolidBrush(CBG);
	FillRect(m, &r, hb);
	DeleteObject(hb);
	s.left = 0; s.top = 0; s.right = rc->right; s.bottom = 3;
	hb = CreateSolidBrush(CACC);
	FillRect(m, &s, hb);
	DeleteObject(hb);
	//
	// Application icon (109 x 128 source)
	if (hBmp) {
		src = CreateCompatibleDC(m);
		o = SelectObject(src, hBmp);
		SetStretchBltMode(m, HALFTONE);
		SetBrushOrgEx(m, 0, 0, NULL);
		StretchBlt(m, 16, 14, 48, 56, src, 0, 0, 109, 128, SRCCOPY);
		SelectObject(src, o);
		DeleteDC(src);
	}
	SetBkMode(m, TRANSPARENT);
	SelectObject(m, fTitle);
	SetTextColor(m, CTEXT);
	WText(m, 78, 12, "wtap");
	SelectObject(m, fSub);
	SetTextColor(m, CMUTED);
	WText(m, 79, 44, "Tap tempo for WING delay FX - v1.3 - (c)2021-26 Patrick-Gilles Maillot");
	//
	// IP input panel
	WFillRound(m, 16, 84, 384, 122, 14, CIN, CBORD);
	// Delay card
	WFillRound(m, 16, 134, 504, 214, 18, CCARD, CBORD);
	// Input panels
	WFillRound(m, 260, 164, 316, 200, 14, CIN, CBORD);		// FX slot
	WFillRound(m, 16, 334, 112, 372, 14, CIN, CBORD);		// Ch
	WFillRound(m, 122, 334, 272, 372, 14, CIN, CBORD);		// Sens
	WFillRound(m, 16, 382, 166, 420, 14, CIN, CBORD);		// BPM
	//
	// Captions
	SelectObject(m, fCap);
	SetTextColor(m, CMUTED);
	SetTextCharacterExtra(m, 1);
	WText(m, 30, 96, "IP");
	WText(m, 32, 144, "DELAY (MS)");
	WText(m, 260, 144, "FX SLOT");
	WText(m, 30, 346, "CH");
	WText(m, 136, 346, "SENS");
	WText(m, 30, 394, "BPM");
	WText(m, 16, 438, "MIDI IN");
	SetTextCharacterExtra(m, 0);
}
//
// Signature of the program state that changes how buttons look (used to repaint only on change)
int WStateSig(void) {
	return wConnected | (wAutoFlag << 1) | (wAveragingFlag << 2) | (wGlobalTapFlag << 3)
			| ((wWingFxIndex >= 0) << 4);
}
//
//
// Connect to WING. Uses the IP in the edit field (or the one given with -i when the window
// does not exist yet).
void WConnect() {
	if (hwndipaddr) GetWindowText(hwndipaddr, wingip, GetWindowTextLength(hwndipaddr) + 1);
	SetWindowText(hwndconx, "Connecting...");
	UpdateWindow(hwndconx);
	if (wOpen(wingip) != WSUCCESS) {
		MessageBox(hwndMain, "No Wing found", NULL, MB_OK);
		SetWindowText(hwndipaddr, "");
		SetWindowText(hwndconx, "Connect");
		wingip[0] = 0;
		wConnected = 0;
	} else {
		if (wMeterUDPPort(M_port) != WSUCCESS)  {
			MessageBox(hwndMain, "Error on Meter UDP port", NULL, MB_OK);
			SetWindowText(hwndipaddr, "");
			SetWindowText(hwndconx, "Connect");
			wingip[0] = 0;
			wConnected = 0;
		} else {
			SetWindowText(hwndipaddr, wingip);
			SetWindowText(hwndconx, "Disconnect");
			wConnected = 1;
		}
	}
}
//
//
int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, PWSTR lpCmdLine, int nCmdTap)
{
	RECT sz;
	HWND hw;
	// Create application bitmap, taskbar and systray icons, from the "file" in XRRIcon.h
	hBmp = CreateBitmap(109, 128, 1, 32, WTapIcon);
	WIconInfo.fIcon = TRUE;
	WIconInfo.hbmColor = hBmp;
	WIconInfo.hbmMask = CreateBitmap(109, 128, 1, 1, 0);
	// Ensure we have an icon that can be selected, especially for systray
	if ((WIcon = CreateIconIndirect(&WIconInfo)) == 0) WIcon = LoadIcon(NULL, IDI_APPLICATION);
	//
	hbrBG = CreateSolidBrush(CBG);
	hbrCard = CreateSolidBrush(CCARD);
	hbrIn = CreateSolidBrush(CIN);
	//
	WNDCLASSW wc = { 0 };
	wc.lpszClassName = L"wtap";
	wc.hInstance = hInstance;
	wc.hbrBackground = hbrBG;
	wc.lpfnWndProc = WndProc;
	wc.hCursor = LoadCursor(0, IDC_ARROW);
	wc.hIcon = WIcon;
	RegisterClassW(&wc);
	//
	// Create the window hidden, let WM_CREATE build everything, then show it once, fully formed.
	sz.left = 0; sz.top = 0; sz.right = WCW; sz.bottom = WCH;
	AdjustWindowRect(&sz, WSTYLE, FALSE);
	hw = CreateWindowW(wc.lpszClassName, L"wtap - Set Tap tempo for WING Delay FX",
			WSTYLE, 100, 100, sz.right - sz.left, sz.bottom - sz.top, 0, 0, hInstance, 0);
	ShowWindow(hw, SW_SHOWNORMAL);
	UpdateWindow(hw);
	//
	while (keep_running) {
		// Drain every pending message first so input is never queued behind WING polling
		while (PeekMessage(&wMsg, NULL, 0, 0, PM_REMOVE)) {
			if (wMsg.message == WM_QUIT) {
				keep_running = 0;
				break;
			}
			// ctrl-t is used for tap. Can be used from keyboard or shortcut from Streamdeck.
			// Handled as soon as the character message is seen, once per key press (no auto-repeat).
			if (wMsg.message == WM_CHAR && wMsg.wParam == 0x14 && !(wMsg.lParam & 0x40000000)) {
				WTap();
			}
			TranslateMessage(&wMsg);
			DispatchMessage(&wMsg);
		}
		if (!keep_running) break;
		//
		if (wConnected) {
			now = time(NULL);				// maintain meters
			if (now > before + 4) {			// by sending
				wRenewMeters(M_id);			// request every less than
				before = now;				// 5 seconds
			}
			//
			// as we keep communication with WING, consume events
			// but just ignore most of them
			if ((events = wGetParsedEventsTimed(TV, MAXEVENTS, 500)) > (MAXEVENTS - 24)) {
				printf("events: %d\n", events);	fflush(stdout);
			}
			for (int i = 0; i < events; i++) {
				if (TV[i].token == wDelayToken) {
					// Received Delay value adjustment request
					if (IgnoreDelaySetting) {
						IgnoreDelaySetting = 0;
					} else {
						sprintf(WTmpStr, "%.2f", TV[i].d.fdata);
						SetWindowText(hwndprog, WTmpStr);
						// set wDelayValue accordingly (valid for wFxDelayMultiplier == 1.)
						wDelayValue = TV[i].d.fdata;
					}
				} else
				if (TV[i].token  == wFxSlotToken) {
					// Received Delay model change request
					if (TV[i].d.sdata) {
						WchckFX(TV[i].d.sdata);
						free(TV[i].d.sdata);
					}
					if (wGlobalTapFlag) {
						// Ensure the next request for Delay set, coming from WING after the change of model
						// is not overwriting the global setting for delay value
						IgnoreDelaySetting = 1;
					}
				} else
				if (TV[i].token  == wGateP1Token) {
					sprintf(WTmpStr, "%.1f", TV[i].d.fdata);
					SetWindowText(hwndsens, WTmpStr);
				} else {
					if (TV[i].type == S32) {
						if (TV[i].d.sdata) free(TV[i].d.sdata);		// No memory leak
					}
				}
			}
			//
			if (wAutoFlag && wDelayToken) WAutoTap();
			// Should the wapi call ever return immediately (error), do not spin at 100% CPU; wake up on any input.
			if (events < 0) MsgWaitForMultipleObjects(0, NULL, FALSE, 1, QS_ALLINPUT);
		} else {
			// Not connected: sleep until a message arrives (no Sleep(): its granularity is ~15ms)
			MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
		}
	}
	return (int) wMsg.wParam;
}
//
//
LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
int		i;
static int lastSig = -1;
	//
	switch (msg) {
	case WM_CREATE:
		hwndMain = hwnd;
		WDarkTitleBar(hwnd);
		//
		fTitle = WFont(24, 700, "Segoe UI");
		fSub   = WFont(14, 400, "Segoe UI");
		fBody  = WFont(16, 400, "Segoe UI");
		fBtn   = WFont(16, 600, "Segoe UI");
		fCap   = WFont(12, 700, "Segoe UI");
		fBig   = WFont(34, 700, "Segoe UI");
		//
		// Connection row
		hwndipaddr = WMkEdit(hwnd, 50, 93, 324, 20);
		hwndconx = WMkBtn(hwnd, "Connect", 392, 84, 112, 38, 1);
		//
		// Delay card: read-out, FX slot, model check
		hwndprog = WMkStatic(hwnd, 32, 158, 210, 48, SS_LEFT, fBig);
		hwnddelslot = WMkEdit(hwnd, 270, 172, 36, 20);
		hwndcheck = WMkBtn(hwnd, "Check", 324, 164, 164, 36, 2);
		//
		// TAP and its modifiers
		hwndTAP = WMkBtn(hwnd, "TAP", 16, 226, 300, 96, WID_TAP);
		hwndavg = WMkBtn(hwnd, "Avg/5 OFF", 328, 226, 176, 28, 6);
		hwndmul = WMkBtn(hwnd, "Multiplier: 1", 328, 260, 176, 28, 9);
		hwndglb = WMkBtn(hwnd, "Global tap", 328, 294, 176, 28, 7);
		//
		// Auto (gate) row
		hwndchnl = WMkEdit(hwnd, 58, 343, 44, 20);
		hwndsens = WMkEdit(hwnd, 182, 343, 78, 20);
		hwndauto = WMkBtn(hwnd, "Auto OFF", 282, 334, 222, 38, 4);
		//
		// BPM row
		hwndbpmvalue = WMkEdit(hwnd, 68, 391, 86, 20);
		hwndbpm = WMkBtn(hwnd, "Set BPM", 176, 382, 96, 38, 5);
		hwnbpnv = WMkBtn(hwnd, "1/4 Note", 282, 382, 222, 38, 8);
		//
		// MIDI IN
		wMidiInNumDevices = WListMidiInDevices();
		hd_InMidiPort = CreateWindowA("combobox", NULL, CBS_DROPDOWNLIST | WS_CHILD | WS_VISIBLE | WS_VSCROLL,
				90, 432, 414, (wMidiInNumDevices + 1) * 24 + 8, hwnd, (HMENU)0, NULL, NULL);
		SendMessage(hd_InMidiPort, WM_SETFONT, (WPARAM) fBody, TRUE);
		WDarkCombo(hd_InMidiPort);
		// Load dropdown item list
		for (int k = 0; k < wMidiInNumDevices; k++) {
			SendMessage(hd_InMidiPort, CB_ADDSTRING, (WPARAM)0, (LPARAM)XInMidiNames[k]);
		}
		SendMessage(hd_InMidiPort, CB_SETCURSEL, (WPARAM)wMidiInPort, (LPARAM)0);
		//
		SetWindowText(hwndipaddr, (LPSTR)wingip);
		SetWindowText(hwndprog, "FX?");
		lastSig = WStateSig();
		SetTimer(hwnd, 1, 150, NULL);
		// Connect (or search for WING) once the window is visible and painted
		PostMessage(hwnd, WM_WCONNECT, 0, 0);
		break;
		//
	case WM_WCONNECT:
		// Posted messages are served before WM_PAINT: force a full paint first, as WConnect() may block
		RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
		WConnect();
		return 0;
		//
	case WM_WMIDI:
		// A MIDI beat delta was measured by the MIDI callback (on its own thread); use it here
		{
			float d = wMidiDelta;
			if (wConnected && d > 0. && d <= wWingFxMaxTimeValue) {
				WTapApply(d);
				sprintf(WTmpStr, "%d", (int)round(240000. / d / wBeatQuantize));
				SetWindowText(hwndbpmvalue, (LPSTR)WTmpStr);
			}
		}
		return 0;
		//
	case WM_TIMER:
		// Refresh buttons/read-out whose look depends on program state
		{
			int sig = WStateSig();
			if (sig != lastSig) {
				lastSig = sig;
				InvalidateRect(hwndconx, NULL, FALSE);
				InvalidateRect(hwndcheck, NULL, FALSE);
				InvalidateRect(hwndauto, NULL, FALSE);
				InvalidateRect(hwndavg, NULL, FALSE);
				InvalidateRect(hwndglb, NULL, FALSE);
				InvalidateRect(hwndprog, NULL, FALSE);
			}
		}
		return 0;
		//
	case WM_ERASEBKGND:
		return 1;
		//
	case WM_PAINT:
		{
			RECT rc;
			HDC m;
			HBITMAP mb;
			HGDIOBJ old;
			GetClientRect(hwnd, &rc);
			hdc = BeginPaint(hwnd, &ps);
			m = CreateCompatibleDC(hdc);
			mb = CreateCompatibleBitmap(hdc, rc.right, rc.bottom);
			old = SelectObject(m, mb);
			WPaintMain(m, &rc);
			BitBlt(hdc, 0, 0, rc.right, rc.bottom, m, 0, 0, SRCCOPY);
			SelectObject(m, old);
			DeleteObject(mb);
			DeleteDC(m);
			EndPaint(hwnd, &ps);
		}
		return 0;
		//
	case WM_DRAWITEM:
		WDrawButton((const DRAWITEMSTRUCT *) lParam);
		return TRUE;
		//
	case WM_CTLCOLOREDIT:
		SetTextColor((HDC) wParam, CTEXT);
		SetBkColor((HDC) wParam, CIN);
		return (LRESULT) hbrIn;
		//
	case WM_CTLCOLORLISTBOX:
		SetTextColor((HDC) wParam, CTEXT);
		SetBkColor((HDC) wParam, CIN);
		return (LRESULT) hbrIn;
		//
	case WM_CTLCOLORSTATIC:
		if ((HWND) lParam == hd_InMidiPort) {
			SetTextColor((HDC) wParam, CTEXT);
			SetBkColor((HDC) wParam, CIN);
			return (LRESULT) hbrIn;
		}
		SetBkColor((HDC) wParam, CCARD);
		SetTextColor((HDC) wParam, ((HWND) lParam == hwndprog) ? ((wWingFxIndex >= 0) ? CGREEN : CMUTED) : CTEXT);
		return (LRESULT) hbrCard;
		//
	case WM_COMMAND:
		if (HIWORD(wParam) == BN_CLICKED) {	// user action
			switch(LOWORD(wParam)) {
			case 1:
				if (wConnected) {
					wConnected = 0;
					if ((wChannelStrip > 0) && (wChannelStrip < 41)) {
						if (wSetTokenInt(CH_1_GATE_ON + ((wChannelStrip - 1) * (CH_2_GATE - CH_1_GATE)), 0) != WSUCCESS) WApiError("gate off");
					}
					wClose();
					wingip[0] = 0;
					// Back to a clean, disconnected state
					wAutoFlag = 0;
					wWingFxIndex = -1;
					wWingFxMaxTimeValue = 0.;
					wDelayToken = 0;
					SetWindowText(hwndipaddr, "");
					SetWindowText(hwndconx, "Connect");
					SetWindowText(hwndauto, "Auto OFF");
					SetWindowText(hwndcheck, "Check");
					SetWindowText(hwndprog, "FX?");
				} else {
					WConnect();
				}
				break;
			case 2:
				if (wConnected) {
					GetWindowText(hwnddelslot, WTmpStr, GetWindowTextLength(hwnddelslot) + 1);
					sscanf(WTmpStr, "%d", &wDelayFxSlot);
					if (Wcheckdly(wDelayFxSlot) < 0) {
						SetWindowText(hwndprog, "FX?");
					} else {
						if (wGlobalTapFlag) {
							// Set Global delay value
							sprintf(WTmpStr, "%.2f", WSetTapValue(wDelayValue));
							SetWindowText(hwndprog, (LPSTR)WTmpStr);
						} else {
							// Set current delay value
							float f;
							if (wGetTokenFloat(wDelayToken, &f) != WSUCCESS) {
								WApiError("delay value");
							} else {
								sprintf(WTmpStr, "%.2f", f);
								SetWindowText(hwndprog, (LPSTR)WTmpStr);
							}
						}
					}
				}
				break;
			case WID_TAP:
				// Mouse taps are already handled on button press (WBtnProc). Only keyboard
				// activation (space/enter on the focused button) reaches this point with wTapDown == 0.
				if (!wTapDown) WTap();
				break;
			case 4:
				if (wConnected) {
					// Auto/Manual mode; we expect wDelayFxSlot to be set correctly
					wAutoFlag ^= 1;
					SetWindowText(hwndauto, (wAutoFlag?"Auto ON":"Auto OFF"));
					//
					// Set channel related elements
					GetWindowText(hwndchnl, WTmpStr, GetWindowTextLength(hwndchnl) + 1);
					sscanf(WTmpStr, "%d", &wChannelStrip);
					if (wAutoFlag && ((wChannelStrip > 0) && (wChannelStrip < 41))) {
						for (i = 0; i < 29; i++) mbits[i] = 0;
						i = (wChannelStrip - 1) / 8;
						mbits[i] = 1 << (7 - ((wChannelStrip - 1) - i * 8));
						if (wSetMetersRequest(M_id, mbits) != WSUCCESS) { WApiError("meters request"); wAutoFlag = 0; SetWindowText(hwndauto, "Auto OFF"); break; } // channel 1; Meter req ID 3
						//
						before = 0;
						if (wSetTokenString(CH_1_GATE_MDL + ((wChannelStrip - 1) * (CH_2_GATE - CH_1_GATE)), "GATE") != WSUCCESS) { WApiError("gate model"); wAutoFlag = 0; SetWindowText(hwndauto, "Auto OFF"); break; }
						if (wSetTokenInt(CH_1_GATE_ON + ((wChannelStrip - 1) * (CH_2_GATE - CH_1_GATE)), 1) != WSUCCESS) { WApiError("gate on"); wAutoFlag = 0; SetWindowText(hwndauto, "Auto OFF"); break; }
						//
						i = CH_1_GATE_1 + ((wChannelStrip - 1) * (CH_2_GATE - CH_1_GATE));
						if (wWingFxIndex >= 0) {
							GetWindowText(hwndsens, WTmpStr, GetWindowTextLength(hwndsens) + 1);
							sscanf(WTmpStr, "%f", &wChannelGAteSensitivity);
							// Set Channel and sensitivity
							if (wSetTokenFloat(i, wChannelGAteSensitivity) != WSUCCESS) WApiError("gate sensitivity");
						}
						wGateP1Token = i;
					} else {
						if ((wChannelStrip > 0) && (wChannelStrip < 41)) {
							if (wSetTokenInt(CH_1_GATE_ON + ((wChannelStrip - 1) * (CH_2_GATE - CH_1_GATE)), 0) != WSUCCESS) WApiError("gate off");
						}
					}
				}
				break;
			case 5:
				if (wConnected) {
					// direct BPM mode; we expect wDelayFxSlot to be set correctly
					if (wWingFxIndex >= 0) {
						GetWindowText(hwndbpmvalue, WTmpStr, GetWindowTextLength(hwndbpmvalue) + 1);
						sscanf(WTmpStr, "%f", &wBPMValue);
						if (wBPMValue > 0.) {
							wDelayValue = 240000. / wBPMValue / (float)wBeatQuantize;
							sprintf(WTmpStr, "%.2f", WSetTapValue(wDelayValue));
							SetWindowText(hwndprog, WTmpStr);
						}
					}
				}
				break;
			case 6:
				if (wConnected) {
					// averaging functionality...
					wAveragingFlag ^= 1;
					SetWindowText(hwndavg, ((wAveragingFlag)? "Avg/5 ON":"Avg/5 OFF"));
					if (wAveragingFlag) {
						wAverageDTimeTableIndex = 0;			//reset index when setting averaging
						// we use -1. for flagging position a 'unused slot'
						for (i = 0; i < 5; i++) wAverageDTimeValuesTable[i] = -1.0;
					}
				}
				break;
			case 7:
				if (wConnected) {
					wGlobalTapFlag ^= 1;
					// wGlobalTapFlag turns off averaging
					if (wGlobalTapFlag) {
						wAveragingFlag = 0;
						SetWindowText(hwndavg, "Avg/5 OFF");
					}
				}
				break;
			case 8:
				// Loop through note values 1/1... 1/32
				if (wBeatQuantize == 1) {
					wBeatQuantize = 2;
					SetWindowText(hwnbpnv, "1/2 Note");
				} else
				if (wBeatQuantize == 2) {
					wBeatQuantize = 4;
					SetWindowText(hwnbpnv, "1/4 Note");
				} else
				if (wBeatQuantize == 4) {
					wBeatQuantize = 8;
					SetWindowText(hwnbpnv, "1/8 Note");
				} else
				if (wBeatQuantize == 8) {
					wBeatQuantize = 16;
					SetWindowText(hwnbpnv, "1/16 Note");
				} else
				if (wBeatQuantize == 16) {
					wBeatQuantize = 32;
					SetWindowText(hwnbpnv, "1/32 Note");
				} else
				if (wBeatQuantize == 32) {
					wBeatQuantize = 1;
					SetWindowText(hwnbpnv, "1/1 Note");
				}
				if (wConnected) {
					if (wBPMValue > 0.) {
						wDelayValue = 240000. / wBPMValue / (float)wBeatQuantize;
						sprintf(WTmpStr, "%.2f", WSetTapValue(wDelayValue));
						SetWindowText(hwndprog, WTmpStr);
					}
				}
				break;
			case 9:
				// Cycle through the delay multipliers: 1, x2, /2, x3, /3, x4, /4
				wMulIndex = (wMulIndex + 1) % XMULsz;
				wFxDelayMultiplier = xval[wMulIndex];
				sprintf(WTmpStr, "Multiplier: %s", wFXDelayMultiplierTable[wMulIndex]);
				SetWindowText(hwndmul, WTmpStr);
				break;
			default:
				break;
			}
		} else
		if (HIWORD(wParam) == CBN_SELCHANGE) {	// user action
			if ((HWND) lParam == hd_InMidiPort) {
				wMidiInPort = SendMessage(hd_InMidiPort, CB_GETCURSEL,(WPARAM) 0, (LPARAM) 0);
				if (MidiInDevice) WCloseMidiIn();
				if (wMidiInPort > 0) {
					WMidiIn_Connect();
				}
			}
		} else
		if (HIWORD(wParam) == EN_CHANGE) {
			if (wConnected && (HWND) lParam == hwndsens) {
				// Only interested in reading real-time updates to sensitivity
				if ((wChannelStrip > 0)  && (wChannelStrip < 41)) {
					GetWindowText(hwndsens, WTmpStr, GetWindowTextLength(hwndsens) + 1);
					sscanf(WTmpStr, "%f", &wChannelGAteSensitivity);
					if (wSetTokenFloat(CH_1_GATE_1 + ((wChannelStrip - 1) * (CH_2_GATE - CH_1_GATE)), wChannelGAteSensitivity) != WSUCCESS) WApiError("gate sensitivity");
				}
			}
		}
		break;
		//
	case WM_DESTROY:
		KillTimer(hwnd, 1);
		if (MidiInDevice) WCloseMidiIn();
		keep_running = 0;
		PostQuitMessage(0);
		break;
	default:
		break;
	}
	return DefWindowProcW(hwnd, msg, wParam, lParam);
}
//
//
void WAutoTap() {
	union {
		unsigned char	cc[2];
		short			ii;
	} endian;
	unsigned char   buf[MSIZE];		// Meter dada buffer
	//
	// Read meters (if any data) with a short timeout; the loop comes back right away, and a long
	// wait here only delays the handling of GUI messages (taps) when Auto is ON.
	if (wGetMeters(buf, MSIZE, 2000) > 0) {
		endian.cc[0] = buf[5 + 10];
		endian.cc[1] = buf[4 + 10];
		if (endian.ii == 0) {
			wDelayValue = WComputeDeltaTime();
			if (wDelayValue > 60.) {		// minimum resolution set by meters
				sprintf(WTmpStr, "%.2f", WSetTapValue(wDelayValue));
				SetWindowText(hwndprog, WTmpStr);
			}
		}
	}
	return;
}
//
//
// Time elapsed (ms, with sub-millisecond resolution) since the previous call
float WComputeDeltaTime() {
	double t = WNowMs();
	float d = (float)(t - wLastTap);
	wLastTap = t;
	return d;
}
//
//
float WComputeDelayAverage(float f) {
	float ff;
	int i, j;

	wAverageDTimeValuesTable[wAverageDTimeTableIndex] = f;
	if (++wAverageDTimeTableIndex > 4) wAverageDTimeTableIndex = 0;
	ff = 0.0;
	j = 0;
	for (i = 0; i < 5; i++) {
		if (wAverageDTimeValuesTable[i] >= 0.) {
			// can use slot i in average calculation
			ff += wAverageDTimeValuesTable[i];
			j++;
		}
	}
	if (j) ff = ff / j;
	return ff;
}
//
//
float WSetTapValue(float f) {
//
	if (f <= wWingFxMaxTimeValue) {	// Avoid issue with first tap that would set delays to max
		f = f / wWingFxMaxTimeValue * wFxDelayMultiplier;
		if (f < 0.) f = 0.;
		if (f > 1.) f = 1.;
		if (wAveragingFlag) f = WComputeDelayAverage(f);
		f = f * wWingFxMaxTimeValue;
		if (wDelayToken) wSetTokenFloat(wDelayToken, f);
	} else {
		if (wGetTokenFloat(wDelayToken, &f) != WSUCCESS) WApiError("delay value");
	}
	return (f);
}
//
//
int	Wcheckdly(int slot) {
	char tmpstr[32];
	// Check if a delay effect is installed at fx slot slot
	// get model name at slot slot; Returns the index of the delay parameter in the FX
	// The call to wGetTokenString should get clean/accurate data on the model currently
	// loaded as we otherwise consume WING events in the mainloop
	wFxSlotToken = FX_1_MDL + (slot - 1) * (FX_2 - FX_1);
	if (wGetTokenString(wFxSlotToken, tmpstr) != WSUCCESS) {
		WApiError("FX model name");
		return -1;
	}
	return (WchckFX(tmpstr));
}
//
//
// WFXisDLY(): Search if the effect listed in buf[] is a known/supported delay effect
// return -1 if not, or its index in the list of known dly effects otherwise
int WFXisDLY(char* buf,  char** d, int dlen) {
	int i;
	for (i = 0; i < dlen; i++) {
		if (strcmp(buf, d[i]) == 0) return i;
	}
	return -1;
}
//
//
int WchckFX(char* tmpstr) {
	int k = 0;
	if ((k = WFXisDLY(tmpstr, wWingDelayFXStrings, wWingDelayFXStringsTableSize)) >= 0) {
		SetWindowText(hwndcheck, tmpstr);
		wWingFxIndex = wWingFxDelayTimeSlot[k];
		wWingFxMaxTimeValue = wWingFxDelayMaxTimeValueTable[k];
		wDelayToken = FX_1_1 + wWingFxIndex + (wDelayFxSlot - 1) * (FX_2 - FX_1);
		if (wGlobalTapFlag) {
			sprintf(WTmpStr, "%.2f", WSetTapValue(wDelayValue));
			SetWindowText(hwndprog, (LPSTR)WTmpStr);
		} else {
			float f;
			if (wGetTokenFloat(wDelayToken, &f) != WSUCCESS) {
				WApiError("delay value");
			} else {
				sprintf(WTmpStr, "%.2f", f);
				SetWindowText(hwndprog, (LPSTR)WTmpStr);
			}
		}
		if (wChannelStrip && wAutoFlag)
			if (wSetTokenInt(CH_1_GATE_ON + ((wChannelStrip - 1) * (CH_2_GATE - CH_1_GATE)), 0) != WSUCCESS) WApiError("gate off");
		return 0;
	}
	SetWindowText(hwndcheck, "Check");
	wAutoFlag = 0;
	SetWindowText(hwndauto, "Auto OFF");
	if (wChannelStrip)
		if (wSetTokenInt(CH_1_GATE_ON + ((wChannelStrip - 1) * (CH_2_GATE - CH_1_GATE)), 0) != WSUCCESS) WApiError("gate off");
	wWingFxIndex = -1;
	wWingFxMaxTimeValue = 0.;
	wDelayToken = 0;
	return -1;
}
//
//
// MIDI functions
//
// MIDI callback. It runs on a thread owned by the MIDI driver, so it must NOT touch the GUI or call
// wapi: SetWindowText() from here is a cross-thread SendMessage which can deadlock against
// midiInClose()/midiInReset() called from the GUI thread. It only timestamps the beat and posts a message.
void CALLBACK WReceiveMidi(HMIDIIN hMidiIn, UINT uMsg, DWORD_PTR dwInstance, DWORD_PTR dwParam1, DWORD_PTR dwParam2) {
	if (MidiInDevice && uMsg == MIM_DATA && dwParam1 == 0xf8) {
		// we're interested in 0xf8 (MIDI clock) system messages only
		wQuantizeNoteCounter += 1;
		if (wQuantizeNoteCounter >= 96/wBeatQuantize) {
			double t = WNowMs();
			wMidiDelta = (float)(t - wMidiLast);
			wMidiLast = t;
			wQuantizeNoteCounter = 0;
			PostMessage(hwndMain, WM_WMIDI, 0, 0);
		}
	}
	return;
}
//
// MIDI connect. Or disconnect. Try to open and connect the selected MIDI devices
// MIDI in is used to get MTC from DAW
// MIDI out is used to send to DAW the different requests for play, stop, pause, etc.
// returns 0 if not connected, and 1 if connected
int WMidiIn_Connect() {
	int i;
	//
	MidiInDevice = NULL;
	// MIDI in port
	i = wMidiInPort - 1;
	if (midiInOpen(&MidiInDevice, i, (DWORD_PTR) WReceiveMidi, 0, CALLBACK_FUNCTION) != MMSYSERR_NOERROR) {
		MidiInDevice = NULL;
		return 0;
	}
	MidiInHdr.lpData = wMidiInBuffer;
	MidiInHdr.dwBufferLength  = MSIZE;
	if (midiInPrepareHeader(MidiInDevice, &MidiInHdr, sizeof(MidiInHdr)) != MMSYSERR_NOERROR ||
		midiInAddBuffer(MidiInDevice, &MidiInHdr, sizeof(MidiInHdr)) != MMSYSERR_NOERROR) {
		midiInClose(MidiInDevice);
		MidiInDevice = NULL;
		return 0;
	}
	wQuantizeNoteCounter = 0;
	wMidiLast = WNowMs();
	if (midiInStart(MidiInDevice) != MMSYSERR_NOERROR) {
		WCloseMidiIn();
		return 0;
	}
	return 1;
}
//
// WListMidiInDevices(): List available MIDI IN devices
int WListMidiInDevices() {
	int 			i, NumDevs;
	MIDIINCAPS		mic;
	//
	NumDevs = midiInGetNumDevs() + 1;  	// Get the number of MIDI In devices in this computer
	// Go through all of those devices, displaying their names
	XInMidiNames = malloc((NumDevs) * sizeof(char*));
	XInMidiNames[0] = malloc(32);
	strcpy(XInMidiNames[0], "Off");
	for (i = 1; i < NumDevs; i++) {
		XInMidiNames[i] = malloc(32);
		// Get info about the next device
		if (midiInGetDevCaps(i - 1, &mic, sizeof(MIDIINCAPS)) == MMSYSERR_NOERROR) {
			memcpy(XInMidiNames[i], mic.szPname, 31);
			XInMidiNames[i][31] = 0;
		} else {
			strcpy(XInMidiNames[i], "?");		// never leave an entry uninitialized
		}
	}
	return NumDevs;
}
//
// WCloseMidiIn(): closing MIDI IN device
void WCloseMidiIn() {
	//
	if (!MidiInDevice) return;
	midiInStop(MidiInDevice);
	midiInReset(MidiInDevice);
	midiInUnprepareHeader(MidiInDevice, &MidiInHdr, sizeof(MidiInHdr));
	midiInClose(MidiInDevice);
	MidiInDevice = NULL;
	return;
}
//
//
// Help screen. In a GUI-subsystem build (-mwindows) there is no console, so borrow the parent's
// (cmd / PowerShell) or create one; in a console build just un-hide the existing one.
static void WShowHelp(void) {
	int created = 0;
	if (GetConsoleWindow() == NULL) {
		if (AttachConsole(ATTACH_PARENT_PROCESS) || (created = AllocConsole())) {
			freopen("CONOUT$", "w", stdout);
			freopen("CONOUT$", "w", stderr);
		}
	} else {
		ShowWindow(GetConsoleWindow(), SW_SHOW);
	}
	printf("--wtap-- ver 1.3  (c)2021-26 Patrick-Gilles Maillot\n");
	unsigned int ui = wVer();
	printf("Using wapi ver: %i.%i.%i-%i\n", ui >> 24, (ui & 0xff0000) >> 16,
		  (ui & 0xff00) >> 8, ui & 0xff);
	printf("\nusage: wtap [-i <IP>, provide WING IP for the program, not searching for it in network]");
	printf("\n            [-h this screen]\n");
	fflush(stdout);
	if (created) {
		printf("\nPress <Enter> to close\n");
		getchar();
	}
}
//
//
// main program
int main(int argc, char **argv) {
	int	i;
	//
	HINSTANCE hPrevInstance = 0;
	PWSTR pCmdLine = 0;
	int nCmdFile = 0;
	HWND con;

	// Console build only: hide the console as early as possible (a -mwindows build has none, hence no flash)
	if ((con = GetConsoleWindow()) != NULL) ShowWindow(con, SW_HIDE);
	hInstance = GetModuleHandle(NULL);
	wLastTap = WNowMs();				// get precise time (also initializes the timer frequency)
	wMidiLast = wLastTap;
	while ((i = getopt(argc, argv, "i:h")) != -1) {
		switch ((char)i) {
		case 'i':
			strcpy(wingip, optarg);
			break;
		case 'h':	// help
		case '?':	// help
			WShowHelp();
			exit(0);
			break;
		default:
			break;
		}
	}
	//
	// Launch program
	FreeConsole();
	wWinMain(hInstance, hPrevInstance, pCmdLine, nCmdFile);
	wClose();
	return 0;
}
