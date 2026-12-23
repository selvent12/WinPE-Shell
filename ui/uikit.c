/*
 * uikit.c - small helpers shared by the flyouts and windows of WinPE-ShellUI (own code, Win32/GDI).
 *   - Windows 11 like flyout drawing (rounded fills, fonts at a DPI scale);
 *   - starting another WinPE-ShellUI command (Quick settings tiles, clipboard agent);
 *   - dark mode: the "apps" choice of Windows (HKCU Personalize AppsUseLightTheme = 0, or [ui] theme=dark|light in
 *     winpe-shellui.ini), applied to the classic controls of our windows through WM_CTLCOLOR* (WinPE has no visual
 *     styles, so no DarkMode_Explorer theme) and to list views through their colours.
 */
#include "shellui.h"
#include "../common/bootstick.h"
#include <shellapi.h>
#include <stdlib.h>
#include <commctrl.h>
#include <wchar.h>
#include <stdio.h>

void UiFillRound(HDC dc, const RECT *r, int radius, COLORREF c)
{
    HBRUSH b = CreateSolidBrush(c);
    HPEN p = CreatePen(PS_SOLID, 1, c);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p);
    RoundRect(dc, r->left, r->top, r->right, r->bottom, 2 * radius, 2 * radius);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(b); DeleteObject(p);
}

HFONT UiFont(double s, int px, int weight)
{
    return CreateFontW(-(int)(px * s + 0.5), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
}

/* WinPE-ShellUI.exe <args>, not waited for */
BOOL UiRunSelf(const wchar_t *args)
{
    wchar_t exe[MAX_PATH], cmd[MAX_PATH + 300];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    _snwprintf_s(cmd, _countof(cmd), _TRUNCATE, L"\"%s\" %s", exe, args);
    ZeroMemory(&si, sizeof(si)); si.cb = sizeof(si);
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) { Log(L"run '%s' failed err=%lu", args, GetLastError()); return FALSE; }
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return TRUE;
}

/* a program by full path or command line (ShellExecute: also documents and control panel items) */
BOOL UiRun(const wchar_t *file, const wchar_t *params)
{
    HINSTANCE r = ShellExecuteW(NULL, NULL, file, params, NULL, SW_SHOWNORMAL);
    Log(L"run %s %s -> %d", file, params ? params : L"", (int)(INT_PTR)r);
    return (INT_PTR)r > 32;
}

/* ---------------------------------------------------------------- dark mode */

static int s_dark = -1;
static HBRUSH s_bg, s_edit;

BOOL UiDark(void)
{
    if (s_dark < 0) {
        wchar_t v[16];
        DWORD light = 1, cb = sizeof(light);
        GetPrivateProfileStringW(L"ui", L"theme", L"", v, _countof(v), WPS_INI);
        if (!_wcsicmp(v, L"dark")) s_dark = 1;
        else if (!_wcsicmp(v, L"light")) s_dark = 0;
        else s_dark = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                                   L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &light, &cb) == ERROR_SUCCESS && light == 0;
    }
    return s_dark == 1;
}

COLORREF UiColor(int which)
{
    BOOL d = UiDark();
    switch (which) {
    case UIC_BG: return d ? RGB(32, 32, 32) : GetSysColor(COLOR_BTNFACE);
    case UIC_TEXT: return d ? RGB(240, 240, 240) : GetSysColor(COLOR_WINDOWTEXT);
    case UIC_FIELD: return d ? RGB(45, 45, 45) : GetSysColor(COLOR_WINDOW);
    case UIC_DIM: return d ? RGB(160, 160, 160) : GetSysColor(COLOR_GRAYTEXT);
    case UIC_ACCENT: return d ? RGB(76, 194, 255) : RGB(0, 95, 184);
    }
    return 0;
}

HBRUSH UiBgBrush(void)
{
    if (!s_bg) s_bg = CreateSolidBrush(UiColor(UIC_BG));
    return s_bg;
}

/* WM_CTLCOLOR* of a window that should follow the dark mode; TRUE = *res is the answer */
BOOL UiCtlColor(UINT msg, WPARAM wp, LPARAM lp, LRESULT *res)
{
    HDC dc = (HDC)wp;
    (void)lp;
    if (!UiDark()) return FALSE;
    switch (msg) {
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORDLG:
        SetTextColor(dc, UiColor(UIC_TEXT));
        SetBkColor(dc, UiColor(UIC_BG));
        *res = (LRESULT)UiBgBrush();
        return TRUE;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
        if (!s_edit) s_edit = CreateSolidBrush(UiColor(UIC_FIELD));
        SetTextColor(dc, UiColor(UIC_TEXT));
        SetBkColor(dc, UiColor(UIC_FIELD));
        *res = (LRESULT)s_edit;
        return TRUE;
    }
    return FALSE;
}

static BOOL CALLBACK DarkChild(HWND c, LPARAM lp)
{
    wchar_t cls[64];
    (void)lp;
    GetClassNameW(c, cls, _countof(cls));
    if (!_wcsicmp(cls, WC_LISTVIEWW)) {
        ListView_SetBkColor(c, UiColor(UIC_FIELD));
        ListView_SetTextBkColor(c, UiColor(UIC_FIELD));
        ListView_SetTextColor(c, UiColor(UIC_TEXT));
    } else if (!_wcsicmp(cls, L"Button")) {
        LONG st = GetWindowLongW(c, GWL_STYLE) & BS_TYPEMASK;
        if (st == BS_PUSHBUTTON || st == BS_DEFPUSHBUTTON) UiDarkButton(c);
    }
    return TRUE;
}

/* window background and its list views / push buttons dark (call after the controls exist) */
void UiDarkWindow(HWND h)
{
    HMODULE dwm;
    if (!UiDark()) return;
    dwm = LoadLibraryExW(L"dwmapi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (dwm) {   /* dark title bar (DWMWA_USE_IMMERSIVE_DARK_MODE = 20); no DWM: nothing happens */
        typedef HRESULT (WINAPI *SetAttr)(HWND, DWORD, LPCVOID, DWORD);
        SetAttr f = (SetAttr)(void *)GetProcAddress(dwm, "DwmSetWindowAttribute");
        BOOL on = TRUE;
        if (f) f(h, 20, &on, sizeof(on));
        FreeLibrary(dwm);
    }
    SetClassLongPtrW(h, GCLP_HBRBACKGROUND, (LONG_PTR)UiBgBrush());
    EnumChildWindows(h, DarkChild, 0);
    InvalidateRect(h, NULL, TRUE);
}

/* classic push buttons ignore WM_CTLCOLORBTN: drawn here (flat, rounded, hover, focus and pressed states).
   Classic subclassing (GWLP_WNDPROC + window property): WinPE-ShellUI has no comctl32 v6 manifest. */
#define DARKBTN_PROP L"WinPE-Shell.DarkBtn"
#define DARKBTN_HOT  L"WinPE-Shell.DarkBtnHot"
static LRESULT CALLBACK DarkButtonProc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    WNDPROC old = (WNDPROC)GetPropW(h, DARKBTN_PROP);
    if (!old) return DefWindowProcW(h, m, wp, lp);
    if (m == WM_PAINT || m == WM_PRINTCLIENT) {
        PAINTSTRUCT ps;
        RECT r;
        wchar_t t[128];
        HDC dc = m == WM_PAINT ? BeginPaint(h, &ps) : (HDC)wp;
        LRESULT st = SendMessageW(h, BM_GETSTATE, 0, 0);
        BOOL en = IsWindowEnabled(h), def = (GetWindowLongW(h, GWL_STYLE) & BS_TYPEMASK) == BS_DEFPUSHBUTTON;
        HFONT f = (HFONT)SendMessageW(h, WM_GETFONT, 0, 0);
        HGDIOBJ of;
        COLORREF bg = !en ? RGB(42, 42, 42) : ((st & BST_PUSHED) ? RGB(38, 38, 38) : (GetPropW(h, DARKBTN_HOT) ? RGB(66, 66, 66) : RGB(55, 55, 55)));
        GetClientRect(h, &r);
        FillRect(dc, &r, UiBgBrush());
        UiFillRound(dc, &r, 4, def && en ? RGB(0, 95, 184) : bg);
        if (GetFocus() == h) { RECT f2 = r; InflateRect(&f2, -3, -3); DrawFocusRect(dc, &f2); }
        GetWindowTextW(h, t, _countof(t));
        of = SelectObject(dc, f ? f : GetStockObject(DEFAULT_GUI_FONT));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, en ? RGB(240, 240, 240) : RGB(120, 120, 120));
        DrawTextW(dc, t, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | ((SendMessageW(h, WM_QUERYUISTATE, 0, 0) & UISF_HIDEACCEL) ? DT_HIDEPREFIX : 0));
        SelectObject(dc, of);
        if (m == WM_PAINT) EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_MOUSEMOVE && !GetPropW(h, DARKBTN_HOT)) {    /* hover state (comctl32 v5 buttons do not track it) */
        TRACKMOUSEEVENT t = { sizeof(t), TME_LEAVE, h, 0 };
        SetPropW(h, DARKBTN_HOT, (HANDLE)1);
        InvalidateRect(h, NULL, FALSE);
        TrackMouseEvent(&t);
    }
    if (m == WM_MOUSELEAVE) RemovePropW(h, DARKBTN_HOT);
    if (m == WM_MOUSELEAVE || m == WM_ENABLE || m == WM_SETFOCUS || m == WM_KILLFOCUS || m == BM_SETSTATE || m == BM_SETSTYLE || m == WM_SETTEXT) {
        LRESULT r = CallWindowProcW(old, h, m, wp, lp);
        InvalidateRect(h, NULL, FALSE);
        return r;
    }
    if (m == WM_NCDESTROY) {
        SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)old);
        RemovePropW(h, DARKBTN_PROP);
        RemovePropW(h, DARKBTN_HOT);
    }
    return CallWindowProcW(old, h, m, wp, lp);
}

void UiDarkButton(HWND b)
{
    if (!UiDark() || GetPropW(b, DARKBTN_PROP)) return;
    SetPropW(b, DARKBTN_PROP, (HANDLE)GetWindowLongPtrW(b, GWLP_WNDPROC));
    SetWindowLongPtrW(b, GWLP_WNDPROC, (LONG_PTR)DarkButtonProc);
}

/* 1 bpp icon mask, all zero = "use the colour bitmap" (CreateBitmap without bits leaves it undefined) */
HBITMAP UiIconMask(int w, int h)
{
    size_t cb = (size_t)((w + 15) / 16) * 2 * h;
    BYTE *z = (BYTE *)calloc(1, cb);
    HBITMAP b = z ? CreateBitmap(w, h, 1, 1, z) : NULL;
    free(z);
    return b;
}

/* a secret typed into an edit control: its buffer is overwritten before it is emptied */
void UiWipeEdit(HWND edit)
{
    wchar_t x[300];
    int n = GetWindowTextLengthW(edit);
    if (n > 0) {
        wmemset(x, L'x', _countof(x));
        x[min(n, (int)_countof(x) - 1)] = 0;
        SetWindowTextW(edit, x);
    }
    SetWindowTextW(edit, L"");
}

/* <stick>\MyPE\config\<name> on the boot stick (external drive with MyPE\mype-stick, bootstick.h); FALSE: no stick */
BOOL UiStickFile(const wchar_t *name, wchar_t *path, size_t cch)
{
    DWORD drives = GetLogicalDrives();
    int d;
    path[0] = 0;
    for (d = 2; d < 26; d++) {
        if (!(drives & (1u << d)) || !StickDriveMatches((wchar_t)(L'A' + d), L"MyPE\\mype-stick")) continue;
        if (_snwprintf_s(path, cch, _TRUNCATE, L"%c:\\MyPE\\config\\%s", L'A' + d, name) > 0 && StickPathPlain(path)) return TRUE;
        path[0] = 0;
    }
    return FALSE;
}
