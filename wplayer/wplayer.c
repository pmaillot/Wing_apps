/*
 * wplayer.c
 *
 *  Created on: May 16, 2021
 *      Author: Patrick-Gilles Maillot
 *      A USB/SDcard music player
 *
 *
 * v 0.1: Initial version
 * v 0.2: Added -s option on command line to autoselect source
 *        Counter, Song name, From/To/Loop added
 * v 0.3: New management of events
 * v 0.4: Got rid of fixed time milliseconds - using WWaitTokenEvent instead
 * v 0.5: Added Recording capability for SD cards, creating New Rec <length in seconds>
 * v 0.6: Corrected a possible memory leak
 * v 0.7: Increased event buffer size
 * v 0.8: Added application icon handling
 * v 1.0: adapted to FW 1.13.4 and beyond
 * v 1.1: adapted to FW 2.9 and beyond
 *        caught a possible core dump when using loop on USB playback
 * v 1.2: added random option for SD cards
 *        better management of SD card session list retrieval, avoiding network fail error
 * v 1.3: Fixed random error on get session position request
 * v 1.4: Tested against FW 3.1.3 and added echo/sync when using console commands
 * v 1.5: Modernized GUI: dark theme, flat rounded owner-drawn buttons with vector icons,
 *        segmented source selector, "now playing" card, mm:ss counter, dark title bar,
 *        double-buffered painting (no more flicker / per-paint font leaks)
 */
//
#define MAXEVENTS 512
//
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
//
#include "../wapi/wapi.h"
#include "../wapi/wext.h"
#include "WRRIcon.h"
//
#define MNUM		10
#define NCHPERNAME	20				// number of characters per session or file name
//
#ifdef __WIN32__
#include <windows.h>
#include <windowsx.h>
#define millisleep(a)	Sleep(a)
#else
#define millisleep(a)	usleep((a)*1000)
typedef unsigned short	boolean;
#endif
//
//
enum {Wnoentry = 0, Wconnect, Wstop, Wplay, Wpause, Wprev, Wnext, Wrandom, Wfrom, Wloop, Wrec};
enum {Wsrc0 = 20, Wsrc1, Wsrc2, Wsrc3};		// segmented source selector buttons (OFF, USB, SD1, SD2)
enum {OFF = 0, USB, SD1, SD2};
enum {WtSTOP = 0, WtPAUSE, WtPLAY, WtREC};
enum {WtPREV = 0, WtNEXT, WtRANDOM};
char* WState[] =		{"Stopped", "Paused", "Playing", "Recording", "Loop ON"};
char* WAction[4][4] = 	{{"STOP", "STOP", "STOP", "STOP"},
						{"STOP", "PAUSE", "PLAY", "STOP"},
						{"STOP", "PPAUSE", "PLAY", "REC"},
						{"STOP", "PPAUSE", "PLAY", "REC"}};
char* WPrevNext[2] = {"PREV", "NEXT"};

//
// program parameters
int		GUI;				// by default, the Windows GUI version is selected
int		keep_running = 1;	// Main loop control
char  	wingip[24] = "";	// string for IP
int		wconnected = 0;		// 1 if connected
//
// Program data
char	rec_name[32];					// New recording name (NewRec + <numb of seconds>)
int		WCurrentSource;					// Current source for music files (init = 0 / OFF)
int		WNewSource;						// New request for music files source
int		WNbUSBListlen;					// Number of titles in USB stick playlist
int		WNbSDSessions;					// Number of sessions in SD1
int		WNbSDSessions;					// Number of sessions in SD2
int		WSessionNumber;					// Current SD card session number (prev and next functions)
int		WTransport = WtSTOP;			// Current transport value: {WtSTOP, WtPAUSE, WtPLAY}
char*	WSessionListNames = NULL;		// List of files as comma separated strings
int		WeTime = 0;						// Elapsed time during play, record etc.
int		WoTime = -1;					// Previous second value of Elapsed time
int		WLoopOn = 0;					// Loop On flag
int		WFrom = 0;						// Start from that point (in seconds)
int		WTo = 0;						// Loop to that point in seconds
wTV		tv[MAXEVENTS];					// Events buffer for waiting operations
//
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
#define CAMBER	RGB(251, 191, 36)
#define CRED		RGB(248, 82, 106)
#define CBTN		RGB(36, 39, 53)		// button idle
#define CGNT		RGB(22, 70, 58)		// tints used for "active" buttons
#define CAMT		RGB(72, 58, 22)
#define CRDT		RGB(78, 28, 40)
#define CACT		RGB(52, 44, 104)
//
// Window geometry (client area, pixels)
#define WCW			420
#define WH_COLLAPSED	182
#define WH_EXPANDED		452
#define WSTYLE		(WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN)
//
//Windows GUI handles
#ifdef __WIN32__
WINBASEAPI HWND WINAPI GetConsoleWindow(void);
LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
//
HINSTANCE		hPrevInstance = 0;
PWSTR			pCmdLine = 0;
int				nCmdFile = 0;
HINSTANCE		hInstance = 0;
HWND			hMain;
HWND			hIP_st, hConnx, hStatus, hName, hValNow, hValFrom, hValTo;
HWND			hSrc[4];
HWND			hStop, hPlay, hPause, hPrev, hNext, hRnd, hFrom, hLoop, hRec;
HWND			hHover = NULL;			// button currently under the mouse
HFONT			fTitle, fSub, fBody, fBtn, fCap, fNow, fCnt;
HBRUSH			hbrBG, hbrCard, hbrIn;
HDC				hdc;
HBITMAP			hBmp;
PAINTSTRUCT		ps;
MSG				wMsg;
HICON			WIcon;
ICONINFO 		WIconInfo;
WNDPROC			WOrigBtnProc;
#endif
//
//
int 		wmainloop(void);
void		WFreeAllocatedSpace(void);
void		WChangeSource(int from, int to);
void		WSetTransportPane(int source);
void		WTransportTrig(int source, int action);
void		WSDPrevNext(int dir, int source, wtoken SessionPos, wtoken OpenSession);
void		WTranspPrevNext(int source, int prevnext);
void		WTranspFrom(int Source, int from);
//
//
#if defined(_WIN32)
//
// ---------------------------------------------------------------------------------------
// GUI helpers
// ---------------------------------------------------------------------------------------
//
// Display a number of seconds as m:ss in the counter field
void WSetCounter(int secs) {
	char s[16];
	if (secs < 0) secs = 0;
	sprintf(s, "%d:%02d", secs / 60, secs % 60);
	SetWindowTextA(hValNow, s);
}
//
// Resize the main window so that its client area is 'h' pixels high
void WSetClientHeight(int h) {
	RECT r;
	r.left = 0; r.top = 0; r.right = WCW; r.bottom = h;
	AdjustWindowRect(&r, WSTYLE, FALSE);
	SetWindowPos(hMain, NULL, 0, 0, r.right - r.left, r.bottom - r.top,
			SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}
//
// Colour of the status text / dot, derived from the status text itself so console-driven
// changes (which only update the text) are reflected too.
COLORREF WStatusColor(void) {
	char b[32];
	if (!hStatus) return CMUTED;
	GetWindowTextA(hStatus, b, sizeof(b));
	if (strcmp(b, WState[2]) == 0) return CGREEN;
	if (strcmp(b, WState[1]) == 0) return CAMBER;
	if (strcmp(b, WState[3]) == 0) return CRED;
	if (strcmp(b, WState[4]) == 0) return CACC2;
	return CMUTED;
}
//
// Dark title bar / caption colours (Windows 10 1809+ / 11). Loaded dynamically: no extra link flags,
// silently ignored on older systems.
void WDarkTitleBar(HWND hwnd) {
	typedef HRESULT (WINAPI *DwmSetFn)(HWND, DWORD, LPCVOID, DWORD);
	HMODULE dwm = LoadLibraryA("dwmapi.dll");
	DwmSetFn fn;
	BOOL on = TRUE;
	COLORREF cap = CBG, txt = CTEXT;
	DWORD corner = 2;			// DWMWCP_ROUND
	if (!dwm) return;
	fn = (DwmSetFn) GetProcAddress(dwm, "DwmSetWindowAttribute");
	if (fn) {
		fn(hwnd, 20, &on, sizeof(on));		// DWMWA_USE_IMMERSIVE_DARK_MODE
		fn(hwnd, 19, &on, sizeof(on));		// same, pre-20H1 builds
		fn(hwnd, 35, &cap, sizeof(cap));	// DWMWA_CAPTION_COLOR
		fn(hwnd, 36, &txt, sizeof(txt));	// DWMWA_TEXT_COLOR
		fn(hwnd, 33, &corner, sizeof(corner));	// DWMWA_WINDOW_CORNER_PREFERENCE
	}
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
	return RGB(WClamp255(GetRValue(c) + d),
			WClamp255(GetGValue(c) + d),
			WClamp255(GetBValue(c) + d));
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
// Vector transport icons, centered on (cx, cy)
#define PT(i, X, Y)	do { p[i].x = (X); p[i].y = (Y); } while (0)
void WDrawGlyph(HDC dc, int id, int cx, int cy, COLORREF c) {
	POINT p[3];
	HBRUSH br = CreateSolidBrush(c);
	HPEN pen = CreatePen(PS_SOLID, 1, c);
	HGDIOBJ ob = SelectObject(dc, br);
	HGDIOBJ op = SelectObject(dc, pen);
	switch (id) {
	case Wplay:
		PT(0, cx - 5, cy - 8); PT(1, cx - 5, cy + 8); PT(2, cx + 9, cy);
		Polygon(dc, p, 3);
		break;
	case Wpause:
		Rectangle(dc, cx - 8, cy - 8, cx - 2, cy + 9);
		Rectangle(dc, cx + 3, cy - 8, cx + 9, cy + 9);
		break;
	case Wstop:
		Rectangle(dc, cx - 7, cy - 7, cx + 8, cy + 8);
		break;
	case Wprev:
		Rectangle(dc, cx - 10, cy - 8, cx - 7, cy + 9);
		PT(0, cx + 9, cy - 8); PT(1, cx + 9, cy + 8); PT(2, cx - 5, cy);
		Polygon(dc, p, 3);
		break;
	case Wnext:
		Rectangle(dc, cx + 7, cy - 8, cx + 10, cy + 9);
		PT(0, cx - 9, cy - 8); PT(1, cx - 9, cy + 8); PT(2, cx + 5, cy);
		Polygon(dc, p, 3);
		break;
	case Wrec:
		Ellipse(dc, cx - 7, cy - 7, cx + 8, cy + 8);
		break;
	default:
		break;
	}
	SelectObject(dc, ob);
	SelectObject(dc, op);
	DeleteObject(br);
	DeleteObject(pen);
}
//
// Owner-draw rendering of every button (double-buffered)
void WDrawButton(const DRAWITEMSTRUCT *d) {
	int id = (int) d->CtlID;
	int w = d->rcItem.right - d->rcItem.left;
	int h = d->rcItem.bottom - d->rcItem.top;
	char txt[48];
	BOOL pressed = (d->itemState & ODS_SELECTED) != 0;
	BOOL hover = (d->hwndItem == hHover);
	COLORREF bg = CBTN, fg = CTEXT, border = CBORD, gl = CTEXT;
	HFONT f = fBtn;
	RECT r;
	HDC m;
	HBITMAP bm;
	HGDIOBJ ob;
	HBRUSH hb;
	//
	GetWindowTextA(d->hwndItem, txt, sizeof(txt));
	switch (id) {
	case Wconnect:
		if (wconnected) { bg = CGNT; fg = CGREEN; border = CGREEN; }
		else            { bg = CACC; fg = RGB(255, 255, 255); border = CACC; }
		break;
	case Wplay:
		gl = CGREEN;
		if (WTransport == WtPLAY && WCurrentSource != OFF) { bg = CGNT; border = CGREEN; }
		break;
	case Wpause:
		if (WTransport == WtPAUSE && WCurrentSource != OFF) { bg = CAMT; gl = CAMBER; border = CAMBER; }
		break;
	case Wrec:
		gl = CRED;
		if (WTransport == WtREC) { bg = CRDT; border = CRED; }
		break;
	case Wloop:
		if (WLoopOn) { bg = CACT; fg = CACC2; border = CACC; }
		break;
	case Wsrc0: case Wsrc1: case Wsrc2: case Wsrc3:
		if (WCurrentSource == id - Wsrc0) { bg = CACC; fg = RGB(255, 255, 255); border = CACC; }
		else fg = CMUTED;
		break;
	default:
		break;
	}
	if (pressed) bg = WAdj(bg, -10);
	else if (hover) bg = WAdj(bg, 14);
	//
	m = CreateCompatibleDC(d->hDC);
	bm = CreateCompatibleBitmap(d->hDC, w, h);
	ob = SelectObject(m, bm);
	r.left = 0; r.top = 0; r.right = w; r.bottom = h;
	hb = CreateSolidBrush(CBG);
	FillRect(m, &r, hb);
	DeleteObject(hb);
	WFillRound(m, 0, 0, w, h, 16, bg, border);
	SetBkMode(m, TRANSPARENT);
	if (id == Wplay || id == Wpause || id == Wstop || id == Wprev || id == Wnext || id == Wrec) {
		WDrawGlyph(m, id, w / 2, h / 2 + (pressed ? 1 : 0), gl);
	} else {
		SelectObject(m, f);
		SetTextColor(m, fg);
		if (pressed) OffsetRect(&r, 0, 1);
		DrawTextA(m, txt, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
	}
	BitBlt(d->hDC, d->rcItem.left, d->rcItem.top, w, h, m, 0, 0, SRCCOPY);
	SelectObject(m, ob);
	DeleteObject(bm);
	DeleteDC(m);
}
//
// Button subclass: hover tracking, hand cursor, no background erase (no flicker)
LRESULT CALLBACK WBtnProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
	switch (msg) {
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
	HWND e = CreateWindowA("Edit", NULL, WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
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
	COLORREF sc;
	//
	hb = CreateSolidBrush(CBG);
	FillRect(m, &r, hb);
	DeleteObject(hb);
	s.left = 0; s.top = 0; s.right = rc->right; s.bottom = 3;
	hb = CreateSolidBrush(CACC);
	FillRect(m, &s, hb);
	DeleteObject(hb);
	//
	// Application icon
	if (hBmp) {
		src = CreateCompatibleDC(m);
		o = SelectObject(src, hBmp);
		SetStretchBltMode(m, HALFTONE);
		SetBrushOrgEx(m, 0, 0, NULL);
		StretchBlt(m, 16, 16, 52, 52, src, 0, 0, 128, 128, SRCCOPY);
		SelectObject(src, o);
		DeleteDC(src);
	}
	SetBkMode(m, TRANSPARENT);
	SelectObject(m, fTitle);
	SetTextColor(m, CTEXT);
	TextOutA(m, 80, 14, "wplayer", 7);
	SelectObject(m, fSub);
	SetTextColor(m, CMUTED);
	TextOutA(m, 81, 44, "Wing USB/SD player  \xB7  v1.5 (c) Patrick-Gilles Maillot", 55);
	//
	// IP input panel
	WFillRound(m, 16, 84, 284, 122, 14, CIN, CBORD);
	SelectObject(m, fCap);
	SetTextColor(m, CMUTED);
	SetTextCharacterExtra(m, 1);
	TextOutA(m, 30, 96, "IP", 2);
	SetTextCharacterExtra(m, 0);
	//
	if (rc->bottom > WH_COLLAPSED + 10) {
		// Now playing card
		WFillRound(m, 16, 182, 404, 278, 18, CCARD, CBORD);
		SelectObject(m, fCap);
		SetTextColor(m, CMUTED);
		SetTextCharacterExtra(m, 1);
		TextOutA(m, 32, 194, "NOW PLAYING", 11);
		TextOutA(m, 300, 194, "TIME", 4);
		SetTextCharacterExtra(m, 0);
		// status dot
		sc = WStatusColor();
		hb = CreateSolidBrush(sc);
		o = SelectObject(m, hb);
		{
			HPEN pen = CreatePen(PS_SOLID, 1, sc);
			HGDIOBJ op = SelectObject(m, pen);
			Ellipse(m, 32, 253, 41, 262);
			SelectObject(m, op);
			DeleteObject(pen);
		}
		SelectObject(m, o);
		DeleteObject(hb);
		// From / Loop-to input panels
		WFillRound(m, 96, 390, 196, 422, 14, CIN, CBORD);
		WFillRound(m, 288, 390, 404, 422, 14, CIN, CBORD);
		SelectObject(m, fSub);
		SetTextColor(m, CMUTED);
		TextOutA(m, 18, 430, "From / Loop positions are in seconds", 36);
	}
}
//
//
// Windows main function and main loop
//
int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, PWSTR lpCmdLine, int nCmdFile) {
	RECT sz;
	//
	hBmp = CreateBitmap(128, 128, 1, 32, WRRIcon);
	WIconInfo.fIcon = TRUE;
	WIconInfo.hbmMask = CreateBitmap(128, 128, 1, 1, 0);
	WIconInfo.hbmColor = hBmp;
	//
	// Ensure we have an icon that can be selected, especially for systray
	if ((WIcon = CreateIconIndirect(&WIconInfo)) == 0) {
		WIcon = LoadIcon(NULL, IDI_APPLICATION);
	}//
	hbrBG = CreateSolidBrush(CBG);
	hbrCard = CreateSolidBrush(CCARD);
	hbrIn = CreateSolidBrush(CIN);
	//
	WNDCLASSW wc = {0};
	wc.lpszClassName = L"wplayer";
	wc.hInstance = hInstance;
	wc.hbrBackground = hbrBG;
	wc.lpfnWndProc = WndProc;
	wc.hCursor = LoadCursor(0, IDC_ARROW);
	wc.hIcon = WIcon;
	RegisterClassW(&wc);
	//
	sz.left = 0; sz.top = 0; sz.right = WCW; sz.bottom = WH_COLLAPSED;
	AdjustWindowRect(&sz, WSTYLE, FALSE);
	CreateWindowW(wc.lpszClassName,
		L"wplayer - Wing USB/SD Player",
		WSTYLE | WS_VISIBLE, 100, 140,
		sz.right - sz.left, sz.bottom - sz.top, 0, 0, hInstance, 0);
	//
	// Main loop
	wmainloop();
	return (int) wMsg.wParam;
}
//
//
// Windows Callbacks
//
LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
	//
	char	str1[64];
	static int lastSig = -1;
	static COLORREF lastCol = 0;
	//
	switch (msg) {
	case WM_CREATE:
		hMain = hwnd;
		WDarkTitleBar(hwnd);
		//
		fTitle = WFont(24, 700, "Segoe UI");
		fSub   = WFont(13, 400, "Segoe UI");
		fBody  = WFont(15, 400, "Segoe UI");
		fBtn   = WFont(14, 600, "Segoe UI");
		fCap   = WFont(11, 700, "Segoe UI");
		fNow   = WFont(18, 600, "Segoe UI");
		fCnt   = WFont(26, 600, "Consolas");
		//
		// Connection row
		hIP_st = WMkEdit(hwnd, 50, 93, 224, 20);
		hConnx = WMkBtn(hwnd, "Connect", 294, 84, 110, 38, Wconnect);
		//
		// Source selector (segmented)
		hSrc[0] = WMkBtn(hwnd, "OFF",  16,  132, 94, 34, Wsrc0);
		hSrc[1] = WMkBtn(hwnd, "USB",  114, 132, 94, 34, Wsrc1);
		hSrc[2] = WMkBtn(hwnd, "SD 1", 212, 132, 94, 34, Wsrc2);
		hSrc[3] = WMkBtn(hwnd, "SD 2", 310, 132, 94, 34, Wsrc3);
		WCurrentSource = OFF;
		//
		// Now playing card
		hName   = WMkStatic(hwnd, 32, 212, 356, 28, SS_LEFT, fNow);
		hStatus = WMkStatic(hwnd, 48, 247, 150, 22, SS_LEFT, fBody);
		hValNow = WMkStatic(hwnd, 270, 243, 120, 30, SS_RIGHT, fCnt);
		//
		// Transport buttons (below the fold until a source is selected)
		hPrev  = WMkBtn(hwnd, "Prev",   16,  292, 58, 46, Wprev);
		hPlay  = WMkBtn(hwnd, "Play",   82,  292, 58, 46, Wplay);
		hPause = WMkBtn(hwnd, "Pause",  148, 292, 58, 46, Wpause);
		hStop  = WMkBtn(hwnd, "Stop",   214, 292, 58, 46, Wstop);
		hNext  = WMkBtn(hwnd, "Next",   280, 292, 58, 46, Wnext);
		hRec   = WMkBtn(hwnd, "Rec",    346, 292, 58, 46, Wrec);
		hRnd   = WMkBtn(hwnd, "Random (SD)", 16, 346, 388, 32, Wrandom);
		//
		// From, to, Loop
		hFrom    = WMkBtn(hwnd, "From", 16,  390, 72, 32, Wfrom);
		hValFrom = WMkEdit(hwnd, 106, 396, 80, 20);
		hLoop    = WMkBtn(hwnd, "Loop", 208, 390, 72, 32, Wloop);
		hValTo   = WMkEdit(hwnd, 298, 396, 96, 20);
		//
		SetWindowText(hName, "No title");
		SetWindowText(hStatus, "Idle");
		WSetCounter(0);
		if (wingip[0]) {
			SetWindowText(hIP_st, wingip);
			SetWindowText(hConnx, "Disconnect");
			SetWindowText(hStatus, "Idle");
			SetWindowText(hName, "");
		}
		SetTimer(hwnd, 1, 150, NULL);
		break;
	//
	case WM_TIMER:
		{
			// Refresh buttons/dot whose look depends on program state
			int sig = WTransport | (WLoopOn << 4) | (WCurrentSource << 8) | (wconnected << 12);
			COLORREF col = WStatusColor();
			if (sig != lastSig) {
				int i;
				lastSig = sig;
				InvalidateRect(hPlay, NULL, FALSE);
				InvalidateRect(hPause, NULL, FALSE);
				InvalidateRect(hRec, NULL, FALSE);
				InvalidateRect(hLoop, NULL, FALSE);
				InvalidateRect(hConnx, NULL, FALSE);
				for (i = 0; i < 4; i++) InvalidateRect(hSrc[i], NULL, FALSE);
			}
			if (col != lastCol) {
				RECT dot;
				lastCol = col;
				dot.left = 28; dot.top = 248; dot.right = 46; dot.bottom = 268;
				InvalidateRect(hwnd, &dot, FALSE);
				InvalidateRect(hStatus, NULL, FALSE);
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
	case WM_CTLCOLORSTATIC:
		SetBkColor((HDC) wParam, CCARD);
		SetTextColor((HDC) wParam, ((HWND) lParam == hStatus) ? WStatusColor() : CTEXT);
		return (LRESULT) hbrCard;
	//
	case WM_COMMAND:
		if (HIWORD(wParam) == BN_CLICKED) {	// user action
			switch (LOWORD(wParam)) {
			case Wsrc0: case Wsrc1: case Wsrc2: case Wsrc3:
				// Source choice
				if (wconnected) {
					WNewSource = LOWORD(wParam) - Wsrc0;
					if (WNewSource != WCurrentSource) {
						WChangeSource(WCurrentSource, WNewSource);
						WCurrentSource = WNewSource;
					}
				} else {
					MessageBox(NULL, "Connect first", "Warning!", MB_ICONWARNING);
				}
				break;
			case Wconnect:
				// Connect to IP address in edit box
				if (wconnected) {
					WTransportTrig(WCurrentSource, WtSTOP);
					WSetTransportPane(OFF);
					WCurrentSource = OFF;
					SetWindowText(hConnx, "Connect");
					SetWindowText(hStatus, "Idle");
					SetWindowText(hValNow, "");
					wClose();
					wingip[0] = 0;
					SetWindowText(hIP_st, wingip);
					wconnected = 0;
				} else {
					GetWindowText(hIP_st, wingip, GetWindowTextLength(hIP_st) + 1);
					if (wOpen(wingip) != WSUCCESS) {
						wingip[0] = 0;
						SetWindowText(hIP_st, wingip);
						MessageBox(NULL, "Invalid IP", "Warning!", MB_ICONWARNING);
						SetWindowText(hConnx, "Connect");
						wconnected = 0;
					} else {
						SetWindowText(hIP_st, wingip);
						SetWindowText(hConnx, "Disconnect");
						SetWindowText(hStatus, "Idle");
						wconnected = 1;
					}
				}
				break;
			case Wstop:
				WTransportTrig(WCurrentSource, WtSTOP);
				break;
			case Wplay:
				if (WTransport != WtREC) WTransportTrig(WCurrentSource, WtPLAY);
				else MessageBox(NULL, "Not authorized while Recording", NULL, MB_ICONERROR);
				break;
			case Wpause:
				if (WTransport != WtREC) WTransportTrig(WCurrentSource, WtPAUSE);
				else MessageBox(NULL, "Not authorized while Recording", NULL, MB_ICONERROR);
				break;
			case Wprev:
				if (WTransport != WtREC) WTranspPrevNext(WCurrentSource, WtPREV);
				else MessageBox(NULL, "Not authorized while Recording", NULL, MB_ICONERROR);
				break;
			case Wnext:
				if (WTransport != WtREC) WTranspPrevNext(WCurrentSource, WtNEXT);
				else MessageBox(NULL, "Not authorized while Recording", NULL, MB_ICONERROR);
				break;
			case Wrandom:
				if (WTransport != WtREC) WTranspPrevNext(WCurrentSource, WtRANDOM);
				else MessageBox(NULL, "Not authorized while Recording", NULL, MB_ICONERROR);
				break;
			case Wfrom:
				if (WTransport != WtREC) {
					GetWindowText(hValFrom, str1, GetWindowTextLength(hValFrom) + 1);
					sscanf(str1, "%i", &WFrom);
					WTranspFrom(WCurrentSource, WFrom);
					WSetCounter(WFrom);
				} else {
					MessageBox(NULL, "Not authorized while Recording", NULL, MB_ICONERROR);
				}
				break;
			case Wloop:
				// Do not enable during Recording
				if (WTransport != WtREC) {
					WLoopOn ^= 1;
					if (WLoopOn) {
						GetWindowText(hValFrom, str1, GetWindowTextLength(hValFrom) + 1);
						sscanf(str1, "%i", &WFrom);
						GetWindowText(hValTo, str1, GetWindowTextLength(hValTo) + 1);
						sscanf(str1, "%i", &WTo);
						if (WTo <= WFrom) {
							MessageBox(NULL, "invalid from / loop values", NULL, MB_ICONERROR);
							WLoopOn = 0;
						} else {
							SetWindowText(hStatus, WState[4]);
						}
					} else {
						SetWindowText(hStatus, WState[WTransport]);
					}
				} else {
					MessageBox(NULL, "Not authorized while Recording", NULL, MB_ICONERROR);
				}
				break;
			case Wrec:
				if (WTransport == WtSTOP) WTransportTrig(WCurrentSource, WtREC);
				else MessageBox(NULL, "Recording is only permitted from a STOP state", NULL, MB_ICONERROR);
				break;
			case Wnoentry:
			default:
				break;
			}
		}
		break;
		//
	case WM_DESTROY:
		// Quit
		KillTimer(hwnd, 1);
		keep_running = 0;
		PostQuitMessage(0);
		break;
	default:
		break;
	}
	return DefWindowProcW(hwnd, msg, wParam, lParam);
}
#endif
//
//
// help file printing for command-line program
void whelp() {
	printf("wplayer - Wing USB/SD Player\n");
	printf("v 1.5 -- [c]2021-26 - Patrick-Gilles Maillot\n");
	printf("Usage: wplayer [-i ipv4 address]\n");
	printf("               [-g [0/1], start in GUI mode [1]]\n");
	printf("               [-s [0/1/2/3], Select source at startup: 0: off, 1:usb, 2: SD1, 3: SD2]\n");
	printf("               [-h] this help");
	return;
}
//
//
// Free allocated space for song list (SD1 and SD2)
void WFreeAllocatedSpace() {
	// Free existing list and start from a Null list
	if (WSessionListNames) free (WSessionListNames);
	WSessionListNames = NULL;
	WNbSDSessions = 0;
	return;
}
//
// WWaitTokenEvent(): wait for specific even in event queue (make
// sure WING is ready before continuing processing)
// Max wait time is set to 200ms in order not to block program
// we loop at a rate of 200us inside these 200ms... should be enough
// to catch up about 100 events
void WWaitTokenEvent(wtoken token) {
	int i, nbevents;
	int wait;
	struct timeval	wtimeout, wtimenow;
	//
	gettimeofday(&wtimeout, NULL);
	wtimeout.tv_usec += 200000;
	if (wtimeout.tv_usec >= 1000000) {
		wtimeout.tv_usec -= 1000000;
		wtimeout.tv_sec += 1;
	}
	wait = 1;
	while(wait) {
		nbevents = wGetParsedEventsTimed(tv, MAXEVENTS, 200);
		for (i = 0; i < nbevents; i++) {
			// we don't really need the data :)
			// Make sure we don't create memory leaks...
			if (tv[i].type == S32) free(tv[i].d.sdata);
			// if we get our token... get out of here
			if (tv[i].token == token) return;
		}
		gettimeofday(&wtimenow, NULL);
		if (timercmp(&wtimenow, &wtimeout, >)) {
			return;
		}
	}
}
//
//
void WgetSessionNames(wtoken NameList) {
	int num = 0;
	int i, k, len, w;
	unsigned char *str = NULL;	// pointer to list of names from $STAT_SNAMELIST
	//
	// Prepare/allocate new space
	if ((WSessionListNames = malloc(24 * WNbSDSessions)) != NULL) {
		if (wGetTokenDef(NameList, &num, &str) != WSUCCESS) {
			if (wGetTokenDef(NameList, &num, &str) != WSUCCESS) {
				MessageBox(NULL, "Communication error - sessions names", NULL, MB_ICONERROR);
				return;
			}
		}
		// parse definition data
		// skip index (2), parent(4), self(4)
		// Node: index.w, len.b, len bytes, len.b, len bytes, flag.w
		// data[flag] for str-enum:  count.w, [itemlen.b, item, longitemlen.b, longitem] * count
		k = 2;
		len = str[k++];
		k += len;
		len = str[k++];
		k += len;
		k += 2;							// Ignore flag.w
		w = str[k] << 8 | str[k+1];		// Get count.w
		k += 2;
		if (w != WNbSDSessions) {
			MessageBox(NULL, "inconsistent number of sessions", NULL, MB_ICONERROR);
			WFreeAllocatedSpace();
			if (str) free(str);
			SetWindowText(hName, "No listing!");
			WSetCounter(0);
		}
		// now parsing: [itemlen.b, item, longitemlen.b, longitem] * w
		for (i = 0; i < w; i++) {
			if (str[k]) {
				len = str[k++];
				strcpy(WSessionListNames + i * 20, (char*)(str + k));
				k+= len;
				len = str[k++];
				k+= len;		// ignore longitem
			} else {
				k+=2;
				strcpy(WSessionListNames + i * 20, "No Name");
			}
		}
		// Done, free str space allocated by GetTokenDef()
		if (str) free(str);

	} else {
		MessageBox(NULL, "Memory alloc error - sessions names", NULL, MB_ICONERROR);
		return;
	}
	SetWindowText(hName, WSessionListNames + (WSessionNumber -1) * 20);
	WSetCounter(0);
}
//
//
// Change of source from 'from' to 'to'. 0 is OFF, 1: USB, 2: SD1, 3 SD2
void WChangeSource(int from, int to) {
	char tmpstr[20];
	unsigned char *WNbUSBSongList;
	int	len;
	//
	// Depending on from and to, take actions
	if (from != OFF) {
		// Stop any potentially running source: USB, SD1, SD2 associated to from
		if (WTransport != WtSTOP) {
			WTransportTrig(from, WtSTOP);
			Sleep(1000);	// and wait for SD to settle if needed...
		}
		// Stop Loop if it was ON
		if (WLoopOn) {
			WLoopOn = 0;
			SetWindowText(hStatus, WState[WTransport]);
		}
	}
	// Starting from a Null list; Open device and get number of files
	// Validate if SD expansion card is present (if needed)
	if ((to == SD1) || (to == SD2)) {
		if (wGetTokenString(CARDS_$TYPE, tmpstr) != WSUCCESS) {
			MessageBox(NULL, "Communication error - cardtype", NULL, MB_ICONERROR);
			return;
		}
		if (strcmp(tmpstr, "WLIVE") != 0) {
			MessageBox(NULL, "WLIVE card not present", NULL, MB_ICONERROR);
			return;
		}
	}
	// Switch to new device (i.e. USB, SD1, or SD2)
	if (to != OFF) {
		WSessionNumber = 1;
		WFreeAllocatedSpace();
		switch(to) {
		case USB:
			// Free allocated space if needed
			// Get number of songs
			if (wGetTokenDef(PLAY_$SONGS, &len, &WNbUSBSongList) != WSUCCESS) {
				MessageBox(NULL, "Communication error - play.$songs", NULL, MB_ICONERROR);
				return;
			}
			//What we get back is [0xdf, len.w, parent.l, hash.l, ]
			// index.w, namelen.b, name, longnamelen.b, longname, flags.w, node
			// The number of songs is listed at index 12 & 13, big endian
			WNbUSBListlen = WNbUSBSongList[12] << 8 | WNbUSBSongList[13];
			if (WNbUSBListlen > 0) {
				// Get current position
				if (wGetTokenInt(PLAY_$ACTIDX, &len) != WSUCCESS) {
					MessageBox(NULL, "Communication error - $actidx", NULL, MB_ICONERROR);
					return;
				}
			} else {
				SetWindowText(hName, "Empty! - No Playlist");
			}
			break;
		case SD1:
			// Get number of sessions
			if (wGetTokenInt(CARDS_WLIVE_1_$STAT_SESSIONS, &WNbSDSessions) != WSUCCESS) {
				MessageBox(NULL, "Communication error - sessions", NULL, MB_ICONERROR);
				return;
			}
			// Set to session 1
			if (wSetTokenInt(CARDS_WLIVE_1_$CTL_OPENSESSION, 1) != WSUCCESS) {
				MessageBox(NULL, "Communication error - sessionpos", NULL, MB_ICONERROR);
				return;
			}
			// Get Session List names
			WgetSessionNames(CARDS_WLIVE_1_$STAT_SNAMELIST);
			break;
		case SD2:
			// Get number of sessions
			if (wGetTokenInt(CARDS_WLIVE_2_$STAT_SESSIONS, &WNbSDSessions) != WSUCCESS) {
				MessageBox(NULL, "Communication error - sessions", NULL, MB_ICONERROR);
				return;
			}
			// Set to session 1
			if (wSetTokenInt(CARDS_WLIVE_2_$CTL_OPENSESSION, 1) != WSUCCESS) {
				MessageBox(NULL, "Communication error - opensession", NULL, MB_ICONERROR);
				return;
			}
			WgetSessionNames(CARDS_WLIVE_2_$STAT_SNAMELIST);
			break;
		default:
			break;
		}
		WTransportTrig(to, WtSTOP);
	} else {
		SetWindowText(hStatus, "Idle");
	}
	// Source activated, enable transport
	WSetTransportPane(to);
	return;
}
//
//
// Set transport options according to source type
// USB stick supports STOP, PLAY, PAUSE, NEXT, PREV, play all, repeat
// SD cards support STOP, PPAUSE, PLAY, playmode
// Maybe add shuffle, loop or jog capabilities to both?
// PREV and Next may be possible for SD too
void WSetTransportPane(int source) {
	if (source == OFF) {
		WSetClientHeight(WH_COLLAPSED);
		SetWindowText(hName, "No title");
		SetWindowText(hStatus, "Idle");

	} else {
		WSetClientHeight(WH_EXPANDED);
	}
	return;
}
//
// Manage clicks on Stop, Pause, Play for all sources
void WTransportTrig(int source, int action) {
	wtoken token[4] = {0, PLAY_$ACTION, CARDS_WLIVE_1_$CTL_CONTROL, CARDS_WLIVE_2_$CTL_CONTROL};
	//
	if (source != OFF) {
		if (action <= WtREC) {
			if (wSetTokenString(token[source], WAction[source][action])!= WSUCCESS) {
				MessageBox(NULL, "Communication error - playaction", NULL, MB_ICONERROR);
				return;
			}
			if (action == WtSTOP) {
				if (WTransport != WtSTOP) {
					if (source == USB) WWaitTokenEvent(PLAY_$ACTSTATE);
					else if (source == SD1) WWaitTokenEvent(CARDS_WLIVE_1_$STAT_STATE);
					else if (source == SD2) WWaitTokenEvent(CARDS_WLIVE_2_$STAT_STATE);
					if (WTransport == WtREC) {
						// we just finalized a new recording: Name that session
						sprintf(rec_name, "NewRec - %is", WeTime);
						// Seems we really have to wait here... at least more than 1000ms.
						Sleep(1500);
						if (source == SD1) {
							WWaitTokenEvent(CARDS_WLIVE_1_$STAT_SDFREE);
							wSetTokenInt(CARDS_WLIVE_1_$CTL_OPENSESSION, 1);
							WWaitTokenEvent(CARDS_WLIVE_1_$CTL_OPENSESSION);
							wSetTokenString(CARDS_WLIVE_1_$CTL_NAMESESSION, rec_name);
							// events $ctl/namesession, $stat/sessionpos, $stat/sessionlenwill be generated
							WWaitTokenEvent(CARDS_WLIVE_1_$STAT_SESSIONLEN);
							WSessionNumber = 1;
							// New session is named. Rebuild local list
							WFreeAllocatedSpace();
							// Get number of sessions
							if (wGetTokenInt(CARDS_WLIVE_1_$STAT_SESSIONS, &WNbSDSessions) != WSUCCESS) {
								MessageBox(NULL, "Communication error - sessions", NULL, MB_ICONERROR);
								return;
							}
							WWaitTokenEvent(CARDS_WLIVE_1_$STAT_SESSIONS);
							// Set session 1 as being selected
							if (wSetTokenInt(CARDS_WLIVE_1_$CTL_OPENSESSION, 1) != WSUCCESS) {
								MessageBox(NULL, "Communication error - sessionpos", NULL, MB_ICONERROR);
								return;
							}
							WWaitTokenEvent(CARDS_WLIVE_1_$CTL_OPENSESSION);
							// Get Session List names
							WgetSessionNames(CARDS_WLIVE_1_$STAT_SNAMELIST);
							if (wSetTokenString(token[source], WAction[source][action])!= WSUCCESS) {
								MessageBox(NULL, "Communication error - playaction", NULL, MB_ICONERROR);
								return;
							}
						} else if (source == SD2) {
							WWaitTokenEvent(CARDS_WLIVE_2_$STAT_SDFREE);
							wSetTokenInt(CARDS_WLIVE_2_$CTL_OPENSESSION, 1);
							WWaitTokenEvent(CARDS_WLIVE_2_$CTL_OPENSESSION);
							wSetTokenString(CARDS_WLIVE_2_$CTL_NAMESESSION, rec_name);
							// events $ctl/namesession, $stat/sessionpos, $stat/sessionlen will be generated
							WWaitTokenEvent(CARDS_WLIVE_2_$STAT_SESSIONLEN);
							WSessionNumber = 1;
							// New session is named. Rebuild local list
							WFreeAllocatedSpace();
							// Get number of sessions
							if (wGetTokenInt(CARDS_WLIVE_2_$STAT_SESSIONS, &WNbSDSessions) != WSUCCESS) {
								MessageBox(NULL, "Communication error - sessions", NULL, MB_ICONERROR);
								return;
							}
							WWaitTokenEvent(CARDS_WLIVE_2_$STAT_SESSIONS);
							// Set session 1 as being selected
							if (wSetTokenInt(CARDS_WLIVE_2_$CTL_OPENSESSION, 1) != WSUCCESS) {
								MessageBox(NULL, "Communication error - sessionpos", NULL, MB_ICONERROR);
								return;
							}
							WWaitTokenEvent(CARDS_WLIVE_2_$CTL_OPENSESSION);
							// Get Session List names
							WgetSessionNames(CARDS_WLIVE_2_$STAT_SNAMELIST);
							if (wSetTokenString(token[source], WAction[source][action])!= WSUCCESS) {
								MessageBox(NULL, "Communication error - playaction", NULL, MB_ICONERROR);
								return;
							}
						}
					}
				}
			} else if (action == WtREC) {
				if (source == USB) {
					MessageBox(NULL, "Record is not implemented for USB", NULL, MB_ICONERROR);
				} else {
					// erase current session name if needed
					SetWindowText(hName, "");
					// Below is if we want a different name structure for new recordings
//					// Get start time for recording
//					struct timeval rec_time;
//					time_t t;
//					struct tm *info;
//					gettimeofday(&rec_time, NULL);
//					t = rec_time.tv_sec;
//					info = localtime(&t);
//					strftime (rec_name, sizeof rec_name, "NewRec %H:%M:%S", info);
				}
			}
			if (action == WtPLAY && source > USB) {
				SetWindowText(hName, WSessionListNames + (WSessionNumber -1) * 20);
// test				wSetTokenString($CTL_USER_USER_1_BU_NAME,WSessionListNames + (WSessionNumber -1) * 20 );
			}
			if (!WLoopOn) SetWindowText(hStatus, WState[action]);
			WTransport = action;
		}
	}
	return;
}
//
// Set SD card (SD1 or SD2 source) to select previous or next (dir) session.
void WSDPrevNext(int dir, int source, wtoken SessionPos, wtoken OpenSession) {
	int OldTransport;
	// If Playing, then stop before changing session
	OldTransport = WTransport;
	if (WTransport != WtSTOP) WTransportTrig(source, WtSTOP);
	// Read session number and set number to previous or next
	if (wGetTokenIntTimed(SessionPos, &WSessionNumber, 100000) != WSUCCESS) {
		if (wGetTokenIntTimed(SessionPos, &WSessionNumber, 100000) != WSUCCESS) {
			MessageBox(NULL, "Communication error - get sessionpos", NULL, MB_ICONERROR);
			return;
		}
	}
	if (dir == WtNEXT) {
		WSessionNumber += 1;
		if (WSessionNumber > WNbSDSessions) WSessionNumber = 1;
	} else
	if (dir == WtPREV){
		WSessionNumber -= 1;
		if (WSessionNumber < 1) WSessionNumber = WNbSDSessions;
	} else
	if (dir == WtRANDOM) {
		WSessionNumber = (rand() % WNbSDSessions) + 1;
	}
	if (wSetTokenInt(OpenSession, WSessionNumber) != WSUCCESS) {
		MessageBox(NULL, "Communication error - set opensession", NULL, MB_ICONERROR);
		return;
	}
	// Display the session name (needed if not in play mode)
	SetWindowText(hName, WSessionListNames + (WSessionNumber -1) * 20);
	if (source == SD1) WWaitTokenEvent(CARDS_WLIVE_1_$CTL_OPENSESSION);
	else               WWaitTokenEvent(CARDS_WLIVE_2_$CTL_OPENSESSION);
	if (OldTransport != WtSTOP) WTransportTrig(source, OldTransport);
	return;
}
//
// Manage transport previous and next for all sources
void WTranspPrevNext(int source, int prevnext) {
	//
	// prevnext: 0: previous, 1: next
	switch(source) {
	case USB:
		if (prevnext != WtRANDOM) {
			if (wSetTokenString(PLAY_$ACTION, WPrevNext[prevnext])!= WSUCCESS) {
				MessageBox(NULL, "Communication error - playaction", NULL, MB_ICONERROR);
				return;
			}
		} else {
			MessageBox(NULL, "Random is not applicable to USB", NULL, MB_ICONERROR);
		}
		break;
	case SD1:
		WSDPrevNext(prevnext, SD1, CARDS_WLIVE_1_$STAT_SESSIONPOS, CARDS_WLIVE_1_$CTL_OPENSESSION);
		break;
	case SD2:
		WSDPrevNext(prevnext, SD2, CARDS_WLIVE_2_$STAT_SESSIONPOS, CARDS_WLIVE_2_$CTL_OPENSESSION);
		break;
	default:
		break;
	}
	return;
}
//
// Manage starting counter for all sources
void WTranspFrom(int Source, int from) {
	int OldTransport;
	//
	OldTransport = WTransport;
	switch(Source) {
	case USB:
		if (WTransport == WtPLAY) {
			WTransportTrig(USB, WtPAUSE);
			WWaitTokenEvent(PLAY_$ACTSTATE);
		}
		if (wSetTokenFloat(PLAY_$POS, (float)(from)) != WSUCCESS) {
			MessageBox(NULL, "Communication error - set playpos", NULL, MB_ICONERROR);
			return;
		}
		if (OldTransport == WtPLAY) WTransportTrig(USB, WtPLAY);
		break;
	case SD1:
		if (WTransport == WtPLAY) {
			WTransportTrig(SD1, WtPAUSE);
			WWaitTokenEvent(CARDS_WLIVE_1_$STAT_STATE);
		}
		if (wSetTokenFloat(CARDS_WLIVE_1_$CTL_STIME, (float)(from) * 1000.) != WSUCCESS) {
			MessageBox(NULL, "Communication error - set statetime", NULL, MB_ICONERROR);
			return;
		}
		if (wSetTokenInt(CARDS_WLIVE_1_$CTL_GOTOMARKER, 101) != WSUCCESS) {
			MessageBox(NULL, "Communication error - set gotomarker", NULL, MB_ICONERROR);
			return;
		}
		WWaitTokenEvent(CARDS_WLIVE_1_$CTL_GOTOMARKER);
		if (OldTransport == WtPLAY) WTransportTrig(SD1, WtPLAY);
		break;
	case SD2:
		if (WTransport == WtPLAY) {
			WTransportTrig(SD2, WtPAUSE);
			WWaitTokenEvent(CARDS_WLIVE_2_$STAT_STATE);
		}
		if (wSetTokenFloat(CARDS_WLIVE_2_$CTL_STIME, (float)(from) * 1000.) != WSUCCESS) {
			MessageBox(NULL, "Communication error - set statetime", NULL, MB_ICONERROR);
			return;
		}
		if (wSetTokenInt(CARDS_WLIVE_2_$CTL_GOTOMARKER, 101) != WSUCCESS) {
			MessageBox(NULL, "Communication error - set gotomarker", NULL, MB_ICONERROR);
			return;
		}
		WWaitTokenEvent(CARDS_WLIVE_2_$CTL_GOTOMARKER);
		if (OldTransport == WtPLAY) WTransportTrig(SD2, WtPLAY);
		break;
	default:
		break;
	}
}
//
//
// The mainloop routine used in both command line mode and Windows GUI mode after Windows events
// have been taken care of. The 'keep_running' flag (vs. a simple '1') is important as it ensure the
// Windows mainloop thread correctly dies when keep_running is set to 0, avoiding a hanging process.
// Detect WING events and act upon them
int wmainloop() {
	int 	nbEvents;

	//
	while(keep_running) {
		if (GUI) {
			if(PeekMessage(&wMsg, NULL, 0, 0, PM_REMOVE)) {
				TranslateMessage(&wMsg);
				DispatchMessage(&wMsg);
			}
		}
		if (wconnected) {
			// the calls to wKeepAlive() help keeping the resource cost to minimal, around 0 to 0.1% of CPU
			// vs. 33%CPU if we directly loop on wGetVoidPTokenTimed().
			if (wKeepAlive() < WZERO) {		// maintain communication
				printf ("error KeepAlive\n");
				fflush(stdout);
			}
			// check events with a 500us timeout
			if ((nbEvents = wGetParsedEventsTimed(tv, MAXEVENTS, 500)) > 0) {
				if (nbEvents > MAXEVENTS) {
					nbEvents = MAXEVENTS;
					MessageBox(NULL, "Events overflow!", NULL, MB_ICONWARNING);
				}
				for (int l = 0; l < nbEvents; l++) {
					if (tv[l].token == PLAY_$POS || tv[l].token == CARDS_WLIVE_1_$STAT_ETIME || tv[l].token == CARDS_WLIVE_2_$STAT_ETIME) {
						if (tv[l].token == PLAY_$POS) WeTime = (int) (tv[l].d.fdata);
						else                          WeTime = (int) (tv[l].d.fdata / 1000);
						if (WLoopOn) {
							if (WTo < WeTime) {
								WTranspFrom(WCurrentSource, WFrom);
								millisleep(10);
								WeTime = WFrom;
							}
						}
						if (WeTime != WoTime) {
							WSetCounter(WeTime);
							WoTime = WeTime;
						}
					// !!! The use of if() else() is important here as some of the functions called in the if()
					// part may have removed/killed the contents of the tv[] array; therefore making the rest
					// of the tests irrelevant, especially the memory leak test at the end of the else() part
					// where the free() statement would cause a core dump.
					} else {
						if (tv[l].token == PLAY_$SONG) {
							// Display the name respective of the value of play/$song
							SetWindowText(hName, tv[l].d.sdata);
						} else
						if ((tv[l].token == CARDS_WLIVE_1_$STAT_SESSIONPOS) || (tv[l].token == CARDS_WLIVE_2_$STAT_SESSIONPOS)) {
							WSessionNumber = tv[l].d.idata;
							SetWindowText(hName, WSessionListNames + (tv[l].d.idata -1) * 20);
						} else
						if (tv[l].token == CARDS_WLIVE_1_$STAT_STATE || tv[l].token == CARDS_WLIVE_2_$STAT_STATE) {
							if (strcmp(tv[l].d.sdata, "STOP") == 0) {
								SetWindowText(hStatus, WState[0]);
							}
						} else
						// Update app state changes coming from console actions; We're only interested in what corresponds to
						// the current player source (USB, card 1 or card 2)
						if (WCurrentSource == USB) {
							if (tv[l].token == PLAY_$ACTSTATE) {
								if (strcmp(tv[l].d.sdata, "STOP") == 0) {
									if (!WLoopOn) SetWindowText(hStatus, WState[0]);
								} else
								if (strcmp(tv[l].d.sdata, "PAUSE") == 0) {
									if (!WLoopOn) SetWindowText(hStatus, WState[1]);
								} else
								if (strcmp(tv[l].d.sdata, "PLAY") == 0) {
									if (!WLoopOn) SetWindowText(hStatus, WState[2]);
								}
							}
						} else if (WCurrentSource == SD1) {
							if (tv[l].token == CARDS_WLIVE_1_$STAT_STATE) {
								if (strcmp(tv[l].d.sdata, "STOP") == 0) {
									if (!WLoopOn) SetWindowText(hStatus, WState[0]);
								} else
								if (strcmp(tv[l].d.sdata, "PPAUSE") == 0) {
									if (!WLoopOn) SetWindowText(hStatus, WState[1]);
								} else
								if (strcmp(tv[l].d.sdata, "PLAY") == 0) {
									if (!WLoopOn) SetWindowText(hStatus, WState[2]);
								}
							}
						} else if (WCurrentSource == SD2) {
							if (tv[l].token == CARDS_WLIVE_2_$STAT_STATE) {
								if (strcmp(tv[l].d.sdata, "STOP") == 0) {
									if (!WLoopOn) SetWindowText(hStatus, WState[0]);
								} else
								if (strcmp(tv[l].d.sdata, "PPAUSE") == 0) {
									if (!WLoopOn) SetWindowText(hStatus, WState[1]);
								} else
								if (strcmp(tv[l].d.sdata, "PLAY") == 0) {
									if (!WLoopOn) SetWindowText(hStatus, WState[2]);
								}
							}
						}
						// Avoid memory leaks
						if (tv[l].type == S32) free(tv[l].d.sdata);
					}
				}
			}
		} else {
			millisleep(25);
		}
	}
	return(0);
}
//
//
int main(int argc, char **argv) {
	int		i;
	//
	// set defaults
	GUI = 1;
	srand(time(NULL));
	//
	// any arguments passed?
	while ((i = getopt(argc, argv, "g:i:d:u:s:h")) != -1) {
		switch ((char)i) {
		case 'g':
			sscanf(optarg, "%i", &GUI);
			break;
		case 'i':
			strcpy(wingip, optarg );
			break;
		case 'd':
			break;
		case 'u':
			break;
		case 's':
			sscanf(optarg, "%i", &WNewSource);
			if (WNewSource < OFF) WNewSource = OFF;
			if (WNewSource > SD2) WNewSource = SD2;
			WChangeSource(WCurrentSource, WNewSource);
			WCurrentSource = WNewSource;
			break;
		default:
		case 'h':
			whelp();
			return(0);
			break;
		}
	}
	//
	// we don't know the IP of our console...
	if (wOpen(wingip) != WSUCCESS) {
		printf("WING not found at IP: %s\n", wingip);
		wconnected = 0;
//		exit(1);
	} else {
		printf("WING found at IP: %s\n", wingip);
		unsigned int ui = wVer();
		printf("Using wapi ver: %i.%i.%i-%i\n", ui >> 24, (ui & 0xff0000) >> 16, (ui & 0xff00) >> 8, ui & 0xff);
		wconnected = 1;
	}
	//
	if (GUI) {
#ifdef __WIN32__
		ShowWindow(GetConsoleWindow(), SW_HIDE); // Hide console window
		// Single instance run test
		// Ensure single instance running
		CreateMutex (0, 0, "SomeUniqueWINGPlayerName");
		if (GetLastError() == ERROR_ALREADY_EXISTS) {
			// app possibly already running
			ShowWindow(GetConsoleWindow(), SW_SHOW); // show console window
			printf("It seems another instance of wplayer is already running\n");
			printf("press <Enter> to exit\n");
			getc(stdin);
			return -1;
		}
		wWinMain(hInstance, hPrevInstance, pCmdLine, nCmdFile);
#else
		printf("GUI mode not supported outside of Windows\n");
#endif
		return 0;
	}
	//
	wmainloop();
	// Free allocated space if needed
	WFreeAllocatedSpace();
	return 0;
}
