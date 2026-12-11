/*
 *
 *  wautorec_gui.c
 *  (c) 2026 Patrick-Gilles Maillot
 *  Windows GUI Version
 *
 *  A watchdog to automatically start SD1/SD2 recording sessions based on an event from
 *  Wing: Audio level above a threshold, Change in Main Mutes, etc.
 *
 *  GUI by: Claude (Anthropic) - 2026 (further modifications and debugging needed)
 *
 *  Compile with:
 *    gcc wautorec_gui.c -o wautorec_gui.exe -mwindows -lws2_32 -lcomctl32 \
 *        -lgdi32 -luser32 -I../wapi ../wapi/wapi.c ../wapi/wext.c -lpthread
 *
 *  ver. 0.01: Initial release
 *       0.02: added User mute/fader/meter triggers by reading an optional .txt file
 *       0.03: added SD1/SD2 state update on console feedback and program startup
 *             added DAW as a possible recording destination. The command to record/stop recording
 *               is sent from the WING, not from the program.
 *       0.04: set U4 for button triggers on Compact, still using layer 14 for other (rack and std types)
 *       0.05: changed DAW triggers to use push rather than toggle.
 *             added taking console CC button actions into account in GUI (see MButton[])
 *       0.06: added time-based triggers
 *       1.00: updated old MIDI controls to newer ones (see usbmidicc)
 */
#ifdef __WIN32__
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <richedit.h>
#include "wautorec_icon.h"
#else
#endif
//
#include "../wapi/wapi.h"
#include "../wapi/wext.h"
//
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
//
// CONSTANTS & IDs
#define MAXEVENTS		512
#define MAXLEN			1920
#define MTIMEOUT			10000
#define WTIMEOUT			100000
#define KSIZE			128
#define LOG_MAXLINES		500
#define INVALID			1000000
//
// Control IDs
enum {ID_WING_IP = 100, ID_BTN_CONNECT, ID_BTN_DISCONNECT, ID_CHK_SD1,
	ID_CHK_SD2, ID_CHK_DAW, ID_BTN_REC_ON, ID_BTN_REC_OFF, ID_BTN_MARKER, ID_STTIME1, ID_SPTIME1,
	ID_STTIME2, ID_SPTIME2, ID_CHK_TIME1, ID_CHK_TIME2,
	ID_CHK_MUTE1, ID_CHK_MUTE2, ID_CHK_MUTE3, ID_CHK_MUTE4, ID_CHK_MUTEU, ID_CHK_FADER1, ID_CHK_FADER2,
	ID_CHK_FADER3, ID_CHK_FADER4, ID_CHK_FADERU, ID_CHK_METER1, ID_CHK_METER2, ID_CHK_METER3,
	ID_CHK_METER4, ID_CHK_METERU, ID_FADER_THRESH, ID_SPIN_FADER, ID_COMBO_METER, ID_METER_THRESH,
	ID_SPIN_METER, ID_DELAY_SPIN, ID_DELAY_EDIT, ID_CHK_VERBOSE, ID_LOG,
	ID_BTN_CLEAR_LOG, ID_TIMER_MAIN, ID_LED_CONNECT, ID_LED_SD1, ID_LED_SD2, ID_LED_DAW};
//
// Status LED states
enum {LED_OFF = 0, LED_RED, LED_YELLOW, LED_GREEN};
#define LED_1		1
#define LED_2		2
#define LED_D		4
#define LED_ALL		0xF
//
// Window dimensions
#define WIN_W   530
#define WIN_H   630
//
// Colors - Dark Pro Audio Theme
#define CLR_BG			RGB(28,  32,   40)	// near-black blue-grey background
#define CLR_PANEL		RGB(36,  42,   54)	// panel / card background
#define CLR_BORDER		RGB(55,  65,   81)	// subtle border
#define CLR_ACCENT		RGB(251, 191,  36)	// amber accent
#define CLR_ACCENT2		RGB(52,  211, 153)	// emerald green for recording
#define CLR_DANGER		RGB(239,  68,  68)	// red
#define CLR_TEXT			RGB(229, 231, 235)	// light text
#define CLR_HEADER		RGB(17,   24,  39)	// darkest - header bar
#define CLR_LED_OFF		CLR_BORDER
#define CLR_LED_RED		CLR_DANGER
#define CLR_LED_YELLOW	CLR_ACCENT
#define CLR_LED_GREEN	CLR_ACCENT2
//
// GLOBAL APPLICATION STATE
wTV TV[MAXEVENTS];
//
char wingip[24] = "";
char StTime1[32] = "";
char SpTime1[32] = "";
char StTime2[32] = "";
char SpTime2[32] = "";
char ConsoleModel[64];
int ConsoleCompact = 0;
int M_id = 3;
int M_port;
unsigned char mBuf[MAXLEN];
int mLen = 0;
int verbose = 0;
int Mainloop = 0; // 0 = not running
time_t MeterTime;
time_t RenewMeterTime = 0;
time_t RecMeterStopTime;
struct tm *local_time;
int S1 = 0;
int S2 = 0;
time_t S1Start, S1Stop = -1;
time_t S2Start, S2Stop = -1;
//
int RecordSD1 = 1;
int RecordSD2 = 0;
int RecordDAW = 0;
int RecSD1On = 0;
int RecSD2On = 0;
int RecDAWOn = 0;
int CheckRecDelay = 2;
//
int MainMute[5] = {1, 0, 0, 0, 0};
int MainFader[5] = {0, 0, 0, 0, 0};
float FaderThreshold = -80.0f;
float OldMainFader[5];
//
int MeterThreshold = -9;
int MeterCvrt;
int RecMeterOn = 0;
//
int UserMeterIndex[5] = {8, 8, 8, 8, 8};		// meter index position where to read 4 words for L/R meters
int UserMbitsByte = 0;						// User meter index Byte in mbits to set User metering
unsigned char UserMbit = 0x40;				// which bit in UserMbitsByte to OR with default mbits array
//
unsigned char mbits[30] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
//
wtoken MMute[] = {Unknown, MAIN_1_MUTE, MAIN_2_MUTE, MAIN_3_MUTE, MAIN_4_MUTE, INVALID};
wtoken MFader[] = {Unknown, MAIN_1_FDR, MAIN_2_FDR, MAIN_3_FDR, MAIN_4_FDR, INVALID};
wtoken MButton[] = {Unknown, $CTL_USER_14_1_BU_3, $CTL_USER_14_2_BU_3, $CTL_USER_14_3_BU_3,
							 $CTL_USER_U4_1_BU_3, $CTL_USER_U4_2_BU_3, $CTL_USER_U4_3_BU_3};
//
// THREADING
pthread_t mThread;
pthread_mutex_t mMutex = PTHREAD_MUTEX_INITIALIZER;
int mBytes;
unsigned char mBuffer[MAXLEN];
//
pthread_t mainThread;
pthread_mutex_t logMutex = PTHREAD_MUTEX_INITIALIZER;
//
// GUI STATE
HICON			WIcon;
ICONINFO 		WIconInfo;
HWND hWnd;
HWND hLog;
HWND hWingIP, hStartTime1, hStartTime2, hStopTime1, hStopTime2;
HWND hBtnConnect, hBtnDisconnect;
HWND hChkSD1, hChkSD2, hChkDAW;
HWND hBtnRecOn, hBtnRecOff, hBtnMarker;
HWND hChkMute[5], hChkFader[5], hChkMeter[5], hChkTime[2];
HWND hFaderThresh, hSpinFader;
HWND hMeterThresh, hSpinMeter;
HWND hDelayEdit, hSpinDelay;
HWND hChkVerbose;
HWND hLedSD1, hLedSD2, hLedDAW;
HWND hStatusBar;
//
// LED owner-draw windows
HWND hLedConnect; // connection status
HWND hLedRec1; // SD1 recording
HWND hLedRec2; // SD2 recording
HWND hLedRecD; // DAW recording
//
int ledConnectState = LED_OFF;
int ledRec1State = LED_OFF;
int ledRec2State = LED_OFF;
int ledRecDState = LED_OFF;
//
HFONT hFontUI;
HFONT hFontMono;
HFONT hFontBold;
HFONT hFontTitle;
//
HBRUSH hBrBg;
HBRUSH hBrPanel;
HBRUSH hBrHeader;
//
BOOL isConnected = FALSE;
//
// Pending log lines from worker threads
#define LOG_QUEUE_SIZE 64
char logQueue[LOG_QUEUE_SIZE][256];
int logQHead = 0, logQTail = 0;
CRITICAL_SECTION logCS;
//
extern wtoken wGetTokenFromName(char* str);
//
// HELPERS - original logic functions
//
int TokExists(wtoken tok, wtoken *array, int arraymax) {
// if the array is not ordered low to high, or if the size of the array is low enough
// use the for() approach, otherwise use the binary devide approach
	for (int i = 1; i < arraymax; i++) {
		if (tok == array[i]) return i;
	}
	return 0;
//	int first = 1, last = arraymax - 1;
//	while (first <= last) {
//		int middle = (first + last) / 2;
//		if (array[middle] == tok) return middle;
//		if (array[middle] < tok)  first = middle + 1;
//		else                      last = middle - 1;
//	}
//	return 0;
}
//
int metercvrt(int in) {
	if (in >= 0) return 0;
	if (in >= -1536) return (int)((float) in * 24.f / 1536.f);
	if (in >= -4608) return (int)(((float) in + 1536.f) * 36.f / 3072.f) - 24;
	if (in >= -9216) return (int)(((float) in + 4608.f) * 36.f / 4608.f) - 60;
	return (int)(((float) in + 9216.f) * 31.f / 23552.f) - 96;
}
//
// THREAD-SAFE LOGGING
//
void GUI_Log(const char *fmt, ...) {
	char buf[256];
	if (verbose) {
		va_list ap;
		va_start(ap, fmt);
		vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
		va_end(ap);
		EnterCriticalSection(&logCS);
		strcpy(logQueue[logQTail], buf);
		logQTail = (logQTail + 1) % LOG_QUEUE_SIZE;
		LeaveCriticalSection(&logCS);
		// Signal main thread to flush log
		PostMessage(hWnd, WM_USER + 1, 0, 0);
	}
}
//
//
void FlushLogQueue(void) {
	EnterCriticalSection(&logCS);
	while (logQHead != logQTail) {
		char *line = logQueue[logQHead];
		logQHead = (logQHead + 1) % LOG_QUEUE_SIZE;
		// Append to rich edit log with timestamp
		char ts[32];
		time_t now = time(NULL);
		struct tm *tm_ = localtime(&now);
		strftime(ts, sizeof(ts), "[%H:%M:%S] ", tm_);
		// Append timestamp
		int len = GetWindowTextLength(hLog);
		SendMessage(hLog, EM_SETSEL, len, len);
		SendMessage(hLog, EM_REPLACESEL, FALSE, (LPARAM) ts);
		// Append message
		len = GetWindowTextLength(hLog);
		SendMessage(hLog, EM_SETSEL, len, len);
		char lineln[300];
		snprintf(lineln, sizeof(lineln), "%s\r\n", line);
		SendMessage(hLog, EM_REPLACESEL, FALSE, (LPARAM) lineln);
		// Limit lines
		int lineCount = SendMessage(hLog, EM_GETLINECOUNT, 0, 0);
		if (lineCount > LOG_MAXLINES) {
			int firstLine = SendMessage(hLog, EM_LINEINDEX, 0, 0);
			int secondLine = SendMessage(hLog, EM_LINEINDEX, 1, 0);
			SendMessage(hLog, EM_SETSEL, firstLine, secondLine);
			SendMessage(hLog, EM_REPLACESEL, FALSE, (LPARAM) "");
		}

		// Scroll to end
		SendMessage(hLog, EM_SCROLLCARET, 0, 0);
	}
	LeaveCriticalSection(&logCS);
}
//
// RECORDING CONTROL (thread-safe wrappers around wapi calls)
//
void RecordPLAYPAUSE(int mask) {
	if (RecordSD1 && (mask & LED_1)) {
		RecSD1On = 0;
		ledRec1State = LED_GREEN;
		InvalidateRect(hLedRec1, NULL, FALSE);
		GUI_Log("SD1 Pause or Play");
	}
	if (RecordSD2 && (mask & LED_2)) {
		RecSD2On = 0;
		ledRec2State = LED_GREEN;
		InvalidateRect(hLedRec2, NULL, FALSE);
		GUI_Log("SD2 Pause or Play");
	}
	if (RecordDAW && (mask & LED_D)) {
		RecDAWOn = 0;
		ledRecDState = LED_GREEN;
		InvalidateRect(hLedRecD, NULL, FALSE);
		GUI_Log("DAW Pause or Play");
	}
}
//
//
void RecordON(int mask) {
	char recstr[16];
	int i;
	recstr[0] = recstr[1] = i = 0;
	if (!RecSD1On && RecordSD1 && (mask & LED_1)) {
		// is SD1 already recording? (do not touch!)
		while (wGetTokenStringTimed(CARDS_WLIVE_1_$STAT_STATE, recstr, WTIMEOUT) != WSUCCESS) {
			if (++i > 10) {
				GUI_Log("ERROR: Failed to get SD1 state");
				return;
			}
		}
		if (recstr[1] != 'E') {  // rEc
			if (wSetTokenString(CARDS_WLIVE_1_$CTL_CONTROL, "REC") == WSUCCESS) {
				RecSD1On = 1;
				ledRec1State = LED_RED;
				InvalidateRect(hLedRec1, NULL, FALSE);
				GUI_Log("Recording started on SD1");
			} else {
				GUI_Log("ERROR: Failed to start recording on SD1");
			}
		}
	}
	recstr[0] = recstr[1] = i = 0;
	if (!RecSD2On && RecordSD2 && (mask & LED_2)) {
		// is SD2 already recording? (do not touch!)
		while (wGetTokenStringTimed(CARDS_WLIVE_2_$STAT_STATE, recstr, WTIMEOUT) != WSUCCESS) {
			if (++i > 10) {
				GUI_Log("ERROR: Failed to get SD2 state");
				return;
			}
		}
		if (recstr[1] != 'E') {  // rEc
			if (wSetTokenString(CARDS_WLIVE_2_$CTL_CONTROL, "REC") == WSUCCESS) {
				RecSD2On = 1;
				ledRec2State = LED_RED;
				InvalidateRect(hLedRec2, NULL, FALSE);
				GUI_Log("Recording started on SD2");
			} else {
				GUI_Log("ERROR: Failed to start recording on SD2");
			}
		}
	}
	if (!RecDAWOn && RecordDAW && (mask & LED_D)) {
		// is DAW already recording? (do not touch!)
		// test, and at some point send MIDI/COnsole command for DAW start recording
		if (ConsoleCompact) {
			if (wSetTokenInt($CTL_USER_U4_2_BU_3, 0x7f) == WSUCCESS) {
				Sleep(1);
				if (wSetTokenInt($CTL_USER_U4_2_BU_3, 0) == WSUCCESS) {
					RecDAWOn = 1;
					ledRecDState = LED_RED;
					InvalidateRect(hLedRecD, NULL, FALSE);
					GUI_Log("Recording start request sent to DAW");
				} else {
					GUI_Log("ERROR: Failed to send start recording request to DAW");
				}
			} else {
				GUI_Log("ERROR: Failed to send start recording request to DAW");
			}
		} else {
			if (wSetTokenInt($CTL_USER_14_2_BU_3, 0x7f) == WSUCCESS) {
				Sleep(1);
				if (wSetTokenInt($CTL_USER_14_2_BU_3, 0) == WSUCCESS) {
					RecDAWOn = 1;
					ledRecDState = LED_RED;
					InvalidateRect(hLedRecD, NULL, FALSE);
					GUI_Log("Recording start request sent to DAW");
				} else {
					GUI_Log("ERROR: Failed to send start recording request to DAW");
				}
			} else {
				GUI_Log("ERROR: Failed to send start recording request to DAW");
			}
		}
	}
}
//
//
void RecordOFF(int mask) {
	if (RecSD1On && RecordSD1 && (mask & LED_1)) {
		if (wSetTokenString(CARDS_WLIVE_1_$CTL_CONTROL, "STOP") == WSUCCESS) {
			RecSD1On = 0;
			ledRec1State = LED_OFF;
			InvalidateRect(hLedRec1, NULL, FALSE);
			GUI_Log("Recording stopped on SD1");
		} else {
			GUI_Log("ERROR: Failed to stop recording on SD1");
		}
	}
	if (RecSD2On && RecordSD2 && (mask & LED_2)) {
		if (wSetTokenString(CARDS_WLIVE_2_$CTL_CONTROL, "STOP") == WSUCCESS) {
			RecSD2On = 0;
			ledRec2State = LED_OFF;
			InvalidateRect(hLedRec2, NULL, FALSE);
			GUI_Log("Recording stopped on SD2");
		} else {
			GUI_Log("ERROR: Failed to stop recording on SD2");
		}
	}
	if (RecDAWOn && RecordDAW && (mask & LED_D)) {
		// test and at some point call MIDI/DAW for stopping recording
		if (ConsoleCompact) {
			if (wSetTokenInt($CTL_USER_U4_1_BU_3, 0x7f) == WSUCCESS) {
				Sleep(1);
				if (wSetTokenInt($CTL_USER_U4_1_BU_3, 0) == WSUCCESS) {
					RecDAWOn = 0;
					ledRecDState = LED_OFF;
					InvalidateRect(hLedRecD, NULL, FALSE);
					GUI_Log("Sent Recording stop request to DAW");
				} else {
					GUI_Log("ERROR: Failed to send stop request to DAW");
				}
			} else {
				GUI_Log("ERROR: Failed to send stop request to DAW");
			}
		} else {
			if (wSetTokenInt($CTL_USER_14_1_BU_3, 0x7f) == WSUCCESS) {
				Sleep(1);
				if (wSetTokenInt($CTL_USER_14_1_BU_3, 0) == WSUCCESS) {
					RecDAWOn = 0;
					ledRecDState = LED_OFF;
					InvalidateRect(hLedRecD, NULL, FALSE);
					GUI_Log("Sent Recording stop request to DAW");
				} else {
					GUI_Log("ERROR: Failed to send stop request to DAW");
				}
			} else {
				GUI_Log("ERROR: Failed to send stop request to DAW");
			}
		}
	}
}
//
//
void SetMarker(void) {
	if (!(RecSD1On | RecSD2On | RecDAWOn)) {
		GUI_Log("No device recording ongoing - marker not set");
		return;
	}
	if (RecSD1On) {
		if (wSetTokenInt(CARDS_WLIVE_1_$CTL_SETMARKER, 1) == WSUCCESS)
			GUI_Log("Marker set on SD1");
		else
			GUI_Log("ERROR: Setting marker on SD1 failed");
	}
	if (RecSD2On) {
		if (wSetTokenInt(CARDS_WLIVE_2_$CTL_SETMARKER, 1) == WSUCCESS)
			GUI_Log("Marker set on SD2");
		else
			GUI_Log("ERROR: Setting marker on SD2 failed");
	}
	if (RecDAWOn) {
		if (ConsoleCompact) {
			if (wSetTokenInt($CTL_USER_U4_3_BU_3, 0x7f) == WSUCCESS) {
				Sleep(1);
				if (wSetTokenInt($CTL_USER_U4_3_BU_3, 0) == WSUCCESS) {
					GUI_Log("Marker set on SD2");
				} else {
					GUI_Log("ERROR: Setting DAW marker failed");
				}
			} else {
				GUI_Log("ERROR: Setting DAW marker failed");
			}
		} else {
			if (wSetTokenInt($CTL_USER_14_3_BU_3, 0x7f) == WSUCCESS) {
				Sleep(1);
				if (wSetTokenInt($CTL_USER_14_3_BU_3, 0) == WSUCCESS) {
					GUI_Log("Marker set on SD2");
				} else {
					GUI_Log("ERROR: Setting DAW marker failed");
				}
			} else {
				GUI_Log("ERROR: Setting DAW marker failed");
			}
		}
	}
}
//
//  BACKGROUND THREADS
void* GetMeters(void *arg) {
	while (Mainloop) {
		MeterTime = time(NULL);
		if (MeterTime >= RenewMeterTime) {
			wRenewMeters(M_id);
			RenewMeterTime = MeterTime + 5;
		}
		if (mLen == 0) {
			if ((mBytes = wGetMeters(mBuffer, MAXLEN, MTIMEOUT)) > 0) {
				pthread_mutex_lock(&mMutex);
				memcpy(mBuf, mBuffer, mBytes);
				mLen = mBytes;
				pthread_mutex_unlock(&mMutex);
			}
		} else {
			Sleep(40);
		}
	}
	return NULL;
}
//
// Main event-processing loop (runs in background thread)
//
void* MainEventLoop(void *arg) {
	union {
		unsigned char cc[2];
		short ii;
	} endian;
	int i, events, tv;
	//
	while (Mainloop) {
		// Process meters
		if (mLen > 0) {
			if (RecMeterOn) {
				int meterIndex = UserMeterIndex[RecMeterOn - 1];
				int metervalue;
				endian.cc[0] = mBuf[meterIndex + 1];
				endian.cc[1] = mBuf[meterIndex];
				metervalue = endian.ii;
				endian.cc[0] = mBuf[meterIndex + 3];
				endian.cc[1] = mBuf[meterIndex + 2];
				if (metervalue > endian.ii) endian.ii = metervalue;
				metervalue = metercvrt(endian.ii);
				if (metervalue > MeterCvrt) {
					RecMeterStopTime = MeterTime + CheckRecDelay * 60;
					RecordON(LED_ALL);
				} else {
					if (MeterTime > RecMeterStopTime)
						RecordOFF(LED_ALL);
				}
			}
			mLen = 0;
		}
		// Process time-based start/stop
		if (S1) {
			if (S1Start != -1) {
				if (MeterTime >= S1Start) {
					RecordON(LED_ALL);
					S1Start = -1;
				}
			} else if (S1Stop != -1) {
				if (S1Stop < MeterTime) {
					RecordOFF(LED_ALL);
					S1Stop = -1;
				}
			}
		}
		if (S2) {
			if (S2Start != -1) {
				if (MeterTime >= S2Start) {
					RecordON(LED_ALL);
					S2Start = -1;
				}
			} else if (S2Stop != -1) {
				if (S2Stop < MeterTime) {
					RecordOFF(LED_ALL);
					S2Stop = -1;
				}
			}
		}
		// Process Wing events
		if ((events = wGetParsedEventsTimed(TV, MAXEVENTS, 512)) > 0) {
			for (tv = 0; tv < events; tv++) {
				if ((i = TokExists(TV[tv].token, MMute, sizeof(MMute) / sizeof(int))) != 0) {
					if (MainMute[i - 1]) {
						if (TV[tv].d.idata == 1) {
							if (RecSD1On | RecSD2On | RecDAWOn) {
								if (i == 5) GUI_Log("User muted");
								else        GUI_Log("Main %d muted", i);
							}
							RecordOFF(LED_ALL);
						} else {
							if(!(RecSD1On | RecSD2On | RecDAWOn)) {
								if (i == 5) GUI_Log("User unmuted");
								else        GUI_Log("Main %d unmuted", i);
							}
							RecordON(LED_ALL);
						}
					}
				} else if ((i = TokExists(TV[tv].token, MFader, sizeof(MFader) / sizeof(int))) != 0) {
					if (MainFader[i - 1]) {
						if (TV[tv].d.fdata > OldMainFader[i - 1]) {
							if (TV[tv].d.fdata > FaderThreshold) {
								if(!(RecSD1On | RecSD2On | RecDAWOn)) {
									if (i == 5) GUI_Log("User fader above threshold");
									else        GUI_Log("Main %d fader above threshold", i);
								}
								RecordON(LED_ALL);
							}
						} else {
							if (TV[tv].d.fdata < FaderThreshold) {
								if (RecSD1On | RecSD2On | RecDAWOn) {
									if (i == 5) GUI_Log("User fader below threshold");
									else        GUI_Log("Main %d fader below threshold", i);
								}
								RecordOFF(LED_ALL);
							}
						}
						OldMainFader[i - 1] = TV[tv].d.fdata;
					}
				} else if ((i = TokExists(TV[tv].token, MButton, sizeof(MButton) / sizeof(int))) != 0) {
					if (i == 1 || i == 4) {
						RecordOFF(LED_ALL);
					} else  if (i == 2 || i == 5) {
						RecordON(LED_ALL);
					} else if (i == 3 || i == 6) {
						SetMarker();
					}
				} else if(TV[tv].token == CARDS_WLIVE_1_$STAT_STATE) {
					// receiving SD 1 state notifications (PLAY/PPAUSE/STOP/REC)
					if (TV[tv].d.sdata[1] == 'T') {			// sTop
						RecordOFF(LED_1);
					} else if (TV[tv].d.sdata[0] == 'P') {	// Ppause or Play
						RecordPLAYPAUSE(LED_1);
					} else if (TV[tv].d.sdata[1] == 'E') {	// rEc
						RecordON(LED_1);
					}
				} else if(TV[tv].token == CARDS_WLIVE_2_$STAT_STATE) {
					// receiving SD 2 state notifications (PLAY/PPAUSE/STOP/REC)
					if (TV[tv].d.sdata[1] == 'T') {			// sTop
						RecordOFF(LED_2);
					} else if (TV[tv].d.sdata[0] == 'P') {	// Ppause or Play
						RecordPLAYPAUSE(LED_2);
					} else if (TV[tv].d.sdata[1] == 'E') {	// rEc
						RecordON(LED_2);
					}
				}
				if ((TV[tv].type == S32) && (TV[tv].d.sdata))
					free(TV[tv].d.sdata);
			}
		}
		Sleep(10);
	}
	return NULL;
}
//
// GUI HELPERS
//
// Read all controls back into global state
void SyncStateFromGUI(void) {
	// SD cards
	RecordSD1 = 	(SendMessage(hChkSD1, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
	RecordSD2 = (SendMessage(hChkSD2, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
	RecordDAW = (SendMessage(hChkDAW, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
	// Mutes & Faders*/
	for (int i = 0; i < 5; i++) {
		MainMute[i] = (SendMessage(hChkMute[i], BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
		MainFader[i] = (SendMessage(hChkFader[i], BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
	}
	// Fader threshold
	char buf[32];
	GetWindowText(hFaderThresh, buf, sizeof(buf));
	float fv = (float) strtod(buf, 0);
	if (fv > 0.f) fv = 0.f;
	if (fv < -144.f) fv = -144.f;
	FaderThreshold = fv;
	// Meter threshold
	GetWindowText(hMeterThresh, buf, sizeof(buf));
	int mv = atoi(buf);
	if (mv > 0) mv = 0;
	if (mv < -120) mv = -120;
	MeterThreshold = mv;
	MeterCvrt = metercvrt(MeterThreshold * 256);
	// Delay
	GetWindowText(hDelayEdit, buf, sizeof(buf));
	int dv = atoi(buf);
	if (dv < 1) dv = 1;
	if (dv > 60) dv = 60;
	CheckRecDelay = dv;
	// Verbose
	verbose = (SendMessage(hChkVerbose, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
	// enable Time triggers
	GetWindowText(hStartTime1, StTime1, sizeof(StTime1));
	GetWindowText(hStopTime1, SpTime1, sizeof(SpTime1));
	GetWindowText(hStartTime2, StTime2, sizeof(StTime2));
	GetWindowText(hStopTime2, SpTime2, sizeof(SpTime2));
	// set times into actual app timers
	MeterTime = time(NULL);
	local_time = localtime(&MeterTime);
	time_t ref = local_time->tm_hour * 3600 + local_time->tm_min * 60;
	if ((SendMessage(hChkTime[0], BM_GETCHECK, 0, 0) == BST_CHECKED)) {
		S1 = 1;
		int s1, s2, sh, sm, sl;
		s1 = sscanf(StTime1, "%d:%d", &sh, &sm);
		s2 = sscanf(SpTime1, "%d", &sl);
		if ((s1 == 2) && (s2 == 1)) {
			S1Start = sh * 3600 + sm * 60;
			if (S1Start < ref) {
				S1Start = MeterTime + 24 * 3600 - (ref - S1Start);
				GUI_Log("Start time will be passed midnight!");
			} else {
				S1Start = MeterTime - ref + S1Start;
			}
		}
		S1Stop = S1Start + sl * 60;
		if (S1Start != -1) GUI_Log("S1 set to start at %2d:%2d for %d minutes", sh, sm, sl);
	} else {
		if (S1Start != -1) GUI_Log("S1 reset");
		S1 = 0;
		S1Start = S1Stop = -1;
	}
	if ((SendMessage(hChkTime[1], BM_GETCHECK, 0, 0) == BST_CHECKED)) {
		S2 = 1;
		int s1, s2, sh, sm, sl;
		s1 = sscanf(StTime2, "%d:%d", &sh, &sm);
		s2 = sscanf(SpTime2, "%d", &sl);
		if ((s1 == 2) && (s2 == 1)) {
			S2Start = sh * 3600 + sm * 60;
			if (S2Start < ref) {
				S2Start = MeterTime + 24 * 3600 - (ref - S2Start);
				GUI_Log("Start time will be passed midnight!");
			} else {
				S2Start = MeterTime - ref + S2Start;
			}
		}
		S2Stop = S2Start + sl * 60;
		if (S1Start != -1) GUI_Log("S2 set to start at %2d:%2d for %d minutes", sh, sm, sl);
	} else {
		if (S2Start != -1) GUI_Log("S2 reset");
		S2 = 0;
		S2Start = S2Stop = -1;
	}
}
//
//LED DRAWING
//
void DrawLED(HDC hdc, RECT *rc, int state, const char *label) {
	int cx = (rc->right - rc->left);
	int cy = (rc->bottom - rc->top);
	int r = min(cx, cy) / 2 - 2;
	int ox = rc->left + (cx / 2);
	int oy = rc->top + r + 4;
	// Background
	HBRUSH bgBr = CreateSolidBrush(CLR_PANEL);
	FillRect(hdc, rc, bgBr);
	DeleteObject(bgBr);
	HBRUSH br;
	switch (state) {
	case LED_RED:
		br = CreateSolidBrush(CLR_LED_RED);
		break;
	case LED_YELLOW:
		br = CreateSolidBrush(CLR_LED_YELLOW);
		break;
	case LED_GREEN:
		br = CreateSolidBrush(CLR_LED_GREEN);
		break;
	default:
		br = CreateSolidBrush(CLR_LED_OFF);
		break;
	}
	// LED dot
	SetBkMode(hdc, TRANSPARENT);
	SelectObject(hdc, br);
	Ellipse(hdc, ox - r, oy - r, ox + r, oy + r);
	DeleteObject(br);
	SetTextColor(hdc, CLR_TEXT);
	SelectObject(hdc, hFontUI);
	RECT tr = {rc->left, oy + r + 4, rc->right, rc->bottom};
	DrawText(hdc, label, -1, &tr, DT_CENTER | DT_TOP);
}
//
//PANEL DRAWING (section headers)
//
void DrawPanel(HDC hdc, RECT *rc, const char *title) {
	// Panel fill
	HBRUSH panBr = CreateSolidBrush(CLR_PANEL);
	FillRect(hdc, rc, panBr);
	DeleteObject(panBr);
	// Border
	HPEN pen = CreatePen(PS_SOLID, 1, CLR_BORDER);
	SelectObject(hdc, pen);
	SelectObject(hdc, GetStockObject(NULL_BRUSH));
	Rectangle(hdc, rc->left, rc->top, rc->right, rc->bottom);
	DeleteObject(pen);
	// Title bar
	RECT tr = {rc->left + 1, rc->top + 1, rc->right - 1, rc->top + 22};
	HBRUSH titBr = CreateSolidBrush(CLR_ACCENT);
	FillRect(hdc, &tr, titBr);
	DeleteObject(titBr);

	SetBkMode(hdc, TRANSPARENT);
	SetTextColor(hdc, CLR_HEADER);
	SelectObject(hdc, hFontBold);
	RECT ttxt = {tr.left + 8, tr.top + 1, tr.right, tr.bottom};
	DrawText(hdc, title, -1, &ttxt, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
}
//
// CONNECT / DISCONNECT
//
void DoConnect(void) {
	GetWindowText(hWingIP, wingip, sizeof(wingip));
	GUI_Log("Connecting to WING at %s...",
			wingip[0] ? wingip : "(auto-discover)");
	if (wOpen(wingip) != WSUCCESS) {
		GUI_Log("ERROR: Could not find a WING console on network!");
		ledConnectState = LED_RED;
		InvalidateRect(hLedConnect, NULL, FALSE);
		MessageBox(hWnd,
				"Could not find a WING console on the local network!\n\nMake sure the console is powered on and connected.",
				"Connection Failed", MB_OK | MB_ICONERROR);
		return;
	}
	// show IP
	SetWindowText(hWingIP, (LPSTR) wingip);
	//
	// Get User additional settings if available
	FILE *Ufile = fopen("./wautorecuserdata.txt", "r");
	if (Ufile) {
		char str[256];
		// read file ignoring comments lines and excluding tailing \a
		while (*fgets(str, 255, Ufile) == '#') {};
		*strchr(str, 0x0a) = 0;
		// mute command in the form "ch.1.mute"
		if ((MMute[5] = wGetTokenFromName(str)) == 0) {
			MessageBox(hWnd,"Unknown WING 'mute' control", "Ignored", MB_OK | MB_ICONERROR);
		}
		while (*fgets(str, 255, Ufile) == '#') {};
		*strchr(str, 0x0a) = 0;
		// fader or level command in the form "ch.1.fdr"
		if ((MFader[5] = wGetTokenFromName(str)) == 0) {
			MessageBox(hWnd,"Unknown WING 'fader' control", "Ignored", MB_OK | MB_ICONERROR);
		}
		while (*fgets(str, 255, Ufile) == '#') {};
		*strchr(str, 0x0a) = 0;
		sscanf(str, "%d %2hhx", &UserMbitsByte, &UserMbit);
		// meter byte index: valid values [0..13] (ch..fx)
		if ((UserMbitsByte < 0) || (UserMbitsByte > 13)) {
			MessageBox(hWnd,"Invalid WING 'meter byte' control", "Ignored", MB_OK | MB_ICONERROR);
			UserMbit = 0;
		}
		// meter bit mask must be single bit (a power of 2, i.e. hex: 0, 1, 2, 4, 8, 10, 20, 40, 80)
		if (UserMbit & (UserMbit -1)) {
			MessageBox(hWnd,"Invalid WING 'bit mask' control", "Ignored", MB_OK | MB_ICONERROR);
			UserMbit = 0;
		}
		fclose (Ufile);
	} else {
		GUI_Log("No additional User data");
	}
	// which Console type
	if (wGetTokenStringTimed($SYSCFG_$CNSMDL, ConsoleModel, WTIMEOUT) != WSUCCESS) {
		MessageBox(hWnd,"Failed to get console model", "Error", MB_OK | MB_ICONERROR);
		return;
	}
	if (strstr(ConsoleModel, "compact") != 0) {
		ConsoleCompact = 1;
	}
	// ensure external MIDI ctrl is enabled
	wSetTokenInt($CTL_MIDI_USBMIDICC, 1);
	wSetTokenInt($CTL_MIDI_DINMIDICC, 1);
	// Init Console CC buttons for MCU features
	// Choose layer 14 and buttons 1 up, 1 down, 2 up
	// Set button mode to MIDINP (push) or layer U4 on Compact
	if (ConsoleCompact) {
		wSetTokenString($CTL_USER_U4_1_BU_MODE, "MIDINP");
		wSetTokenString($CTL_USER_U4_2_BU_MODE, "MIDINP");
		wSetTokenString($CTL_USER_U4_3_BU_MODE, "MIDINP");
		// Set button name according to function
		wSetTokenString($CTL_USER_U4_1_BU_NAME, "Stop");
		wSetTokenString($CTL_USER_U4_2_BU_NAME, "Record");
		wSetTokenString($CTL_USER_U4_3_BU_NAME, "Marker");
		// init MIDI values for button 1, 2, 3 per need: STOP (T1) 90 5d 0/7f
		//                                                REC (T3) 90 5f 0/7f
		//                                             MARKER (T6) 90 54 0/7f
		wSetTokenInt($CTL_USER_U4_1_BU_1, 1);
		wSetTokenInt($CTL_USER_U4_1_BU_2, 0x5d);
		wSetTokenInt($CTL_USER_U4_2_BU_1, 1);
		wSetTokenInt($CTL_USER_U4_2_BU_2, 0x5f);
		wSetTokenInt($CTL_USER_U4_3_BU_1, 1);
		wSetTokenInt($CTL_USER_U4_3_BU_2, 0x54);
	} else {
		wSetTokenString($CTL_USER_14_1_BU_MODE, "MIDINP");
		wSetTokenString($CTL_USER_14_2_BU_MODE, "MIDINP");
		wSetTokenString($CTL_USER_14_3_BU_MODE, "MIDINP");
		// Set button name according to function
		wSetTokenString($CTL_USER_14_1_BU_NAME, "Stop");
		wSetTokenString($CTL_USER_14_2_BU_NAME, "Record");
		wSetTokenString($CTL_USER_14_3_BU_NAME, "Marker");
		// init MIDI values for button 1, 2, 3 per need: STOP (T1) 90 5d 0/7f
		//                                                REC (T3) 90 5f 0/7f
		//                                             MARKER (T6) 90 54 0/7f
		wSetTokenInt($CTL_USER_14_1_BU_1, 1);
		wSetTokenInt($CTL_USER_14_1_BU_2, 0x5d);
		wSetTokenInt($CTL_USER_14_2_BU_1, 1);
		wSetTokenInt($CTL_USER_14_2_BU_2, 0x5f);
		wSetTokenInt($CTL_USER_14_3_BU_1, 1);
		wSetTokenInt($CTL_USER_14_3_BU_2, 0x54);
	}
	// send command: toggle value of button param 3 (...B_3)
	//
	// Get SD1/SD2 state
	char recstr[16];
	if (wGetTokenStringTimed(CARDS_WLIVE_1_$STAT_STATE, recstr, WTIMEOUT) != WSUCCESS) {
		MessageBox(hWnd,"Failed to get SD1 state", "Error", MB_OK | MB_ICONERROR);
		return;
	}
	if (recstr[1] == 'T') {			// sTop
		RecordOFF(LED_1);
	} else if (recstr[0] == 'P') {	// Ppause or Play
		RecordPLAYPAUSE(LED_1);
	} else if (recstr[1] == 'E') {	// rEc
		RecordON(LED_1);
	}
	if (wGetTokenStringTimed(CARDS_WLIVE_2_$STAT_STATE, recstr, WTIMEOUT) != WSUCCESS) {
		MessageBox(hWnd,"Failed to get SD2 state", "Error", MB_OK | MB_ICONERROR);
		return;
	}
	if (recstr[1] == 'T') {			// sTop
		RecordOFF(LED_2);
	} else if (recstr[0] == 'P') {	// Ppause or Play
		RecordPLAYPAUSE(LED_2);
	} else if (recstr[1] == 'E') {	// rEc
		RecordON(LED_2);
	}
	//
	//
	M_port = (RenewMeterTime % 5000) + 10000;
	MeterCvrt = metercvrt(MeterThreshold * 256);
	if (wMeterUDPPort(M_port) != WSUCCESS) {
		GUI_Log("ERROR: Failed to set UDP meter port");
		return;
	}
	if (wSetMetersRequest(M_id, mbits) != WSUCCESS) {
		GUI_Log("ERROR: Failed to set meter request");
		return;
	}
	GUI_Log("Connected to WING successfully (meter port %d)", M_port);
	SyncStateFromGUI();
	isConnected = TRUE;
	Mainloop = 1;
	ledConnectState = LED_GREEN;
	InvalidateRect(hLedConnect, NULL, FALSE);
	// Start threads
	pthread_create(&mThread, NULL, GetMeters, NULL);
	pthread_create(&mainThread, NULL, MainEventLoop, NULL);
	// Update UI
	EnableWindow(hBtnConnect, FALSE);
	EnableWindow(hBtnDisconnect, TRUE);
	EnableWindow(hWingIP, FALSE);
}
//
void DoDisconnect(void) {
	Mainloop = 0;
	//RecordOFF(LED_ALL);	// do we want to stop all recording on exit? not sure.
	Sleep(200);
	wClose();
	//
	isConnected = FALSE;
	ledConnectState = LED_OFF;
	InvalidateRect(hLedConnect, NULL, FALSE);
	InvalidateRect(hLedRec1, NULL, FALSE);
	InvalidateRect(hLedRec2, NULL, FALSE);
	InvalidateRect(hLedRecD, NULL, FALSE);
	//
	GUI_Log("Disconnected from WING");
	EnableWindow(hBtnConnect, TRUE);
	EnableWindow(hBtnDisconnect, FALSE);
	EnableWindow(hWingIP, TRUE);
}
//
// CONTROLS CREATION  helpers
//
// Styled button
HWND MakeBtn(HWND parent, const char *text, int x, int y, int w, int h, int id) {
	return CreateWindow("BUTTON", text,
			WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | BS_FLAT,
			x, y, w, h, parent, (HMENU)(UINT_PTR)id, GetModuleHandle(NULL), NULL);
}
//
// Checkbox
HWND MakeChk(HWND parent, const char *text, int x, int y, int w, int h, int id, BOOL checked) {
	HWND hw = CreateWindow("BUTTON", text,
			WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | BS_FLAT,
			x, y, w, h, parent, (HMENU)(UINT_PTR)id, GetModuleHandle(NULL), NULL);
	SendMessage(hw, BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0);
	return hw;
}
//
// Static label
HWND MakeLbl(HWND parent, const char *text, int x, int y, int w, int h) {
	return CreateWindow("STATIC", text, WS_CHILD | WS_VISIBLE | SS_LEFT,
			x, y, w, h, parent, NULL, GetModuleHandle(NULL), NULL);
}
//
// Edit box
HWND MakeEdit(HWND parent, const char *text, int x, int y, int w, int h, int id) {
	HWND hw = CreateWindowEx(WS_EX_CLIENTEDGE, "EDIT", text,
	WS_CHILD | WS_VISIBLE | ES_LEFT | ES_AUTOHSCROLL, x, y, w, h, parent,
			(HMENU) (UINT_PTR) id, GetModuleHandle(NULL), NULL);
	return hw;
}
//
// Spin control
HWND MakeSpin(HWND parent, HWND buddy, int id, int lo, int hi, int pos) {
	HWND hw = CreateWindow(UPDOWN_CLASS, NULL,
			WS_CHILD | WS_VISIBLE | UDS_ARROWKEYS | UDS_SETBUDDYINT | UDS_ALIGNRIGHT | UDS_NOTHOUSANDS,
			0, 0, 0, 0, parent, (HMENU)(UINT_PTR)id, GetModuleHandle(NULL), NULL);
	SendMessage(hw, UDM_SETBUDDY, (WPARAM) buddy, 0);
	SendMessage(hw, UDM_SETRANGE, 0, MAKELONG(hi, lo));
	SendMessage(hw, UDM_SETPOS, 0, pos);
	return hw;
}
//
// WINDOW CREATION
//
void CreateControls(HWND hWnd) {
	int lx = 10, ly = 60; // left column x, y
	// ---- CONNECTION PANEL ------------------------------------------
	// IP label + edit
	MakeLbl(hWnd, "WING IP Address:", lx + 4, ly + 39, 120, 18);
	hWingIP = MakeEdit(hWnd, wingip, lx + 126, ly + 35, 115, 22, ID_WING_IP);
	hBtnConnect = MakeBtn(hWnd, "CONNECT", lx + 256, ly + 34, 90, 24, ID_BTN_CONNECT);
	hBtnDisconnect = MakeBtn(hWnd, "DISCONNECT", lx + 350, ly + 34, 90, 24, ID_BTN_DISCONNECT);
	EnableWindow(hBtnDisconnect, FALSE);
	// LEDs
	hLedConnect = CreateWindow("STATIC", "", WS_CHILD | WS_VISIBLE | SS_OWNERDRAW,
			lx + 450, ly + 27, 49, 32, hWnd, (HMENU)ID_LED_CONNECT, GetModuleHandle(NULL), NULL);

	ly += 70;
	// ---- SD CARD PANEL ---------------------------------------------
	MakeLbl(hWnd, "Record on:", lx + 4, ly + 34, 80, 18);
	hChkSD1 = MakeChk(hWnd, "SD1", lx + 80, ly + 22, 50, 20, ID_CHK_SD1,	RecordSD1);
	hChkSD2 = MakeChk(hWnd, "SD2", lx + 80, ly + 41, 50, 20, ID_CHK_SD2, RecordSD2);
	hChkDAW = MakeChk(hWnd, "DAW", lx + 140, ly + 32, 50, 20, ID_CHK_DAW, RecordSD2);

	hBtnRecOn = MakeBtn(hWnd, "REC", lx + 204, ly + 29, 50, 24, ID_BTN_REC_ON);
	hBtnRecOff = MakeBtn(hWnd, "STOP", lx + 262, ly + 29, 50, 24, ID_BTN_REC_OFF);
	hBtnMarker = MakeBtn(hWnd, "MARK", lx + 320, ly + 29, 50, 24, ID_BTN_MARKER);

	hLedRec1 = CreateWindow("STATIC", "", WS_CHILD | WS_VISIBLE | SS_OWNERDRAW,
			lx + 380, ly + 24, 30, 32, hWnd, (HMENU)ID_LED_SD1, GetModuleHandle(NULL), NULL);
	hLedRec2 = CreateWindow("STATIC", "", WS_CHILD | WS_VISIBLE | SS_OWNERDRAW,
			lx + 420, ly + 24, 30, 32, hWnd, (HMENU)ID_LED_SD2, GetModuleHandle(NULL), NULL);
	hLedRecD = CreateWindow("STATIC", "", WS_CHILD | WS_VISIBLE | SS_OWNERDRAW,
			lx + 460, ly + 24, 30, 32, hWnd, (HMENU)ID_LED_DAW, GetModuleHandle(NULL), NULL);

	ly += 90;
	// ---- TIME TRIGGERS ---------------------------------------------
	MakeLbl(hWnd, "Time triggers:", lx + 4, ly + 6, 100, 18);
	const char *tnames[] = {"S1", "S2"};
	hChkTime[0] = MakeChk(hWnd, tnames[0], lx + 110, ly + 4, 40, 20, ID_CHK_TIME1, 0);
	hStartTime1 = MakeEdit(hWnd, StTime1, lx + 150, ly + 4, 70, 22, ID_STTIME1);
	hStopTime1 = MakeEdit(hWnd, SpTime1, lx + 230, ly + 4, 50, 22, ID_SPTIME1);

	hChkTime[1] = MakeChk(hWnd, tnames[1], lx + 310, ly + 4, 40, 20, ID_CHK_TIME2, 0);
	hStartTime2 = MakeEdit(hWnd, StTime2, lx + 350, ly + 4, 70, 22, ID_STTIME2);
	hStopTime2 = MakeEdit(hWnd, SpTime2, lx + 430, ly + 4, 50, 22, ID_SPTIME2);
	ly += 32;
	// ---- MUTE TRIGGERS ---------------------------------------------
	MakeLbl(hWnd, "Mute triggers:", lx + 4, ly + 6, 100, 18);
	const char *mnames[] = {"Main 1", "Main 2", "Main 3", "Main 4", "User"};
	for (int i = 0; i < 5; i++) {
		hChkMute[i] = MakeChk(hWnd, mnames[i], lx + 110 + i * 80, ly + 4, 76, 20,
			ID_CHK_MUTE1 + i, MainMute[i]);
	}
	// ---- FADER TRIGGERS --------------------------------------------
	ly += 32;
	MakeLbl(hWnd, "Fader triggers:", lx + 4, ly + 6, 100, 18);
	for (int i = 0; i < 5; i++) {
		hChkFader[i] = MakeChk(hWnd, mnames[i], lx + 110 + i * 80, ly + 4, 76, 20,
			ID_CHK_FADER1 + i, 0);
	}
	// ---- Meter TRIGGERS --------------------------------------------
	ly += 32;
	MakeLbl(hWnd, "Meter triggers:", lx + 4, ly + 6, 100, 18);
	for (int i = 0; i < 5; i++) {
		hChkMeter[i] = MakeChk(hWnd, mnames[i], lx + 110 + i * 80, ly + 4, 76, 20,
			ID_CHK_METER1 + i, 0);
	}
	// Fader threshold
	ly += 32;
	MakeLbl(hWnd, "Fader threshold (dB):", lx + 4, ly + 6, 148, 18);
	char fbuf[16];
	sprintf(fbuf, "%.0f", FaderThreshold);
	hFaderThresh = MakeEdit(hWnd, fbuf, lx + 141, ly + 2, 60, 22, ID_FADER_THRESH);
	hSpinFader = MakeSpin(hWnd, hFaderThresh, ID_SPIN_FADER, -144, 0, (int) FaderThreshold);
	// Meter Threshold
	MakeLbl(hWnd, "Meter threshold (dB):", lx + 230, ly + 6, 152, 18);
	char mbuf[16];
	sprintf(mbuf, "%d", MeterThreshold);
	hMeterThresh = MakeEdit(hWnd, mbuf, lx + 368, ly + 2, 60, 22, ID_METER_THRESH);
	hSpinMeter = MakeSpin(hWnd, hMeterThresh, ID_SPIN_METER, -120, 0, MeterThreshold);
	// ---- STOP DELAY ------------------------------------------------
	ly += 34;
	MakeLbl(hWnd, "Stop delay (minutes):", lx + 4, ly + 6, 152, 18);
	char dbuf[8];
	sprintf(dbuf, "%d", CheckRecDelay);
	hDelayEdit = MakeEdit(hWnd, dbuf, lx + 141, ly + 2, 50, 22, ID_DELAY_EDIT);
	hSpinDelay = MakeSpin(hWnd, hDelayEdit, ID_DELAY_SPIN, 1, 60, CheckRecDelay);
	// Verbose checkbox
	hChkVerbose = MakeChk(hWnd, "Verbose logging", lx + 230, ly + 4, 140, 20, ID_CHK_VERBOSE, verbose);
	ly += 54;
	// ---- LOG OUTPUT ------------------------------------------------
	LoadLibrary("RICHED20.DLL");
	hLog = CreateWindowEx(WS_EX_CLIENTEDGE, RICHEDIT_CLASS, "", WS_CHILD | WS_VISIBLE | WS_VSCROLL |
			ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, lx, ly, WIN_W - 26, WIN_H - ly - 40,
			hWnd, (HMENU) ID_LOG, GetModuleHandle(NULL), NULL);
	// Clear log button
	MakeBtn(hWnd, "Clear Log", WIN_W - 100, ly - 22, 80, 24, ID_BTN_CLEAR_LOG);
	// Apply fonts to all controls
	HWND hChild = GetWindow(hWnd, GW_CHILD);
	while (hChild) {
		SendMessage(hChild, WM_SETFONT, (WPARAM) hFontUI, TRUE);
		hChild = GetNextWindow(hChild, GW_HWNDNEXT);
	}
	SendMessage(hLog, WM_SETFONT, (WPARAM) hFontMono, TRUE);
}
//
// OWNERDRAW LED handler
//
void HandleLEDDraw(DRAWITEMSTRUCT *dis) {
	HWND hw = dis->hwndItem;
	int state;
	const char *label;
	if (hw == hLedConnect) {
		state = ledConnectState;
		label = "LINK";
	} else if (hw == hLedRec1) {
		state = ledRec1State;
		label = "SD1";
	} else if (hw == hLedRec2) {
		state = ledRec2State;
		label = "SD2";
	} else if (hw == hLedRecD) {
		state = ledRecDState;
		label = "DAW";
	} else
		return;
	DrawLED(dis->hDC, &dis->rcItem, state, label);
}
//
// WM_CTLCOLOR for child control backgrounds
//
HBRUSH HandleCtlColor(HDC hdc, HWND hCtrl) {
	SetBkMode(hdc, TRANSPARENT);
	SetTextColor(hdc, CLR_TEXT);
	SetBkColor(hdc, CLR_PANEL);
	return hBrPanel;
}
//
// MAIN WINDOW PROC
//
LRESULT CALLBACK WndProc(HWND hWnd_, UINT msg, WPARAM wParam, LPARAM lParam) {
	int i;
	switch (msg) {

	case WM_CREATE: {
		// Fonts
		hFontUI = CreateFont(16, 0, 0, 0, FW_NORMAL, 0, 0, 0,
		ANSI_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
		CLEARTYPE_QUALITY, DEFAULT_PITCH, "Arial");
		hFontBold = CreateFont(16, 0, 0, 0, FW_BOLD, 0, 0, 0,
		ANSI_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
		CLEARTYPE_QUALITY, DEFAULT_PITCH, "Arial");
		hFontTitle = CreateFont(24, 0, 0, 0, FW_BOLD, 0, 0, 0,
		ANSI_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
		CLEARTYPE_QUALITY, DEFAULT_PITCH, "Arial");
		hFontMono = CreateFont(16, 0, 0, 0, FW_NORMAL, 0, 0, 0,
		ANSI_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
		CLEARTYPE_QUALITY, DEFAULT_PITCH, "Consolas");

		hBrBg = CreateSolidBrush(CLR_BG);
		hBrPanel = CreateSolidBrush(CLR_PANEL);
		hBrHeader = CreateSolidBrush(CLR_HEADER);

		InitializeCriticalSection(&logCS);
		CreateControls(hWnd_);

		// Log initial message
		GUI_Log("wautorec GUI ver 1.00  (c)2026 Patrick-Gilles Maillot");
		GUI_Log("Enter Wing IP (or leave blank for auto-discover) then click CONNECT");
		GUI_Log("Default: Main 1 mute controls SD1 recording");
		// find Wing and Connect
		DoConnect();
		break;
	}

	case WM_ERASEBKGND: {
		HDC hdc = (HDC) wParam;
		RECT rc;
		GetClientRect(hWnd_, &rc);
		FillRect(hdc, &rc, hBrBg);
		return 1;
	}

	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC hdc = BeginPaint(hWnd_, &ps);

		// Header bar
		RECT hdr = {0, 0, WIN_W, 54};
		FillRect(hdc, &hdr, hBrHeader);

		// Amber left accent stripe
		RECT stripe = {0, 0, 6, 54};
		HBRUSH sbr = CreateSolidBrush(CLR_ACCENT);
		FillRect(hdc, &stripe, sbr);
		DeleteObject(sbr);

		// Title
		SetBkMode(hdc, TRANSPARENT);
		SetTextColor(hdc, CLR_ACCENT);
		SelectObject(hdc, hFontTitle);
		RECT tr = {16, 8, 400, 48};
		DrawText(hdc, "wautorec", -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

		SetTextColor(hdc, CLR_TEXT);
		SelectObject(hdc, hFontUI);
		RECT sr = {130, 14, 500, 48};
		DrawText(hdc, "WING Auto-Recording -- v1.00-- (c) Patrick-Gilles Maillot", -1, &sr,
				DT_LEFT | DT_VCENTER | DT_SINGLELINE);

		// Panel backgrounds (draw behind the child controls)
		// Connection panel
		RECT p1 = {10, 58, WIN_W - 15, 126};
		DrawPanel(hdc, &p1, "Connection");
		RECT ll = {452, 63, 520, 80};
		DrawText(hdc, "LINK", -1, &ll, DT_CENTER);

		// SD Card & Recording Controls
		RECT p2 = {10, 127, WIN_W - 15, 198};
		DrawPanel(hdc, &p2, "SD Card Recording");
		RECT l2 = {390, 130, 420, 160};
		DrawText(hdc, "SD1", -1, &l2, DT_CENTER);
		RECT l3 = {425, 130, 460, 160};
		DrawText(hdc, "SD2", -1, &l3, DT_CENTER);
		RECT l4 = {470, 130, 500, 160};
		DrawText(hdc, "DAW", -1, &l4, DT_CENTER);

		// Trigger Settings
		RECT p3 = {10, 191, WIN_W - 15, 382};
		DrawPanel(hdc, &p3, "Trigger Settings");

		// Log
		RECT p4 = {10, 414, WIN_W - 15, WIN_H - 18};
		DrawPanel(hdc, &p4, "Activity Log");

		EndPaint(hWnd_, &ps);
		break;
	}

	case WM_CTLCOLORBTN:
	case WM_CTLCOLORSTATIC:
	case WM_CTLCOLOREDIT:
	case WM_CTLCOLORLISTBOX:
		return (LRESULT) HandleCtlColor((HDC) wParam, (HWND) lParam);
	//
	case WM_DRAWITEM: {
		DRAWITEMSTRUCT *dis = (DRAWITEMSTRUCT*) lParam;
		UINT id = dis->CtlID;
		if ((id >= ID_LED_CONNECT) && (id <= ID_LED_DAW)) HandleLEDDraw(dis);
		return TRUE;
	}
	//
	case WM_COMMAND: {
		int id = LOWORD(wParam);
		switch (id) {
		case ID_BTN_CONNECT:
			DoConnect();
			break;
		case ID_BTN_DISCONNECT:
			DoDisconnect();
			break;
		case ID_BTN_REC_ON:
			if (!isConnected) {
				MessageBox(hWnd_, "Not connected to WING", "Info", MB_OK | MB_ICONINFORMATION);
				break;
			}
			SyncStateFromGUI();
			RecordON(LED_ALL);
			break;
		case ID_BTN_REC_OFF:
			if (!isConnected)
				break;
			SyncStateFromGUI();
			RecordOFF(LED_ALL);
			break;
		case ID_BTN_MARKER:
			if (!isConnected)
				break;
			SetMarker();
			break;
		case ID_BTN_CLEAR_LOG:
			SetWindowText(hLog, "");
			break;
			// Auto-sync on any control change
		case ID_CHK_SD1:
		case ID_CHK_SD2:
		case ID_CHK_DAW:
		case ID_CHK_TIME1:
		case ID_CHK_TIME2:
		case ID_CHK_MUTE1:
		case ID_CHK_MUTE2:
		case ID_CHK_MUTE3:
		case ID_CHK_MUTE4:
		case ID_CHK_MUTEU:
		case ID_CHK_FADER1:
		case ID_CHK_FADER2:
		case ID_CHK_FADER3:
		case ID_CHK_FADER4:
		case ID_CHK_FADERU:
		case ID_CHK_VERBOSE:
			SyncStateFromGUI();
			break;
		case ID_CHK_METER1:
			if ((i = SendMessage(hChkMeter[0], BM_GETCHECK, 0, 0)) != 0) {
				SendMessage(hChkMeter[1], BM_SETCHECK, 0, 0);
				SendMessage(hChkMeter[2], BM_SETCHECK, 0, 0);
				SendMessage(hChkMeter[3], BM_SETCHECK, 0, 0);
				SendMessage(hChkMeter[4], BM_SETCHECK, 0, 0);
				RecMeterOn = 1;
				mbits[8] = 0x80;
				if (wSetMetersRequest(M_id, mbits) != WSUCCESS) {
					GUI_Log("ERROR: Failed to set meter request");
				}
			} else {
				RecMeterOn = 0;
				mbits[8] = 0;
				mbits[UserMbitsByte] = 0;
				wSetMetersRequest(M_id, mbits);
			}
			break;
		case ID_CHK_METER2:
			if ((i = SendMessage(hChkMeter[1], BM_GETCHECK, 0, 0)) != 0) {
				SendMessage(hChkMeter[0], BM_SETCHECK, 0, 0);
				SendMessage(hChkMeter[2], BM_SETCHECK, 0, 0);
				SendMessage(hChkMeter[3], BM_SETCHECK, 0, 0);
				SendMessage(hChkMeter[4], BM_SETCHECK, 0, 0);
				RecMeterOn = 2;
				mbits[8] = 0x40;
				if (wSetMetersRequest(M_id, mbits) != WSUCCESS) {
					GUI_Log("ERROR: Failed to set meter request");
				}
			} else {
				RecMeterOn = 0;
				mbits[8] = 0;
				mbits[UserMbitsByte] = 0;
				wSetMetersRequest(M_id, mbits);
			}
			break;
		case ID_CHK_METER3:
			if ((i = SendMessage(hChkMeter[2], BM_GETCHECK, 0, 0)) != 0) {
				SendMessage(hChkMeter[0], BM_SETCHECK, 0, 0);
				SendMessage(hChkMeter[1], BM_SETCHECK, 0, 0);
				SendMessage(hChkMeter[3], BM_SETCHECK, 0, 0);
				SendMessage(hChkMeter[4], BM_SETCHECK, 0, 0);
				RecMeterOn = 3;
				mbits[8] = 0x20;
				if (wSetMetersRequest(M_id, mbits) != WSUCCESS) {
					GUI_Log("ERROR: Failed to set meter request");
				}
			} else {
				RecMeterOn = 0;
				mbits[8] = 0;
				mbits[UserMbitsByte] = 0;
				wSetMetersRequest(M_id, mbits);
			}
			break;
		case ID_CHK_METER4:
			if ((i = SendMessage(hChkMeter[3], BM_GETCHECK, 0, 0)) != 0) {
				SendMessage(hChkMeter[0], BM_SETCHECK, 0, 0);
				SendMessage(hChkMeter[1], BM_SETCHECK, 0, 0);
				SendMessage(hChkMeter[2], BM_SETCHECK, 0, 0);
				SendMessage(hChkMeter[4], BM_SETCHECK, 0, 0);
				RecMeterOn = 4;
				mbits[8] = 0x10;
				if (wSetMetersRequest(M_id, mbits) != WSUCCESS) {
					GUI_Log("ERROR: Failed to set meter request");
				}
			} else {
				RecMeterOn = 0;
				mbits[8] = 0;
				mbits[UserMbitsByte] = 0;
				wSetMetersRequest(M_id, mbits);
			}
			break;
		case ID_CHK_METERU:
			if ((i = SendMessage(hChkMeter[4], BM_GETCHECK, 0, 0)) != 0) {
				SendMessage(hChkMeter[0], BM_SETCHECK, 0, 0);
				SendMessage(hChkMeter[1], BM_SETCHECK, 0, 0);
				SendMessage(hChkMeter[2], BM_SETCHECK, 0, 0);
				SendMessage(hChkMeter[3], BM_SETCHECK, 0, 0);
				RecMeterOn = 5;
				mbits[8] = 0;
				mbits[UserMbitsByte] = UserMbit;
				if (wSetMetersRequest(M_id, mbits) != WSUCCESS) {
					GUI_Log("ERROR: Failed to set meter request");
				}
			} else {
				RecMeterOn = 0;
				mbits[8] = 0;
				mbits[UserMbitsByte] = 0;
				wSetMetersRequest(M_id, mbits);
			}
			break;
		}
		break;
	}

	case WM_USER + 1:
		FlushLogQueue();
		break;
	//
	case WM_DESTROY:
		if (isConnected) DoDisconnect();
		DeleteObject(hFontUI);
		DeleteObject(hFontBold);
		DeleteObject(hFontTitle);
		DeleteObject(hFontMono);
		DeleteObject(hBrBg);
		DeleteObject(hBrPanel);
		DeleteObject(hBrHeader);
		DeleteCriticalSection(&logCS);
		PostQuitMessage(0);
		wClose();
		break;
	//
	default:
		return DefWindowProc(hWnd_, msg, wParam, lParam);
	}
	return 0;
}
//
// WINMAIN
//
int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR cmdLine, int nShow) {
	// Enable visual styles
	// Create application bitmap, taskbar and systray icons, from the "file" in WWLIcon.h
	// used below and in setting a UI bitmap in the Windows WM_PAINT section
	HBITMAP hBmp = CreateBitmap(64, 64, 1, 32, WWLIcon);
	WIconInfo.fIcon = TRUE;
	WIconInfo.hbmMask = CreateBitmap(64, 64, 1, 1, 0);
	WIconInfo.hbmColor = hBmp;
	//
	// Ensure we have an icon that can be selected, especially for systray
	if ((WIcon = CreateIconIndirect(&WIconInfo)) == 0) {
		WIcon = LoadIcon(NULL, IDI_APPLICATION);
	}
	InitCommonControls();
	//
	WNDCLASSEX wc = {0};
	wc.cbSize = sizeof(wc);
	wc.style = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
	wc.lpfnWndProc = WndProc;
	wc.hInstance = hInst;
	wc.hbrBackground = (HBRUSH) (COLOR_WINDOW + 1);
	wc.lpszClassName = "wautorec_gui";
	wc.hIcon = WIcon;
	wc.hCursor = LoadCursor(NULL, IDC_ARROW);
	RegisterClassEx(&wc);
	//
	hWnd = CreateWindowEx(
	WS_EX_APPWINDOW, "wautorec_gui", "wautorec:  WING Auto-Recording Watchdog",
			WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, CW_USEDEFAULT, CW_USEDEFAULT,
			WIN_W, WIN_H, NULL, NULL, hInst, NULL);

	ShowWindow(GetConsoleWindow(), SW_HIDE);
	ShowWindow(hWnd, nShow);
	UpdateWindow(hWnd);
	//
	MSG msg;
	while (GetMessage(&msg, NULL, 0, 0)) {
		TranslateMessage(&msg);
		DispatchMessage(&msg);
	}
	return (int) msg.wParam;
}
