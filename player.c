/*
 * Minimal BASS player with tempo (BASS_FX), recording (BASSenc),
 * plugin loading and status display in a SysListView32.
 *
 * A playlist fills the left pane; opened files (dialog, command line,
 * drag & drop from Explorer) are queued there and played in order.
 * Double-click or Enter plays the selected entry, Delete removes it
 * (removing the playing track stops it).
 *
 * Keyboard:
 *   O           Open file(s) (added to the playlist)
 *   Tab         Switch between the playlist and the status list
 *   Space       Play / Pause
 *   Enter       Play from the start
 *   Pause/Break Play / Pause (global hotkey, works even without focus)
 *   Left/Right  Seek -5 / +5 sec
 *   B           Play backwards (toggle)
 *   F11 / F12   Hold to fast rewind / forward (tape-style cue/review)
 *   T / Shift+T Tempo down / up;   Ctrl+T reset
 *   P / Shift+P Pitch down / up (1 semitone);   Ctrl+P reset
 *   Q / Shift+Q Frequency down / up (100 Hz);   Ctrl+Q reset to native
 *   Backspace   Reset tempo, pitch and frequency
 *   C           Command box, MaPlEr syntax (e.g. 2:30, +5, t10, p=-3, q44100,
 *               v50, i58, n26; several at once: "v40 p+2 i58")
 *   M           Mono (downmix both channels, toggle)
 *   K           Add a bookmark at the current position
 *   Ctrl+B      Show the BPM and detect it from the current position
 *   Ctrl+Shift+B  Hide the BPM row again
 *   R           Start recording what is playing (-> Music\BASS PlAIer)
 *   E           Stop recording
 *   1..9, 0          Cut EQ band 1 dB (1 = 80 Hz .. 0 = 14 kHz)  [10-band EQ]
 *   Shift+1..9, 0    Boost that EQ band 1 dB
 *   Ctrl+1..9, 0     Reset that EQ band to 0 dB
 *   I / Shift+I      Cut / boost all EQ bands 1 dB
 *   Ctrl+I           Reset all EQ bands to flat
 *   Alt+F4         Quit
 *
 * Everything is also reachable from the menu bar (File, Play, Sound,
 * Bookmarks, Record, Help); bookmarks are kept in bookmarks.txt next to
 * the exe, so they survive a restart.
 *
 * Build with MinGW-w64 (see Makefile / build.bat).
 */

#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bass.h"
#include "bass_fx.h"
#include "bassenc.h"

#define APP_TITLE   "BASS PlAIer"
#define ID_LISTVIEW 1001
#define ID_PLAYLIST 1002
#define ID_TIMER    1
#define ID_HOTKEY_PAUSE 1
#define PLUGIN_DIR  "plugins"
#define REC_DIR     "BASS PlAIer"      /* recordings go to Music\BASS PlAIer */
#define PLAYLIST_W  200                /* width of the playlist pane (px) */
#define WM_APP_TRACKEND (WM_APP + 1)   /* posted when the playing track ends */

/* ---- bookmarks ---- */
#define BM_MAX        64               /* most bookmarks we keep */
#define BM_FILE       "bookmarks.txt"  /* saved next to the exe */
#define BM_MENU_FIXED 4                /* fixed items above the bookmark list */

/* ---- menu command ids ----
 * Every item does exactly what the matching key does, so the menu is a
 * discoverable copy of the keyboard rather than a second code path. */
enum {
    IDM_OPEN = 2000, IDM_ADD, IDM_REMOVE, IDM_CLEAR, IDM_EXIT,
    IDM_PLAY, IDM_RESTART, IDM_PREV, IDM_NEXT, IDM_REVERSE,
    IDM_BACK5, IDM_FWD5, IDM_BACK30, IDM_FWD30, IDM_GOTO, IDM_BPM,
    IDM_MONO,
    IDM_TEMPO_DN, IDM_TEMPO_UP, IDM_TEMPO_RST,
    IDM_PITCH_DN, IDM_PITCH_UP, IDM_PITCH_RST,
    IDM_FREQ_DN,  IDM_FREQ_UP,  IDM_FREQ_RST,
    IDM_VOL_DN,   IDM_VOL_UP,   IDM_VOL_RST,
    IDM_EQ_ALL_DN, IDM_EQ_ALL_UP, IDM_EQ_ALL_RST,
    IDM_RESET_ALL,
    IDM_REC_START, IDM_REC_STOP,
    IDM_BM_ADD, IDM_BM_CLEAR,
    IDM_HELP_KEYS, IDM_ABOUT,
    IDM_BPM_HIDE
};
#define IDM_BM_FIRST      2200   /* + n: jump to bookmark n */
#define IDM_BM_DEL_FIRST  2300   /* + n: remove bookmark n */
#define IDM_EQ_FIRST      2400   /* + band*3 + (0 cut, 1 boost, 2 reset) */

/* ---- global state ---- */
static HWND      g_hMain   = NULL;     /* main window */
static HWND      g_hList   = NULL;     /* SysListView32 (status) */
static WNDPROC   g_listProc = NULL;    /* original listview procedure */
static HWND      g_hPlist  = NULL;     /* SysListView32 (playlist) */
static WNDPROC   g_plistProc = NULL;   /* original playlist procedure */
static HWND      g_hFocus  = NULL;     /* pane that keeps the keyboard focus */
static DWORD     g_stream  = 0;        /* tempo stream (what we play) */
static DWORD     g_revStream = 0;      /* reverse decoder (direction control) */
static BOOL      g_reverse = FALSE;    /* playing backwards continuously? */
static BOOL      g_cueing  = FALSE;    /* fast cue/review while F11/F12 held? */
#define CUE_RATE  4.0f                 /* playback rate multiplier while cueing */
#define CUE_SLIDE 350                  /* ms to glide the rate up/down (spin-up feel) */
static float     g_tempo   = 0.0f;     /* tempo change in percent */
static float     g_pitch   = 0.0f;     /* pitch change in semitones */
static float     g_freq    = 0.0f;     /* playback sample rate in Hz */
static float     g_freqDef = 0.0f;     /* file's native sample rate (for reset) */
static BOOL      g_rec     = FALSE;    /* recording right now? */
static char      g_file[MAX_PATH] = "";
static char      g_recFile[MAX_PATH] = "";  /* current recording filename */
static float     g_bpm     = 0.0f;     /* BPM of the source, 0 = not known */
static BOOL      g_mono    = FALSE;    /* downmix to mono? (kept across files) */
static HDSP      g_monoDsp = 0;        /* the downmix DSP on the stream */
static volatile LONG g_bpmGen  = 0;    /* id of the newest BPM scan */
static volatile LONG g_bpmBusy = 0;    /* number of scans running */

/* ---- bookmarks: a named position in a file ---- */
typedef struct {
    char   path[MAX_PATH];
    char   name[64];
    double pos;                        /* seconds on the file's own timeline */
} BOOKMARK;
static BOOKMARK g_bm[BM_MAX];
static int      g_bmCount = 0;

/* ---- playlist ---- */
static char    (*g_plFiles)[MAX_PATH] = NULL;  /* full paths, grows on demand */
static int       g_plCount = 0;
static int       g_plCap   = 0;
static int       g_plCur   = -1;       /* index of the playing track, or -1 */

/* ---- 10-band peaking equalizer (BASS_FX) ---- */
#define EQ_BANDS    10
#define EQ_PER_ROW  5     /* shown 5 bands per list row */
static HFX        g_eqFx = 0;               /* peaking EQ effect on the stream */
static float      g_eqGain[EQ_BANDS] = {0}; /* per-band gain in dB; persists across files */
/* band centre frequencies (Hz) */
static const float g_eqFreq[EQ_BANDS] = {
    80.0f, 160.0f, 320.0f, 450.0f, 900.0f,
    1800.0f, 3600.0f, 7000.0f, 10000.0f, 14000.0f
};

/* ---- ListView rows ---- */
enum {
    ROW_FILE = 0, ROW_STATUS, ROW_POS, ROW_REMAIN, ROW_LEN,
    ROW_TEMPO, ROW_PITCH, ROW_FREQ, ROW_BPM, ROW_VOL, ROW_MONO, ROW_REC,
    ROW_EQ_LO,                     /* EQ bands 1-5 on one row, 6-10 on the next */
    ROW_EQ_HI,
    ROW_COUNT
};

/* column-0 label for each logical row */
static const char *g_rowName[ROW_COUNT] = {
    "File:", "Status:", "Position:", "Remaining:", "Length:",
    "Speed:", "Pitch:", "Frequency:", "BPM:", "Volume:", "Mono:", "Recording:",
    "Equalizer 1:", "Equalizer 2:"
};
/* current listview index of each logical row, or -1 while hidden */
static int  g_rowIdx[ROW_COUNT];
static BOOL g_showTempo = FALSE;   /* Tempo row hidden while tempo == 0 % */
static BOOL g_showPitch = FALSE;   /* Pitch row hidden while pitch == 0 */
static BOOL g_showEq    = FALSE;   /* EQ rows hidden while every band == 0 dB */
static BOOL g_showMono  = FALSE;   /* Mono row hidden while playing in stereo */
static BOOL g_showBpm   = FALSE;   /* BPM row hidden until Ctrl+B asks for it */

static BOOL handleKey(HWND hwnd, WPARAM key);   /* forward */
static void cueStop(void);                      /* forward (used by ListProc) */
static void updateList(void);                   /* forward (used by ListProc) */
static void plPlay(HWND hwnd, int idx);         /* forward (used by PlistProc) */
static void plRemove(int idx);                  /* forward (used by PlistProc) */

/* Subclass: the list sends keys to our handler first.
 * Keys we don't use (e.g. arrow up/down) pass through to the list itself. */
static LRESULT CALLBACK ListProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_KEYDOWN) {
        if (wp == VK_TAB) {           /* Tab: jump to the playlist pane */
            SetFocus(g_hPlist);
            return 0;
        }
        if (handleKey(GetParent(hwnd), wp))
            return 0;                 /* used -> swallow the key */
        /* otherwise: fall through to the list (navigation) */
    }
    if (msg == WM_KEYUP && (wp == VK_F11 || wp == VK_F12)) {
        cueStop();                    /* released -> stop fast cue/review */
        updateList();
        return 0;
    }
    /* Swallow WM_CHAR so the list's type-to-search doesn't move the
     * selection when our hotkeys (T, V, O, ...) are pressed. Arrow
     * navigation uses WM_KEYDOWN, so it is unaffected. */
    if (msg == WM_CHAR)
        return 0;
    if (msg == WM_DROPFILES)          /* dropped on the list -> main window */
        return SendMessage(GetParent(hwnd), WM_DROPFILES, wp, lp);
    if (msg == WM_SETFOCUS)
        g_hFocus = hwnd;              /* remember which pane the user is in */
    return CallWindowProc(g_listProc, hwnd, msg, wp, lp);
}

/* Subclass for the playlist: Enter plays the selected track, Delete removes
 * it; everything else behaves like the status list (global hotkeys work). */
static LRESULT CALLBACK PlistProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_KEYDOWN) {
        if (wp == VK_TAB) {           /* Tab: jump to the status pane */
            SetFocus(g_hList);
            return 0;
        }
        if (wp == VK_RETURN) {
            int sel = ListView_GetNextItem(hwnd, -1, LVNI_SELECTED);
            if (sel >= 0) plPlay(GetParent(hwnd), sel);
            return 0;
        }
        if (wp == VK_DELETE) {
            int sel = ListView_GetNextItem(hwnd, -1, LVNI_SELECTED);
            if (sel >= 0) {
                plRemove(sel);
                int count = ListView_GetItemCount(hwnd);
                if (sel >= count) sel = count - 1;   /* keep a row selected */
                if (sel >= 0)
                    ListView_SetItemState(hwnd, sel,
                        LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            }
            return 0;
        }
        if (handleKey(GetParent(hwnd), wp))
            return 0;                 /* used -> swallow the key */
    }
    if (msg == WM_KEYUP && (wp == VK_F11 || wp == VK_F12)) {
        cueStop();
        updateList();
        return 0;
    }
    if (msg == WM_CHAR)
        return 0;
    if (msg == WM_DROPFILES)
        return SendMessage(GetParent(hwnd), WM_DROPFILES, wp, lp);
    if (msg == WM_SETFOCUS)
        g_hFocus = hwnd;              /* remember which pane the user is in */
    return CallWindowProc(g_plistProc, hwnd, msg, wp, lp);
}

static void lvSetText(int row, const char *txt)
{
    if (g_rowIdx[row] >= 0)
        ListView_SetItemText(g_hList, g_rowIdx[row], 1, (LPSTR)txt);
}

/* (re)insert the visible rows; the Tempo and EQ rows can be hidden.
 * Only called when the visible set actually changes, not every tick. */
static void rebuildRows(void)
{
    /* remember the selection so it follows its row instead of jumping to the
     * top (like a Delphi TListView): same row if it survives, else the row
     * that takes its place among the remaining ones. */
    int oldSel = ListView_GetNextItem(g_hList, -1, LVNI_SELECTED);
    int selRow = -1;
    if (oldSel >= 0)
        for (int r = 0; r < ROW_COUNT; r++)
            if (g_rowIdx[r] == oldSel) { selRow = r; break; }

    ListView_DeleteAllItems(g_hList);
    for (int r = 0; r < ROW_COUNT; r++) g_rowIdx[r] = -1;

    int idx = 0;
    for (int r = 0; r < ROW_COUNT; r++) {
        if (r == ROW_TEMPO && !g_showTempo) continue;
        if (r == ROW_PITCH && !g_showPitch) continue;
        if (r == ROW_BPM && !g_showBpm) continue;
        if (r == ROW_MONO  && !g_showMono)  continue;
        if ((r == ROW_EQ_LO || r == ROW_EQ_HI) && !g_showEq) continue;
        LVITEM it = {0};
        it.mask = LVIF_TEXT;
        it.iItem = idx;
        it.iSubItem = 0;
        it.pszText = (LPSTR)g_rowName[r];
        ListView_InsertItem(g_hList, &it);
        ListView_SetItemText(g_hList, idx, 1, (LPSTR)"");
        g_rowIdx[r] = idx;
        idx++;
    }

    /* restore the selection */
    if (oldSel >= 0) {
        int newSel;
        if (selRow >= 0 && g_rowIdx[selRow] >= 0)
            newSel = g_rowIdx[selRow];          /* the same row is still shown */
        else {
            int count = ListView_GetItemCount(g_hList);   /* its row went away: */
            newSel = (oldSel < count) ? oldSel : count - 1;  /* keep the position */
        }
        if (newSel >= 0)
            ListView_SetItemState(g_hList, newSel,
                LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    }
}

static void buildList(HWND hwnd)
{
    /* playlist pane on the left */
    g_hPlist = CreateWindowEx(0, WC_LISTVIEW, "",
        WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_NOSORTHEADER |
        LVS_SHOWSELALWAYS,
        0, 0, PLAYLIST_W, 220, hwnd, (HMENU)ID_PLAYLIST,
        GetModuleHandle(NULL), NULL);
    ListView_SetExtendedListViewStyle(g_hPlist,
        LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);

    LVCOLUMN col = {0};
    col.mask = LVCF_TEXT | LVCF_WIDTH;
    col.cx = PLAYLIST_W - 24; col.pszText = (LPSTR)"Playlist";
    ListView_InsertColumn(g_hPlist, 0, &col);

    /* status pane on the right */
    g_hList = CreateWindowEx(0, WC_LISTVIEW, "",
        WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_NOSORTHEADER,
        PLAYLIST_W, 0, 480, 220, hwnd, (HMENU)ID_LISTVIEW,
        GetModuleHandle(NULL), NULL);
    ListView_SetExtendedListViewStyle(g_hList,
        LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);

    col.cx = 130; col.pszText = (LPSTR)"Property";
    ListView_InsertColumn(g_hList, 0, &col);
    col.cx = 350; col.pszText = (LPSTR)"Value";
    ListView_InsertColumn(g_hList, 1, &col);

    rebuildRows();   /* Tempo and EQ rows start hidden (everything is zeroed) */

    /* subclass both lists so they handle the keyboard themselves */
    g_listProc  = (WNDPROC)SetWindowLongPtr(g_hList,  GWLP_WNDPROC, (LONG_PTR)ListProc);
    g_plistProc = (WNDPROC)SetWindowLongPtr(g_hPlist, GWLP_WNDPROC, (LONG_PTR)PlistProc);
    /* accept files dropped from Explorer on any part of the window */
    DragAcceptFiles(hwnd, TRUE);
    DragAcceptFiles(g_hList, TRUE);
    DragAcceptFiles(g_hPlist, TRUE);
    g_hFocus = g_hPlist;   /* start in the playlist */
    SetFocus(g_hPlist);
}

/* ---- helper: folder the exe lives in (dir is a MAX_PATH buffer) ---- */
static BOOL exeDir(char *dir)
{
    DWORD n = GetModuleFileName(NULL, dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return FALSE;
    char *slash = strrchr(dir, '\\');
    if (!slash) return FALSE;
    *slash = 0;                     /* strip the exe name */
    return TRUE;
}

/* ---- full path of a file next to the exe ----
 * Resolved against the exe like the plugins folder, not the working
 * directory; FALSE if the path would not fit. */
static BOOL exeFile(char *out, size_t n, const char *leaf)
{
    char dir[MAX_PATH];
    if (!exeDir(dir)) return FALSE;
    return snprintf(out, n, "%s\\%s", dir, leaf) < (int)n;
}

/* ---- plugin loading: all .dll in the plugins folder next to the exe ----
 * The folder is resolved against the exe, not the working directory: opening
 * a file from Explorer starts us in the folder of that file, and a relative
 * path would then find no plugins at all. */
static void loadPlugins(void)
{
    char dir[MAX_PATH];
    if (!exeDir(dir)) return;

    WIN32_FIND_DATA fd;
    char pattern[MAX_PATH];
    snprintf(pattern, sizeof(pattern), "%s\\%s\\*.dll", dir, PLUGIN_DIR);
    HANDLE h = FindFirstFile(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        char full[MAX_PATH];
        snprintf(full, sizeof(full), "%s\\%s\\%s", dir, PLUGIN_DIR, fd.cFileName);
        BASS_PluginLoad(full, 0);   /* ignore errors for non-bass dlls */
    } while (FindNextFile(h, &fd));
    FindClose(h);
}

/* ---- helper: format seconds as h:mm:ss (hours always shown) ---- */
static void fmtTime(double secs, char *out, size_t n)
{
    if (secs < 0) secs = 0;
    int s = (int)(secs + 0.5);
    snprintf(out, n, "%d:%02d:%02d", s / 3600, (s % 3600) / 60, s % 60);
}

/* ---- BPM detection with BASS_FX ----
 * BASS_FX_BPM_DecodeGet() needs its own decoding channel and reads the
 * file as fast as it can, so the scan runs in a worker thread and the
 * result is picked up by the timer that refreshes the list. */
#define BPM_MIN       45      /* detection range, see MAKELONG below */
#define BPM_MAX      230
#define BPM_SCAN_SECS 60.0    /* how much audio to analyse */

typedef struct {
    char   path[MAX_PATH];
    double start;             /* where to start the analysis (seconds) */
    LONG   gen;               /* which scan this is */
} BPMJOB;

static DWORD WINAPI bpmThread(LPVOID param)
{
    BPMJOB *job = (BPMJOB *)param;
    float bpm = 0.0f;

    DWORD dec = BASS_StreamCreateFile(FALSE, job->path, 0, 0,
        BASS_STREAM_DECODE | BASS_SAMPLE_FLOAT);
    if (dec) {
        double len = BASS_ChannelBytes2Seconds(dec,
            BASS_ChannelGetLength(dec, BASS_POS_BYTE));
        double start = job->start;
        double end;
        /* too close to the end (or unknown length) -> analyse from the start */
        if (len > 0.0 && start > len - 5.0) start = 0.0;
        if (start < 0.0) start = 0.0;
        end = start + BPM_SCAN_SECS;
        if (len > 0.0 && end > len) end = len;
        bpm = BASS_FX_BPM_DecodeGet(dec, start, end,
            MAKELONG(BPM_MIN, BPM_MAX), 0, NULL, NULL);
        BASS_FX_BPM_Free(dec);
        BASS_StreamFree(dec);
    }

    /* a newer scan (or another file) may have been started meanwhile */
    if (job->gen == g_bpmGen) g_bpm = bpm;
    InterlockedDecrement((LONG *)&g_bpmBusy);
    free(job);
    return 0;
}

/* throw away the result of any scan that is still running */
static void cancelBpm(void)
{
    InterlockedIncrement((LONG *)&g_bpmGen);
    g_bpm = 0.0f;
}

static void startBpmScan(double startSec)
{
    if (!g_stream || !g_file[0]) return;

    BPMJOB *job = (BPMJOB *)malloc(sizeof(*job));
    if (!job) return;
    lstrcpyn(job->path, g_file, MAX_PATH);
    job->start = startSec;
    cancelBpm();
    job->gen = g_bpmGen;

    InterlockedIncrement((LONG *)&g_bpmBusy);
    HANDLE th = CreateThread(NULL, 0, bpmThread, job, 0, NULL);
    if (!th) {
        InterlockedDecrement((LONG *)&g_bpmBusy);
        free(job);
    } else {
        CloseHandle(th);
    }
}

/* wait for a running scan, so the worker is not left decoding
 * while BASS is being shut down */
static void waitForBpm(void)
{
    int spins = 500;                 /* at most ~5 seconds */
    while (g_bpmBusy && spins-- > 0) Sleep(10);
}

/* the position we are playing, in seconds (on the file's own timeline) */
static double curPos(void)
{
    if (!g_stream) return 0.0;
    return BASS_ChannelBytes2Seconds(g_stream,
        BASS_ChannelGetPosition(g_stream, BASS_POS_BYTE));
}

static void stopEncode(void)
{
    if (g_rec && g_stream) {
        BASS_Encode_Stop(g_stream);
        g_rec = FALSE;
    }
}

static void closeStream(void)
{
    stopEncode();
    cancelBpm();
    if (g_stream) {
        BASS_ChannelStop(g_stream);
        BASS_StreamFree(g_stream);   /* BASS_FX_FREESOURCE frees the whole chain */
        g_stream = 0;
        g_revStream = 0;             /* freed together with the stream */
        g_eqFx = 0;                  /* effect is freed together with the stream */
        g_monoDsp = 0;               /* DSP is freed together with the stream */
        g_cueing = FALSE;
    }
}

/* ---- attach the 10-band peaking EQ to the current stream ---- */
static void setupEq(void)
{
    if (!g_stream) return;
    g_eqFx = BASS_ChannelSetFX(g_stream, BASS_FX_BFX_PEAKEQ, 0);
    if (!g_eqFx) return;

    BASS_BFX_PEAKEQ eq;
    eq.fQ        = 0.0f;            /* 0 -> use fBandwidth instead */
    eq.fBandwidth = 1.0f;          /* one octave per band */
    eq.lChannel  = BASS_BFX_CHANALL;
    for (int b = 0; b < EQ_BANDS; b++) {
        eq.lBand   = b;
        eq.fCenter = g_eqFreq[b];
        eq.fGain   = g_eqGain[b];  /* reapply any previously chosen gains */
        BASS_FXSetParameters(g_eqFx, &eq);
    }
}

static void changeEqBand(int band, float delta)
{
    if (band < 0 || band >= EQ_BANDS) return;
    float g = g_eqGain[band] + delta;
    if (g < -15.0f) g = -15.0f;
    if (g >  15.0f) g =  15.0f;
    g_eqGain[band] = g;
    if (g_eqFx) {
        BASS_BFX_PEAKEQ eq;
        eq.lBand = band;
        BASS_FXGetParameters(g_eqFx, &eq);   /* keep centre/bandwidth, change gain */
        eq.fGain = g;
        BASS_FXSetParameters(g_eqFx, &eq);
    }
}

/* cut/boost every band by the same amount */
static void changeAllEq(float delta)
{
    for (int b = 0; b < EQ_BANDS; b++)
        changeEqBand(b, delta);
}

static void resetEq(void)
{
    for (int b = 0; b < EQ_BANDS; b++) {
        g_eqGain[b] = 0.0f;
        if (g_eqFx) {
            BASS_BFX_PEAKEQ eq;
            eq.lBand = b;
            BASS_FXGetParameters(g_eqFx, &eq);
            eq.fGain = 0.0f;
            BASS_FXSetParameters(g_eqFx, &eq);
        }
    }
}

/* any EQ band away from 0 dB? (decides whether the EQ rows are shown) */
static BOOL eqActive(void)
{
    for (int b = 0; b < EQ_BANDS; b++)
        if (g_eqGain[b] != 0.0f) return TRUE;
    return FALSE;
}

/* ---- anti-alias filter of the tempo stream ----
 * BASS_FX runs everything through SoundTouch's anti-alias filter, even at
 * rate 1. Its taps are rounded with +0.5 but never truncated in the float
 * build, so the filter colours the sound slightly (residual about -70 dB).
 * It is only needed when the rate differs from 1 (pitch, frequency, cue), so
 * it is switched off otherwise and a recording stays bit-identical. */
static void updateAAFilter(void)
{
    if (!g_stream) return;
    BOOL need = g_cueing || g_pitch != 0.0f ||
                (g_freqDef > 0.0f && g_freq != g_freqDef) ||
                BASS_ChannelIsSliding(g_stream, BASS_ATTRIB_TEMPO_FREQ);
    BASS_ChannelSetAttribute(g_stream, BASS_ATTRIB_TEMPO_OPTION_USE_AA_FILTER,
                             need ? 1.0f : 0.0f);
}

/* a frequency glide (cue spin-up/down) has finished: re-check the filter */
static void CALLBACK onSlideEnd(HSYNC handle, DWORD channel, DWORD data, void *user)
{
    (void)handle; (void)channel; (void)data; (void)user;
    updateAAFilter();
}

/* ---- mono downmix ----
 * A DSP on the playing stream averages the channels of every frame and
 * writes the result back to all of them, so the same signal comes out of
 * both speakers. The chain is 32-bit float (see playFile), so the samples
 * can be averaged as they are.
 * user = the channel count, which cannot change while the stream lives. */
static void CALLBACK monoProc(HDSP handle, DWORD channel, void *buffer,
                              DWORD length, void *user)
{
    (void)handle; (void)channel;
    int chans = (int)(DWORD_PTR)user;
    float *p = (float *)buffer;
    DWORD frames = length / (DWORD)(sizeof(float) * chans);

    for (DWORD f = 0; f < frames; f++, p += chans) {
        float sum = 0.0f;
        for (int c = 0; c < chans; c++) sum += p[c];
        sum /= (float)chans;
        for (int c = 0; c < chans; c++) p[c] = sum;
    }
}

/* attach or remove the downmix, following g_mono */
static void setupMono(void)
{
    if (g_monoDsp && g_stream) BASS_ChannelRemoveDSP(g_stream, g_monoDsp);
    g_monoDsp = 0;
    if (!g_stream || !g_mono) return;

    BASS_CHANNELINFO info;
    if (!BASS_ChannelGetInfo(g_stream, &info)) return;
    /* nothing to mix on a mono file, and the callback assumes float samples */
    if (info.chans < 2 || !(info.flags & BASS_SAMPLE_FLOAT)) return;
    g_monoDsp = BASS_ChannelSetDSP(g_stream, monoProc,
                                   (void *)(DWORD_PTR)info.chans, 0);
}

static void toggleMono(void)
{
    g_mono = !g_mono;
    setupMono();           /* takes effect on the next buffer */
}

/* ---- playlist handling ---- */
static const char *plBase(int idx)     /* filename without the directory */
{
    const char *base = strrchr(g_plFiles[idx], '\\');
    return base ? base + 1 : g_plFiles[idx];
}

/* row text: the playing track is marked with "> " */
static void plSetRowText(int idx)
{
    char buf[MAX_PATH + 4];
    snprintf(buf, sizeof(buf), "%s%s",
             idx == g_plCur ? "> " : "", plBase(idx));
    ListView_SetItemText(g_hPlist, idx, 0, buf);
}

/* append a file to the playlist; returns its index or -1 */
static int plAdd(const char *path)
{
    if (g_plCount == g_plCap) {
        int newCap = g_plCap ? g_plCap * 2 : 32;
        void *p = realloc(g_plFiles, newCap * sizeof(*g_plFiles));
        if (!p) return -1;
        g_plFiles = p;
        g_plCap = newCap;
    }
    lstrcpyn(g_plFiles[g_plCount], path, MAX_PATH);

    LVITEM it = {0};
    it.mask = LVIF_TEXT;
    it.iItem = g_plCount;
    it.pszText = (LPSTR)plBase(g_plCount);
    ListView_InsertItem(g_hPlist, &it);
    return g_plCount++;
}

static void plRemove(int idx)
{
    if (idx < 0 || idx >= g_plCount) return;
    memmove(g_plFiles[idx], g_plFiles[idx + 1],
            (size_t)(g_plCount - idx - 1) * sizeof(*g_plFiles));
    g_plCount--;
    ListView_DeleteItem(g_hPlist, idx);
    if (g_plCur == idx) {
        /* the playing row is gone: unload it, so it can't be played again
         * from a list it is no longer in (an empty list plays nothing) */
        closeStream();
        g_file[0] = 0;
        g_plCur = -1;
        updateList();
    } else if (g_plCur > idx) {
        g_plCur--;
    }
}

/* throw the whole playlist away (and whatever is playing from it) */
static void plClear(void)
{
    closeStream();
    g_file[0] = 0;
    g_plCur = -1;
    g_plCount = 0;
    ListView_DeleteAllItems(g_hPlist);
    updateList();
}

/* the playing track reached its end (posted from the BASS sync thread) */
static void CALLBACK onTrackEnd(HSYNC handle, DWORD channel, DWORD data, void *user)
{
    (void)handle; (void)channel; (void)data; (void)user;
    PostMessage(g_hMain, WM_APP_TRACKEND, 0, 0);
}

/* ---- open file and create tempo stream ---- */
static BOOL playFile(HWND hwnd, const char *path)
{
    closeStream();

    /* chain: file decoder -> reverse decoder -> tempo wrapper.
     * The reverse stage gives live forward/backward direction control. */
    DWORD dec = BASS_StreamCreateFile(FALSE, path, 0, 0,
        BASS_STREAM_DECODE | BASS_SAMPLE_FLOAT);
    if (!dec) {
        MessageBox(hwnd, "Could not open the file.", APP_TITLE, MB_ICONERROR);
        return FALSE;
    }
    g_revStream = BASS_FX_ReverseCreate(dec, 2.0f,
        BASS_STREAM_DECODE | BASS_FX_FREESOURCE);
    if (!g_revStream) {
        BASS_StreamFree(dec);
        MessageBox(hwnd, "Could not create reverse stream.", APP_TITLE, MB_ICONERROR);
        return FALSE;
    }
    g_stream = BASS_FX_TempoCreate(g_revStream, BASS_FX_FREESOURCE);
    if (!g_stream) {
        BASS_StreamFree(g_revStream);
        g_revStream = 0;
        MessageBox(hwnd, "Could not create tempo stream.", APP_TITLE, MB_ICONERROR);
        return FALSE;
    }

    lstrcpyn(g_file, path, MAX_PATH);
    g_tempo = 0.0f;
    g_pitch = 0.0f;
    g_reverse = FALSE;
    /* reverse streams default to playing backwards: force forward from the start */
    BASS_ChannelSetAttribute(g_revStream, BASS_ATTRIB_REVERSE_DIR, BASS_FX_RVS_FORWARD);
    BASS_ChannelSetPosition(g_stream, 0, BASS_POS_BYTE);
    BASS_ChannelSetAttribute(g_stream, BASS_ATTRIB_TEMPO, 0.0f);
    BASS_ChannelSetAttribute(g_stream, BASS_ATTRIB_TEMPO_PITCH, 0.0f);
    /* default frequency = the file's native sample rate */
    g_freq = 0.0f;
    BASS_ChannelGetAttribute(g_stream, BASS_ATTRIB_TEMPO_FREQ, &g_freq);
    if (g_freq <= 0.0f) {            /* fallback to the channel's reported rate */
        BASS_CHANNELINFO info;
        if (BASS_ChannelGetInfo(g_stream, &info)) g_freq = (float)info.freq;
    }
    g_freqDef = g_freq;
    updateAAFilter();          /* rate is 1 -> AA filter off (bit-exact path) */
    /* switch the AA filter off again once a cue glide back to normal is over */
    BASS_ChannelSetSync(g_stream, BASS_SYNC_SLIDE, 0, onSlideEnd, NULL);
    setupEq();                 /* 10-band EQ (reapplies current gains) */
    setupMono();               /* mono downmix, if it is switched on */
    /* advance to the next playlist track when this one ends */
    BASS_ChannelSetSync(g_stream, BASS_SYNC_END, 0, onTrackEnd, NULL);
    BASS_ChannelPlay(g_stream, FALSE);
    /* the BPM row is off by default, so only spend a worker thread on the
     * analysis while it is actually being shown */
    if (g_showBpm) startBpmScan(0.0);
    else           cancelBpm();   /* drop the previous track's value */
    return TRUE;
}

/* play playlist entry idx and mark it as the current track */
static void plPlay(HWND hwnd, int idx)
{
    if (idx < 0 || idx >= g_plCount) return;
    if (!playFile(hwnd, g_plFiles[idx])) return;
    int old = g_plCur;
    g_plCur = idx;
    if (old >= 0 && old < g_plCount) plSetRowText(old);   /* clear old marker */
    plSetRowText(idx);
    ListView_EnsureVisible(g_hPlist, idx, FALSE);
    updateList();
}

/* file dialog: the chosen files are appended to the playlist; with play
 * set, the first of them also starts playing (the menu can queue without
 * interrupting what is on) */
static void openFiles(HWND hwnd, BOOL play)
{
    static char buf[32768];    /* room for many selected files */
    buf[0] = 0;
    OPENFILENAME ofn = {0};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = "Audio files\0*.mp3;*.ogg;*.wav;*.flac;*.aac;*.m4a;*.opus\0All files\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = sizeof(buf);
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST |
                OFN_EXPLORER | OFN_ALLOWMULTISELECT;
    if (!GetOpenFileName(&ofn)) return;

    int first = -1;
    if (ofn.nFileOffset > 0 && buf[ofn.nFileOffset - 1] == '\0') {
        /* multiple files: directory, then a double-null list of names */
        const char *dir = buf;
        for (const char *p = buf + lstrlen(buf) + 1; *p; p += lstrlen(p) + 1) {
            char full[MAX_PATH];
            snprintf(full, sizeof(full), "%s\\%s", dir, p);
            int idx = plAdd(full);
            if (first < 0) first = idx;
        }
    } else {
        first = plAdd(buf);    /* single file: buf is the full path */
    }
    if (first >= 0 && play) plPlay(hwnd, first);
}

/* ---- seek relative ---- */
static void seekBy(double deltaSecs)
{
    if (!g_stream) return;
    QWORD pos = BASS_ChannelGetPosition(g_stream, BASS_POS_BYTE);
    double cur = BASS_ChannelBytes2Seconds(g_stream, pos);
    double nw = cur + deltaSecs;
    if (nw < 0) nw = 0;
    BASS_ChannelSetPosition(g_stream,
        BASS_ChannelSeconds2Bytes(g_stream, nw), BASS_POS_BYTE);
}

static void setTempo(float v)
{
    if (!g_stream) return;
    if (v < -95.0f)  v = -95.0f;   /* BASS_FX limit */
    if (v > 5000.0f) v = 5000.0f;
    g_tempo = v;
    BASS_ChannelSetAttribute(g_stream, BASS_ATTRIB_TEMPO, g_tempo);
}
static void changeTempo(float delta) { setTempo(g_tempo + delta); }
static void resetTempo(void)         { setTempo(0.0f); }

/* pitch in semitones (independent of tempo) */
static void setPitch(float v)
{
    if (!g_stream) return;
    if (v < -60.0f) v = -60.0f;
    if (v >  60.0f) v =  60.0f;
    g_pitch = v;
    updateAAFilter();          /* on before shifting, off once back at 0 */
    BASS_ChannelSetAttribute(g_stream, BASS_ATTRIB_TEMPO_PITCH, g_pitch);
}
static void changePitch(float delta) { setPitch(g_pitch + delta); }
static void resetPitch(void)         { setPitch(0.0f); }

/* playback sample rate in Hz (changes speed and pitch together) */
static void setFreq(float v)
{
    if (!g_stream) return;
    if (v < 1000.0f)   v = 1000.0f;
    if (v > 192000.0f) v = 192000.0f;
    g_freq = v;
    BASS_ChannelSetAttribute(g_stream, BASS_ATTRIB_TEMPO_FREQ, g_freq);
    updateAAFilter();          /* after setting: this also ends a running glide */
}
static void changeFreq(float delta) { setFreq(g_freq + delta); }
static void resetFreq(void)         { if (g_freqDef > 0.0f) setFreq(g_freqDef); }

static void setVol(float v)   /* linear factor: 1.0 = 100 % */
{
    if (!g_stream) return;
    if (v < 0.0f) v = 0.0f;
    if (v > 3.0f) v = 3.0f;   /* up to 300 % */
    BASS_ChannelSetAttribute(g_stream, BASS_ATTRIB_VOL, v);
}

static void changeVol(float delta)
{
    if (!g_stream) return;
    float v = 1.0f;
    BASS_ChannelGetAttribute(g_stream, BASS_ATTRIB_VOL, &v);
    setVol(v + delta);
}

static void resetVol(void) { setVol(1.0f); }

/* ---- reverse playback & tape-style fast cue/review ---- */
static void setReverseDir(int dir)   /* +1 = forward, -1 = backward */
{
    if (g_revStream)
        BASS_ChannelSetAttribute(g_revStream, BASS_ATTRIB_REVERSE_DIR,
            dir < 0 ? BASS_FX_RVS_REVERSE : BASS_FX_RVS_FORWARD);
}

/* toggle continuous backwards playback at normal speed */
static void toggleReverse(void)
{
    if (!g_revStream) return;
    g_reverse = !g_reverse;
    if (!g_cueing) setReverseDir(g_reverse ? -1 : +1);
    if (BASS_ChannelIsActive(g_stream) != BASS_ACTIVE_PLAYING)
        BASS_ChannelPlay(g_stream, FALSE);
}

/* hold F11/F12: scrub fast in the given direction, like a tape recorder.
 * Speed comes from cranking the playback rate up, so the pitch rises too. */
static void cueStart(int dir)        /* +1 = forward, -1 = backward */
{
    if (!g_stream || g_cueing) return;
    g_cueing = TRUE;
    updateAAFilter();                    /* the rate is about to leave 1 */
    setReverseDir(dir);
    /* glide the rate up rather than jumping, so it spins up like a tape.
     * Slide the attribute directly so the user's g_freq setting is untouched. */
    BASS_ChannelSlideAttribute(g_stream, BASS_ATTRIB_TEMPO_FREQ,
        g_freq * CUE_RATE, CUE_SLIDE);
    if (BASS_ChannelIsActive(g_stream) != BASS_ACTIVE_PLAYING)
        BASS_ChannelPlay(g_stream, FALSE);
}

static void cueStop(void)
{
    if (!g_cueing) return;
    g_cueing = FALSE;
    setReverseDir(g_reverse ? -1 : +1);   /* back to the chosen direction */
    BASS_ChannelSlideAttribute(g_stream, BASS_ATTRIB_TEMPO_FREQ,
        g_freq, CUE_SLIDE);               /* glide back down to normal */
}

static void togglePlay(void)
{
    if (!g_stream) return;
    if (BASS_ChannelIsActive(g_stream) == BASS_ACTIVE_PLAYING)
        BASS_ChannelPause(g_stream);
    else
        BASS_ChannelPlay(g_stream, FALSE);
}

static void playFromStart(void)
{
    if (!g_stream) return;
    BASS_ChannelPlay(g_stream, TRUE);   /* TRUE = restart from the beginning */
}

/* ---- folder recordings are written to ----
 * Always an absolute path. A bare filename lands in the working directory,
 * which is whatever started us: the folder of a file opened from Explorer,
 * the last folder picked in the open dialog, or even System32.
 * SHGetSpecialFolderLocation and SHGetMalloc are used rather than
 * SHGetFolderPath because the Windows 95 shell32 has them too. */
#ifndef CSIDL_MYMUSIC
#define CSIDL_MYMUSIC 0x000d            /* Windows ME / 2000 and later */
#endif
static BOOL shellFolder(int csidl, char *dir)
{
    LPITEMIDLIST pidl;
    LPMALLOC m;
    if (SHGetSpecialFolderLocation(NULL, csidl, &pidl) != S_OK) return FALSE;
    BOOL ok = SHGetPathFromIDList(pidl, dir) && dir[0];
    if (SHGetMalloc(&m) == S_OK) {
        m->lpVtbl->Free(m, pidl);
        m->lpVtbl->Release(m);
    }
    return ok;
}

/* "BASS PlAIer" in the user's Music folder; My Documents where there is no
 * Music folder (Windows 95/98/NT 4), the exe's folder as a last resort. If
 * the subfolder cannot be created its parent is used as it is. */
static BOOL recDir(char *dir)
{
    if (!shellFolder(CSIDL_MYMUSIC, dir) && !shellFolder(CSIDL_PERSONAL, dir) &&
        !exeDir(dir))
        return FALSE;
    size_t n = strlen(dir);
    if (n > 0 && dir[n - 1] == '\\') dir[n - 1] = 0;   /* drive root "C:\" */
    char sub[MAX_PATH];
    if (snprintf(sub, sizeof(sub), "%s\\%s", dir, REC_DIR) >= (int)sizeof(sub))
        return TRUE;
    CreateDirectory(sub, NULL);         /* fails harmlessly if it exists */
    DWORD a = GetFileAttributes(sub);
    if (a != 0xFFFFFFFF && (a & FILE_ATTRIBUTE_DIRECTORY))
        lstrcpy(dir, sub);
    return TRUE;
}

/* ---- start recording what is playing ---- */
static void startEncode(HWND hwnd)
{
    if (!g_stream || g_rec) return;
    char dir[MAX_PATH];
    if (!recDir(dir)) {
        MessageBox(hwnd, "Could not find a folder for the recording.", APP_TITLE, MB_ICONERROR);
        return;
    }
    /* unique filename with date+time so nothing is overwritten */
    SYSTEMTIME t; GetLocalTime(&t);
    if (snprintf(g_recFile, sizeof(g_recFile),
            "%s\\recording_%04d%02d%02d_%02d%02d%02d.wav", dir,
            t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond)
            >= (int)sizeof(g_recFile)) {
        MessageBox(hwnd, "The recording folder path is too long.", APP_TITLE, MB_ICONERROR);
        return;
    }
    /* BASS_ENCODE_PCM writes a WAV in the channel's own format. The
     * channel is float, so this produces a 32-bit float WAV. (Add
     * BASS_ENCODE_FP_16BIT to convert to 16-bit integer instead.) */
    if (BASS_Encode_Start(g_stream, g_recFile,
            BASS_ENCODE_PCM, NULL, NULL))
        g_rec = TRUE;
    else {
        char msg[MAX_PATH + 64];
        snprintf(msg, sizeof(msg), "Could not start recording to\n%s", g_recFile);
        MessageBox(hwnd, msg, APP_TITLE, MB_ICONERROR);
    }
}

/* ---- update ListView ---- */
static void updateList(void)
{
    char buf[256];

    /* show the Tempo row only when tempo != 0, the Pitch row only when
     * pitch != 0, and the EQ rows only when at least one band is boosted/cut.
     * Rebuild only on a real change. */
    BOOL wantTempo = (g_tempo != 0.0f);
    BOOL wantPitch = (g_pitch != 0.0f);
    BOOL wantEq    = eqActive();
    BOOL wantMono  = g_mono;
    if (wantTempo != g_showTempo || wantPitch != g_showPitch ||
        wantEq != g_showEq || wantMono != g_showMono) {
        g_showTempo = wantTempo;
        g_showPitch = wantPitch;
        g_showEq    = wantEq;
        g_showMono  = wantMono;
        rebuildRows();
    }

    if (g_stream) {
        const char *base = strrchr(g_file, '\\');
        lvSetText(ROW_FILE, base ? base + 1 : g_file);

        DWORD st = BASS_ChannelIsActive(g_stream);
        snprintf(buf, sizeof(buf), "%s%s",
            st == BASS_ACTIVE_PLAYING ? "Playing" :
            st == BASS_ACTIVE_PAUSED  ? "Paused"  :
            st == BASS_ACTIVE_STALLED ? "Buffering" : "Stopped",
            g_cueing ? "  <<>> cue" : g_reverse ? "  << reverse" : "");
        lvSetText(ROW_STATUS, buf);

        char t[32];
        QWORD pos = BASS_ChannelGetPosition(g_stream, BASS_POS_BYTE);
        QWORD len = BASS_ChannelGetLength(g_stream, BASS_POS_BYTE);
        /* BASS reports time on the original timeline; scale it to real
         * playback time at the current tempo. +100 % = double speed
         * (half the time), -50 % = half speed (double the time). */
        double factor = (g_tempo + 100.0) / 100.0;
        if (factor < 0.01) factor = 0.01;        /* guard (tempo is clamped >= -90) */
        double posSec = BASS_ChannelBytes2Seconds(g_stream, pos) / factor;
        double lenSec = BASS_ChannelBytes2Seconds(g_stream, len) / factor;
        fmtTime(posSec, t, sizeof(t));
        lvSetText(ROW_POS, t);
        fmtTime(lenSec - posSec, t, sizeof(t));   /* time remaining */
        lvSetText(ROW_REMAIN, t);
        fmtTime(lenSec, t, sizeof(t));
        lvSetText(ROW_LEN, t);

        snprintf(buf, sizeof(buf), "%.0f %%", g_tempo);
        lvSetText(ROW_TEMPO, buf);

        snprintf(buf, sizeof(buf), "%g", g_pitch);
        lvSetText(ROW_PITCH, buf);

        snprintf(buf, sizeof(buf), "%.0f Hz", g_freq);
        lvSetText(ROW_FREQ, buf);

        /* tempo and frequency both change the speed, and with it the BPM */
        if (g_bpm > 0.0f) {
            float rate = (100.0f + g_tempo) / 100.0f;
            if (g_freqDef > 0.0f && g_freq > 0.0f) rate *= g_freq / g_freqDef;
            float cur = g_bpm * rate;
            if (rate != 1.0f)
                snprintf(buf, sizeof(buf), "%.1f (original %.1f)", cur, g_bpm);
            else
                snprintf(buf, sizeof(buf), "%.1f", g_bpm);
        } else if (g_bpmBusy) {
            snprintf(buf, sizeof(buf), "analysing...");
        } else {
            snprintf(buf, sizeof(buf), "unknown");
        }
        lvSetText(ROW_BPM, buf);

        float vol = 1.0f;
        BASS_ChannelGetAttribute(g_stream, BASS_ATTRIB_VOL, &vol);
        snprintf(buf, sizeof(buf), "%.0f %%", vol * 100.0f);
        lvSetText(ROW_VOL, buf);
    } else {
        lvSetText(ROW_FILE, "(none)");
        lvSetText(ROW_STATUS, "Stopped");
        lvSetText(ROW_POS, "0:00:00");
        lvSetText(ROW_REMAIN, "0:00:00");
        lvSetText(ROW_LEN, "0:00:00");
        lvSetText(ROW_TEMPO, "0 %");
        lvSetText(ROW_FREQ, "-");
        lvSetText(ROW_BPM, "-");
        lvSetText(ROW_VOL, "100 %");
    }
    /* the downmix cannot do anything with a file that is already mono */
    if (g_mono)
        lvSetText(ROW_MONO,
                  (g_stream && !g_monoDsp) ? "on (nothing to mix down)" : "on");

    if (g_rec) {
        char rb[MAX_PATH + 8];
        snprintf(rb, sizeof(rb), "YES -> %s", g_recFile);
        lvSetText(ROW_REC, rb);
    } else {
        lvSetText(ROW_REC, "no");
    }

    /* EQ gains: 5 bands per row as "freq:gain" cells (persist always) */
    for (int r = 0; r < 2; r++) {
        char line[256];
        line[0] = 0;
        for (int i = 0; i < EQ_PER_ROW; i++) {
            int b = r * EQ_PER_ROW + i;
            char cell[32];
            if (g_eqFreq[b] >= 1000.0f)
                snprintf(cell, sizeof(cell), "%gk:%+.0f",
                         g_eqFreq[b] / 1000.0, g_eqGain[b]);
            else
                snprintf(cell, sizeof(cell), "%g:%+.0f",
                         (double)g_eqFreq[b], g_eqGain[b]);
            if (i) strncat(line, ",   ", sizeof(line) - strlen(line) - 1);
            strncat(line, cell, sizeof(line) - strlen(line) - 1);
        }
        lvSetText(ROW_EQ_LO + r, line);
    }
}

/* ---- small modal input dialog (returns the entered text) ---- */
static char g_inText[256];
static BOOL g_inDone, g_inOk;

static LRESULT CALLBACK InputProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_COMMAND) {
        if (LOWORD(w) == IDOK) {
            GetWindowText(GetDlgItem(h, 100), g_inText, sizeof(g_inText));
            g_inOk = TRUE; g_inDone = TRUE;
        } else if (LOWORD(w) == IDCANCEL) {
            g_inDone = TRUE;
        }
        return 0;
    }
    if (m == WM_CLOSE) { g_inDone = TRUE; return 0; }
    return DefWindowProc(h, m, w, l);
}

static BOOL inputBox(HWND parent, const char *title, const char *prompt,
                     const char *init, char *out, int outlen)
{
    static BOOL reg = FALSE;
    HINSTANCE hi = GetModuleHandle(NULL);
    if (!reg) {
        WNDCLASS wc = {0};
        wc.lpfnWndProc   = InputProc;
        wc.hInstance     = hi;
        wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = "InputBox";
        RegisterClass(&wc);
        reg = TRUE;
    }
    g_inDone = g_inOk = FALSE; g_inText[0] = 0;

    RECT pr; GetWindowRect(parent, &pr);
    HWND dlg = CreateWindowEx(WS_EX_DLGMODALFRAME, "InputBox", title,
        WS_POPUP | WS_CAPTION | WS_SYSMENU,
        pr.left + 50, pr.top + 60, 300, 150, parent, NULL, hi, NULL);

    HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    HWND st = CreateWindow("STATIC", prompt, WS_CHILD | WS_VISIBLE,
        14, 14, 260, 20, dlg, NULL, hi, NULL);
    HWND ed = CreateWindowEx(WS_EX_CLIENTEDGE, "EDIT", "",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
        14, 40, 258, 24, dlg, (HMENU)100, hi, NULL);
    HWND ok = CreateWindow("BUTTON", "OK",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
        56, 78, 80, 28, dlg, (HMENU)IDOK, hi, NULL);
    HWND ca = CreateWindow("BUTTON", "Cancel",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP,
        146, 78, 100, 28, dlg, (HMENU)IDCANCEL, hi, NULL);
    SendMessage(st, WM_SETFONT, (WPARAM)font, TRUE);
    SendMessage(ed, WM_SETFONT, (WPARAM)font, TRUE);
    SendMessage(ok, WM_SETFONT, (WPARAM)font, TRUE);
    SendMessage(ca, WM_SETFONT, (WPARAM)font, TRUE);

    if (init && *init) {
        SetWindowText(ed, init);       /* offer a value to edit or overtype */
        SendMessage(ed, EM_SETSEL, 0, -1);
    }

    EnableWindow(parent, FALSE);
    ShowWindow(dlg, SW_SHOW);
    SetFocus(ed);

    MSG msg;
    while (!g_inDone && GetMessage(&msg, NULL, 0, 0)) {
        if (!IsDialogMessage(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
    }
    EnableWindow(parent, TRUE);
    DestroyWindow(dlg);
    SetForegroundWindow(parent);
    if (g_inOk && out) lstrcpyn(out, g_inText, outlen);
    return g_inOk;
}

/* jump to a specific time in seconds */
static void seekTo(double secs)
{
    if (!g_stream) return;
    if (secs < 0) secs = 0;
    BASS_ChannelSetPosition(g_stream,
        BASS_ChannelSeconds2Bytes(g_stream, secs), BASS_POS_BYTE);
}

/* ---- command box, with the same syntax as MaPlEr ----
 * Several commands can be given at once, separated by spaces:
 *   30      go to 30 minutes        2:30 / 1:02:03   go to m:ss / h:mm:ss
 *   +5      5 minutes forward       -0:30            30 seconds back
 *   t10     tempo +10 %             t+5 / t-5        tempo 5 % up / down
 *   p2      pitch +2 semitones      p=-3             pitch to -3
 *   q44100  frequency 44100 Hz      q+5000           frequency 5000 Hz up
 *   v50     volume 50 %             v-10             volume 10 % down
 *   i58     EQ band 5 to +8 dB      i9-3 / i0=-3     band 9 3 dB down /
 *                                                    band 10 (0) to -3 dB
 *   n26     play track 26           n+15 / n-1       15 tracks on / 1 back
 * After the letter, '+' or '-' changes the current value, while '=' or a
 * plain number sets it, so a negative value is set with '='.
 * Example: "v40 p+2 i58 i9-3 i0=-3". */

/* The value after a command letter: "=x" or "x" sets (rel = FALSE), "+x" or
 * "-x" changes by x (rel = TRUE, *val carries the sign). FALSE unless s is
 * exactly one number. */
static BOOL parseCmdValue(const char *s, BOOL *rel, double *val)
{
    char *end;
    *rel = (*s == '+' || *s == '-');
    if (*s == '=') s++;
    const char *d = (*s == '+' || *s == '-') ? s + 1 : s;
    if (!isdigit((unsigned char)*d) && *d != '.') return FALSE;
    *val = strtod(s, &end);
    return end != s && *end == 0;
}

/* A time: "m" (decimals allowed: 1.5 = 1:30), "m:ss" or "h:mm:ss".
 * FALSE unless s is exactly such a time. */
static BOOL parseCmdTime(const char *s, double *secs)
{
    double t = 0.0;
    int parts = 0;
    for (;;) {
        char *end;
        if (!isdigit((unsigned char)*s) && *s != '.') return FALSE;
        double v = strtod(s, &end);
        if (end == s) return FALSE;
        t = t * 60.0 + v;
        parts++;
        if (*end == 0) break;
        if (*end != ':' || parts == 3) return FALSE;
        s = end + 1;
    }
    *secs = (parts == 1) ? t * 60.0 : t;   /* a bare number means minutes */
    return TRUE;
}

/* run one command; FALSE if it could not be understood */
static BOOL runOneCommand(HWND hwnd, const char *s)
{
    BOOL rel;
    double v;
    switch (tolower((unsigned char)*s)) {
    case 't':
        if (!parseCmdValue(s + 1, &rel, &v)) return FALSE;
        setTempo((float)(rel ? g_tempo + v : v));
        return TRUE;
    case 'p':
        if (!parseCmdValue(s + 1, &rel, &v)) return FALSE;
        setPitch((float)(rel ? g_pitch + v : v));
        return TRUE;
    case 'q':
        if (!parseCmdValue(s + 1, &rel, &v)) return FALSE;
        setFreq((float)(rel ? g_freq + v : v));
        return TRUE;
    case 'v': {                                 /* percent */
        if (!parseCmdValue(s + 1, &rel, &v)) return FALSE;
        float cur = 1.0f;
        if (g_stream) BASS_ChannelGetAttribute(g_stream, BASS_ATTRIB_VOL, &cur);
        setVol((float)(rel ? cur + v / 100.0 : v / 100.0));
        return TRUE;
    }
    case 'i': {                                 /* i<band><value>, band 0 = 10 */
        if (!isdigit((unsigned char)s[1])) return FALSE;
        int band = (s[1] == '0') ? EQ_BANDS - 1 : s[1] - '1';
        if (!parseCmdValue(s + 2, &rel, &v)) return FALSE;
        changeEqBand(band, (float)(rel ? v : v - g_eqGain[band]));
        return TRUE;
    }
    case 'n': {                                 /* track number, from 1 */
        if (!parseCmdValue(s + 1, &rel, &v)) return FALSE;
        if (g_plCount == 0) return FALSE;
        int idx = rel ? g_plCur + (int)v : (int)v - 1;
        if (idx < 0) idx = 0;
        if (idx >= g_plCount) idx = g_plCount - 1;
        plPlay(hwnd, idx);
        ListView_SetItemState(g_hPlist, -1, 0, LVIS_SELECTED);
        ListView_SetItemState(g_hPlist, idx,
            LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        return TRUE;
    }
    case '+': case '-':                         /* relative time */
        if (!parseCmdTime(s + 1, &v)) return FALSE;
        seekBy(*s == '-' ? -v : v);
        return TRUE;
    default:                                    /* absolute time */
        if (!parseCmdTime(s, &v)) return FALSE;
        seekTo(v);
        return TRUE;
    }
}

static void runCommand(HWND hwnd)
{
    char buf[sizeof(g_inText)];
    if (!inputBox(hwnd, "Enter command:", "Enter command:", NULL,
                  buf, sizeof(buf)))
        return;
    BOOL bad = FALSE;
    for (char *tok = strtok(buf, " \t"); tok; tok = strtok(NULL, " \t"))
        if (!runOneCommand(hwnd, tok)) bad = TRUE;
    if (bad) MessageBeep(MB_ICONEXCLAMATION);   /* something was not understood */
}


/* ---- BPM row on demand ----
 * Hidden by default: BASS_FX always returns a guess, which is noise on
 * material without a beat. Nothing is analysed while the row is hidden. */
static void showBpm(void)          /* Ctrl+B: show the row and detect from here */
{
    if (!g_showBpm) { g_showBpm = TRUE; rebuildRows(); }
    startBpmScan(curPos());
}

static void hideBpm(void)          /* Ctrl+Shift+B: hide it again */
{
    if (!g_showBpm) return;
    g_showBpm = FALSE;
    cancelBpm();                   /* discard a running scan */
    rebuildRows();
}

/* ---- bookmarks ----
 * A bookmark is a named position in a file. The list lives in a plain
 * tab-separated text file next to the exe, one line per bookmark, so it
 * can also be edited by hand:  seconds<TAB>name<TAB>file
 * Positions are kept on the file's own timeline (like seeking), so they
 * stay correct whatever tempo or frequency is set when they are used. */
static void bmLoad(void)
{
    char path[MAX_PATH];
    if (!exeFile(path, sizeof(path), BM_FILE)) return;
    FILE *f = fopen(path, "r");
    if (!f) return;

    char line[MAX_PATH + 128];
    g_bmCount = 0;
    while (g_bmCount < BM_MAX && fgets(line, sizeof(line), f)) {
        char *nl = strpbrk(line, "\r\n");
        if (nl) *nl = 0;
        if (!line[0] || line[0] == '#') continue;      /* blank or comment */
        char *tab1 = strchr(line, '\t');
        if (!tab1) continue;
        *tab1++ = 0;
        char *tab2 = strchr(tab1, '\t');
        if (!tab2) continue;
        *tab2++ = 0;
        if (!*tab2) continue;                          /* no filename */

        BOOKMARK *b = &g_bm[g_bmCount];
        b->pos = atof(line);
        if (b->pos < 0.0) b->pos = 0.0;
        lstrcpyn(b->name, *tab1 ? tab1 : tab2, sizeof(b->name));
        lstrcpyn(b->path, tab2, MAX_PATH);
        g_bmCount++;
    }
    fclose(f);
}

static void bmSave(void)
{
    char path[MAX_PATH];
    if (!exeFile(path, sizeof(path), BM_FILE)) return;
    FILE *f = fopen(path, "w");
    if (!f) return;      /* read-only folder: bookmarks just won't persist */
    fputs("# BASS PlAIer bookmarks: seconds<TAB>name<TAB>file\n", f);
    for (int i = 0; i < g_bmCount; i++)
        fprintf(f, "%.3f\t%s\t%s\n", g_bm[i].pos, g_bm[i].name, g_bm[i].path);
    fclose(f);
}

static void rebuildBookmarkMenu(void);   /* forward (menu code below) */

/* bookmark the position we are playing, under a name the user can edit */
static void bmAdd(HWND hwnd)
{
    if (!g_stream || !g_file[0]) return;
    if (g_bmCount >= BM_MAX) {
        MessageBox(hwnd, "There is no room for more bookmarks.",
                   APP_TITLE, MB_ICONINFORMATION);
        return;
    }

    double pos = curPos();
    char t[32];
    fmtTime(pos, t, sizeof(t));
    const char *base = strrchr(g_file, '\\');
    char suggest[64], name[64];
    /* time first: with a long filename it is the name that gets cut */
    snprintf(suggest, sizeof(suggest), "%s  %s", t, base ? base + 1 : g_file);
    if (!inputBox(hwnd, "Add bookmark", "Name:", suggest, name, sizeof(name)))
        return;
    /* a tab would break the file format, an empty name hides the entry */
    for (char *p = name; *p; p++) if (*p == '\t') *p = ' ';
    if (!name[0]) lstrcpyn(name, suggest, sizeof(name));

    BOOKMARK *b = &g_bm[g_bmCount++];
    lstrcpyn(b->path, g_file, MAX_PATH);
    lstrcpyn(b->name, name, sizeof(b->name));
    b->pos = pos;
    bmSave();
    rebuildBookmarkMenu();
}

static void bmRemove(int idx)
{
    if (idx < 0 || idx >= g_bmCount) return;
    memmove(&g_bm[idx], &g_bm[idx + 1],
            (size_t)(g_bmCount - idx - 1) * sizeof(g_bm[0]));
    g_bmCount--;
    bmSave();
    rebuildBookmarkMenu();
}

static void bmClear(HWND hwnd)
{
    if (g_bmCount == 0) return;
    if (MessageBox(hwnd, "Remove all bookmarks?", APP_TITLE,
                   MB_OKCANCEL | MB_ICONQUESTION) != IDOK) return;
    g_bmCount = 0;
    bmSave();
    rebuildBookmarkMenu();
}

/* play a bookmark: its file is loaded (and queued) if it isn't on already */
static void bmGo(HWND hwnd, int idx)
{
    if (idx < 0 || idx >= g_bmCount) return;
    double pos = g_bm[idx].pos;                /* copies: plPlay may remove */
    char path[MAX_PATH];                       /* the entry from under us    */
    lstrcpyn(path, g_bm[idx].path, MAX_PATH);

    if (!g_stream || lstrcmpi(g_file, path) != 0) {
        int at = -1;
        for (int i = 0; i < g_plCount; i++)
            if (lstrcmpi(g_plFiles[i], path) == 0) { at = i; break; }
        if (at < 0) at = plAdd(path);          /* not queued yet: queue it */
        if (at < 0) return;
        plPlay(hwnd, at);
        if (!g_stream) return;                 /* the file could not be played */
    }
    BASS_ChannelSetPosition(g_stream,
        BASS_ChannelSeconds2Bytes(g_stream, pos), BASS_POS_BYTE);
    /* a bookmark plays: pick it up again if the track was paused or had
     * run to its end */
    if (BASS_ChannelIsActive(g_stream) != BASS_ACTIVE_PLAYING)
        BASS_ChannelPlay(g_stream, FALSE);
    updateList();
}

/* ---- menu bar ----
 * Every item does what the matching key does, so the menu is a
 * discoverable copy of the keyboard rather than a second code path. */
static HMENU g_bmMenu    = NULL;   /* the Bookmarks popup (rebuilt on change) */
static HMENU g_bmDelMenu = NULL;   /* its Remove submenu */

/* label for one EQ band, e.g. "80 Hz" or "14 kHz" */
static void eqBandLabel(int band, char *out, size_t n)
{
    if (g_eqFreq[band] >= 1000.0f)
        snprintf(out, n, "%g kHz", g_eqFreq[band] / 1000.0);
    else
        snprintf(out, n, "%g Hz", (double)g_eqFreq[band]);
}

/* the bookmark list itself: one item to play it, one under Remove to
 * delete it. Called whenever the list changes. */
static void rebuildBookmarkMenu(void)
{
    if (!g_bmMenu || !g_bmDelMenu) return;

    while (GetMenuItemCount(g_bmMenu) > BM_MENU_FIXED)
        DeleteMenu(g_bmMenu, BM_MENU_FIXED, MF_BYPOSITION);
    while (GetMenuItemCount(g_bmDelMenu) > 0)
        DeleteMenu(g_bmDelMenu, 0, MF_BYPOSITION);

    if (g_bmCount == 0) {
        AppendMenu(g_bmMenu,    MF_STRING | MF_GRAYED, 0, "(none yet)");
        AppendMenu(g_bmDelMenu, MF_STRING | MF_GRAYED, 0, "(none yet)");
        return;
    }
    for (int i = 0; i < g_bmCount; i++) {
        char label[160], t[32];
        fmtTime(g_bm[i].pos, t, sizeof(t));
        /* the first nine get a number to type */
        if (i < 9)
            snprintf(label, sizeof(label), "&%d  %s\t%s", i + 1, g_bm[i].name, t);
        else
            snprintf(label, sizeof(label), "%d  %s\t%s", i + 1, g_bm[i].name, t);
        AppendMenu(g_bmMenu, MF_STRING, IDM_BM_FIRST + i, label);
        snprintf(label, sizeof(label), "%s\t%s", g_bm[i].name, t);
        AppendMenu(g_bmDelMenu, MF_STRING, IDM_BM_DEL_FIRST + i, label);
    }
}

static void buildMenu(HWND hwnd)
{
    HMENU bar = CreateMenu();

    HMENU file = CreatePopupMenu();
    AppendMenu(file, MF_STRING, IDM_OPEN,   "&Open files...\tO");
    AppendMenu(file, MF_STRING, IDM_ADD,    "&Add to playlist...");
    AppendMenu(file, MF_SEPARATOR, 0, NULL);
    AppendMenu(file, MF_STRING, IDM_REMOVE, "&Remove selected track\tDel");
    AppendMenu(file, MF_STRING, IDM_CLEAR,  "&Clear playlist");
    AppendMenu(file, MF_SEPARATOR, 0, NULL);
    AppendMenu(file, MF_STRING, IDM_EXIT,   "E&xit\tAlt+F4");
    AppendMenu(bar, MF_POPUP, (UINT_PTR)file, "&File");

    HMENU play = CreatePopupMenu();
    AppendMenu(play, MF_STRING, IDM_PLAY,    "&Play / Pause\tSpace");
    AppendMenu(play, MF_STRING, IDM_RESTART, "Play from the &start\tEnter");
    AppendMenu(play, MF_SEPARATOR, 0, NULL);
    AppendMenu(play, MF_STRING, IDM_PREV,    "Pre&vious track");
    AppendMenu(play, MF_STRING, IDM_NEXT,    "&Next track");
    AppendMenu(play, MF_SEPARATOR, 0, NULL);
    AppendMenu(play, MF_STRING, IDM_REVERSE, "Play &backwards\tB");
    AppendMenu(play, MF_SEPARATOR, 0, NULL);
    AppendMenu(play, MF_STRING, IDM_BACK5,   "Back 5 seconds\tLeft");
    AppendMenu(play, MF_STRING, IDM_FWD5,    "Forward 5 seconds\tRight");
    AppendMenu(play, MF_STRING, IDM_BACK30,  "Back 30 seconds\tCtrl+Left");
    AppendMenu(play, MF_STRING, IDM_FWD30,   "Forward 30 seconds\tCtrl+Right");
    AppendMenu(play, MF_STRING, IDM_GOTO,    "&Go to / command...\tC");
    AppendMenu(play, MF_SEPARATOR, 0, NULL);
    AppendMenu(play, MF_STRING, IDM_BPM,      "Show and detect B&PM\tCtrl+B");
    AppendMenu(play, MF_STRING, IDM_BPM_HIDE, "&Hide BPM\tCtrl+Shift+B");
    AppendMenu(bar, MF_POPUP, (UINT_PTR)play, "&Play");

    HMENU tempo = CreatePopupMenu();
    AppendMenu(tempo, MF_STRING, IDM_TEMPO_DN,  "&Slower\tT");
    AppendMenu(tempo, MF_STRING, IDM_TEMPO_UP,  "&Faster\tShift+T");
    AppendMenu(tempo, MF_STRING, IDM_TEMPO_RST, "&Reset\tCtrl+T");

    HMENU pitch = CreatePopupMenu();
    AppendMenu(pitch, MF_STRING, IDM_PITCH_DN,  "&Down a semitone\tP");
    AppendMenu(pitch, MF_STRING, IDM_PITCH_UP,  "&Up a semitone\tShift+P");
    AppendMenu(pitch, MF_STRING, IDM_PITCH_RST, "&Reset\tCtrl+P");

    HMENU freq = CreatePopupMenu();
    AppendMenu(freq, MF_STRING, IDM_FREQ_DN,  "&Down 100 Hz\tQ");
    AppendMenu(freq, MF_STRING, IDM_FREQ_UP,  "&Up 100 Hz\tShift+Q");
    AppendMenu(freq, MF_STRING, IDM_FREQ_RST, "&Native rate\tCtrl+Q");

    HMENU vol = CreatePopupMenu();
    AppendMenu(vol, MF_STRING, IDM_VOL_DN,  "&Down\tV");
    AppendMenu(vol, MF_STRING, IDM_VOL_UP,  "&Up\tShift+V");
    AppendMenu(vol, MF_STRING, IDM_VOL_RST, "&Reset (100 %)\tCtrl+V");

    HMENU eq = CreatePopupMenu();
    AppendMenu(eq, MF_STRING, IDM_EQ_ALL_DN,  "&Cut all bands\tI");
    AppendMenu(eq, MF_STRING, IDM_EQ_ALL_UP,  "&Boost all bands\tShift+I");
    AppendMenu(eq, MF_STRING, IDM_EQ_ALL_RST, "&Flat\tCtrl+I");
    AppendMenu(eq, MF_SEPARATOR, 0, NULL);
    for (int b = 0; b < EQ_BANDS; b++) {
        /* one submenu per band; the number keys do the same thing, so the
         * key is shown next to the band like any other shortcut */
        char band[32], label[64];
        eqBandLabel(b, band, sizeof(band));
        HMENU one = CreatePopupMenu();
        AppendMenu(one, MF_STRING, IDM_EQ_FIRST + b * 3 + 0, "&Cut 1 dB");
        AppendMenu(one, MF_STRING, IDM_EQ_FIRST + b * 3 + 1, "&Boost 1 dB");
        AppendMenu(one, MF_STRING, IDM_EQ_FIRST + b * 3 + 2, "&Reset");
        snprintf(label, sizeof(label), "%s\t%c", band,
                 b == EQ_BANDS - 1 ? '0' : (char)('1' + b));
        AppendMenu(eq, MF_POPUP, (UINT_PTR)one, label);
    }

    HMENU sound = CreatePopupMenu();
    AppendMenu(sound, MF_STRING, IDM_MONO, "&Mono\tM");
    AppendMenu(sound, MF_SEPARATOR, 0, NULL);
    AppendMenu(sound, MF_POPUP, (UINT_PTR)tempo, "&Tempo");
    AppendMenu(sound, MF_POPUP, (UINT_PTR)pitch, "&Pitch");
    AppendMenu(sound, MF_POPUP, (UINT_PTR)freq,  "&Frequency");
    AppendMenu(sound, MF_POPUP, (UINT_PTR)vol,   "&Volume");
    AppendMenu(sound, MF_POPUP, (UINT_PTR)eq,    "&Equalizer");
    AppendMenu(sound, MF_SEPARATOR, 0, NULL);
    AppendMenu(sound, MF_STRING, IDM_RESET_ALL,
               "&Reset tempo, pitch and frequency\tBackspace");
    AppendMenu(bar, MF_POPUP, (UINT_PTR)sound, "&Sound");

    g_bmMenu    = CreatePopupMenu();
    g_bmDelMenu = CreatePopupMenu();
    AppendMenu(g_bmMenu, MF_STRING, IDM_BM_ADD, "&Add bookmark here...\tK");
    AppendMenu(g_bmMenu, MF_POPUP, (UINT_PTR)g_bmDelMenu, "&Remove");
    AppendMenu(g_bmMenu, MF_STRING, IDM_BM_CLEAR, "Remove a&ll...");
    AppendMenu(g_bmMenu, MF_SEPARATOR, 0, NULL);   /* BM_MENU_FIXED items */
    rebuildBookmarkMenu();                         /* then the list itself */
    AppendMenu(bar, MF_POPUP, (UINT_PTR)g_bmMenu, "&Bookmarks");

    HMENU rec = CreatePopupMenu();
    AppendMenu(rec, MF_STRING, IDM_REC_START, "&Start recording\tR");
    AppendMenu(rec, MF_STRING, IDM_REC_STOP,  "S&top recording\tE");
    AppendMenu(bar, MF_POPUP, (UINT_PTR)rec, "&Record");

    HMENU help = CreatePopupMenu();
    AppendMenu(help, MF_STRING, IDM_HELP_KEYS, "&Keyboard shortcuts");
    AppendMenu(help, MF_SEPARATOR, 0, NULL);
    AppendMenu(help, MF_STRING, IDM_ABOUT,     "&About");
    AppendMenu(bar, MF_POPUP, (UINT_PTR)help, "&Help");

    SetMenu(hwnd, bar);
}

/* grey out what cannot be done right now and tick the toggles */
static void updateMenuState(HWND hwnd)
{
    /* items that do nothing without a loaded track (the EQ and the mono
     * setting are kept across files, so those stay available, and so does
     * the command box, whose i and n commands work without a track) */
    static const int needStream[] = {
        IDM_PLAY, IDM_RESTART, IDM_REVERSE, IDM_BACK5, IDM_FWD5,
        IDM_BACK30, IDM_FWD30,
        IDM_TEMPO_DN, IDM_TEMPO_UP, IDM_TEMPO_RST,
        IDM_PITCH_DN, IDM_PITCH_UP, IDM_PITCH_RST,
        IDM_FREQ_DN, IDM_FREQ_UP, IDM_FREQ_RST,
        IDM_VOL_DN, IDM_VOL_UP, IDM_VOL_RST,
        IDM_RESET_ALL, IDM_BM_ADD
    };
    HMENU bar = GetMenu(hwnd);
    if (!bar) return;

    UINT on = g_stream ? MF_ENABLED : MF_GRAYED;
    for (int i = 0; i < (int)(sizeof(needStream) / sizeof(needStream[0])); i++)
        EnableMenuItem(bar, needStream[i], MF_BYCOMMAND | on);

    int sel = ListView_GetNextItem(g_hPlist, -1, LVNI_SELECTED);
    EnableMenuItem(bar, IDM_REMOVE, MF_BYCOMMAND |
        (sel >= 0 ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(bar, IDM_CLEAR, MF_BYCOMMAND |
        (g_plCount > 0 ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(bar, IDM_PREV, MF_BYCOMMAND |
        (g_plCur > 0 ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(bar, IDM_NEXT, MF_BYCOMMAND |
        (g_plCur >= 0 && g_plCur + 1 < g_plCount ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(bar, IDM_REC_START, MF_BYCOMMAND |
        (g_stream && !g_rec ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(bar, IDM_REC_STOP, MF_BYCOMMAND |
        (g_rec ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(bar, IDM_BM_CLEAR, MF_BYCOMMAND |
        (g_bmCount > 0 ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(bar, IDM_BPM_HIDE, MF_BYCOMMAND |
        (g_showBpm ? MF_ENABLED : MF_GRAYED));

    CheckMenuItem(bar, IDM_REVERSE, MF_BYCOMMAND |
        (g_reverse ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(bar, IDM_MONO, MF_BYCOMMAND |
        (g_mono ? MF_CHECKED : MF_UNCHECKED));
}

static void showKeys(HWND hwnd)
{
    MessageBox(hwnd,
        "O           Open file(s), added to the playlist\r\n"
        "Tab         Switch between the playlist and the status list\r\n"
        "Enter       Play the selected track / play from the start\r\n"
        "Delete      Remove the selected track\r\n"
        "Space       Play / pause (Pause/Break works without focus)\r\n"
        "Left/Right  Seek 5 sec, with Ctrl 30 sec\r\n"
        "B           Play backwards\r\n"
        "F11 / F12   Hold for fast rewind / forward\r\n"
        "M           Mono\r\n"
        "K           Add a bookmark here\r\n"
        "T / P / Q   Tempo / pitch / frequency down"
        " (Shift up, Ctrl reset)\r\n"
        "V           Volume down (Shift up, Ctrl reset)\r\n"
        "1..9, 0     Cut an EQ band (Shift boost, Ctrl reset)\r\n"
        "I           Cut all EQ bands (Shift boost, Ctrl flat)\r\n"
        "Backspace   Reset tempo, pitch and frequency\r\n"
        "C           Command box (2:30, +5, t10, p=-3, q44100, v50, i58, n26;\r\n"
        "            several at once: v40 p+2 i58)\r\n"
        "Ctrl+B      Show the BPM and detect it from here\r\n"
        "Ctrl+Shift+B  Hide the BPM row\r\n"
        "R / E       Start / stop recording (to Music\\BASS PlAIer)\r\n"
        "Alt+F4      Quit",
        "Keyboard shortcuts", MB_OK | MB_ICONINFORMATION);
}

static void showAbout(HWND hwnd)
{
    MessageBox(hwnd,
        APP_TITLE "\r\n\r\n"
        "A small player built on BASS, BASS_FX and BASSenc:\r\n"
        "playlist, tempo, pitch and frequency control, reverse and\r\n"
        "tape-style cueing, a 10-band equalizer, BPM detection,\r\n"
        "mono downmix, bookmarks and recording to WAV.",
        "About " APP_TITLE, MB_OK | MB_ICONINFORMATION);
}

/* one menu item; the ranges (bookmarks, EQ bands) are handled by the caller */
static void menuCommand(HWND hwnd, int id)
{
    int sel;
    switch (id) {
    case IDM_OPEN:    openFiles(hwnd, TRUE);  break;
    case IDM_ADD:     openFiles(hwnd, FALSE); break;
    case IDM_REMOVE:
        sel = ListView_GetNextItem(g_hPlist, -1, LVNI_SELECTED);
        if (sel >= 0) plRemove(sel);
        break;
    case IDM_CLEAR:   plClear(); break;
    case IDM_EXIT:    PostMessage(hwnd, WM_CLOSE, 0, 0); break;

    case IDM_PLAY:    togglePlay();    break;
    case IDM_RESTART: playFromStart(); break;
    case IDM_PREV:    if (g_plCur > 0) plPlay(hwnd, g_plCur - 1); break;
    case IDM_NEXT:    if (g_plCur >= 0 && g_plCur + 1 < g_plCount)
                          plPlay(hwnd, g_plCur + 1);
                      break;
    case IDM_REVERSE: toggleReverse(); break;
    case IDM_BACK5:   seekBy(-5.0);    break;
    case IDM_FWD5:    seekBy(+5.0);    break;
    case IDM_BACK30:  seekBy(-30.0);   break;
    case IDM_FWD30:   seekBy(+30.0);   break;
    case IDM_GOTO:    runCommand(hwnd);       break;
    case IDM_BPM:      showBpm(); break;
    case IDM_BPM_HIDE: hideBpm(); break;

    case IDM_MONO:      toggleMono();        break;
    case IDM_TEMPO_DN:  changeTempo(-1.0f);  break;
    case IDM_TEMPO_UP:  changeTempo(+1.0f);  break;
    case IDM_TEMPO_RST: resetTempo();        break;
    case IDM_PITCH_DN:  changePitch(-1.0f);  break;
    case IDM_PITCH_UP:  changePitch(+1.0f);  break;
    case IDM_PITCH_RST: resetPitch();        break;
    case IDM_FREQ_DN:   changeFreq(-100.0f); break;
    case IDM_FREQ_UP:   changeFreq(+100.0f); break;
    case IDM_FREQ_RST:  resetFreq();         break;
    case IDM_VOL_DN:    changeVol(-0.01f);   break;
    case IDM_VOL_UP:    changeVol(+0.01f);   break;
    case IDM_VOL_RST:   resetVol();          break;
    case IDM_EQ_ALL_DN:  changeAllEq(-1.0f); break;
    case IDM_EQ_ALL_UP:  changeAllEq(+1.0f); break;
    case IDM_EQ_ALL_RST: resetEq();          break;
    case IDM_RESET_ALL: resetTempo(); resetPitch(); resetFreq(); break;

    case IDM_REC_START: startEncode(hwnd); break;
    case IDM_REC_STOP:  stopEncode();      break;

    case IDM_BM_ADD:    bmAdd(hwnd);   break;
    case IDM_BM_CLEAR:  bmClear(hwnd); break;

    case IDM_HELP_KEYS: showKeys(hwnd);  break;
    case IDM_ABOUT:     showAbout(hwnd); break;
    default:            return;
    }
    updateList();
}

/* Returns TRUE if the key was used (and should be swallowed),
 * FALSE if the list should get it itself (e.g. arrow up/down for navigation). */
static BOOL handleKey(HWND hwnd, WPARAM key)
{
    BOOL shift = (GetKeyState(VK_SHIFT)   & 0x8000) != 0;
    BOOL ctrl  = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    BOOL used  = TRUE;

    /* number keys drive the EQ directly, like the volume keys: the plain
     * number cuts its band, Shift+number boosts it, Ctrl+number resets it
     * to 0 dB. 1..9 -> bands 1..9, 0 -> the last band (14 kHz). Top row
     * and numpad both work. */
    if ((key >= '0' && key <= '9') ||
        (key >= VK_NUMPAD0 && key <= VK_NUMPAD9)) {
        int d = (key >= VK_NUMPAD0) ? (int)(key - VK_NUMPAD0)
                                    : (int)(key - '0');
        int band = (d == 0) ? EQ_BANDS - 1 : d - 1;
        if (ctrl)
            changeEqBand(band, -g_eqGain[band]);   /* delta back to 0 dB */
        else
            changeEqBand(band, shift ? +1.0f : -1.0f);
        updateList();
        return TRUE;
    }

    switch (key) {
    case 'O':       openFiles(hwnd, TRUE); break;
    case VK_SPACE:  togglePlay(); break;
    case VK_RETURN: playFromStart(); break;
    case VK_LEFT:   seekBy(ctrl ? -30.0 : -5.0); break;
    case VK_RIGHT:  seekBy(ctrl ? +30.0 : +5.0); break;
    case 'C':       runCommand(hwnd); break;
    case 'M':       toggleMono(); break;              /* mono on/off */
    case 'K':       bmAdd(hwnd); break;               /* bookmark here */
    case 'I':       if (ctrl)  resetEq();                       /* Ctrl+I: flatten */
                    else       changeAllEq(shift ? +1.0f : -1.0f);
                    break;                                      /* I down / Shift+I up (all bands) */
    case 'T':       if (ctrl)       resetTempo();          /* Ctrl+T: reset */
                    else            changeTempo(shift ? +1.0f : -1.0f);
                    break;                                  /* T down / Shift+T up */
    case 'P':       if (ctrl)       resetPitch();          /* Ctrl+P: reset */
                    else            changePitch(shift ? +1.0f : -1.0f);
                    break;                                  /* P down / Shift+P up (semitone) */
    case 'Q':       if (ctrl)       resetFreq();           /* Ctrl+Q: back to native */
                    else            changeFreq(shift ? +100.0f : -100.0f);
                    break;                                  /* Q down / Shift+Q up (100 Hz) */
    case 'V':       if (ctrl)       resetVol();
                    else if (shift)  changeVol(+0.01f);    /* Shift+V: up   */
                    else             changeVol(-0.01f);    /* V: down       */
                    break;
    case 'B':       if (ctrl && shift) hideBpm();      /* Ctrl+Shift+B: hide the BPM */
                    else if (ctrl)     showBpm();      /* Ctrl+B: show it and detect */
                    else               toggleReverse(); /* B: play backwards on/off */
                    break;
    case VK_F11:    cueStart(-1); break;     /* hold = fast rewind  (tape style) */
    case VK_F12:    cueStart(+1); break;     /* hold = fast forward (tape style) */
    case 'R':       startEncode(hwnd); break;
    case 'E':       stopEncode(); break;
    case VK_BACK:   resetTempo(); resetPitch(); resetFreq(); break;  /* reset tempo/pitch/freq */
    default:        used = FALSE; break;   /* arrow up/down etc. -> list */
    }
    if (used) updateList();
    return used;
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        g_hMain = hwnd;
        bmLoad();          /* before the menu, which lists the bookmarks */
        buildMenu(hwnd);
        buildList(hwnd);
        SetTimer(hwnd, ID_TIMER, 200, NULL);
        /* global Pause/Break hotkey: pauses even when we don't have focus */
        RegisterHotKey(hwnd, ID_HOTKEY_PAUSE, 0, VK_PAUSE);
        return 0;
    case WM_SIZE: {
        int w = LOWORD(lp), h = HIWORD(lp);
        int pw = (w > PLAYLIST_W * 2) ? PLAYLIST_W : w / 2;
        MoveWindow(g_hPlist, 0, 0, pw, h, TRUE);
        MoveWindow(g_hList, pw, 0, w - pw, h, TRUE);
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id >= IDM_BM_FIRST && id < IDM_BM_FIRST + BM_MAX) {
            bmGo(hwnd, id - IDM_BM_FIRST);
        } else if (id >= IDM_BM_DEL_FIRST && id < IDM_BM_DEL_FIRST + BM_MAX) {
            bmRemove(id - IDM_BM_DEL_FIRST);
        } else if (id >= IDM_EQ_FIRST && id < IDM_EQ_FIRST + EQ_BANDS * 3) {
            int band = (id - IDM_EQ_FIRST) / 3;
            switch ((id - IDM_EQ_FIRST) % 3) {
            case 0:  changeEqBand(band, -1.0f); break;
            case 1:  changeEqBand(band, +1.0f); break;
            default: changeEqBand(band, -g_eqGain[band]); break;  /* to 0 dB */
            }
            updateList();
        } else {
            menuCommand(hwnd, id);
        }
        return 0;
    }
    case WM_INITMENU:
        updateMenuState(hwnd);
        return 0;
    case WM_NOTIFY: {
        NMHDR *nm = (NMHDR *)lp;
        if (nm->hwndFrom == g_hPlist && nm->code == NM_DBLCLK) {
            int sel = ((NMITEMACTIVATE *)lp)->iItem;
            if (sel >= 0) plPlay(hwnd, sel);
        }
        return 0;
    }
    case WM_DROPFILES: {
        /* files dragged in from Explorer: queue all, play the first */
        HDROP drop = (HDROP)wp;
        UINT n = DragQueryFile(drop, 0xFFFFFFFF, NULL, 0);
        int first = -1;
        for (UINT i = 0; i < n; i++) {
            char path[MAX_PATH];
            if (DragQueryFile(drop, i, path, MAX_PATH)) {
                int idx = plAdd(path);
                if (first < 0) first = idx;
            }
        }
        DragFinish(drop);
        if (first >= 0) plPlay(hwnd, first);
        return 0;
    }
    case WM_COPYDATA: {
        /* a second instance (e.g. Explorer "Open with") hands us a file:
         * dwData 1 = queue and play, 2 = queue only */
        COPYDATASTRUCT *cd = (COPYDATASTRUCT *)lp;
        if (cd && cd->lpData && cd->cbData &&
            (cd->dwData == 1 || cd->dwData == 2)) {
            char path[MAX_PATH];
            lstrcpyn(path, (const char *)cd->lpData, MAX_PATH);
            int idx = plAdd(path);
            if (idx >= 0 && cd->dwData == 1) plPlay(hwnd, idx);
            return TRUE;
        }
        return FALSE;
    }
    case WM_APP_TRACKEND:
        /* while cueing backwards the stream can "end" at position 0:
         * that is not the end of the track, so don't advance */
        if (!g_cueing && g_plCur >= 0 && g_plCur + 1 < g_plCount)
            plPlay(hwnd, g_plCur + 1);
        else
            updateList();
        return 0;
    case WM_SETFOCUS:
        /* keep the keyboard on the pane the user last used (playlist at start) */
        SetFocus(g_hFocus ? g_hFocus : g_hPlist);
        return 0;
    case WM_TIMER:
        updateList();
        return 0;
    case WM_KEYDOWN:
        handleKey(hwnd, wp);
        return 0;
    case WM_KEYUP:
        if (wp == VK_F11 || wp == VK_F12) { cueStop(); updateList(); }
        return 0;
    case WM_HOTKEY:
        if (wp == ID_HOTKEY_PAUSE) { togglePlay(); updateList(); }
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, ID_TIMER);
        UnregisterHotKey(hwnd, ID_HOTKEY_PAUSE);
        closeStream();
        waitForBpm();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE prev, LPSTR cmd, int show)
{
    (void)prev; (void)cmd;

    /* files on the command line (e.g. opened from Explorer): if the player
     * is already running, hand them over to that instance instead of
     * starting a second one. First file plays, the rest are queued. */
    if (__argc > 1) {
        HWND other = FindWindow("BassPlAIerWnd", NULL);
        if (other) {
            for (int i = 1; i < __argc; i++) {
                COPYDATASTRUCT cd;
                cd.dwData = (i == 1) ? 1 : 2;
                cd.cbData = (DWORD)lstrlen(__argv[i]) + 1;
                cd.lpData = __argv[i];
                SendMessage(other, WM_COPYDATA, 0, (LPARAM)&cd);
            }
            if (IsIconic(other)) ShowWindow(other, SW_RESTORE);
            SetForegroundWindow(other);
            return 0;
        }
    }

    /* check runtime version of BASS_FX */
    if (HIWORD(BASS_FX_GetVersion()) != BASSVERSION) {
        MessageBox(NULL, "Wrong bass_fx.dll version.", APP_TITLE, MB_ICONERROR);
        return 1;
    }

    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_LISTVIEW_CLASSES };
    InitCommonControlsEx(&icc);

    if (!BASS_Init(-1, 44100, 0, NULL, NULL)) {
        MessageBox(NULL, "BASS_Init failed.", APP_TITLE, MB_ICONERROR);
        return 1;
    }
    /* smaller buffer = lower latency (default is 500 ms).
     * BASS_CONFIG_BUFFER must be set BEFORE streams are created.
     * Increase it if the sound stutters. */
    BASS_SetConfig(BASS_CONFIG_BUFFER, 100);       /* playback buffer in ms */
    BASS_SetConfig(BASS_CONFIG_UPDATEPERIOD, 10);  /* refill every 10 ms */
    loadPlugins();

    WNDCLASS wc = {0};
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInst;
    wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = "BassPlAIerWnd";
    RegisterClass(&wc);

    HWND hwnd = CreateWindow("BassPlAIerWnd", APP_TITLE,
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 700, 430,
        NULL, NULL, hInst, NULL);
    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);
    SetFocus(hwnd);   /* the main window receives keys, not the list */

    /* queue the command-line files and start playing the first one */
    if (__argc > 1) {
        int first = -1;
        for (int i = 1; i < __argc; i++) {
            int idx = plAdd(__argv[i]);
            if (first < 0) first = idx;
        }
        if (first >= 0) plPlay(hwnd, first);
    }

    MSG m;
    while (GetMessage(&m, NULL, 0, 0)) {
        TranslateMessage(&m);
        DispatchMessage(&m);
    }

    BASS_PluginFree(0);
    BASS_Free();
    free(g_plFiles);
    return (int)m.wParam;
}
