/*
 * qs.c - Quick settings flyout, as the one of Windows 11 (Win+A, also from the agent): own code, Win32/GDI, drawn by
 * hand (dark flyout).
 *
 *   WinPE-ShellUI.exe quick      opens it above the notification area; a second call closes it
 *
 *   tiles     Network (click: on/off, arrow: Network window), Display, Touchpad, On-screen keyboard, Date & time,
 *             Clipboard history
 *   sliders   Brightness (when the display can be controlled: WMI panel or DDC/CI, probed in a worker thread),
 *             Volume (speaker: mute; arrow: list of the playback devices = sound output choice)
 *   footer    battery level
 * Closes when it loses the focus or with Esc. Log: "quick: ...".
 * Test hooks: WM_COMMAND to the window (class WinPE-Shell.Quick): 1..6 = tile, 7 = network arrow, 8 = device list,
 * 9 = log the state.
 */
#include "shellui.h"
#include <objbase.h>
#include <stdlib.h>
#include "brightness.h"
#include <windowsx.h>
#include <wchar.h>
#include <stdio.h>
#include <math.h>

#define QS_CLASS  L"WinPE-Shell.Quick"
#define QS_MUTEX  L"Local\\WinPE-Shell.Quick"
#define WM_APP_BRI (WM_APP + 60)
#define NTILES 6
#define MAXDEV 12

enum { H_NONE = 0, H_TILE = 1, H_NETMORE = 20, H_BRI, H_VOLICON, H_VOL, H_VOLMORE, H_DEV = 40 };

static struct {
    HWND hwnd;
    double s;
    HFONT font, smallf, bold;
    int W, H;
    RECT tile[NTILES], netMore, briRow, briTrack, volRow, volIcon, volTrack, volMore, foot, dev[MAXDEV];
    int hot, drag, downHit;        /* hit under the mouse, slider being dragged, where the button went down */
    BOOL noOsk;                    /* say it after the window is gone */
    int net;                       /* NetQuickState */
    HANDLE netOp;                  /* "net on/off" started from the tile */
    int vol; BOOL muted;
    int bri, nBri;                 /* -1 = not known yet */
    BOOL briProbing;
    AudDevice devs[MAXDEV]; int nDev, defDev; BOOL devOpen;
    HANDLE briThread, briEvent;
    volatile LONG briWant, briQuit;
    BriTarget briT[BRI_MAX];
} Q;

static int QS(double v) { return (int)(v * Q.s + 0.5); }

static const wchar_t *s_tileName[NTILES] = { L"Network", L"Display", L"Touchpad", L"Keyboard", L"Date & time", L"Clipboard" };

/* ---------------------------------------------------------------- brightness worker (WMI / DDC/CI are slow) */

static DWORD WINAPI BriWorker(LPVOID p)
{
    int n, pct = -1, i;
    (void)p;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    n = Bri_Probe(Q.briT, BRI_MAX);
    if (n > 0) pct = Bri_GetPercent(&Q.briT[0]);
    if (!Q.briQuit && Q.hwnd) PostMessageW(Q.hwnd, WM_APP_BRI, (WPARAM)n, (LPARAM)pct);
    while (!Q.briQuit && n > 0) {
        LONG want;
        WaitForSingleObject(Q.briEvent, INFINITE);
        want = InterlockedExchange(&Q.briWant, -1);
        if (Q.briQuit) break;
        if (want >= 0) for (i = 0; i < n; i++) Bri_SetPercent(&Q.briT[i], want);
    }
    if (n > 0) Bri_Free(Q.briT, n);
    CoUninitialize();
    return 0;
}

/* ---------------------------------------------------------------- state */

static void ReadState(void)
{
    if (Q.netOp && WaitForSingleObject(Q.netOp, 0) == WAIT_OBJECT_0) { CloseHandle(Q.netOp); Q.netOp = NULL; }
    Q.net = NetQuickState();
    Q.vol = Aud_GetVolume(&Q.muted);
    if (Q.devOpen) Q.nDev = Aud_ListOutputs(Q.devs, MAXDEV, &Q.defDev);
}

static void BatteryText(wchar_t *t, size_t cch)
{
    SYSTEM_POWER_STATUS ps;
    t[0] = 0;
    if (!GetSystemPowerStatus(&ps) || (ps.BatteryFlag & 128) || ps.BatteryFlag == 255 || ps.BatteryLifePercent > 100) return;
    _snwprintf_s(t, cch, _TRUNCATE, L"Battery %u%%%s", ps.BatteryLifePercent,
                 ps.ACLineStatus == 1 ? ((ps.BatteryFlag & 8) ? L" - charging" : L" - plugged in") : L"");
}

/* ---------------------------------------------------------------- layout */

static void Layout(void)
{
    int pad = QS(16), gap = QS(8), tw = (QS(360) - 2 * pad - 2 * gap) / 3, th = QS(66), y, i, rowH = QS(40);
    Q.W = QS(360);
    for (i = 0; i < NTILES; i++) {
        int c = i % 3, r = i / 3;
        SetRect(&Q.tile[i], pad + c * (tw + gap), pad + r * (th + gap), pad + c * (tw + gap) + tw, pad + r * (th + gap) + th);
    }
    Q.netMore = Q.tile[0]; Q.netMore.left = Q.netMore.right - QS(28);
    y = Q.tile[3].bottom + QS(18);
    if (Q.nBri > 0) {
        SetRect(&Q.briRow, pad, y, Q.W - pad, y + rowH);
        SetRect(&Q.briTrack, pad + QS(44), y, Q.W - pad - QS(76), y + rowH);
        y += rowH + QS(6);
    } else SetRectEmpty(&Q.briRow);
    SetRect(&Q.volRow, pad, y, Q.W - pad, y + rowH);
    SetRect(&Q.volIcon, pad, y + QS(4), pad + QS(32), y + rowH - QS(4));
    SetRect(&Q.volTrack, pad + QS(44), y, Q.W - pad - QS(76), y + rowH);
    SetRect(&Q.volMore, Q.W - pad - QS(32), y + QS(4), Q.W - pad, y + rowH - QS(4));
    y += rowH;
    for (i = 0; i < MAXDEV; i++) SetRectEmpty(&Q.dev[i]);
    if (Q.devOpen) {
        y += QS(4);
        for (i = 0; i < Q.nDev; i++) { SetRect(&Q.dev[i], pad, y, Q.W - pad, y + QS(34)); y += QS(36); }
        if (!Q.nDev) y += QS(34);
    }
    y += QS(14);
    SetRect(&Q.foot, 0, y, Q.W, y + QS(44));
    Q.H = Q.foot.bottom;
}

static void Place(void)
{
    MONITORINFO mi;
    POINT pt;
    RECT r;
    Layout();
    mi.cbSize = sizeof(mi);
    pt.x = 0; pt.y = 0;
    GetWindowRect(Q.hwnd, &r);
    pt.x = r.left; pt.y = r.top;
    GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY), &mi);
    SetWindowPos(Q.hwnd, HWND_TOPMOST, mi.rcWork.right - Q.W - QS(12), mi.rcWork.bottom - Q.H - QS(12), Q.W, Q.H, SWP_NOACTIVATE);
    {   /* rounded corners as in Windows 11 */
        HRGN rg = CreateRoundRectRgn(0, 0, Q.W + 1, Q.H + 1, QS(16), QS(16));
        SetWindowRgn(Q.hwnd, rg, TRUE);
    }
    InvalidateRect(Q.hwnd, NULL, FALSE);
}

/* ---------------------------------------------------------------- painting */

static void Glyph(HDC dc, const RECT *r, int kind, COLORREF c)
{
    /* simple line icons: 0 speaker (+waves by level / cross when muted), 1 sun */
    HPEN pen = CreatePen(PS_SOLID, max(1, QS(1.6)), c);
    HBRUSH br = CreateSolidBrush(c);
    HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, br);
    int cx = (r->left + r->right) / 2, cy = (r->top + r->bottom) / 2, u = QS(3);
    if (kind == 0) {
        POINT p[6] = { { cx - 3 * u, cy - u }, { cx - u, cy - u }, { cx + u, cy - 3 * u }, { cx + u, cy + 3 * u }, { cx - u, cy + u }, { cx - 3 * u, cy + u } };
        Polygon(dc, p, 6);
        SelectObject(dc, GetStockObject(NULL_BRUSH));
        if (Q.muted || Q.vol < 0) {
            MoveToEx(dc, cx + 2 * u, cy - u, NULL); LineTo(dc, cx + 4 * u, cy + u);
            MoveToEx(dc, cx + 4 * u, cy - u, NULL); LineTo(dc, cx + 2 * u, cy + u);
        } else {
            if (Q.vol > 0) Arc(dc, cx - u, cy - 3 * u, cx + 3 * u, cy + 3 * u, cx + u, cy + 3 * u, cx + u, cy - 3 * u);
            if (Q.vol > 50) Arc(dc, cx - 2 * u, cy - 5 * u, cx + 5 * u, cy + 5 * u, cx + u, cy + 5 * u, cx + u, cy - 5 * u);
        }
    } else {
        int i;
        Ellipse(dc, cx - 2 * u, cy - 2 * u, cx + 2 * u, cy + 2 * u);
        for (i = 0; i < 8; i++) {
            double a = i * 3.14159265 / 4;
            MoveToEx(dc, cx + (int)(cos(a) * 3.2 * u), cy + (int)(sin(a) * 3.2 * u), NULL);
            LineTo(dc, cx + (int)(cos(a) * 4.4 * u), cy + (int)(sin(a) * 4.4 * u));
        }
    }
    SelectObject(dc, op); SelectObject(dc, ob);
    DeleteObject(pen); DeleteObject(br);
}

static void Slider(HDC dc, const RECT *track, int pct, BOOL enabled, int hit)
{
    int cy = (track->top + track->bottom) / 2, x0 = track->left + QS(9), x1 = track->right - QS(9), tx;
    RECT bg, fg, th;
    COLORREF acc = enabled ? RGB(76, 194, 255) : RGB(90, 90, 90);
    if (pct < 0) pct = 0;
    tx = x0 + (x1 - x0) * pct / 100;
    SetRect(&bg, x0, cy - QS(2), x1, cy + QS(2));
    UiFillRound(dc, &bg, QS(2), RGB(110, 110, 110));
    SetRect(&fg, x0, cy - QS(2), tx, cy + QS(2));
    if (tx > x0) UiFillRound(dc, &fg, QS(2), acc);
    SetRect(&th, tx - QS(10), cy - QS(10), tx + QS(10), cy + QS(10));
    UiFillRound(dc, &th, QS(10), RGB(69, 69, 69));
    InflateRect(&th, -QS(Q.hot == hit || Q.drag == hit ? 3 : 5), -QS(Q.hot == hit || Q.drag == hit ? 3 : 5));
    UiFillRound(dc, &th, QS(6), acc);
}

static void Paint(HDC wdc)
{
    RECT cr, r;
    HDC dc;
    HBITMAP bmp;
    HGDIOBJ ob, of;
    int i;
    wchar_t t[160];
    GetClientRect(Q.hwnd, &cr);
    dc = CreateCompatibleDC(wdc);
    bmp = CreateCompatibleBitmap(wdc, cr.right, cr.bottom);
    ob = SelectObject(dc, bmp);
    {   HBRUSH b = CreateSolidBrush(RGB(36, 36, 36)); FillRect(dc, &cr, b); DeleteObject(b); }
    SetBkMode(dc, TRANSPARENT);
    of = SelectObject(dc, Q.font);
    for (i = 0; i < NTILES; i++) {
        BOOL on = FALSE, en = TRUE, hot = Q.hot == H_TILE + i;
        const wchar_t *sub = NULL;
        RECT tr = Q.tile[i], tx;
        if (i == 0) {
            switch (Q.net) {
            case -1: sub = L"Not in this build"; en = FALSE; break;
            case 1: sub = L"On"; on = TRUE; break;
            case 2: sub = L"Connected"; on = TRUE; break;
            case 3: sub = L"Turning on..."; on = TRUE; break;
            case 4: sub = L"Turning off..."; break;
            default: sub = L"Off"; break;
            }
        }
        UiFillRound(dc, &tr, QS(6), on ? (hot ? RGB(96, 205, 255) : RGB(76, 194, 255)) : (hot ? RGB(70, 70, 70) : RGB(55, 55, 55)));
        SetTextColor(dc, on ? RGB(0, 0, 0) : (en ? RGB(240, 240, 240) : RGB(130, 130, 130)));
        tx = tr; tx.left += QS(10); tx.right -= i == 0 ? QS(30) : QS(6);
        tx.top += QS(12); tx.bottom = tx.top + QS(22);
        SelectObject(dc, Q.bold);
        DrawTextW(dc, s_tileName[i], -1, &tx, DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        if (sub) {
            SelectObject(dc, Q.smallf);
            tx.top = tx.bottom; tx.bottom = tr.bottom - QS(6);
            DrawTextW(dc, sub, -1, &tx, DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
        if (i == 0 && en) {     /* the arrow of the network tile opens the Network window */
            RECT m = Q.netMore;
            HPEN pen = CreatePen(PS_SOLID, max(1, QS(1.4)), on ? RGB(0, 0, 0) : RGB(240, 240, 240));
            HGDIOBJ op = SelectObject(dc, pen);
            int cx = (m.left + m.right) / 2, cy = (m.top + m.bottom) / 2;
            if (Q.hot == H_NETMORE) { RECT hm = m; InflateRect(&hm, -QS(2), -QS(6)); UiFillRound(dc, &hm, QS(4), on ? RGB(120, 215, 255) : RGB(85, 85, 85)); }
            MoveToEx(dc, m.left, m.top + QS(10), NULL); LineTo(dc, m.left, m.bottom - QS(10));
            MoveToEx(dc, cx - QS(2), cy - QS(5), NULL); LineTo(dc, cx + QS(3), cy); LineTo(dc, cx - QS(3), cy + QS(6));
            SelectObject(dc, op); DeleteObject(pen);
        }
    }
    SelectObject(dc, Q.font);
    if (Q.nBri > 0) {
        r = Q.briRow; r.right = r.left + QS(32);
        Glyph(dc, &r, 1, RGB(240, 240, 240));
        Slider(dc, &Q.briTrack, Q.bri, Q.bri >= 0, H_BRI);
        SetTextColor(dc, RGB(240, 240, 240));
        r = Q.briRow; r.left = Q.briTrack.right + QS(4); r.right = Q.briRow.right - QS(36);
        _snwprintf_s(t, _countof(t), _TRUNCATE, L"%d", Q.bri < 0 ? 0 : Q.bri);
        DrawTextW(dc, t, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
    }
    if (Q.hot == H_VOLICON) UiFillRound(dc, &Q.volIcon, QS(4), RGB(62, 62, 62));
    Glyph(dc, &Q.volIcon, 0, Q.vol < 0 ? RGB(130, 130, 130) : RGB(240, 240, 240));
    Slider(dc, &Q.volTrack, Q.vol, Q.vol >= 0 && !Q.muted, H_VOL);
    SetTextColor(dc, RGB(240, 240, 240));
    r = Q.volRow; r.left = Q.volTrack.right + QS(4); r.right = Q.volMore.left - QS(4);
    _snwprintf_s(t, _countof(t), _TRUNCATE, L"%d", Q.vol < 0 ? 0 : Q.vol);
    DrawTextW(dc, t, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
    {   /* arrow: the playback devices */
        RECT m = Q.volMore;
        HPEN pen = CreatePen(PS_SOLID, max(1, QS(1.4)), RGB(240, 240, 240));
        HGDIOBJ op;
        int cx = (m.left + m.right) / 2, cy = (m.top + m.bottom) / 2;
        if (Q.hot == H_VOLMORE || Q.devOpen) UiFillRound(dc, &m, QS(4), RGB(62, 62, 62));
        op = SelectObject(dc, pen);
        if (Q.devOpen) { MoveToEx(dc, cx - QS(5), cy + QS(2), NULL); LineTo(dc, cx, cy - QS(3)); LineTo(dc, cx + QS(6), cy + QS(3)); }
        else { MoveToEx(dc, cx - QS(2), cy - QS(5), NULL); LineTo(dc, cx + QS(3), cy); LineTo(dc, cx - QS(3), cy + QS(6)); }
        SelectObject(dc, op); DeleteObject(pen);
    }
    if (Q.devOpen) {
        if (!Q.nDev) {
            r = Q.volRow; r.top = Q.volRow.bottom + QS(4); r.bottom = r.top + QS(34); r.left += QS(12);
            SetTextColor(dc, RGB(160, 160, 160));
            DrawTextW(dc, L"No playback device", -1, &r, DT_SINGLELINE | DT_VCENTER);
        }
        for (i = 0; i < Q.nDev; i++) {
            r = Q.dev[i];
            if (Q.hot == H_DEV + i) UiFillRound(dc, &r, QS(4), RGB(62, 62, 62));
            if (i == Q.defDev) { RECT b = r; b.right = b.left + QS(3); InflateRect(&b, 0, -QS(9)); UiFillRound(dc, &b, QS(2), RGB(76, 194, 255)); }
            r.left += QS(14); r.right -= QS(8);
            SetTextColor(dc, RGB(240, 240, 240));
            DrawTextW(dc, Q.devs[i].name, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
    }
    {   /* footer */
        HBRUSH b = CreateSolidBrush(RGB(28, 28, 28));
        FillRect(dc, &Q.foot, b);
        DeleteObject(b);
        BatteryText(t, _countof(t));
        r = Q.foot; r.left += QS(18);
        SetTextColor(dc, RGB(200, 200, 200));
        SelectObject(dc, Q.smallf);
        DrawTextW(dc, t[0] ? t : L"WinPE-Shell", -1, &r, DT_SINGLELINE | DT_VCENTER);
    }
    SelectObject(dc, of);
    BitBlt(wdc, 0, 0, cr.right, cr.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, ob);
    DeleteObject(bmp);
    DeleteDC(dc);
}

/* ---------------------------------------------------------------- input */

static int Hit(POINT p)
{
    int i;
    if (Q.net >= 0 && PtInRect(&Q.netMore, p)) return H_NETMORE;
    for (i = 0; i < NTILES; i++) if (PtInRect(&Q.tile[i], p)) return H_TILE + i;
    if (Q.nBri > 0 && PtInRect(&Q.briTrack, p)) return H_BRI;
    if (PtInRect(&Q.volIcon, p)) return H_VOLICON;
    if (PtInRect(&Q.volTrack, p)) return H_VOL;
    if (PtInRect(&Q.volMore, p)) return H_VOLMORE;
    for (i = 0; i < Q.nDev && Q.devOpen; i++) if (PtInRect(&Q.dev[i], p)) return H_DEV + i;
    return H_NONE;
}

static int TrackPct(const RECT *track, int x)
{
    int x0 = track->left + QS(9), x1 = track->right - QS(9), v;
    v = (int)((x - x0) * 100.0 / max(1, x1 - x0) + 0.5);
    return v < 0 ? 0 : (v > 100 ? 100 : v);
}

static void SetSlider(int which, int x)
{
    if (which == H_VOL && Q.vol >= 0) {
        Q.vol = TrackPct(&Q.volTrack, x);
        Aud_SetVolume(Q.vol);
        Q.muted = Q.vol == 0 ? Q.muted : FALSE;
    } else if (which == H_BRI && Q.bri >= 0) {
        Q.bri = TrackPct(&Q.briTrack, x);
        InterlockedExchange(&Q.briWant, Q.bri);
        SetEvent(Q.briEvent);
    }
    InvalidateRect(Q.hwnd, NULL, FALSE);
}

static void CloseQuick(void) { if (Q.hwnd) DestroyWindow(Q.hwnd); }

static void Action(int hit)
{
    Log(L"quick: %d", hit);
    switch (hit) {
    case H_TILE + 0:
        if (Q.net < 0 || Q.netOp) return;
        Q.net = (Q.net == 1 || Q.net == 2) ? 4 : 3;
        {
            wchar_t exe[MAX_PATH], cmd[MAX_PATH + 40];
            STARTUPINFOW si;
            PROCESS_INFORMATION pi;
            GetModuleFileNameW(NULL, exe, MAX_PATH);
            _snwprintf_s(cmd, _countof(cmd), _TRUNCATE, L"\"%s\" net %s /quiet", exe, Q.net == 3 ? L"on" : L"off");
            ZeroMemory(&si, sizeof(si)); si.cb = sizeof(si);
            if (CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) { CloseHandle(pi.hThread); Q.netOp = pi.hProcess; }
        }
        InvalidateRect(Q.hwnd, NULL, FALSE);
        return;
    case H_NETMORE: UiRunSelf(L"open network"); CloseQuick(); return;
    case H_TILE + 1: UiRunSelf(L"open display"); CloseQuick(); return;
    case H_TILE + 2: UiRunSelf(L"touchpad"); CloseQuick(); return;
    case H_TILE + 3: {
        wchar_t osk[MAX_PATH];
        GetSystemDirectoryW(osk, MAX_PATH);
        wcscat_s(osk, MAX_PATH, L"\\osk.exe");
        if (GetFileAttributesW(osk) == INVALID_FILE_ATTRIBUTES) Q.noOsk = TRUE;     /* a message box now would close with this window (WM_QUIT) */
        else UiRun(osk, NULL);
        CloseQuick();
        return;
    }
    case H_TILE + 4: UiRunSelf(L"datetime"); CloseQuick(); return;
    case H_TILE + 5: CloseQuick(); UiRunSelf(L"clipboard"); return;
    case H_VOLICON: if (Q.vol >= 0) { Aud_SetMute(!Q.muted); Q.muted = !Q.muted; InvalidateRect(Q.hwnd, NULL, FALSE); } return;
    case H_VOLMORE:
        Q.devOpen = !Q.devOpen;
        if (Q.devOpen) Q.nDev = Aud_ListOutputs(Q.devs, MAXDEV, &Q.defDev);
        Place();
        return;
    }
    if (hit >= H_DEV && hit < H_DEV + Q.nDev) {
        Aud_SetDefault(Q.devs[hit - H_DEV].id);
        ReadState();
        InvalidateRect(Q.hwnd, NULL, FALSE);
    }
}

static LRESULT CALLBACK QsProc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        Paint(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_MOUSEMOVE: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        int hit = Hit(p);
        if (Q.drag) { SetSlider(Q.drag, p.x); return 0; }
        if (hit != Q.hot) {
            TRACKMOUSEEVENT t = { sizeof(t), TME_LEAVE, h, 0 };
            Q.hot = hit;
            TrackMouseEvent(&t);
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE: Q.hot = 0; InvalidateRect(h, NULL, FALSE); return 0;
    case WM_LBUTTONDOWN: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        int hit = Hit(p);
        Q.downHit = hit;
        if (hit == H_VOL || hit == H_BRI) { Q.drag = hit; SetCapture(h); SetSlider(hit, p.x); }
        return 0;
    }
    case WM_LBUTTONUP: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (Q.drag) { Q.drag = 0; ReleaseCapture(); InvalidateRect(h, NULL, FALSE); return 0; }
        {
            int hit = Hit(p), down = Q.downHit;
            Q.downHit = H_NONE;
            if (hit == down) Action(hit);
        }
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (Q.drag) {
            Q.drag = 0;
            InvalidateRect(h, NULL, FALSE);
            if (GetForegroundWindow() != h) PostMessageW(h, WM_CLOSE, 0, 0);    /* deactivated during the drag */
        }
        return 0;
    case WM_MOUSEWHEEL: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        int d = GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 2 : -2;
        ScreenToClient(h, &p);
        if (Q.nBri > 0 && PtInRect(&Q.briRow, p) && Q.bri >= 0) { Q.bri = max(0, min(100, Q.bri + d)); InterlockedExchange(&Q.briWant, Q.bri); SetEvent(Q.briEvent); }
        else if (Q.vol >= 0) { Q.vol = max(0, min(100, Q.vol + d)); Aud_SetVolume(Q.vol); }
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) CloseQuick();
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE && !Q.drag) PostMessageW(h, WM_CLOSE, 0, 0);
        return 0;
    case WM_TIMER:
        if (!Q.drag) { ReadState(); InvalidateRect(h, NULL, FALSE); }
        return 0;
    case WM_APP_BRI: {
        BOOL had = Q.nBri > 0;
        Q.nBri = (int)wp; Q.bri = (int)lp; Q.briProbing = FALSE;
        Log(L"quick: brightness targets %d, level %d", Q.nBri, Q.bri);
        if (Q.nBri > 0 && !had) Place(); else InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_COMMAND:    /* test hooks */
        if (LOWORD(wp) >= 1 && LOWORD(wp) <= 6) Action(H_TILE + LOWORD(wp) - 1);
        else if (LOWORD(wp) == 7) Action(H_NETMORE);
        else if (LOWORD(wp) == 8) Action(H_VOLMORE);
        else if (LOWORD(wp) == 9) { ReadState(); Log(L"quick: state net=%d vol=%d muted=%d bri=%d (%d targets) devices=%d default=%d", Q.net, Q.vol, Q.muted, Q.bri, Q.nBri, Q.nDev, Q.defDev); }
        return 0;
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY:
        KillTimer(h, 1);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

int QuickSettings(void)
{
    HANDLE mutex = CreateMutexW(NULL, TRUE, QS_MUTEX);
    WNDCLASSEXW wc;
    MONITORINFO mi;
    POINT pt = { 0, 0 };
    MSG msg;
    HINSTANCE hi = GetModuleHandleW(NULL);
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {     /* Win+A again: close it */
        HWND prev = FindWindowW(QS_CLASS, NULL);
        if (prev) PostMessageW(prev, WM_CLOSE, 0, 0);
        CloseHandle(mutex);
        return 0;
    }
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    ZeroMemory(&Q, sizeof(Q));
    Q.bri = -1; Q.briWant = -1;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc); wc.lpfnWndProc = QsProc; wc.hInstance = hi; wc.lpszClassName = QS_CLASS;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW); wc.style = CS_DROPSHADOW;
    RegisterClassExW(&wc);
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY), &mi);
    Q.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, QS_CLASS, L"Quick settings", WS_POPUP,
                             mi.rcWork.right - 400, mi.rcWork.bottom - 400, 360, 300, NULL, NULL, hi, NULL);
    if (!Q.hwnd) { Log(L"quick: CreateWindow failed err=%lu", GetLastError()); goto done; }
    Q.s = WindowDpi(Q.hwnd) / 96.0;
    Q.font = UiFont(Q.s, 13, FW_NORMAL);
    Q.smallf = UiFont(Q.s, 12, FW_NORMAL);
    Q.bold = UiFont(Q.s, 13, FW_SEMIBOLD);
    ReadState();
    Place();
    ShowWindow(Q.hwnd, SW_SHOW);
    ForceForeground(Q.hwnd);
    SetTimer(Q.hwnd, 1, 1000, NULL);
    Q.briEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    Q.briProbing = TRUE;
    Q.briThread = Q.briEvent ? CreateThread(NULL, 0, BriWorker, NULL, 0, NULL) : NULL;
    Log(L"quick: open (net=%d vol=%d)", Q.net, Q.vol);
    while (GetMessageW(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
done:
    Q.hwnd = NULL;
    InterlockedExchange(&Q.briQuit, 1);
    if (Q.briEvent) SetEvent(Q.briEvent);
    if (Q.briThread) {
        if (WaitForSingleObject(Q.briThread, 3000) != WAIT_OBJECT_0) Q.briEvent = NULL;     /* still in a slow DDC call: it keeps the event */
        CloseHandle(Q.briThread);
    }
    if (Q.briEvent) CloseHandle(Q.briEvent);
    if (Q.noOsk) Message(L"The on-screen keyboard (osk.exe) is not in this image.");
    if (Q.netOp) CloseHandle(Q.netOp);
    if (Q.font) DeleteObject(Q.font);
    if (Q.smallf) DeleteObject(Q.smallf);
    if (Q.bold) DeleteObject(Q.bold);
    CoUninitialize();
    if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
    return 0;
}
