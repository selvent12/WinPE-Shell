/*
 * datetime.c - "Date & time" (Windows Settings > Time & language > Date & time). Own code, Win32 + Winsock.
 *
 *   WinPE-ShellUI.exe datetime [sync [server]]   the window (calendar flyout link, Quick settings, ms-settings:dateandtime);
 *                                                "datetime sync": SNTP synchronisation without a window (rc 0 = ok)
 *
 *   - current date and time; time zone (all zones of the system, as "(UTC+02:00) Athens, Bucharest"), automatic
 *     daylight saving time;
 *   - set the date and time by hand;
 *   - "Sync now": SNTP (RFC 4330) against a time server (default time.windows.com), needs the network;
 *   - "Keep these settings on the boot stick": <stick>\MyPE\config\datetime.ini (time zone, daylight saving, server,
 *     sync when the network is on); the agent sets the time zone at boot (DateTimeApplySaved).
 * WinPE starts in Pacific Standard Time: without a time zone the clock of the PC is shown as if it were PST.
 * Log: "datetime: ...".
 */
#define _CRT_RAND_S             /* rand_s: the SNTP request nonce */
#include "shellui.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <commctrl.h>
#include <wchar.h>
#include <stdio.h>
#include <stdlib.h>

#define DT_CLASS  L"WinPE-Shell.DateTime"
#define DT_MUTEX  L"Local\\WinPE-Shell.DateTime"
#define DT_DEFSERVER L"time.windows.com"
#define WM_APP_SYNCED (WM_APP + 70)
#define MAXTZ 160

enum {
    IDD_NOW = 1001, IDD_TZ, IDD_DST, IDD_DATE, IDD_TIME, IDD_SET, IDD_SERVER, IDD_SYNC, IDD_SYNCSTATE, IDD_KEEP, IDD_CLOSE,
    IDD_LTZ, IDD_LSET, IDD_LSRV, IDD_GSYNC, IDD_GMANUAL
};

typedef struct { DYNAMIC_TIME_ZONE_INFORMATION dtzi; wchar_t display[160]; LONG bias; } TzEntry;

static struct {
    HWND hwnd;
    double s;
    HFONT font, big;
    TzEntry *tz; int nTz;
    HANDLE worker;
    wchar_t syncMsg[300];
    BOOL syncOk;
} D;

static volatile LONG s_quit;       /* window closed: the sync gives up and no longer sets the clock */

static int DS(double v) { return (int)(v * D.s + 0.5); }

static BOOL Privilege(const wchar_t *name)
{
    HANDLE tok;
    TOKEN_PRIVILEGES tp;
    BOOL ok;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) return FALSE;
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    ok = LookupPrivilegeValueW(NULL, name, &tp.Privileges[0].Luid) && AdjustTokenPrivileges(tok, FALSE, &tp, 0, NULL, NULL) && GetLastError() == ERROR_SUCCESS;
    CloseHandle(tok);
    return ok;
}

/* ---------------------------------------------------------------- SNTP */

#define NTP_TO_FILETIME_SEC 9435484800ULL       /* 1601-01-01 .. 1900-01-01 */

static ULONGLONG NowFt(void) { FILETIME f; GetSystemTimePreciseAsFileTime(&f); return ((ULONGLONG)f.dwHighDateTime << 32) | f.dwLowDateTime; }

static ULONGLONG NtpToFt(const BYTE *p)
{
    ULONGLONG sec = ((ULONGLONG)p[0] << 24) | ((ULONGLONG)p[1] << 16) | ((ULONGLONG)p[2] << 8) | p[3];
    ULONGLONG frac = ((ULONGLONG)p[4] << 24) | ((ULONGLONG)p[5] << 16) | ((ULONGLONG)p[6] << 8) | p[7];
    if (!(sec & 0x80000000ULL)) sec += 0x100000000ULL;    /* era 1 (after 2036) */
    return (sec + NTP_TO_FILETIME_SEC) * 10000000ULL + (frac * 10000000ULL >> 32);
}

/* sets the system clock from the server; returns TRUE and the correction in ms */
static BOOL SntpSync(const wchar_t *server, LONGLONG *offsetMs, wchar_t *err, size_t cch)
{
    WSADATA wd;
    ADDRINFOW hints, *res = NULL, *ai;
    BOOL ok = FALSE;
    int rc, nai = 0;
    err[0] = 0;
    if (WSAStartup(MAKEWORD(2, 2), &wd)) { wcsncpy_s(err, cch, L"Winsock is not available.", _TRUNCATE); return FALSE; }
    ZeroMemory(&hints, sizeof(hints));
    hints.ai_family = AF_INET; hints.ai_socktype = SOCK_DGRAM; hints.ai_protocol = IPPROTO_UDP;
    rc = GetAddrInfoW(server, L"123", &hints, &res);
    if (rc || !res) { _snwprintf_s(err, cch, _TRUNCATE, L"The time server '%s' was not found (DNS error %d). Is the network on?", server, rc); WSACleanup(); return FALSE; }
    for (ai = res; ai && !ok && !s_quit && nai < 4; ai = ai->ai_next, nai++) {
        SOCKET s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        BYTE pkt[256];      /* an answer may carry extension fields / a MAC after the 48 bytes */
        int tries;
        if (s == INVALID_SOCKET) continue;
        /* connected: datagrams from any other address are dropped by the stack */
        if (connect(s, ai->ai_addr, (int)ai->ai_addrlen)) { closesocket(s); continue; }
        for (tries = 0; tries < 2 && !ok && !s_quit; tries++) {
            ULONGLONG t0, t1, t2, t3 = 0, start;
            LONGLONG off, rtt;
            BOOL got = FALSE;
            BYTE nonce[8];
            unsigned int r1 = 0, r2 = 0;
            static const BYTE zero[8] = { 0 };
            ZeroMemory(pkt, sizeof(pkt));
            pkt[0] = 0x23;          /* LI 0, version 4, mode 3 (client) */
            /* random transmit timestamp: the answer must echo it as its originate timestamp (RFC 4330 / 5905) */
            rand_s(&r1); rand_s(&r2);
            memcpy(nonce, &r1, 4); memcpy(nonce + 4, &r2, 4);
            memcpy(pkt + 40, nonce, 8);
            t0 = NowFt();
            if (send(s, (const char *)pkt, 48, 0) != 48) break;
            /* up to 3 s; an answer without our nonce (late, for the request before, or forged) is skipped */
            start = GetTickCount64();
            for (;;) {
                ULONGLONG gone = GetTickCount64() - start;
                DWORD to;
                int n;
                if (gone >= 3000) break;
                to = (DWORD)(3000 - gone);
                setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&to, sizeof(to));
                n = recv(s, (char *)pkt, sizeof(pkt), 0);
                t3 = NowFt();
                if (n == SOCKET_ERROR) break;
                if (n >= 48 && !memcmp(pkt + 24, nonce, 8)) { got = TRUE; break; }
            }
            if (!got) { _snwprintf_s(err, cch, _TRUNCATE, L"The time server '%s' did not answer (UDP port 123).", server); continue; }
            if ((pkt[0] & 7) != 4 || ((pkt[0] >> 3) & 7) < 3 || ((pkt[0] >> 3) & 7) > 4 || (pkt[0] >> 6) == 3 || pkt[1] == 0 || pkt[1] > 15 || !memcmp(pkt + 32, zero, 8) || !memcmp(pkt + 40, zero, 8)) {
                _snwprintf_s(err, cch, _TRUNCATE, L"The time server '%s' sent an invalid or unsynchronized answer (stratum %u).", server, pkt[1]);
                continue;
            }
            t1 = NtpToFt(pkt + 32); t2 = NtpToFt(pkt + 40);
            rtt = (LONGLONG)(t3 - t0) - (LONGLONG)(t2 - t1);
            if (t2 < t1 || rtt < -1000000 || rtt > 50000000) {      /* -0.1 s (clock granularity) .. 5 s */
                _snwprintf_s(err, cch, _TRUNCATE, L"The time server '%s' sent times that cannot be right (ignored).", server);
                continue;
            }
            off = ((LONGLONG)(t1 - t0) + (LONGLONG)(t2 - t3)) / 2;
            {
                ULONGLONG n = NowFt() + off;
                FILETIME f;
                SYSTEMTIME st;
                f.dwLowDateTime = (DWORD)n; f.dwHighDateTime = (DWORD)(n >> 32);
                if (s_quit) break;
                if (!FileTimeToSystemTime(&f, &st)) { _snwprintf_s(err, cch, _TRUNCATE, L"The time server '%s' sent a time that cannot be right (ignored).", server); break; }
                Privilege(SE_SYSTEMTIME_NAME);
                if (!SetSystemTime(&st)) { _snwprintf_s(err, cch, _TRUNCATE, L"The clock could not be set (error %lu).", GetLastError()); break; }
            }
            *offsetMs = off / 10000;
            ok = TRUE;
        }
        closesocket(s);
    }
    FreeAddrInfoW(res);
    WSACleanup();
    return ok;
}

/* ---------------------------------------------------------------- time zones */

static int TzCmp(const void *a, const void *b)
{
    const TzEntry *x = (const TzEntry *)a, *y = (const TzEntry *)b;
    if (x->bias != y->bias) return x->bias < y->bias ? 1 : -1;     /* UTC-12 first, as in Windows */
    return _wcsicmp(x->display, y->display);
}

static void TzLoad(void)
{
    DWORD i;
    D.tz = (TzEntry *)calloc(MAXTZ, sizeof(TzEntry));
    if (!D.tz) return;
    for (i = 0; D.nTz < MAXTZ; i++) {
        TzEntry *e = &D.tz[D.nTz];
        wchar_t key[300];
        HKEY k;
        if (EnumDynamicTimeZoneInformation(i, &e->dtzi) != ERROR_SUCCESS) break;
        e->bias = e->dtzi.Bias;
        e->display[0] = 0;
        _snwprintf_s(key, _countof(key), _TRUNCATE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Time Zones\\%s", e->dtzi.TimeZoneKeyName);
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key, 0, KEY_QUERY_VALUE, &k) == ERROR_SUCCESS) {
            if (RegLoadMUIStringW(k, L"Display", e->display, sizeof(e->display), NULL, 0, NULL) != ERROR_SUCCESS) {
                DWORD cb = sizeof(e->display) - sizeof(wchar_t);
                if (RegQueryValueExW(k, L"Display", NULL, NULL, (BYTE *)e->display, &cb) != ERROR_SUCCESS || e->display[0] == L'@') e->display[0] = 0;
            }
            RegCloseKey(k);
        }
        if (!e->display[0]) {
            LONG b = -e->bias;
            _snwprintf_s(e->display, _countof(e->display), _TRUNCATE, L"(UTC%c%02ld:%02ld) %s", b < 0 ? L'-' : L'+', labs(b) / 60, labs(b) % 60, e->dtzi.TimeZoneKeyName);
        }
        D.nTz++;
    }
    qsort(D.tz, D.nTz, sizeof(TzEntry), TzCmp);
}

static int TzFind(const wchar_t *key)
{
    int i;
    for (i = 0; i < D.nTz; i++) if (!_wcsicmp(D.tz[i].dtzi.TimeZoneKeyName, key)) return i;
    return -1;
}

static BOOL TzSet(const DYNAMIC_TIME_ZONE_INFORMATION *z, BOOL dst)
{
    DYNAMIC_TIME_ZONE_INFORMATION t = *z;
    BOOL ok;
    t.DynamicDaylightTimeDisabled = !dst;
    if (!dst) {     /* the flag alone only stops the yearly changes of the rules: no transition dates = no daylight saving */
        ZeroMemory(&t.StandardDate, sizeof(t.StandardDate));
        ZeroMemory(&t.DaylightDate, sizeof(t.DaylightDate));
        t.DaylightBias = 0;
    }
    Privilege(SE_TIME_ZONE_NAME);
    ok = SetDynamicTimeZoneInformation(&t);
    Log(L"datetime: time zone %s (daylight saving %s) -> %s (err %lu)", t.TimeZoneKeyName, dst ? L"automatic" : L"off", ok ? L"ok" : L"FAILED", ok ? 0 : GetLastError());
    if (ok) {   /* the shell clock and other programs follow */
        DWORD_PTR r;
        SendMessageTimeoutW(HWND_BROADCAST, WM_TIMECHANGE, 0, 0, SMTO_ABORTIFHUNG, 1000, &r);
        SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"intl", SMTO_ABORTIFHUNG, 1000, &r);
    }
    return ok;
}

/* agent, at boot: the time zone kept on the boot stick (the network is off at boot: no sync here) */
int DateTimeApplySaved(void)
{
    wchar_t ini[MAX_PATH], key[128];
    DYNAMIC_TIME_ZONE_INFORMATION z;
    DWORD i;
    if (!UiStickFile(L"datetime.ini", ini, _countof(ini)) || GetFileAttributesW(ini) == INVALID_FILE_ATTRIBUTES) return 0;
    GetPrivateProfileStringW(L"datetime", L"timeZone", L"", key, _countof(key), ini);
    if (!key[0]) return 0;
    for (i = 0; EnumDynamicTimeZoneInformation(i, &z) == ERROR_SUCCESS; i++)
        if (!_wcsicmp(z.TimeZoneKeyName, key)) return TzSet(&z, GetPrivateProfileIntW(L"datetime", L"daylightSaving", 1, ini) != 0) ? 1 : 0;
    Log(L"datetime: time zone '%s' of %s not found", key, ini);
    return 0;
}

/* ---------------------------------------------------------------- window */

static HWND Ctl(const wchar_t *cls, const wchar_t *text, DWORD style, int id, int x, int y, int w, int h)
{
    return CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, DS(x), DS(y), DS(w), DS(h), D.hwnd, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
}

static void NowText(void)
{
    wchar_t d[128] = L"", t[64] = L"", line[256];
    SYSTEMTIME st;
    GetLocalTime(&st);
    GetDateFormatW(LOCALE_USER_DEFAULT, DATE_LONGDATE, &st, NULL, d, _countof(d));
    GetTimeFormatW(LOCALE_USER_DEFAULT, 0, &st, NULL, t, _countof(t));
    _snwprintf_s(line, _countof(line), _TRUNCATE, L"%s   %s", t, d);
    SetDlgItemTextW(D.hwnd, IDD_NOW, line);
}

static void SaveStick(void)
{
    wchar_t ini[MAX_PATH], dir[MAX_PATH], srv[128];
    int sel = (int)SendDlgItemMessageW(D.hwnd, IDD_TZ, CB_GETCURSEL, 0, 0);
    BOOL ok = TRUE;
    if (IsDlgButtonChecked(D.hwnd, IDD_KEEP) != BST_CHECKED) return;
    if (!UiStickFile(L"datetime.ini", ini, _countof(ini))) {
        MessageBoxW(D.hwnd, L"The boot stick (a drive with MyPE\\mype-stick) was not found.", L"Date & time", MB_OK | MB_ICONWARNING);
        CheckDlgButton(D.hwnd, IDD_KEEP, BST_UNCHECKED);
        return;
    }
    wcsncpy_s(dir, _countof(dir), ini, _TRUNCATE);
    *wcsrchr(dir, L'\\') = 0;
    CreateDirectoryW(dir, NULL);
    if (sel >= 0 && sel < D.nTz) ok = WritePrivateProfileStringW(L"datetime", L"timeZone", D.tz[sel].dtzi.TimeZoneKeyName, ini);
    if (ok) ok = WritePrivateProfileStringW(L"datetime", L"daylightSaving", IsDlgButtonChecked(D.hwnd, IDD_DST) == BST_CHECKED ? L"1" : L"0", ini);
    GetDlgItemTextW(D.hwnd, IDD_SERVER, srv, _countof(srv));
    if (ok) ok = WritePrivateProfileStringW(L"datetime", L"server", srv, ini);
    if (!ok) {
        DWORD e = GetLastError();
        Log(L"datetime: write %s FAILED err=%lu", ini, e);
        MessageBoxW(D.hwnd, L"The settings could not be written to the boot stick (full or write-protected?).", L"Date & time", MB_OK | MB_ICONWARNING);
        return;
    }
    WritePrivateProfileStringW(NULL, NULL, NULL, ini);
    Log(L"datetime: settings kept in %s", ini);
}

static DWORD WINAPI SyncWorker(LPVOID p)
{
    wchar_t *server = (wchar_t *)p, err[300];
    LONGLONG off = 0;
    D.syncOk = SntpSync(server, &off, err, _countof(err));
    if (D.syncOk) {
        SYSTEMTIME st; wchar_t t[64] = L"";
        GetLocalTime(&st);
        GetTimeFormatW(LOCALE_USER_DEFAULT, 0, &st, NULL, t, _countof(t));
        _snwprintf_s(D.syncMsg, _countof(D.syncMsg), _TRUNCATE, L"Synchronized with %s at %s (the clock was %s by %.1f s).", server, t,
                     off > 0 ? L"behind" : L"ahead", (double)(off < 0 ? -off : off) / 1000.0);
    } else wcsncpy_s(D.syncMsg, _countof(D.syncMsg), err, _TRUNCATE);
    Log(L"datetime: sync with %s: %s", server, D.syncMsg);
    free(server);
    if (D.hwnd) PostMessageW(D.hwnd, WM_APP_SYNCED, 0, 0);
    return 0;
}

static LRESULT CALLBACK DtProc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    LRESULT r;
    if (UiCtlColor(m, wp, lp, &r)) return r;
    switch (m) {
    case WM_TIMER: NowText(); return 0;
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        if (id == IDD_CLOSE || id == IDCANCEL) { DestroyWindow(h); return 0; }
        if ((id == IDD_TZ && code == CBN_SELCHANGE) || id == IDD_DST) {
            int sel = (int)SendDlgItemMessageW(h, IDD_TZ, CB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel < D.nTz) TzSet(&D.tz[sel].dtzi, IsDlgButtonChecked(h, IDD_DST) == BST_CHECKED);
            NowText();
            SaveStick();
            return 0;
        }
        if (id == IDD_SET) {
            SYSTEMTIME d, t;
            if (DateTime_GetSystemtime(GetDlgItem(h, IDD_DATE), &d) != GDT_VALID ||
                DateTime_GetSystemtime(GetDlgItem(h, IDD_TIME), &t) != GDT_VALID) return 0;
            d.wHour = t.wHour; d.wMinute = t.wMinute; d.wSecond = t.wSecond; d.wMilliseconds = 0;
            Privilege(SE_SYSTEMTIME_NAME);
            if (SetLocalTime(&d)) { SetLocalTime(&d); /* twice: the first call may cross a daylight saving change */ Log(L"datetime: set by hand to %04u-%02u-%02u %02u:%02u:%02u", d.wYear, d.wMonth, d.wDay, d.wHour, d.wMinute, d.wSecond); }
            else MessageBoxW(h, L"The date and time could not be changed.", L"Date & time", MB_OK | MB_ICONERROR);
            NowText();
            return 0;
        }
        if (id == IDD_SYNC && !D.worker) {
            wchar_t srv[128], *copy;
            GetDlgItemTextW(h, IDD_SERVER, srv, _countof(srv));
            if (!srv[0]) wcscpy_s(srv, _countof(srv), DT_DEFSERVER);
            copy = _wcsdup(srv);
            SetDlgItemTextW(h, IDD_SYNCSTATE, L"Synchronizing...");
            EnableWindow(GetDlgItem(h, IDD_SYNC), FALSE);
            D.worker = copy ? CreateThread(NULL, 0, SyncWorker, copy, 0, NULL) : NULL;
            if (!D.worker) { free(copy); EnableWindow(GetDlgItem(h, IDD_SYNC), TRUE); }
            SaveStick();
            return 0;
        }
        if (id == IDD_KEEP) {
            if (IsDlgButtonChecked(h, IDD_KEEP) == BST_CHECKED) SaveStick();
            else { wchar_t ini[MAX_PATH]; if (UiStickFile(L"datetime.ini", ini, _countof(ini))) DeleteFileW(ini); }
            return 0;
        }
        return 0;
    }
    case WM_APP_SYNCED:
        if (D.worker) { WaitForSingleObject(D.worker, 2000); CloseHandle(D.worker); D.worker = NULL; }
        SetDlgItemTextW(h, IDD_SYNCSTATE, D.syncMsg);
        EnableWindow(GetDlgItem(h, IDD_SYNC), TRUE);
        NowText();
        return 0;
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY: KillTimer(h, 1); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

static BOOL CALLBACK SetFontCb(HWND c, LPARAM f) { SendMessageW(c, WM_SETFONT, (WPARAM)f, TRUE); return TRUE; }

int DateTimeWindow(int argc, wchar_t **argv)
{
    HANDLE mutex;
    HINSTANCE hi = GetModuleHandleW(NULL);
    WNDCLASSEXW wc;
    INITCOMMONCONTROLSEX icc;
    MONITORINFO mi;
    POINT pt = { 0, 0 };
    RECT r;
    MSG msg;
    DYNAMIC_TIME_ZONE_INFORMATION cur;
    wchar_t ini[MAX_PATH], srv[128] = DT_DEFSERVER;
    int i, y, sel;
    if (argc > 2 && !_wcsicmp(argv[2], L"sync")) {     /* command line sync */
        wchar_t err[300];
        LONGLONG off = 0;
        BOOL ok = SntpSync(argc > 3 ? argv[3] : DT_DEFSERVER, &off, err, _countof(err));
        Log(L"datetime: sync %s: %s (offset %lld ms)", argc > 3 ? argv[3] : DT_DEFSERVER, ok ? L"ok" : err, off);
        return ok ? 0 : 1;
    }
    mutex = CreateMutexW(NULL, TRUE, DT_MUTEX);
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND o = FindWindowW(DT_CLASS, NULL);
        if (o) { ShowWindow(o, SW_RESTORE); ForceForeground(o); }
        CloseHandle(mutex);
        return 0;
    }
    icc.dwSize = sizeof(icc); icc.dwICC = ICC_DATE_CLASSES;
    InitCommonControlsEx(&icc);
    ZeroMemory(&D, sizeof(D));
    TzLoad();
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc); wc.lpfnWndProc = DtProc; wc.hInstance = hi; wc.lpszClassName = DT_CLASS;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW); wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    RegisterClassExW(&wc);
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY), &mi);
    D.hwnd = CreateWindowExW(WS_EX_CONTROLPARENT, DT_CLASS, L"Date & time", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                             mi.rcWork.left + 100, mi.rcWork.top + 80, 100, 100, NULL, NULL, hi, NULL);
    if (!D.hwnd) { free(D.tz); if (mutex) CloseHandle(mutex); return 1; }
    D.s = WindowDpi(D.hwnd) / 96.0;
    D.font = UiFont(D.s, 13, FW_NORMAL);
    D.big = UiFont(D.s, 18, FW_SEMIBOLD);
    if (UiStickFile(L"datetime.ini", ini, _countof(ini))) GetPrivateProfileStringW(L"datetime", L"server", DT_DEFSERVER, srv, _countof(srv), ini);
    y = 14;
    Ctl(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, IDD_NOW, 16, y, 500, 30); y += 42;
    Ctl(L"STATIC", L"Time zone", SS_LEFT, IDD_LTZ, 16, y + 4, 110, 20);
    Ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, IDD_TZ, 130, y, 386, 300); y += 34;
    Ctl(L"BUTTON", L"Adjust for daylight saving time automatically", BS_AUTOCHECKBOX | WS_TABSTOP, IDD_DST, 130, y, 386, 22); y += 36;
    Ctl(L"BUTTON", L"Set the date and time manually", BS_GROUPBOX, IDD_GMANUAL, 10, y, 512, 64); y += 24;
    Ctl(DATETIMEPICK_CLASSW, L"", DTS_LONGDATEFORMAT | WS_TABSTOP, IDD_DATE, 22, y, 250, 26);
    Ctl(DATETIMEPICK_CLASSW, L"", DTS_TIMEFORMAT | WS_TABSTOP, IDD_TIME, 280, y, 130, 26);
    Ctl(L"BUTTON", L"Change", WS_TABSTOP, IDD_SET, 420, y - 1, 90, 28); y += 52;
    Ctl(L"BUTTON", L"Synchronize your clock", BS_GROUPBOX, IDD_GSYNC, 10, y, 512, 100); y += 24;
    Ctl(L"STATIC", L"Time server", SS_LEFT, IDD_LSRV, 22, y + 4, 100, 20);
    Ctl(L"EDIT", srv, ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, IDD_SERVER, 130, y, 280, 26);
    Ctl(L"BUTTON", L"Sync now", WS_TABSTOP, IDD_SYNC, 420, y - 1, 90, 28); y += 34;
    Ctl(L"STATIC", L"Needs the network. The time is set from the server (SNTP, UDP port 123).", SS_LEFT | SS_NOPREFIX, IDD_SYNCSTATE, 22, y, 490, 36); y += 54;
    Ctl(L"BUTTON", L"Keep these settings on the boot stick", BS_AUTOCHECKBOX | WS_TABSTOP, IDD_KEEP, 16, y + 4, 320, 22);
    Ctl(L"BUTTON", L"Close", BS_DEFPUSHBUTTON | WS_TABSTOP, IDD_CLOSE, 432, y, 90, 28); y += 44;
    EnumChildWindows(D.hwnd, SetFontCb, (LPARAM)D.font);
    SendDlgItemMessageW(D.hwnd, IDD_NOW, WM_SETFONT, (WPARAM)D.big, TRUE);
    for (i = 0; i < D.nTz; i++) SendDlgItemMessageW(D.hwnd, IDD_TZ, CB_ADDSTRING, 0, (LPARAM)D.tz[i].display);
    ZeroMemory(&cur, sizeof(cur));
    GetDynamicTimeZoneInformation(&cur);
    sel = TzFind(cur.TimeZoneKeyName);
    SendDlgItemMessageW(D.hwnd, IDD_TZ, CB_SETCURSEL, sel, 0);
    CheckDlgButton(D.hwnd, IDD_DST, cur.DynamicDaylightTimeDisabled ? BST_UNCHECKED : BST_CHECKED);
    CheckDlgButton(D.hwnd, IDD_KEEP, UiStickFile(L"datetime.ini", ini, _countof(ini)) && GetFileAttributesW(ini) != INVALID_FILE_ATTRIBUTES ? BST_CHECKED : BST_UNCHECKED);
    NowText();
    UiDarkWindow(D.hwnd);
    r.left = 0; r.top = 0; r.right = DS(532); r.bottom = DS(y);
    AdjustWindowRectEx(&r, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE, WS_EX_CONTROLPARENT);
    SetWindowPos(D.hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
    ShowWindow(D.hwnd, SW_SHOW);
    ForceForeground(D.hwnd);
    SetTimer(D.hwnd, 1, 1000, NULL);
    Log(L"datetime: window open (%d time zones, current %s)", D.nTz, cur.TimeZoneKeyName);
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (IsDialogMessageW(D.hwnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    D.hwnd = NULL;
    InterlockedExchange(&s_quit, 1);
    if (D.worker) { WaitForSingleObject(D.worker, 8000); CloseHandle(D.worker); }
    free(D.tz);
    if (D.font) DeleteObject(D.font);
    if (D.big) DeleteObject(D.big);
    if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
    return 0;
}
