/*
 * tpad.c - "Mouse & touchpad" settings (Windows Settings > Bluetooth & devices > Touchpad / Mouse). Own code, Win32.
 *
 *   WinPE-ShellUI.exe touchpad      the window (also: Quick settings > Touchpad, ms-settings:devices-touchpad)
 *
 *   touchpad (precision touchpads, SPI_GET/SETTOUCHPADPARAMETERS of Windows 11): cursor speed, sensitivity, taps
 *   (single-click, two-finger right-click, tap and drag, lower right corner), two-finger scrolling, scrolling direction
 *   ("natural" or not), pinch to zoom, leave it on when a mouse is connected;
 *   mouse: pointer speed, primary button.
 * Every change is applied at once (as in Windows). "Keep these settings on the boot stick" writes them to
 * <stick>\MyPE\config\touchpad.ini; the agent applies that file at boot (TouchpadApplySaved). Log: "touchpad: ...".
 */
#include "shellui.h"
#include <stdlib.h>
#include <commctrl.h>
#include <wchar.h>
#include <stdio.h>

#define TP_CLASS  L"WinPE-Shell.Touchpad"
#define TP_MUTEX  L"Local\\WinPE-Shell.Touchpad"

enum {
    IDT_STATUS = 901, IDT_SPEED, IDT_SENS, IDT_TAP, IDT_TAP2, IDT_DRAG, IDT_CORNER, IDT_PAN, IDT_DIR, IDT_ZOOM, IDT_MOUSEON,
    IDT_MSPEED, IDT_SWAP, IDT_KEEP, IDT_CLOSE, IDT_LSPEED, IDT_LSENS, IDT_LDIR, IDT_LMSPEED, IDT_LSWAP, IDT_GTP, IDT_GMOUSE
};

static struct { HWND hwnd; double s; HFONT font, bold; BOOL tpOk, loading; TOUCHPAD_PARAMETERS_V1 tp; } T;

static int TS(double v) { return (int)(v * T.s + 0.5); }

static BOOL TpRead(TOUCHPAD_PARAMETERS_V1 *tp)
{
    ZeroMemory(tp, sizeof(*tp));
    tp->versionNumber = 1;
    return SystemParametersInfoW(SPI_GETTOUCHPADPARAMETERS, sizeof(*tp), tp, 0);
}

static BOOL TpWrite(TOUCHPAD_PARAMETERS_V1 *tp)
{
    BOOL ok;
    tp->versionNumber = 1;
    ok = SystemParametersInfoW(SPI_SETTOUCHPADPARAMETERS, sizeof(*tp), tp, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
    if (!ok) Log(L"touchpad: SPI_SETTOUCHPADPARAMETERS failed err=%lu", GetLastError());
    return ok;
}

/* ---------------------------------------------------------------- boot stick */

static void SaveTo(const wchar_t *ini)
{
    wchar_t v[16];
    int speed = 10;
    SystemParametersInfoW(SPI_GETMOUSESPEED, 0, &speed, 0);
#define PUT(k, x) do { _snwprintf_s(v, _countof(v), _TRUNCATE, L"%d", (int)(x)); WritePrivateProfileStringW(L"touchpad", k, v, ini); } while (0)
    if (T.tpOk) {
        PUT(L"cursorSpeed", T.tp.cursorSpeed);
        PUT(L"sensitivity", T.tp.sensitivityLevel);
        PUT(L"tap", T.tp.tapEnabled);
        PUT(L"twoFingerTap", T.tp.twoFingerTapEnabled);
        PUT(L"tapAndDrag", T.tp.tapAndDragEnabled);
        PUT(L"rightClickZone", T.tp.rightClickZoneEnabled);
        PUT(L"pan", T.tp.panEnabled);
        PUT(L"scrollReversed", T.tp.scrollDirectionReversed);
        PUT(L"zoom", T.tp.zoomEnabled);
        PUT(L"activeWithMouse", T.tp.allowActiveWhenMousePresent);
    }
#undef PUT
    _snwprintf_s(v, _countof(v), _TRUNCATE, L"%d", speed); WritePrivateProfileStringW(L"mouse", L"speed", v, ini);
    WritePrivateProfileStringW(L"mouse", L"swap", GetSystemMetrics(SM_SWAPBUTTON) ? L"1" : L"0", ini);
    WritePrivateProfileStringW(NULL, NULL, NULL, ini);
}

static void Keep(BOOL keep)
{
    wchar_t ini[MAX_PATH], dir[MAX_PATH];
    if (!UiStickFile(L"touchpad.ini", ini, _countof(ini))) {
        if (keep) MessageBoxW(T.hwnd, L"The boot stick (a drive with MyPE\\mype-stick) was not found.", L"Touchpad", MB_OK | MB_ICONWARNING);
        CheckDlgButton(T.hwnd, IDT_KEEP, BST_UNCHECKED);
        return;
    }
    if (!keep) { DeleteFileW(ini); Log(L"touchpad: %s removed", ini); return; }
    wcsncpy_s(dir, _countof(dir), ini, _TRUNCATE);
    *wcsrchr(dir, L'\\') = 0;
    CreateDirectoryW(dir, NULL);
    SaveTo(ini);
    Log(L"touchpad: settings kept in %s", ini);
}

/* agent, at boot: the settings of the boot stick */
int TouchpadApplySaved(void)
{
    wchar_t ini[MAX_PATH];
    TOUCHPAD_PARAMETERS_V1 tp;
    int v;
    if (!UiStickFile(L"touchpad.ini", ini, _countof(ini)) || GetFileAttributesW(ini) == INVALID_FILE_ATTRIBUTES) return 0;
    if (TpRead(&tp)) {
#define GET(k, f) do { v = GetPrivateProfileIntW(L"touchpad", k, -1, ini); if (v >= 0) f; } while (0)
        GET(L"cursorSpeed", if (v >= 1 && v <= 20) tp.cursorSpeed = (UINT)v);
        GET(L"sensitivity", if (v <= 3) tp.sensitivityLevel = (TOUCHPAD_SENSITIVITY_LEVEL)v);
        GET(L"tap", tp.tapEnabled = v != 0);
        GET(L"twoFingerTap", tp.twoFingerTapEnabled = v != 0);
        GET(L"tapAndDrag", tp.tapAndDragEnabled = v != 0);
        GET(L"rightClickZone", tp.rightClickZoneEnabled = v != 0);
        GET(L"pan", tp.panEnabled = v != 0);
        GET(L"scrollReversed", tp.scrollDirectionReversed = v != 0);
        GET(L"zoom", tp.zoomEnabled = v != 0);
        GET(L"activeWithMouse", tp.allowActiveWhenMousePresent = v != 0);
#undef GET
        TpWrite(&tp);
    }
    v = GetPrivateProfileIntW(L"mouse", L"speed", -1, ini);
    if (v >= 1 && v <= 20) SystemParametersInfoW(SPI_SETMOUSESPEED, 0, (PVOID)(INT_PTR)v, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
    v = GetPrivateProfileIntW(L"mouse", L"swap", -1, ini);
    if (v >= 0) SwapMouseButton(v != 0);
    Log(L"touchpad: settings from %s applied", ini);
    return 1;
}

/* ---------------------------------------------------------------- window */

static HWND Ctl(const wchar_t *cls, const wchar_t *text, DWORD style, int id, int x, int y, int w, int h)
{
    return CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, TS(x), TS(y), TS(w), TS(h), T.hwnd, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
}

static void Show(void)
{
    int speed = 10, i;
    T.loading = TRUE;
    T.tpOk = TpRead(&T.tp);
    SetDlgItemTextW(T.hwnd, IDT_STATUS, !T.tpOk ? L"This Windows does not report touchpad settings."
                    : (T.tp.touchpadPresent ? L"A precision touchpad is connected." : L"No precision touchpad found now: the settings apply when one is connected."));
    SendDlgItemMessageW(T.hwnd, IDT_SPEED, TBM_SETPOS, TRUE, T.tp.cursorSpeed ? T.tp.cursorSpeed : 10);
    SendDlgItemMessageW(T.hwnd, IDT_SENS, CB_SETCURSEL, T.tp.sensitivityLevel <= 3 ? T.tp.sensitivityLevel : 2, 0);
    CheckDlgButton(T.hwnd, IDT_TAP, T.tp.tapEnabled ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(T.hwnd, IDT_TAP2, T.tp.twoFingerTapEnabled ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(T.hwnd, IDT_DRAG, T.tp.tapAndDragEnabled ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(T.hwnd, IDT_CORNER, T.tp.rightClickZoneEnabled ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(T.hwnd, IDT_PAN, T.tp.panEnabled ? BST_CHECKED : BST_UNCHECKED);
    SendDlgItemMessageW(T.hwnd, IDT_DIR, CB_SETCURSEL, T.tp.scrollDirectionReversed ? 1 : 0, 0);
    CheckDlgButton(T.hwnd, IDT_ZOOM, T.tp.zoomEnabled ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(T.hwnd, IDT_MOUSEON, T.tp.allowActiveWhenMousePresent ? BST_CHECKED : BST_UNCHECKED);
    for (i = IDT_SPEED; i <= IDT_MOUSEON; i++) EnableWindow(GetDlgItem(T.hwnd, i), T.tpOk);
    SystemParametersInfoW(SPI_GETMOUSESPEED, 0, &speed, 0);
    SendDlgItemMessageW(T.hwnd, IDT_MSPEED, TBM_SETPOS, TRUE, speed);
    SendDlgItemMessageW(T.hwnd, IDT_SWAP, CB_SETCURSEL, GetSystemMetrics(SM_SWAPBUTTON) ? 1 : 0, 0);
    T.loading = FALSE;
}

static void Changed(int id)
{
    wchar_t ini[MAX_PATH];
    if (T.loading) return;
    if (id >= IDT_SPEED && id <= IDT_MOUSEON && T.tpOk) {
        int sens = (int)SendDlgItemMessageW(T.hwnd, IDT_SENS, CB_GETCURSEL, 0, 0);
        T.tp.cursorSpeed = (UINT)SendDlgItemMessageW(T.hwnd, IDT_SPEED, TBM_GETPOS, 0, 0);
        if (sens >= 0 && sens <= 3) T.tp.sensitivityLevel = (TOUCHPAD_SENSITIVITY_LEVEL)sens;
        T.tp.tapEnabled = IsDlgButtonChecked(T.hwnd, IDT_TAP) == BST_CHECKED;
        T.tp.twoFingerTapEnabled = IsDlgButtonChecked(T.hwnd, IDT_TAP2) == BST_CHECKED;
        T.tp.tapAndDragEnabled = IsDlgButtonChecked(T.hwnd, IDT_DRAG) == BST_CHECKED;
        T.tp.rightClickZoneEnabled = IsDlgButtonChecked(T.hwnd, IDT_CORNER) == BST_CHECKED;
        T.tp.panEnabled = IsDlgButtonChecked(T.hwnd, IDT_PAN) == BST_CHECKED;
        T.tp.scrollDirectionReversed = SendDlgItemMessageW(T.hwnd, IDT_DIR, CB_GETCURSEL, 0, 0) == 1;
        T.tp.zoomEnabled = IsDlgButtonChecked(T.hwnd, IDT_ZOOM) == BST_CHECKED;
        T.tp.allowActiveWhenMousePresent = IsDlgButtonChecked(T.hwnd, IDT_MOUSEON) == BST_CHECKED;
        TpWrite(&T.tp);
        Log(L"touchpad: speed=%u sensitivity=%d tap=%d twoFingerTap=%d drag=%d corner=%d pan=%d reversed=%d zoom=%d withMouse=%d",
            T.tp.cursorSpeed, (int)T.tp.sensitivityLevel, T.tp.tapEnabled, T.tp.twoFingerTapEnabled, T.tp.tapAndDragEnabled,
            T.tp.rightClickZoneEnabled, T.tp.panEnabled, T.tp.scrollDirectionReversed, T.tp.zoomEnabled, T.tp.allowActiveWhenMousePresent);
    } else if (id == IDT_MSPEED) {
        int v = (int)SendDlgItemMessageW(T.hwnd, IDT_MSPEED, TBM_GETPOS, 0, 0);
        SystemParametersInfoW(SPI_SETMOUSESPEED, 0, (PVOID)(INT_PTR)v, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
    } else if (id == IDT_SWAP) {
        SwapMouseButton(SendDlgItemMessageW(T.hwnd, IDT_SWAP, CB_GETCURSEL, 0, 0) == 1);
    }
    if (IsDlgButtonChecked(T.hwnd, IDT_KEEP) == BST_CHECKED && UiStickFile(L"touchpad.ini", ini, _countof(ini))) SaveTo(ini);
}

static LRESULT CALLBACK TpProc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    LRESULT r;
    if (UiCtlColor(m, wp, lp, &r)) return r;
    switch (m) {
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        if (id == IDT_CLOSE || id == IDCANCEL) { DestroyWindow(h); return 0; }
        if (id == IDT_KEEP) { Keep(IsDlgButtonChecked(h, IDT_KEEP) == BST_CHECKED); return 0; }
        if ((id == IDT_SENS || id == IDT_DIR || id == IDT_SWAP) && code != CBN_SELCHANGE) return 0;
        Changed(id);
        return 0;
    }
    case WM_HSCROLL:
        if (LOWORD(wp) == TB_ENDTRACK)      /* ends every change (mouse and keys): saved once */
            Changed(GetDlgCtrlID((HWND)lp));
        return 0;
    case WM_SETTINGCHANGE:
        if (wp == SPI_SETTOUCHPADPARAMETERS) Show();
        return 0;
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

static BOOL CALLBACK SetFontCb(HWND c, LPARAM f) { SendMessageW(c, WM_SETFONT, (WPARAM)f, TRUE); return TRUE; }

int TouchpadWindow(int argc, wchar_t **argv)
{
    HANDLE mutex = CreateMutexW(NULL, TRUE, TP_MUTEX);
    HINSTANCE hi = GetModuleHandleW(NULL);
    WNDCLASSEXW wc;
    INITCOMMONCONTROLSEX icc;
    MONITORINFO mi;
    POINT pt = { 0, 0 };
    RECT r;
    MSG msg;
    wchar_t ini[MAX_PATH];
    HWND c;
    int y;
    (void)argc; (void)argv;
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND o = FindWindowW(TP_CLASS, NULL);
        if (o) { ShowWindow(o, SW_RESTORE); ForceForeground(o); }
        CloseHandle(mutex);
        return 0;
    }
    icc.dwSize = sizeof(icc); icc.dwICC = ICC_BAR_CLASSES;
    InitCommonControlsEx(&icc);
    ZeroMemory(&T, sizeof(T));
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc); wc.lpfnWndProc = TpProc; wc.hInstance = hi; wc.lpszClassName = TP_CLASS;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW); wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    RegisterClassExW(&wc);
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY), &mi);
    T.hwnd = CreateWindowExW(WS_EX_CONTROLPARENT, TP_CLASS, L"Mouse & touchpad", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                             mi.rcWork.left + 80, mi.rcWork.top + 60, 100, 100, NULL, NULL, hi, NULL);
    if (!T.hwnd) { if (mutex) CloseHandle(mutex); return 1; }
    T.s = WindowDpi(T.hwnd) / 96.0;
    T.font = UiFont(T.s, 13, FW_NORMAL);
    T.bold = UiFont(T.s, 14, FW_SEMIBOLD);
    y = 12;
    c = Ctl(L"STATIC", L"Touchpad", SS_LEFT, IDT_GTP, 16, y, 420, 22); y += 26;
    Ctl(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, IDT_STATUS, 16, y, 420, 36); y += 40;
    Ctl(L"STATIC", L"Cursor speed", SS_LEFT, IDT_LSPEED, 16, y + 4, 150, 20);
    Ctl(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS | WS_TABSTOP, IDT_SPEED, 170, y, 266, 30); y += 36;
    SendDlgItemMessageW(T.hwnd, IDT_SPEED, TBM_SETRANGE, TRUE, MAKELONG(1, 20));
    SendDlgItemMessageW(T.hwnd, IDT_SPEED, TBM_SETTICFREQ, 1, 0);
    Ctl(L"STATIC", L"Touchpad sensitivity", SS_LEFT, IDT_LSENS, 16, y + 4, 150, 20);
    Ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, IDT_SENS, 170, y, 266, 200); y += 34;
    SendDlgItemMessageW(T.hwnd, IDT_SENS, CB_ADDSTRING, 0, (LPARAM)L"Most sensitive");
    SendDlgItemMessageW(T.hwnd, IDT_SENS, CB_ADDSTRING, 0, (LPARAM)L"High sensitivity");
    SendDlgItemMessageW(T.hwnd, IDT_SENS, CB_ADDSTRING, 0, (LPARAM)L"Medium sensitivity");
    SendDlgItemMessageW(T.hwnd, IDT_SENS, CB_ADDSTRING, 0, (LPARAM)L"Low sensitivity");
    Ctl(L"BUTTON", L"Tap with a single finger to single-click", BS_AUTOCHECKBOX | WS_TABSTOP, IDT_TAP, 16, y, 420, 22); y += 26;
    Ctl(L"BUTTON", L"Tap with two fingers to right-click", BS_AUTOCHECKBOX | WS_TABSTOP, IDT_TAP2, 16, y, 420, 22); y += 26;
    Ctl(L"BUTTON", L"Tap twice and drag to multi-select", BS_AUTOCHECKBOX | WS_TABSTOP, IDT_DRAG, 16, y, 420, 22); y += 26;
    Ctl(L"BUTTON", L"Press the lower right corner of the touchpad to right-click", BS_AUTOCHECKBOX | WS_TABSTOP, IDT_CORNER, 16, y, 420, 22); y += 26;
    Ctl(L"BUTTON", L"Drag two fingers to scroll", BS_AUTOCHECKBOX | WS_TABSTOP, IDT_PAN, 16, y, 420, 22); y += 28;
    Ctl(L"STATIC", L"Scrolling direction", SS_LEFT, IDT_LDIR, 16, y + 4, 150, 20);
    Ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, IDT_DIR, 170, y, 266, 120); y += 34;
    SendDlgItemMessageW(T.hwnd, IDT_DIR, CB_ADDSTRING, 0, (LPARAM)L"Down motion scrolls up");
    SendDlgItemMessageW(T.hwnd, IDT_DIR, CB_ADDSTRING, 0, (LPARAM)L"Down motion scrolls down");
    Ctl(L"BUTTON", L"Pinch to zoom", BS_AUTOCHECKBOX | WS_TABSTOP, IDT_ZOOM, 16, y, 420, 22); y += 26;
    Ctl(L"BUTTON", L"Leave the touchpad on when a mouse is connected", BS_AUTOCHECKBOX | WS_TABSTOP, IDT_MOUSEON, 16, y, 420, 22); y += 36;
    Ctl(L"STATIC", L"Mouse", SS_LEFT, IDT_GMOUSE, 16, y, 420, 22); y += 30;
    Ctl(L"STATIC", L"Mouse pointer speed", SS_LEFT, IDT_LMSPEED, 16, y + 4, 150, 20);
    Ctl(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS | WS_TABSTOP, IDT_MSPEED, 170, y, 266, 30); y += 36;
    SendDlgItemMessageW(T.hwnd, IDT_MSPEED, TBM_SETRANGE, TRUE, MAKELONG(1, 20));
    SendDlgItemMessageW(T.hwnd, IDT_MSPEED, TBM_SETTICFREQ, 1, 0);
    Ctl(L"STATIC", L"Primary mouse button", SS_LEFT, IDT_LSWAP, 16, y + 4, 150, 20);
    Ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, IDT_SWAP, 170, y, 266, 120); y += 40;
    SendDlgItemMessageW(T.hwnd, IDT_SWAP, CB_ADDSTRING, 0, (LPARAM)L"Left");
    SendDlgItemMessageW(T.hwnd, IDT_SWAP, CB_ADDSTRING, 0, (LPARAM)L"Right");
    Ctl(L"BUTTON", L"Keep these settings on the boot stick", BS_AUTOCHECKBOX | WS_TABSTOP, IDT_KEEP, 16, y + 4, 300, 22);
    Ctl(L"BUTTON", L"Close", BS_DEFPUSHBUTTON | WS_TABSTOP, IDT_CLOSE, 346, y, 90, 28); y += 44;
    EnumChildWindows(T.hwnd, SetFontCb, (LPARAM)T.font);
    SendMessageW(c, WM_SETFONT, (WPARAM)T.bold, TRUE);
    SendDlgItemMessageW(T.hwnd, IDT_GMOUSE, WM_SETFONT, (WPARAM)T.bold, TRUE);
    CheckDlgButton(T.hwnd, IDT_KEEP, UiStickFile(L"touchpad.ini", ini, _countof(ini)) && GetFileAttributesW(ini) != INVALID_FILE_ATTRIBUTES ? BST_CHECKED : BST_UNCHECKED);
    Show();
    UiDarkWindow(T.hwnd);
    r.left = 0; r.top = 0; r.right = TS(452); r.bottom = TS(y);
    AdjustWindowRectEx(&r, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE, WS_EX_CONTROLPARENT);
    SetWindowPos(T.hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
    ShowWindow(T.hwnd, SW_SHOW);
    ForceForeground(T.hwnd);
    Log(L"touchpad: window open (read %s, present %d)", T.tpOk ? L"ok" : L"FAILED", T.tpOk ? (int)T.tp.touchpadPresent : -1);
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (IsDialogMessageW(T.hwnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (T.font) DeleteObject(T.font);
    if (T.bold) DeleteObject(T.bold);
    if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
    return 0;
}
