/*
 * bat.c - battery tray icon for laptops (README.md). Own code, Win32/GDI. WinPE has no battery icon of its own.
 *
 *   WinPE-ShellUI.exe tray-bat      tray icon (started at boot, single instance); ends at once when the system has no
 *                                   battery (desktop PC), so it can be started everywhere
 *
 * - icon: battery outline filled by the charge (green, orange at 20 % or less, red at 10 % or less), a plug mark
 *   while on AC power; tooltip: "Battery 76 % - charging" / "... - 1 h 20 min left" / "... - plugged in";
 * - left or right click: a small menu with the same information and the screen timeout on battery;
 * - GetSystemPowerStatus on WM_POWERBROADCAST and every 30 s. Log: "tray-bat: ...".
 */
#include "shellui.h"
#include <shellapi.h>
#include <powrprof.h>
#include <stdlib.h>
#include <wchar.h>

#define TB_CLASS   L"WinPE-Shell.TrayBat"
#define TB_MUTEX   L"Local\\WinPE-Shell.TrayBat"
#define WM_TBCB    (WM_APP + 1)

static struct {
    HWND hwnd;
    HICON icon;
    int iconPct, iconAc, iconSize;
    BOOL added;
    UINT taskbarCreated;
    SYSTEM_POWER_STATUS ps;
} T;

static int SmallIcon(void)
{
    typedef int (WINAPI *Fn)(int, UINT);
    HMODULE u = GetModuleHandleW(L"user32.dll");
    Fn f = u ? (Fn)(void *)GetProcAddress(u, "GetSystemMetricsForDpi") : NULL;
    UINT dpi = T.hwnd ? WindowDpi(T.hwnd) : 96;
    return f && dpi ? f(SM_CXSMICON, dpi) : GetSystemMetrics(SM_CXSMICON);
}

/* 32-bit icon: outline (white), fill by pct, plug mark (small bar left of the body) on AC */
static HICON MakeBatIcon(int pct, BOOL ac, int sz)
{
    BITMAPV5HEADER bh;
    DWORD *bits = NULL, fill;
    HDC dc;
    HBITMAP color, mask;
    ICONINFO ii;
    HICON ic;
    int x, y;
    /* body (outline) and terminal in pixels */
    int l = sz * 2 / 16, r = sz * 13 / 16, t = sz * 4 / 16, b = sz * 12 / 16, th = sz >= 24 ? 2 : 1;
    int inner = r - l - 2 * th - 2, fw = pct < 0 ? 0 : (inner * pct + 50) / 100;
    fill = pct >= 0 && pct <= 10 ? 0xE04848 : (pct >= 0 && pct <= 20 ? 0xF0A030 : 0x4CC24C);
    ZeroMemory(&bh, sizeof(bh));
    bh.bV5Size = sizeof(bh); bh.bV5Width = sz; bh.bV5Height = -sz; bh.bV5Planes = 1; bh.bV5BitCount = 32;
    bh.bV5Compression = BI_BITFIELDS; bh.bV5RedMask = 0x00FF0000; bh.bV5GreenMask = 0x0000FF00; bh.bV5BlueMask = 0x000000FF; bh.bV5AlphaMask = 0xFF000000;
    dc = GetDC(NULL);
    color = CreateDIBSection(dc, (BITMAPINFO *)&bh, DIB_RGB_COLORS, (void **)&bits, NULL, 0);
    ReleaseDC(NULL, dc);
    if (!color || !bits) return NULL;
    ZeroMemory(bits, (size_t)sz * sz * 4);
    for (y = 0; y < sz; y++) for (x = 0; x < sz; x++) {
        DWORD c = 0;
        BOOL inBody = x >= l && x < r && y >= t && y < b;
        BOOL edge = inBody && (x < l + th || x >= r - th || y < t + th || y >= b - th);
        BOOL term = x >= r && x < r + th + 1 && y >= t + (b - t) / 3 && y < b - (b - t) / 3;
        BOOL fl = x >= l + th + 1 && x < l + th + 1 + fw && y >= t + th + 1 && y < b - th - 1;
        BOOL plug = ac && x >= 0 && x < th + 1 && y >= t + (b - t) / 3 && y < b - (b - t) / 3;
        if (edge || term) c = 0xFFFFFF;
        else if (fl) c = fill;
        else if (plug) c = 0xFFFFFF;
        if (c) bits[y * sz + x] = 0xFF000000 | c;
    }
    mask = UiIconMask(sz, sz);
    ZeroMemory(&ii, sizeof(ii));
    ii.fIcon = TRUE; ii.hbmColor = color; ii.hbmMask = mask;
    ic = CreateIconIndirect(&ii);
    DeleteObject(color);
    if (mask) DeleteObject(mask);
    return ic;
}

/* "Battery 76% - 1 h 20 min left" etc. */
static void StatusText(wchar_t *s, size_t n)
{
    int pct = T.ps.BatteryLifePercent <= 100 ? T.ps.BatteryLifePercent : -1;
    wchar_t p[16] = L"?";
    if (pct >= 0) _snwprintf_s(p, _countof(p), _TRUNCATE, L"%d%%", pct);
    if (T.ps.BatteryFlag != 255 && (T.ps.BatteryFlag & 8)) _snwprintf_s(s, n, _TRUNCATE, L"Battery %s - charging", p);
    else if (T.ps.ACLineStatus == 1) _snwprintf_s(s, n, _TRUNCATE, L"Battery %s - plugged in", p);
    else if (T.ps.BatteryLifeTime != (DWORD)-1)
        _snwprintf_s(s, n, _TRUNCATE, L"Battery %s - %lu h %02lu min left", p, T.ps.BatteryLifeTime / 3600, (T.ps.BatteryLifeTime % 3600) / 60);
    else _snwprintf_s(s, n, _TRUNCATE, L"Battery %s - on battery", p);
}

static void Update(BOOL force)
{
    NOTIFYICONDATAW nd;
    int pct, ac, sz;
    if (!GetSystemPowerStatus(&T.ps)) return;
    pct = T.ps.BatteryLifePercent <= 100 ? T.ps.BatteryLifePercent : -1;
    ac = T.ps.ACLineStatus == 1;
    sz = SmallIcon();
    if (force || !T.icon || pct != T.iconPct || ac != T.iconAc || sz != T.iconSize) {
        HICON old = T.icon;
        T.icon = MakeBatIcon(pct, ac, sz);
        T.iconPct = pct; T.iconAc = ac; T.iconSize = sz;
        if (old) DestroyIcon(old);
    }    /* the tooltip (time left) changes without a new icon: always modified */
    ZeroMemory(&nd, sizeof(nd));
    nd.cbSize = sizeof(nd); nd.hWnd = T.hwnd; nd.uID = 1;
    nd.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE; nd.uCallbackMessage = WM_TBCB; nd.hIcon = T.icon;
    StatusText(nd.szTip, _countof(nd.szTip));
    if (T.added && Shell_NotifyIconW(NIM_MODIFY, &nd)) return;
    T.added = Shell_NotifyIconW(NIM_ADD, &nd);
    if (T.added) Log(L"tray-bat: icon added (%s)", nd.szTip);
}

/* screen timeout on battery (power scheme, seconds, 0 = never). The automatic dimming before it is turned off, also on
   AC power: the timeout is the only setting. Kept until the next boot (WinPE runs from RAM). */
static const GUID SUB_VIDEO = { 0x7516b95f, 0xf776, 0x4464, { 0x8c, 0x53, 0x06, 0x16, 0x7f, 0x40, 0xcc, 0x99 } };
static const GUID VIDEO_IDLE = { 0x3c0bc021, 0xc8a8, 0x4e07, { 0xa9, 0x73, 0x6b, 0x14, 0xcb, 0xcb, 0x2b, 0x7e } };
static const GUID VIDEO_DIM = { 0x17aaa29b, 0x8b43, 0x4b94, { 0xaa, 0xfe, 0x35, 0xf6, 0x4d, 0xaa, 0xf1, 0xee } };
#define SCREEN_OFF_DEFAULT 15      /* minutes */
static const int s_offMin[] = { 2, 5, 10, 15, 30, 60, 0 };
#define IDM_OFF 100                /* IDM_OFF + index in s_offMin */

static void SetScreenOff(int minutes)
{
    GUID *sch = NULL;
    DWORD rc = PowerGetActiveScheme(NULL, &sch), dim = 0, act;
    if (rc == ERROR_SUCCESS) {
        rc = PowerWriteDCValueIndex(NULL, sch, &SUB_VIDEO, &VIDEO_IDLE, (DWORD)minutes * 60);
        /* the dimming setting may be missing from the image: the timeout counts without it */
        dim = PowerWriteDCValueIndex(NULL, sch, &SUB_VIDEO, &VIDEO_DIM, 0);
        if (dim == ERROR_SUCCESS) dim = PowerWriteACValueIndex(NULL, sch, &SUB_VIDEO, &VIDEO_DIM, 0);
        act = PowerSetActiveScheme(NULL, sch);      /* always: also puts SetDiskOff into effect */
        if (rc == ERROR_SUCCESS) rc = act;
        LocalFree(sch);
    }
    Log(L"tray-bat: screen off on battery after %d min (0 = never): rc=%lu, no automatic dimming: rc=%lu", minutes, rc, dim);
}

/* hard disks on battery: the image has 30 s (meant as minutes), which parks them all the time. Takes effect with the
   PowerSetActiveScheme of SetScreenOff, called after it. */
#define DISK_OFF_MINUTES 30
static void SetDiskOff(void)
{
    static const GUID subDisk = { 0x0012ee47, 0x9041, 0x4b5d, { 0x9b, 0x77, 0x53, 0x5f, 0xba, 0x8b, 0x14, 0x42 } };
    static const GUID diskIdle = { 0x6738e2c4, 0xe8a5, 0x4a42, { 0xb1, 0x6a, 0xe0, 0x40, 0xe7, 0x69, 0x75, 0x6e } };
    GUID *sch = NULL;
    DWORD rc = PowerGetActiveScheme(NULL, &sch);
    if (rc == ERROR_SUCCESS) {
        rc = PowerWriteDCValueIndex(NULL, sch, &subDisk, &diskIdle, DISK_OFF_MINUTES * 60);
        LocalFree(sch);
    }
    Log(L"tray-bat: hard disks off on battery after %d min: rc=%lu", DISK_OFF_MINUTES, rc);
}

static int GetScreenOff(void)      /* minutes, -1 unknown */
{
    GUID *sch = NULL;
    DWORD sec = 0, rc;
    if (PowerGetActiveScheme(NULL, &sch) != ERROR_SUCCESS) return -1;
    rc = PowerReadDCValueIndex(NULL, sch, &SUB_VIDEO, &VIDEO_IDLE, &sec);
    LocalFree(sch);
    return rc == ERROR_SUCCESS && sec % 60 == 0 ? (int)(sec / 60) : -1;
}

static void InfoMenu(void)
{
    HMENU m = CreatePopupMenu(), off = CreatePopupMenu();
    wchar_t s[128];
    POINT pt;
    int i, cmd, cur = GetScreenOff();
    StatusText(s, _countof(s));
    AppendMenuW(m, MF_STRING | MF_GRAYED, 1, s);
    AppendMenuW(m, MF_STRING | MF_GRAYED, 2, T.ps.ACLineStatus == 1 ? L"Power: AC adapter" : (T.ps.ACLineStatus == 0 ? L"Power: battery" : L"Power: unknown"));
    if (T.ps.SystemStatusFlag & 1) AppendMenuW(m, MF_STRING | MF_GRAYED, 3, L"Battery saver is on");
    for (i = 0; i < (int)_countof(s_offMin); i++) {
        if (s_offMin[i]) _snwprintf_s(s, _countof(s), _TRUNCATE, L"%d minutes", s_offMin[i]);
        else wcscpy_s(s, _countof(s), L"Never");
        AppendMenuW(off, MF_STRING | (s_offMin[i] == cur ? MF_CHECKED : 0), (UINT_PTR)IDM_OFF + i, s);
    }
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)off, L"On battery, turn off screen after");
    GetCursorPos(&pt);
    SetForegroundWindow(T.hwnd);
    cmd = (int)TrackPopupMenu(m, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_RETURNCMD, pt.x, pt.y, 0, T.hwnd, NULL);
    PostMessageW(T.hwnd, WM_NULL, 0, 0);
    DestroyMenu(m);     /* also the submenu */
    if (cmd >= IDM_OFF && cmd < IDM_OFF + (int)_countof(s_offMin)) SetScreenOff(s_offMin[cmd - IDM_OFF]);
}

static LRESULT CALLBACK TrayBatProc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == T.taskbarCreated && m) { Log(L"tray-bat: TaskbarCreated - re-adding the icon"); T.added = FALSE; Update(TRUE); return 0; }
    switch (m) {
    case WM_TIMER:
        Update(FALSE);
        return 0;
    case WM_POWERBROADCAST:
        if (wp == PBT_APMPOWERSTATUSCHANGE) Update(FALSE);
        return TRUE;
    case WM_DPICHANGED:
    case WM_DISPLAYCHANGE:
        Update(TRUE);
        return 0;
    case WM_TBCB:
        if (LOWORD(lp) == WM_LBUTTONUP || LOWORD(lp) == WM_RBUTTONUP) InfoMenu();
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

int BatTray(void)
{
    HANDLE mutex;
    WNDCLASSW wc;
    MSG msg;
    NOTIFYICONDATAW nd;
    SYSTEM_POWER_STATUS ps;
    HINSTANCE hi = GetModuleHandleW(NULL);

    ZeroMemory(&ps, sizeof(ps));
    if (!GetSystemPowerStatus(&ps) || (ps.BatteryFlag & 128) || ps.BatteryFlag == 255) {
        Log(L"tray-bat: no system battery (flag %u) - no icon", (unsigned)ps.BatteryFlag);
        return 0;
    }
    mutex = CreateMutexW(NULL, TRUE, TB_MUTEX);
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) { Log(L"tray-bat: already running"); CloseHandle(mutex); return 0; }
    ZeroMemory(&T, sizeof(T));
    T.iconPct = -9;
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = TrayBatProc; wc.hInstance = hi; wc.lpszClassName = TB_CLASS;
    RegisterClassW(&wc);
    T.taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    /* hidden top-level window: TaskbarCreated and WM_POWERBROADCAST go to top-level windows */
    T.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, TB_CLASS, L"WinPE-Shell battery", WS_POPUP, 0, 0, 0, 0, NULL, NULL, hi, NULL);
    if (!T.hwnd) { Log(L"tray-bat: CreateWindow failed err=%lu", GetLastError()); if (mutex) CloseHandle(mutex); return 1; }
    Log(L"tray-bat: started");
    SetDiskOff();
    SetScreenOff(SCREEN_OFF_DEFAULT);
    Update(TRUE);
    SetTimer(T.hwnd, 1, 30000, NULL);
    while (GetMessageW(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    ZeroMemory(&nd, sizeof(nd));
    nd.cbSize = sizeof(nd); nd.hWnd = T.hwnd; nd.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nd);
    if (T.icon) DestroyIcon(T.icon);
    if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
    return 0;
}
