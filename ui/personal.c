/*
 * personal.c - "Personalize" (Windows Settings > Personalization: Background, Colors). Own code, Win32.
 *
 *   WinPE-ShellUI.exe personalize   the window (desktop menu "Personalize", ms-settings:personalization)
 *
 *   - background picture (JPG, BMP, GIF: what the shell can draw) and how it fits: fill (stretched), tile, center;
 *     applied with SPI_SETDESKWALLPAPER, the shell reloads it (WM_SETTINGCHANGE) on every monitor;
 *   - app mode light / dark for the WinPE-ShellUI windows ([ui] theme in winpe-shellui.ini, AppsUseLightTheme);
 *   - "Keep these settings on the boot stick": the picture is copied to <stick>\MyPE\config\wallpaper.jpg (.bmp), which
 *     the shell looks for at boot (JS_DESKTOP.wallpaper), the fit and the mode go to <stick>\MyPE\config\personalize.ini;
 *     the agent applies that file at boot (PersonalizeApplySaved).
 * Log: "personalize: ...".
 */
#include "shellui.h"
#include <commdlg.h>
#include <wchar.h>
#include <stdio.h>
#include <stdlib.h>

#define PS_CLASS  L"WinPE-Shell.Personalize"
#define PS_MUTEX  L"Local\\WinPE-Shell.Personalize"

enum { IDP_GBG = 1101, IDP_LPIC, IDP_PIC, IDP_BROWSE, IDP_LFIT, IDP_FIT, IDP_GCOL, IDP_LMODE, IDP_MODE, IDP_NOTE, IDP_KEEP, IDP_CLOSE, IDP_PREVIEW };
enum { FIT_FILL = 0, FIT_TILE = 1, FIT_CENTER = 2 };   /* = JS_DESKTOP.wallpaperstyle of the shell */

static struct { HWND hwnd; double s; HFONT font, bold; wchar_t pic[MAX_PATH]; BOOL loading; } P;

static int PS(double v) { return (int)(v * P.s + 0.5); }

static int CurrentFit(void)
{
    wchar_t st[8] = L"", tile[8] = L"";
    DWORD cb = sizeof(st);
    RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"WallpaperStyle", RRF_RT_REG_SZ, NULL, st, &cb);
    cb = sizeof(tile);
    RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"TileWallpaper", RRF_RT_REG_SZ, NULL, tile, &cb);
    if (!wcscmp(tile, L"1")) return FIT_TILE;
    if (!wcscmp(st, L"0")) return FIT_CENTER;
    return FIT_FILL;
}

/* the picture and its fit for the shell (it reads both on WM_SETTINGCHANGE SPI_SETDESKWALLPAPER) */
static BOOL SetWallpaper(const wchar_t *pic, int fit)
{
    HKEY k;
    BOOL ok;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) == ERROR_SUCCESS) {
        const wchar_t *style = fit == FIT_FILL ? L"2" : L"0", *tile = fit == FIT_TILE ? L"1" : L"0";
        RegSetValueExW(k, L"WallpaperStyle", 0, REG_SZ, (const BYTE *)style, (DWORD)((wcslen(style) + 1) * sizeof(wchar_t)));
        RegSetValueExW(k, L"TileWallpaper", 0, REG_SZ, (const BYTE *)tile, (DWORD)((wcslen(tile) + 1) * sizeof(wchar_t)));
        RegSetValueExW(k, L"Wallpaper", 0, REG_SZ, (const BYTE *)pic, (DWORD)((wcslen(pic) + 1) * sizeof(wchar_t)));
        RegCloseKey(k);
    }
    ok = SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, (PVOID)pic, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
    if (!ok) {   /* the registry value is set: tell the shell directly */
        DWORD_PTR r;
        Log(L"personalize: SPI_SETDESKWALLPAPER failed err=%lu, WM_SETTINGCHANGE sent", GetLastError());
        SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, SPI_SETDESKWALLPAPER, (LPARAM)L"Control Panel\\Desktop", SMTO_ABORTIFHUNG, 2000, &r);
    }
    Log(L"personalize: wallpaper %s, fit %d", pic, fit);
    return TRUE;
}

static void SetMode(BOOL dark)
{
    HKEY k;
    DWORD light = dark ? 0 : 1;
    WritePrivateProfileStringW(L"ui", L"theme", dark ? L"dark" : L"light", WPS_INI);
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) == ERROR_SUCCESS) {
        RegSetValueExW(k, L"AppsUseLightTheme", 0, REG_DWORD, (const BYTE *)&light, sizeof(light));
        RegCloseKey(k);
    }
    {
        DWORD_PTR r;
        SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"ImmersiveColorSet", SMTO_ABORTIFHUNG, 1000, &r);
    }
    Log(L"personalize: app mode %s", dark ? L"dark" : L"light");
}

static const wchar_t *Ext(const wchar_t *p) { const wchar_t *e = wcsrchr(p, L'.'); return e && !wcschr(e, L'\\') ? e : L""; }

/* the picture, the fit and the mode on the boot stick; FALSE + message when it cannot */
static BOOL KeepOnStick(HWND owner)
{
    wchar_t ini[MAX_PATH], jpg[MAX_PATH], bmp[MAX_PATH], dir[MAX_PATH], v[8];
    const wchar_t *e = Ext(P.pic), *dst;
    int fit;
    if (!UiStickFile(L"personalize.ini", ini, _countof(ini))) {
        MessageBoxW(owner, L"The boot stick (a drive with MyPE\\mype-stick) was not found.", L"Personalize", MB_OK | MB_ICONWARNING);
        return FALSE;
    }
    wcsncpy_s(dir, _countof(dir), ini, _TRUNCATE);      /* the same folder, also when the stick is pulled now */
    *wcsrchr(dir, L'\\') = 0;
    _snwprintf_s(jpg, _countof(jpg), _TRUNCATE, L"%s\\wallpaper.jpg", dir);
    _snwprintf_s(bmp, _countof(bmp), _TRUNCATE, L"%s\\wallpaper.bmp", dir);
    CreateDirectoryW(dir, NULL);
    if (P.pic[0]) {
        if (!_wcsicmp(e, L".jpg") || !_wcsicmp(e, L".jpeg")) dst = jpg;
        else if (!_wcsicmp(e, L".bmp")) dst = bmp;
        else {
            MessageBoxW(owner, L"Only a JPG or BMP picture can be kept on the boot stick.", L"Personalize", MB_OK | MB_ICONWARNING);
            return FALSE;
        }
        if (_wcsicmp(P.pic, dst)) {
            DWORD da = GetFileAttributesW(dst);
            if (da != INVALID_FILE_ATTRIBUTES && (da & FILE_ATTRIBUTE_REPARSE_POINT)) DeleteFileW(dst);     /* a link: replace it, do not write through it */
            if (!CopyFileW(P.pic, dst, FALSE)) {
                wchar_t m[400];
                _snwprintf_s(m, _countof(m), _TRUNCATE, L"The picture could not be copied to %s (error %lu).", dst, GetLastError());
                MessageBoxW(owner, m, L"Personalize", MB_OK | MB_ICONERROR);
                return FALSE;
            }
            DeleteFileW(dst == jpg ? bmp : jpg);     /* the shell takes wallpaper.jpg first */
        }
    }
    fit = (int)SendDlgItemMessageW(P.hwnd, IDP_FIT, CB_GETCURSEL, 0, 0);
    _snwprintf_s(v, _countof(v), _TRUNCATE, L"%d", fit < FIT_FILL || fit > FIT_CENTER ? FIT_FILL : fit);
    if (!WritePrivateProfileStringW(L"personalize", L"fit", v, ini) ||
        !WritePrivateProfileStringW(L"personalize", L"theme", SendDlgItemMessageW(P.hwnd, IDP_MODE, CB_GETCURSEL, 0, 0) == 1 ? L"dark" : L"light", ini)) {
        Log(L"personalize: write %s FAILED err=%lu", ini, GetLastError());
        MessageBoxW(owner, L"The settings could not be written to the boot stick (full or write-protected?).", L"Personalize", MB_OK | MB_ICONWARNING);
        return FALSE;
    }
    WritePrivateProfileStringW(NULL, NULL, NULL, ini);
    Log(L"personalize: kept in %s", dir);
    return TRUE;
}

/* agent, at boot: the fit and the mode of the boot stick (the picture itself the shell finds on the stick) */
/* the agent starts before the shell: the fit is told again once the desktop (Progman) is there, otherwise the shell
   starts with the fit of its own configuration */
typedef struct { wchar_t pic[MAX_PATH]; int fit; } LateWp;

static DWORD WINAPI LateWallpaper(void *arg)
{
    LateWp *w = (LateWp *)arg;
    int i;
    for (i = 0; i < 240 && !FindWindowW(L"Progman", NULL); i++) Sleep(500);    /* at most 2 minutes */
    if (i < 240) {
        Sleep(3000);                                                            /* the desktop view is created after its frame */
        SetWallpaper(w->pic, w->fit);
        Log(L"personalize: fit %d told to the desktop", w->fit);
    }
    free(w);
    return 0;
}

int PersonalizeApplySaved(void)
{
    wchar_t ini[MAX_PATH], pic[MAX_PATH], theme[16];
    int fit;
    if (!UiStickFile(L"personalize.ini", ini, _countof(ini)) || GetFileAttributesW(ini) == INVALID_FILE_ATTRIBUTES) return 0;
    GetPrivateProfileStringW(L"personalize", L"theme", L"", theme, _countof(theme), ini);
    if (theme[0]) SetMode(!_wcsicmp(theme, L"dark"));
    fit = GetPrivateProfileIntW(L"personalize", L"fit", FIT_FILL, ini);
    if (fit < FIT_FILL || fit > FIT_CENTER) fit = FIT_FILL;
    if (fit != FIT_FILL) {
        if ((UiStickFile(L"wallpaper.jpg", pic, _countof(pic)) && GetFileAttributesW(pic) != INVALID_FILE_ATTRIBUTES) ||
            (UiStickFile(L"wallpaper.bmp", pic, _countof(pic)) && GetFileAttributesW(pic) != INVALID_FILE_ATTRIBUTES)) {
            LateWp *w = (LateWp *)calloc(1, sizeof(LateWp));
            HANDLE th;
            SetWallpaper(pic, fit);
            if (w) {
                wcsncpy_s(w->pic, _countof(w->pic), pic, _TRUNCATE);
                w->fit = fit;
                th = CreateThread(NULL, 0, LateWallpaper, w, 0, NULL);
                if (th) CloseHandle(th); else free(w);
            }
        }
    }
    Log(L"personalize: settings from %s applied (fit %d, theme %s)", ini, fit, theme[0] ? theme : L"-");
    return 1;
}

/* ---------------------------------------------------------------- window */

static HWND Ctl(const wchar_t *cls, const wchar_t *text, DWORD style, int id, int x, int y, int w, int h)
{
    return CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, PS(x), PS(y), PS(w), PS(h), P.hwnd, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
}

static BOOL Keeping(void) { return IsDlgButtonChecked(P.hwnd, IDP_KEEP) == BST_CHECKED; }

static void Browse(void)
{
    OPENFILENAMEW of;
    wchar_t f[MAX_PATH] = L"";
    ZeroMemory(&of, sizeof(of));
    of.lStructSize = sizeof(of);
    of.hwndOwner = P.hwnd;
    of.lpstrFilter = L"Pictures (*.jpg; *.jpeg; *.bmp; *.gif)\0*.jpg;*.jpeg;*.bmp;*.gif\0All files\0*.*\0";
    of.lpstrFile = f;
    of.nMaxFile = MAX_PATH;
    of.lpstrTitle = L"Choose a picture";
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_EXPLORER;
    if (!GetOpenFileNameW(&of)) return;
    wcsncpy_s(P.pic, _countof(P.pic), f, _TRUNCATE);
    SetDlgItemTextW(P.hwnd, IDP_PIC, P.pic);
    SetWallpaper(P.pic, (int)SendDlgItemMessageW(P.hwnd, IDP_FIT, CB_GETCURSEL, 0, 0));
    InvalidateRect(GetDlgItem(P.hwnd, IDP_PREVIEW), NULL, TRUE);
    if (Keeping()) KeepOnStick(P.hwnd);
}

/* preview: the desktop picture as the shell draws it (scaled into a 16:9 frame) */
static void PaintPreview(HDC dc, const RECT *rc)
{
    HBITMAP b = P.pic[0] ? (HBITMAP)LoadImageW(NULL, P.pic, IMAGE_BITMAP, 0, 0, LR_LOADFROMFILE) : NULL;
    HBRUSH bk = CreateSolidBrush(RGB(30, 34, 48));
    FillRect(dc, rc, bk);
    DeleteObject(bk);
    if (!b) {   /* JPG / GIF: not loadable by LoadImage; the name is shown instead */
        RECT t = *rc;
        const wchar_t *n = P.pic[0] ? wcsrchr(P.pic, L'\\') : NULL;
        HGDIOBJ of;
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(230, 230, 230));
        of = SelectObject(dc, P.font);
        DrawTextW(dc, n ? n + 1 : L"(no picture)", -1, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, of);
        return;
    }
    {
        BITMAP bm;
        HDC m = CreateCompatibleDC(dc);
        HGDIOBJ o = SelectObject(m, b);
        GetObject(b, sizeof(bm), &bm);
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, NULL);
        StretchBlt(dc, rc->left, rc->top, rc->right - rc->left, rc->bottom - rc->top, m, 0, 0, bm.bmWidth, bm.bmHeight, SRCCOPY);
        SelectObject(m, o);
        DeleteDC(m);
        DeleteObject(b);
    }
}

static LRESULT CALLBACK PsProc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    LRESULT r;
    if (UiCtlColor(m, wp, lp, &r)) return r;
    switch (m) {
    case WM_DRAWITEM: {
        DRAWITEMSTRUCT *d = (DRAWITEMSTRUCT *)lp;
        if (d->CtlID == IDP_PREVIEW) { PaintPreview(d->hDC, &d->rcItem); return TRUE; }
        break;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        if (P.loading) return 0;
        if (id == IDP_CLOSE || id == IDCANCEL) { DestroyWindow(h); return 0; }
        if (id == IDP_BROWSE) { Browse(); return 0; }
        if (id == IDP_FIT && code == CBN_SELCHANGE) {
            if (P.pic[0]) SetWallpaper(P.pic, (int)SendDlgItemMessageW(h, IDP_FIT, CB_GETCURSEL, 0, 0));
            if (Keeping()) KeepOnStick(h);
            return 0;
        }
        if (id == IDP_MODE && code == CBN_SELCHANGE) {
            SetMode(SendDlgItemMessageW(h, IDP_MODE, CB_GETCURSEL, 0, 0) == 1);
            if (Keeping()) KeepOnStick(h);
            return 0;
        }
        if (id == IDP_KEEP) {
            if (Keeping()) { if (!KeepOnStick(h)) CheckDlgButton(h, IDP_KEEP, BST_UNCHECKED); }
            else {
                wchar_t ini[MAX_PATH];
                if (UiStickFile(L"personalize.ini", ini, _countof(ini))) DeleteFileW(ini);   /* the picture stays (also the default of the stick) */
            }
            return 0;
        }
        return 0;
    }
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

static BOOL CALLBACK SetFontCb(HWND c, LPARAM f) { SendMessageW(c, WM_SETFONT, (WPARAM)f, TRUE); return TRUE; }

int PersonalizeWindow(int argc, wchar_t **argv)
{
    HANDLE mutex = CreateMutexW(NULL, TRUE, PS_MUTEX);
    HINSTANCE hi = GetModuleHandleW(NULL);
    WNDCLASSEXW wc;
    MONITORINFO mi;
    POINT pt = { 0, 0 };
    RECT r;
    MSG msg;
    wchar_t ini[MAX_PATH];
    int y;
    (void)argc; (void)argv;
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND o = FindWindowW(PS_CLASS, NULL);
        if (o) { ShowWindow(o, SW_RESTORE); ForceForeground(o); }
        CloseHandle(mutex);
        return 0;
    }
    ZeroMemory(&P, sizeof(P));
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc); wc.lpfnWndProc = PsProc; wc.hInstance = hi; wc.lpszClassName = PS_CLASS;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW); wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    RegisterClassExW(&wc);
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY), &mi);
    P.hwnd = CreateWindowExW(WS_EX_CONTROLPARENT, PS_CLASS, L"Personalize", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                             mi.rcWork.left + 120, mi.rcWork.top + 70, 100, 100, NULL, NULL, hi, NULL);
    if (!P.hwnd) { if (mutex) CloseHandle(mutex); return 1; }
    P.s = WindowDpi(P.hwnd) / 96.0;
    P.font = UiFont(P.s, 13, FW_NORMAL);
    P.bold = UiFont(P.s, 14, FW_SEMIBOLD);
    {   /* the picture the shell shows (it writes it here; SPI_GETDESKWALLPAPER may still name the WinPE default) */
        DWORD cb = sizeof(P.pic);
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\WinPE-Shell\\Desktop", L"wallpaper", RRF_RT_REG_SZ, NULL, P.pic, &cb) != ERROR_SUCCESS || !P.pic[0])
            if (!SystemParametersInfoW(SPI_GETDESKWALLPAPER, MAX_PATH, P.pic, 0)) P.pic[0] = 0;
    }
    P.loading = TRUE;
    y = 12;
    Ctl(L"STATIC", L"Background", SS_LEFT, IDP_GBG, 16, y, 460, 22); y += 30;
    Ctl(L"STATIC", L"", SS_OWNERDRAW, IDP_PREVIEW, 16, y, 240, 135);
    Ctl(L"STATIC", L"Picture", SS_LEFT, IDP_LPIC, 272, y, 200, 20);
    Ctl(L"EDIT", P.pic, ES_AUTOHSCROLL | ES_READONLY | WS_BORDER, IDP_PIC, 272, y + 22, 204, 26);
    Ctl(L"BUTTON", L"Browse...", WS_TABSTOP, IDP_BROWSE, 272, y + 54, 100, 28);
    Ctl(L"STATIC", L"Fit", SS_LEFT, IDP_LFIT, 272, y + 92, 200, 20);
    Ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, IDP_FIT, 272, y + 112, 204, 120); y += 150;
    SendDlgItemMessageW(P.hwnd, IDP_FIT, CB_ADDSTRING, 0, (LPARAM)L"Fill (stretch)");
    SendDlgItemMessageW(P.hwnd, IDP_FIT, CB_ADDSTRING, 0, (LPARAM)L"Tile");
    SendDlgItemMessageW(P.hwnd, IDP_FIT, CB_ADDSTRING, 0, (LPARAM)L"Center");
    SendDlgItemMessageW(P.hwnd, IDP_FIT, CB_SETCURSEL, CurrentFit(), 0);
    Ctl(L"STATIC", L"Colors", SS_LEFT, IDP_GCOL, 16, y, 460, 22); y += 30;
    Ctl(L"STATIC", L"Choose your app mode", SS_LEFT, IDP_LMODE, 16, y + 4, 200, 20);
    Ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, IDP_MODE, 272, y, 204, 120); y += 32;
    SendDlgItemMessageW(P.hwnd, IDP_MODE, CB_ADDSTRING, 0, (LPARAM)L"Light");
    SendDlgItemMessageW(P.hwnd, IDP_MODE, CB_ADDSTRING, 0, (LPARAM)L"Dark");
    SendDlgItemMessageW(P.hwnd, IDP_MODE, CB_SETCURSEL, UiDark() ? 1 : 0, 0);
    Ctl(L"STATIC", L"The mode applies to the windows of MyPE (network, display, date & time ...) opened from now on.", SS_LEFT | SS_NOPREFIX, IDP_NOTE, 16, y, 460, 36); y += 48;
    Ctl(L"BUTTON", L"Keep these settings on the boot stick", BS_AUTOCHECKBOX | WS_TABSTOP, IDP_KEEP, 16, y + 4, 330, 22);
    Ctl(L"BUTTON", L"Close", BS_DEFPUSHBUTTON | WS_TABSTOP, IDP_CLOSE, 386, y, 90, 28); y += 44;
    EnumChildWindows(P.hwnd, SetFontCb, (LPARAM)P.font);
    SendDlgItemMessageW(P.hwnd, IDP_GBG, WM_SETFONT, (WPARAM)P.bold, TRUE);
    SendDlgItemMessageW(P.hwnd, IDP_GCOL, WM_SETFONT, (WPARAM)P.bold, TRUE);
    CheckDlgButton(P.hwnd, IDP_KEEP, UiStickFile(L"personalize.ini", ini, _countof(ini)) && GetFileAttributesW(ini) != INVALID_FILE_ATTRIBUTES ? BST_CHECKED : BST_UNCHECKED);
    P.loading = FALSE;
    UiDarkWindow(P.hwnd);
    r.left = 0; r.top = 0; r.right = PS(492); r.bottom = PS(y);
    AdjustWindowRectEx(&r, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE, WS_EX_CONTROLPARENT);
    SetWindowPos(P.hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
    ShowWindow(P.hwnd, SW_SHOW);
    ForceForeground(P.hwnd);
    Log(L"personalize: window open (wallpaper %s, fit %d, %s)", P.pic[0] ? P.pic : L"-", CurrentFit(), UiDark() ? L"dark" : L"light");
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (IsDialogMessageW(P.hwnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (P.font) DeleteObject(P.font);
    if (P.bold) DeleteObject(P.bold);
    if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
    return 0;
}
