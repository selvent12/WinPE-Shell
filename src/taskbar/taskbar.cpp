/* Modified for WinPE-Shell, 2026-11-22 and later, by selvent12: see the git history and the change list in README.md. */
/*
 * Copyright 2003, 2004, 2005 Martin Fuchs
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */


//
// Explorer clone
//
// taskbar.cpp
//
// Martin Fuchs, 16.08.2003
//


#include <precomp.h>
#include <WinUser.h>
#include "taskbar.h"
#include "traynotify.h" // for NOTIFYAREA_WIDTH_DEF
#include "win11style.h"
#include <algorithm>
#include <vector>


DynamicFct<BOOL (WINAPI *)(HWND hwnd)> g_SetTaskmanWindow(TEXT("user32"), "SetTaskmanWindow");
DynamicFct<BOOL (WINAPI *)(HWND hwnd)> g_RegisterShellHookWindow(TEXT("user32"), "RegisterShellHookWindow");
DynamicFct<BOOL (WINAPI *)(HWND hwnd)> g_DeregisterShellHookWindow(TEXT("user32"), "DeregisterShellHookWindow");


DynamicFct<BOOL (WINAPI*)(HWND hWnd, DWORD dwType)> g_RegisterShellHook(TEXT("shell32"), (LPCSTR)0xb5);

// constants for RegisterShellHook()
#define RSH_UNREGISTER          0
#define RSH_REGISTER            1
#define RSH_PROGMAN             2
#define RSH_TASKMGR             3


#ifdef _WIN64
#define GCL_HICON GCLP_HICON
#define GCL_HICONSM GCLP_HICONSM
#endif

TaskBarEntry::TaskBarEntry()
{
    _id = 0;
    _hbmp = 0;
    _hicon = 0;
    _bmp_idx = 0;
    _used = 0;
    _btn_idx = 0;
    _fsState = 0;
    _groupCount = 0;
    _active = false;
}

// ======================================================================================================================
// SimpleDropTarget
// ======================================================================================================================

SimpleDropTarget::SimpleDropTarget(HWND hwnd, void *ctx, OverFn over, LeaveFn leave, DropFn drop)
    : _hwnd(hwnd), _ctx(ctx), _fnOver(over), _fnLeave(leave), _fnDrop(drop)
{
    if (FAILED(CoCreateInstance(CLSID_DragDropHelper, NULL, CLSCTX_INPROC_SERVER, IID_IDropTargetHelper, (void **)&_helper)))
        _helper = NULL;
}

SimpleDropTarget::~SimpleDropTarget()
{
    if (_data) _data->Release();
    if (_helper) _helper->Release();
}

STDMETHODIMP SimpleDropTarget::QueryInterface(REFIID riid, void **ppv)
{
    if (riid == IID_IUnknown || riid == IID_IDropTarget) {
        *ppv = static_cast<IDropTarget *>(this);
        AddRef();
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

STDMETHODIMP_(ULONG) SimpleDropTarget::AddRef() { return InterlockedIncrement(&_ref); }
STDMETHODIMP_(ULONG) SimpleDropTarget::Release()
{
    ULONG r = InterlockedDecrement(&_ref);
    if (!r) delete this;
    return r;
}

STDMETHODIMP SimpleDropTarget::DragEnter(IDataObject *pdo, DWORD keys, POINTL pt, DWORD *eff)
{
    if (_data) _data->Release();
    _data = pdo;
    if (_data) _data->AddRef();
    *eff = _fnOver(_ctx, _data, keys, pt, true) & *eff;
    if (_helper) { POINT p = { pt.x, pt.y }; _helper->DragEnter(_hwnd, pdo, &p, *eff); }
    return S_OK;
}

STDMETHODIMP SimpleDropTarget::DragOver(DWORD keys, POINTL pt, DWORD *eff)
{
    *eff = _fnOver(_ctx, _data, keys, pt, false) & *eff;
    if (_helper) { POINT p = { pt.x, pt.y }; _helper->DragOver(&p, *eff); }
    return S_OK;
}

STDMETHODIMP SimpleDropTarget::DragLeave()
{
    _fnLeave(_ctx);
    if (_helper) _helper->DragLeave();
    if (_data) { _data->Release(); _data = NULL; }
    return S_OK;
}

STDMETHODIMP SimpleDropTarget::Drop(IDataObject *pdo, DWORD keys, POINTL pt, DWORD *eff)
{
    DWORD allowed = *eff;
    *eff = _fnDrop(_ctx, pdo, keys, pt) & allowed;
    if (_helper) { POINT p = { pt.x, pt.y }; _helper->Drop(pdo, &p, *eff); }
    if (_data) { _data->Release(); _data = NULL; }
    return S_OK;
}

void SimpleDropTarget::Register(HWND hwnd, void *ctx, OverFn over, LeaveFn leave, DropFn drop)
{
    RevokeDragDrop(hwnd);
    SimpleDropTarget *t = new SimpleDropTarget(hwnd, ctx, over, leave, drop);
    HRESULT hr = RegisterDragDrop(hwnd, t);     // OLE keeps its own reference until RevokeDragDrop
    LOG(FmtString(TEXT("drop target on %p: hr=0x%08x"), hwnd, hr));
    t->Release();
}

// ======================================================================================================================
// window previews (Explorer: thumbnails above a hovered task button). WinPE has no DWM, so there are no live
// thumbnails: the windows are drawn once with PrintWindow when the preview opens (minimized windows: their icon).
// ======================================================================================================================

#define TIMER_PV_HOVER  0x51    // mouse rests on a task button: show its preview
#define TIMER_PV_CHECK  0x52    // preview open: hide it when the mouse left the button and the preview
#define TIMER_DRAG      0x53    // a drag rests on a task button: bring its window to the front (Explorer)
#define PV_CLASS        TEXT("WinPE-Shell.TaskPreview")

namespace {
struct PreviewCard {
    HWND    hwnd;
    HBITMAP thumb;
    int     tw, th;
    HICON   icon;
    String  title;
    RECT    rc;         // card, preview client coordinates
};

struct TaskPreview {
    HWND    hwnd = 0;
    std::vector<PreviewCard> cards;
    int     hot = -1;
    bool    hotClose = false;
    bool    sticky = false;     // opened by a click on a group: stays while the mouse is on it
    bool    list = false;       // too many windows for thumbnails in one row: a list of titles
    int     ownerId = 0;        // task button it belongs to
    int     miss = 0;           // check ticks with the mouse outside
    HWND    toolbar = 0;
    HFONT   font = 0;
};
TaskPreview g_pv;

void ActivateWindowNow(HWND h)
{
    if (IsIconic(h))
        ShowWindowAsync(h, SW_RESTORE);
    if (!SetForegroundWindow(h))
        SwitchToThisWindow(h, TRUE);    // the shell is not in the foreground (e.g. during a drag): still bring it up
}

void PreviewClear()
{
    for (size_t i = 0; i < g_pv.cards.size(); i++) {
        if (g_pv.cards[i].thumb) DeleteObject(g_pv.cards[i].thumb);
    }
    g_pv.cards.clear();
    g_pv.hot = -1;
    g_pv.hotClose = false;
}

void PreviewHide()
{
    if (g_pv.hwnd) ShowWindow(g_pv.hwnd, SW_HIDE);
    PreviewClear();
    g_pv.ownerId = 0;
    g_pv.sticky = false;
}

bool PreviewVisible() { return g_pv.hwnd && IsWindowVisible(g_pv.hwnd); }

// the window drawn by itself (PrintWindow), scaled to fit maxw x maxh
HBITMAP PreviewCapture(HWND h, int maxw, int maxh, int *tw, int *th)
{
    RECT wr;
    if (IsIconic(h) || IsHungAppWindow(h) || !GetWindowRect(h, &wr))
        return 0;
    int w = wr.right - wr.left, hh = wr.bottom - wr.top;
    if (w <= 0 || hh <= 0 || w > 8192 || hh > 8192)
        return 0;
    // PrintWindow waits for the window's thread (WM_PRINT) on the taskbar's own thread: a program that is busy (not yet
    // "hung" after 5 s) would freeze the shell. It must answer within 150 ms, otherwise its icon is shown instead.
    DWORD_PTR res;
    if (GetWindowThreadProcessId(h, NULL) != GetCurrentThreadId() &&
        !SendMessageTimeout(h, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 150, &res))
        return 0;
    double s = min((double)maxw / w, (double)maxh / hh);
    if (s > 1) s = 1;
    *tw = max(1, (int)(w * s)); *th = max(1, (int)(hh * s));
    HDC sdc = GetDC(NULL);
    HDC full = CreateCompatibleDC(sdc), smalldc = CreateCompatibleDC(sdc);
    HBITMAP bf = CreateCompatibleBitmap(sdc, w, hh), bs = CreateCompatibleBitmap(sdc, *tw, *th);
    HGDIOBJ of = SelectObject(full, bf), os = SelectObject(smalldc, bs);
    RECT r = { 0, 0, w, hh };
    FillRect(full, &r, (HBRUSH)GetStockObject(WHITE_BRUSH));
    BOOL ok = PrintWindow(h, full, 2 /*PW_RENDERFULLCONTENT*/) || PrintWindow(h, full, 0);
    SetStretchBltMode(smalldc, HALFTONE);
    SetBrushOrgEx(smalldc, 0, 0, NULL);
    StretchBlt(smalldc, 0, 0, *tw, *th, full, 0, 0, w, hh, SRCCOPY);
    SelectObject(full, of); SelectObject(smalldc, os);
    DeleteObject(bf); DeleteDC(full); DeleteDC(smalldc);
    ReleaseDC(NULL, sdc);
    if (!ok) { DeleteObject(bs); return 0; }
    return bs;
}

// card layout: thumbnails in one row, or a list when they do not fit on the screen
void PreviewMetrics(int *cw, int *ch, int *pad, int *title, int *tmw, int *tmh)
{
    *pad = DPI_SX(8); *title = DPI_SY(26);
    *tmw = DPI_SX(200); *tmh = DPI_SY(120);
    *cw = *tmw + 2 * *pad;
    *ch = g_pv.list ? DPI_SY(34) : *pad + *title + *tmh + *pad;
    if (g_pv.list) *cw = DPI_SX(320);
}

void PreviewLayout(const RECT &btn, bool thumbs)
{
    HMONITOR mon = MonitorFromRect(&btn, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi; mi.cbSize = sizeof(mi);
    GetMonitorInfo(mon, &mi);
    int cw, ch, pad, title, tmw, tmh;
    g_pv.list = !thumbs;
    PreviewMetrics(&cw, &ch, &pad, &title, &tmw, &tmh);
    int n = (int)g_pv.cards.size();
    if (!g_pv.list && n * (cw + pad) + pad > (mi.rcWork.right - mi.rcWork.left) - 2 * pad) {
        g_pv.list = true;
        PreviewMetrics(&cw, &ch, &pad, &title, &tmw, &tmh);
    }
    int W, H;
    if (g_pv.list) {
        int rows = min(n, max(1, ((mi.rcWork.bottom - mi.rcWork.top) - 4 * pad) / ch));
        W = cw + 2 * pad; H = rows * ch + 2 * pad;
        for (int i = 0; i < n; i++)
            SetRect(&g_pv.cards[i].rc, pad, pad + i * ch, pad + cw, pad + (i + 1) * ch);
    } else {
        W = n * (cw + pad) + pad; H = ch + 2 * pad;
        for (int i = 0; i < n; i++)
            SetRect(&g_pv.cards[i].rc, pad + i * (cw + pad), pad, pad + i * (cw + pad) + cw, pad + ch);
    }
    // above a bottom taskbar, below a top one, centered on the button and kept on the monitor
    RECT bar;
    GetWindowRect(GetAncestor(g_pv.toolbar, GA_ROOT), &bar);
    int x = (btn.left + btn.right) / 2 - W / 2, y;
    if ((bar.top + bar.bottom) / 2 > (mi.rcMonitor.top + mi.rcMonitor.bottom) / 2) y = bar.top - H - DPI_SY(6);
    else y = bar.bottom + DPI_SY(6);
    x = max((int)mi.rcWork.left + pad, min(x, (int)mi.rcWork.right - pad - W));
    y = max((int)mi.rcMonitor.top, min(y, (int)mi.rcMonitor.bottom - H));
    SetWindowPos(g_pv.hwnd, HWND_TOPMOST, x, y, W, H, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(g_pv.hwnd, NULL, FALSE);
}

void CloseZoneOf(const PreviewCard &c, RECT *z)
{
    int s = g_pv.list ? DPI_SY(26) : DPI_SY(26);
    int top = g_pv.list ? (c.rc.top + c.rc.bottom - s) / 2 : c.rc.top + DPI_SY(3);
    SetRect(z, c.rc.right - DPI_SX(4) - s, top, c.rc.right - DPI_SX(4), top + s);
}

int PreviewHit(POINT pt, bool *close)
{
    *close = false;
    for (size_t i = 0; i < g_pv.cards.size(); i++) {
        if (PtInRect(&g_pv.cards[i].rc, pt)) {
            RECT z;
            CloseZoneOf(g_pv.cards[i], &z);
            *close = PtInRect(&z, pt) != FALSE;
            return (int)i;
        }
    }
    return -1;
}

void PreviewPaint(HDC dc)
{
    RECT cr;
    GetClientRect(g_pv.hwnd, &cr);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, cr.right, cr.bottom);
    HGDIOBJ ob = SelectObject(mem, bmp);
    HBRUSH bg = CreateSolidBrush(RGB(36, 36, 36));
    FillRect(mem, &cr, bg);
    DeleteObject(bg);
    HBRUSH frame = CreateSolidBrush(RGB(80, 80, 80));
    FrameRect(mem, &cr, frame);
    DeleteObject(frame);
    HGDIOBJ of = SelectObject(mem, g_pv.font);
    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, RGB(240, 240, 240));
    int cw, ch, pad, title, tmw, tmh;
    PreviewMetrics(&cw, &ch, &pad, &title, &tmw, &tmh);
    int ics = DPI_SX(16);
    for (size_t i = 0; i < g_pv.cards.size(); i++) {
        PreviewCard &c = g_pv.cards[i];
        bool hot = (int)i == g_pv.hot;
        if (hot) W11_FillRound(mem, c.rc, DPI_SX(6), RGB(62, 62, 62));
        RECT tr = c.rc;
        if (!g_pv.list) tr.bottom = tr.top + title + DPI_SY(3);
        int iy = (tr.top + tr.bottom - ics) / 2;
        if (c.icon) DrawIconEx(mem, tr.left + DPI_SX(8), iy, c.icon, ics, ics, 0, NULL, DI_NORMAL);
        RECT tx = { tr.left + DPI_SX(8) + ics + DPI_SX(8), tr.top, tr.right - DPI_SX(34), tr.bottom };
        DrawText(mem, c.title.c_str(), -1, &tx, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        if (hot) {
            RECT z;
            CloseZoneOf(c, &z);
            if (g_pv.hotClose) W11_FillRound(mem, z, DPI_SX(4), RGB(196, 43, 28));
            int in = DPI_SX(8);
            HPEN pen = CreatePen(PS_SOLID, max(1, DPI_SX(1)), RGB(240, 240, 240));
            HGDIOBJ op = SelectObject(mem, pen);
            MoveToEx(mem, z.left + in, z.top + in, NULL); LineTo(mem, z.right - in, z.bottom - in);
            MoveToEx(mem, z.right - in - 1, z.top + in, NULL); LineTo(mem, z.left + in - 1, z.bottom - in);
            SelectObject(mem, op);
            DeleteObject(pen);
        }
        if (g_pv.list)
            continue;
        RECT area = { c.rc.left + pad, c.rc.top + title + DPI_SY(3), c.rc.right - pad, c.rc.bottom - pad };
        if (c.thumb) {
            HDC t = CreateCompatibleDC(mem);
            HGDIOBJ ot = SelectObject(t, c.thumb);
            int x = (area.left + area.right - c.tw) / 2, y = (area.top + area.bottom - c.th) / 2;
            BitBlt(mem, x, y, c.tw, c.th, t, 0, 0, SRCCOPY);
            SelectObject(t, ot);
            DeleteDC(t);
        } else if (c.icon) {
            int big = DPI_SX(48);
            DrawIconEx(mem, (area.left + area.right - big) / 2, (area.top + area.bottom - big) / 2, c.icon, big, big, 0, NULL, DI_NORMAL);
        }
    }
    SelectObject(mem, of);
    BitBlt(dc, 0, 0, cr.right, cr.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, ob);
    DeleteObject(bmp);
    DeleteDC(mem);
}

LRESULT CALLBACK PreviewProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_MOUSEMOVE: {
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        bool cl;
        int i = PreviewHit(pt, &cl);
        if (i != g_pv.hot || cl != g_pv.hotClose) {
            g_pv.hot = i; g_pv.hotClose = cl;
            InvalidateRect(h, NULL, FALSE);
        }
        TRACKMOUSEEVENT t = { sizeof(t), TME_LEAVE, h, 0 };
        TrackMouseEvent(&t);
        return 0;
    }
    case WM_MOUSELEAVE:
        g_pv.hot = -1; g_pv.hotClose = false;
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_LBUTTONUP:
    case WM_MBUTTONUP: {
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        bool cl;
        int i = PreviewHit(pt, &cl);
        if (i < 0) return 0;
        HWND w = g_pv.cards[i].hwnd;
        if (cl || msg == WM_MBUTTONUP) {     // close the window, as the "x" of the preview in Explorer
            PostMessage(w, WM_SYSCOMMAND, SC_CLOSE, 0);
            if (g_pv.cards[i].thumb) DeleteObject(g_pv.cards[i].thumb);
            g_pv.cards.erase(g_pv.cards.begin() + i);
            g_pv.hot = -1;
            if (g_pv.cards.empty()) { PreviewHide(); return 0; }
            RECT r; GetWindowRect(h, &r);
            RECT btn = { (r.left + r.right) / 2, r.bottom, (r.left + r.right) / 2, r.bottom };
            if (g_pv.ownerId && SendMessage(g_pv.toolbar, TB_GETRECT, g_pv.ownerId, (LPARAM)&btn))
                MapWindowPoints(g_pv.toolbar, NULL, (POINT *)&btn, 2);
            PreviewLayout(btn, !g_pv.list);
            return 0;
        }
        PreviewHide();
        ActivateWindowNow(w);
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        PreviewPaint(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    }
    return DefWindowProc(h, msg, wp, lp);
}

// do n thumbnails fit in one row on the monitor of the button? (the same test as in PreviewLayout)
bool PreviewThumbsFit(const RECT &btn, int n)
{
    MONITORINFO mi = { sizeof(mi) };
    if (!GetMonitorInfo(MonitorFromRect(&btn, MONITOR_DEFAULTTONEAREST), &mi))
        return true;
    int cw, ch, pad, title, tmw, tmh;
    g_pv.list = false;
    PreviewMetrics(&cw, &ch, &pad, &title, &tmw, &tmh);
    return n * (cw + pad) + pad <= (mi.rcWork.right - mi.rcWork.left) - 2 * pad;
}

void PreviewShow(HWND toolbar, int ownerId, const RECT &btn, const std::vector<HWND> &wins, bool thumbs, bool sticky)
{
    if (!g_pv.hwnd) {
        WNDCLASSEX wc = { sizeof(wc) };
        wc.style = CS_DROPSHADOW;
        wc.lpfnWndProc = PreviewProc;
        wc.hInstance = g_Globals._hInstance;
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.lpszClassName = PV_CLASS;
        RegisterClassEx(&wc);
        g_pv.hwnd = CreateWindowEx(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, PV_CLASS, TEXT(""), WS_POPUP,
                                   0, 0, 10, 10, NULL, NULL, g_Globals._hInstance, NULL);
        g_pv.font = CreateFont(-DPI_SY(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                               CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, TEXT("Segoe UI"));
    }
    if (!g_pv.hwnd)
        return;
    PreviewClear();
    g_pv.toolbar = toolbar;
    g_pv.ownerId = ownerId;
    g_pv.sticky = sticky;
    g_pv.miss = 0;
    int cw, ch, pad, title, tmw, tmh;
    if (thumbs && !PreviewThumbsFit(btn, (int)wins.size()))
        thumbs = false;     // shown as a list: no pictures of the windows needed
    g_pv.list = !thumbs;
    PreviewMetrics(&cw, &ch, &pad, &title, &tmw, &tmh);
    for (size_t i = 0; i < wins.size(); i++) {
        PreviewCard c;
        ZeroMemory(&c.rc, sizeof(c.rc));
        c.hwnd = wins[i];
        c.tw = c.th = 0;
        c.thumb = thumbs ? PreviewCapture(wins[i], tmw, tmh, &c.tw, &c.th) : 0;
        c.icon = get_window_icon_small(wins[i]);
        TCHAR t[256] = TEXT("");
        GetWindowText(wins[i], t, 256);
        c.title = t;
        g_pv.cards.push_back(c);
    }
    PreviewLayout(btn, thumbs);
}
} // namespace

TaskBarMap::~TaskBarMap()
{
    while (!empty()) {
        iterator it = begin();
        DeleteBitmap(it->second._hbmp);
        if (it->second._hicon)
            DestroyIcon(it->second._hicon);
        erase(it);
    }
}


TaskBar::TaskBar(HWND hwnd)
    :  super(hwnd),
       WM_SHELLHOOK(RegisterWindowMessage(WINMSG_SHELLHOOK))
{
    _last_btn_width = 0;
    _last_btn_count = 0;

    _mmMetrics_org.cbSize = sizeof(MINIMIZEDMETRICS);

    SystemParametersInfo(SPI_GETMINIMIZEDMETRICS, sizeof(_mmMetrics_org), &_mmMetrics_org, 0);

    // configure the window manager to hide windows when they are minimized
    // This is neccessary to enable shell hook messages.
    if (!(_mmMetrics_org.iArrange & ARW_HIDE)) {
        MINIMIZEDMETRICS _mmMetrics_new = _mmMetrics_org;

        _mmMetrics_new.iArrange |= ARW_HIDE;

        SystemParametersInfo(SPI_SETMINIMIZEDMETRICS, sizeof(_mmMetrics_new), &_mmMetrics_new, 0);
    }
}

TaskBar::~TaskBar()
{
    PreviewHide();
    if (_htoolbar) {
        RevokeDragDrop(_htoolbar);
        RemoveWindowSubclass(_htoolbar, ToolbarSubclass, 1);
    }

    if (g_RegisterShellHook)
        (*g_RegisterShellHook)(_hwnd, RSH_UNREGISTER);

    if (g_DeregisterShellHookWindow)
        (*g_DeregisterShellHookWindow)(_hwnd);
    else
        KillTimer(_hwnd, 0);

    if (g_SetTaskmanWindow)
        (*g_SetTaskmanWindow)(0);

    SystemParametersInfo(SPI_SETMINIMIZEDMETRICS, sizeof(_mmMetrics_org), &_mmMetrics_org, 0);
}

HWND TaskBar::Create(HWND hwndParent)
{
    ClientRect clnt(hwndParent);

    int taskbar_pos = 80;   // This start position will be adjusted in DesktopBar::Resize().
    static BtnWindowClass wcTaskBar(CLASSNAME_TASKBAR);
    wcTaskBar.hbrBackground = TASKBAR_BRUSH();
    return Window::Create(WINDOW_CREATOR(TaskBar), 0,
                          wcTaskBar, TITLE_TASKBAR,
                          WS_CHILD | WS_VISIBLE | CCS_TOP | CCS_NODIVIDER | CCS_NORESIZE,
                          taskbar_pos, clnt.top + 1, clnt.right - taskbar_pos - (NOTIFYAREA_WIDTH_DEF + 1), clnt.bottom - 2, hwndParent);
}

LRESULT TaskBar::Init(LPCREATESTRUCT pcs)
{
    if (super::Init(pcs))
        return 1;

    /* FIXME: There's an internal padding for non-flat toolbar. Get rid of it somehow. */
    DWORD ws = WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN | CCS_TOP |
               CCS_NODIVIDER | TBSTYLE_LIST | TBSTYLE_TOOLTIPS | TBSTYLE_WRAPABLE | TBSTYLE_FLAT;

    _htoolbar = CreateToolbarEx(_hwnd, ws /* |TBSTYLE_AUTOSIZE */, IDW_TASKTOOLBAR, 0, 0, 0, NULL,
                                0, 0, 0, TASKBAR_ICON_SIZE, TASKBAR_ICON_SIZE, sizeof(TBBUTTON));

    SendMessage(_htoolbar, TB_SETBUTTONWIDTH, 0, MAKELONG(TASKBUTTONWIDTH_MAX, TASKBUTTONWIDTH_MAX));
    //RECT rc;
    //GetWindowRect(_htoolbar, &rc);
    //MoveWindow(_htoolbar, rc.left, rc.top, rc.right - rc.left, 48, TRUE);
    //SendMessage(_htoolbar, TB_SETEXTENDEDSTYLE, 0, TBSTYLE_EX_MIXEDBUTTONS);
    //SendMessage(_htoolbar, TB_SETDRAWTEXTFLAGS, DT_CENTER|DT_VCENTER, DT_CENTER|DT_VCENTER);
    //SetWindowFont(_htoolbar, GetStockFont(DEFAULT_GUI_FONT), FALSE);
    //SendMessage(_htoolbar, TB_SETPADDING, 0, MAKELPARAM(8,8));

    // set metrics for the Taskbar toolbar to enable button spacing
    TBMETRICS metrics;

    metrics.cbSize = sizeof(TBMETRICS);
    metrics.dwMask = TBMF_BARPAD | TBMF_BUTTONSPACING;
    metrics.cxBarPad = 0;
    metrics.cyBarPad = JCFG_TB(2, "padding-top").ToInt();
    metrics.cxButtonSpacing = W11_Enabled() ? 0 : 3;
    metrics.cyButtonSpacing = 0;

    SendMessage(_htoolbar, TB_SETMETRICS, 0, (LPARAM)&metrics);

    if (W11_Enabled()) {
        // icon-only buttons: the window title is not drawn, the toolbar shows it as the tooltip
        SendMessage(_htoolbar, TB_SETEXTENDEDSTYLE, 0, TBSTYLE_EX_MIXEDBUTTONS);
        _last_btn_width = W11_TaskButtonWidth();
        W11_SetButtonMetrics(_last_btn_width, pcs->cy);
    }

    _next_id = IDC_FIRST_APP;

    // "x" in the corner of the hovered task button closes that window (idea from PExplorer/WinXShell 0e27747, which
    // used the toolbar's drop-down arrow; here drawn on the button so it also fits the icon-only win11 buttons)
    _task_close_button = JCFG2_DEF("JS_TASKBAR", "task_close_button", false).ToBool() != FALSE;

    // Explorer: one button per program (a click on it lists its windows), previews when a button is hovered, middle
    // click opens a new window of the program, a drag resting on a button brings its window to the front
    _group_buttons = JCFG2_DEF("JS_TASKBAR", "group_buttons", true).ToBool() != FALSE;
    _previews = JCFG2_DEF("JS_TASKBAR", "previews", true).ToBool() != FALSE;
    SetWindowSubclass(_htoolbar, ToolbarSubclass, 1, (DWORD_PTR)this);
    SimpleDropTarget::Register(_htoolbar, this, DragOverCb, DragLeaveCb, DropCb);
    if (_previews) {    // the preview shows the title: no tooltip on top of it
        HWND tt = (HWND)SendMessage(_htoolbar, TB_GETTOOLTIPS, 0, 0);
        if (tt) SendMessage(tt, TTM_ACTIVATE, FALSE, 0);
    }

    // register the taskbar window as task manager window to make the following call to RegisterShellHookWindow working
    if (g_SetTaskmanWindow)
        (*g_SetTaskmanWindow)(_hwnd);

    if (g_RegisterShellHookWindow) {
        LOG(TEXT("Using shell hooks for notification of shell events."));

        (*g_RegisterShellHookWindow)(_hwnd);
    } else {
        LOG(TEXT("Shell hooks not available."));

        SetTimer(_hwnd, 0, 200, NULL);
    }

    if (g_RegisterShellHook)
    {
        OSVERSIONINFO osInfo;
        osInfo.dwOSVersionInfoSize = sizeof(OSVERSIONINFO);
        GetVersionEx(&osInfo);

        (*g_RegisterShellHook)(NULL, RSH_REGISTER);

        if (osInfo.dwPlatformId == VER_PLATFORM_WIN32_WINDOWS)
            (*g_RegisterShellHook)(_hwnd, RSH_PROGMAN);
        else
            (*g_RegisterShellHook)(_hwnd, RSH_TASKMGR);
    }
    Refresh();

    return 0;
}

LRESULT TaskBar::WndProc(UINT nmsg, WPARAM wparam, LPARAM lparam)
{
    switch (nmsg) {
    case WM_SIZE:
        if (W11_Enabled() && HIWORD(lparam))
            W11_SetButtonMetrics(_last_btn_width ? _last_btn_width : W11_TaskButtonWidth(), HIWORD(lparam));
        SendMessage(_htoolbar, WM_SIZE, 0, 0);
        ResizeButtons();
        break;

    case WM_TIMER:
        if (wparam == TIMER_PV_HOVER) {
            KillTimer(_hwnd, TIMER_PV_HOVER);
            if (_hover_id && _previews)
                ShowPreview(_hover_id, false);
            return 0;
        }
        if (wparam == TIMER_PV_CHECK) {     // hide the preview once the mouse is neither on the buttons nor on it
            if (!PreviewVisible()) { KillTimer(_hwnd, TIMER_PV_CHECK); return 0; }
            POINT pt;
            RECT a, b;
            GetCursorPos(&pt);
            GetWindowRect(g_pv.hwnd, &a);
            GetWindowRect(_htoolbar, &b);
            if (PtInRect(&a, pt) || PtInRect(&b, pt)) g_pv.miss = 0;
            else if (++g_pv.miss >= (g_pv.sticky ? 4 : 2)) { PreviewHide(); KillTimer(_hwnd, TIMER_PV_CHECK); }
            return 0;
        }
        if (wparam == TIMER_DRAG) {
            KillTimer(_hwnd, TIMER_DRAG);
            TaskBarMap::iterator it = _map.find_id(_drag_id);
            if (_drag_id && it != _map.end()) {
                std::vector<HWND> wins;
                GroupWindows(it, wins);
                HWND pick = wins.empty() ? it->first : wins[0];
                for (HWND w = GetTopWindow(NULL); w && wins.size() > 1; w = GetWindow(w, GW_HWNDNEXT))   // the topmost of the group
                    if (std::find(wins.begin(), wins.end(), w) != wins.end()) { pick = w; break; }
                LOG(FmtString(TEXT("taskbar: drag rests on a button: %p to the front"), pick));
                ActivateWindowNow(pick);
                _last_foreground_wnd = pick;
            }
            return 0;
        }
        Refresh();
        return 0;

    case PM_GET_WIDTH:          // win11 + align center: the desktop bar sizes this window to the buttons
        return W11_WidthFor(VisibleButtons());

    case WM_CONTEXTMENU: {
        Point pt(lparam);
        ScreenToClient(_htoolbar, &pt);

        if ((HWND)wparam == _htoolbar && SendMessage(_htoolbar, TB_HITTEST, 0, (LPARAM)&pt) >= 0)
            break;  // avoid displaying context menu for application button _and_ desktop bar at the same time

        goto def;
    }

    case PM_GET_LAST_ACTIVE:
        return (LRESULT)(HWND)_last_foreground_wnd;

    case WM_SYSCOLORCHANGE:
        SendMessage(_htoolbar, WM_SYSCOLORCHANGE, 0, 0);
        break;

    default: def:
        if (nmsg == WM_SHELLHOOK) {
            switch (wparam) {
            case HSHELL_WINDOWCREATED:
            case HSHELL_WINDOWDESTROYED:
            case HSHELL_WINDOWACTIVATED:
            case HSHELL_REDRAW:
#ifdef HSHELL_FLASH
            case HSHELL_FLASH:
#endif
/*
already be handled by HSHELL_WINDOWCREATED
#ifdef HSHELL_RUDEAPPACTIVATED
            case HSHELL_RUDEAPPACTIVATED:
#endif
*/
                Refresh();
                break;
            }
        } else {
            return super::WndProc(nmsg, wparam, lparam);
        }
    }

    return 0;
}

int TaskBar::Command(int id, int code)
{
    TaskBarMap::iterator found = _map.find_id(id);

    if (found != _map.end()) {
        if (_task_close_button) {     // click released on the "x": close the window like its own close button
            RECT z;
            Point pt(GetMessagePos());
            ScreenToClient(_htoolbar, &pt);
            if (CloseZone(id, &z) && PtInRect(&z, pt)) {
                PostMessage(found->first, WM_SYSCOMMAND, SC_CLOSE, 0);
                return 0;
            }
        }
        KillTimer(_hwnd, TIMER_PV_HOVER);
        if (_group_buttons && found->second._groupCount > 1) {     // a group: its windows to choose from (Explorer)
            if (PreviewVisible() && g_pv.sticky && g_pv.ownerId == id) PreviewHide();
            else ShowPreview(id, true);
            return 0;
        }
        PreviewHide();
        ActivateApp(found);
        return 0;
    }

    return super::Command(id, code);
}

bool TaskBar::CloseZone(int id, RECT *zone) const
{
    RECT rc;
    // a group button stands for several windows: no "x" (it would close one of them, picked by chance); the windows
    // of the group have their own "x" in the preview
    if (_group_buttons) {
        TaskBarMap &m = const_cast<TaskBarMap &>(_map);
        TaskBarMap::iterator it = m.find_id(id);
        if (it != m.end() && it->second._groupCount > 1)
            return false;
    }
    if (!SendMessage(_htoolbar, TB_GETRECT, id, (LPARAM)&rc))
        return false;
    int s = DPI_SX(12), m = DPI_SX(3);
    if (rc.right - rc.left < 3 * s)     // too narrow (many windows): no "x"
        return false;
    SetRect(zone, rc.right - m - s, rc.top + DPI_SY(5), rc.right - m, rc.top + DPI_SY(5) + s);
    return true;
}

// the "x" of the hovered button (no separate highlight: the toolbar does not repaint while the mouse moves inside the
// same button, so it would lag behind)
void TaskBar::DrawCloseGlyph(HDC hdc, int id)
{
    RECT z;
    if (!CloseZone(id, &z))
        return;
    // dark rounded background: the "x" sits on the corner of the icon and was hard to see on it (VM 2026-11-28)
    W11_FillRound(hdc, z, DPI_SX(3), RGB(45, 45, 45));
    int in = DPI_SX(3);
    HPEN pen = CreatePen(PS_SOLID, max(1, DPI_SX(1)), TASKBAR_TEXTCOLOR());
    HGDIOBJ old = SelectObject(hdc, pen);
    MoveToEx(hdc, z.left + in, z.top + in, NULL);     LineTo(hdc, z.right - in, z.bottom - in);
    MoveToEx(hdc, z.right - in - 1, z.top + in, NULL); LineTo(hdc, z.left + in - 1, z.bottom - in);
    SelectObject(hdc, old);
    DeleteObject(pen);
}

int TaskBar::Notify(int id, NMHDR *pnmh)
{
    if (pnmh->hwndFrom == _htoolbar) {
        switch (pnmh->code) {
        case NM_RCLICK: {
            TBBUTTONINFO btninfo;
            TaskBarMap::iterator it;
            Point pt(GetMessagePos());
            ScreenToClient(_htoolbar, &pt);

            btninfo.cbSize = sizeof(TBBUTTONINFO);
            btninfo.dwMask = TBIF_BYINDEX | TBIF_COMMAND;

            int idx = (int)SendMessage(_htoolbar, TB_HITTEST, 0, (LPARAM)&pt);

            if (idx >= 0 &&
                SendMessage(_htoolbar, TB_GETBUTTONINFO, idx, (LPARAM)&btninfo) != -1 &&
                (it = _map.find_id(btninfo.idCommand)) != _map.end()) {
                //TaskBarEntry& entry = it->second;

                //ActivateApp(it, false, false);  // don't restore minimized windows on right button click

                static DynamicFct<DWORD(STDAPICALLTYPE *)(RESTRICTIONS)> pSHRestricted(TEXT("SHELL32"), "SHRestricted");
                if (pSHRestricted && !(*pSHRestricted)(REST_NOTRAYCONTEXTMENU))
                    ShowAppSystemMenu(it);
            }
            break;
        }
        case NM_CUSTOMDRAW: {
            LPNMTBCUSTOMDRAW lptbcd = (LPNMTBCUSTOMDRAW)pnmh;
            switch (lptbcd->nmcd.dwDrawStage) {
            case CDDS_PREPAINT:
                return CDRF_NOTIFYITEMDRAW;
            case CDDS_ITEMPREPAINT: {
                if (W11_Enabled())
                    return DrawW11Button(lptbcd);
                lptbcd->clrText = TASKBAR_TEXTCOLOR();
#define CDRF_USECDCOLORS 0x00800000
                // classic buttons: the "x" is drawn after the button
                return CDRF_USECDCOLORS | (_task_close_button && (lptbcd->nmcd.uItemState & CDIS_HOT) ? CDRF_NOTIFYPOSTPAINT : 0);
            }
            case CDDS_ITEMPOSTPAINT:
                DrawCloseGlyph(lptbcd->nmcd.hdc, (int)lptbcd->nmcd.dwItemSpec);
                return CDRF_DODEFAULT;
            default:
                return CDRF_DODEFAULT;
            }
        }
        default:
            return super::Notify(id, pnmh);
        }
    }
    return 0;
}


void TaskBar::ActivateApp(TaskBarMap::iterator it, bool can_minimize, bool can_restore)
{
    HWND hwnd = it->first;

    bool minimize_it = can_minimize && !IsIconic(hwnd) &&
                       (hwnd == GetForegroundWindow() || hwnd == _last_foreground_wnd);

    // switch to selected application window
    if (can_restore && !minimize_it)
        if (IsIconic(hwnd))
            PostMessage(hwnd, WM_SYSCOMMAND, SC_RESTORE, 0);

    // In case minimize_it is true, we _have_ to switch to the app before
    // posting SW_MINIMIZE to be compatible with some applications (e.g. "Sleipnir")
    SetForegroundWindow(hwnd);

    if (minimize_it) {
        PostMessage(hwnd, WM_SYSCOMMAND, SC_MINIMIZE, 0);
        _last_foreground_wnd = 0;
    } else
        _last_foreground_wnd = hwnd;

    Refresh();
}

#define ENABLESYSMENUITEM(m, item, cond) EnableMenuItem((m), (item), \
MF_BYCOMMAND | ((cond)?MF_ENABLED:MF_GRAYED))

void TaskBar::ShowAppSystemMenu(TaskBarMap::iterator it)
{
    HWND hTaskWindow = it->first;
    if (IsHungAppWindow(hTaskWindow))   // it could not carry out a command of the menu, and the taskbar would wait for it
        return;
    HMENU hmenu = GetSystemMenu(it->first, FALSE);

    if (hmenu) {
        POINT pt;
        GetCursorPos(&pt);

        WINDOWPLACEMENT wndpl;
        wndpl.length = sizeof(WINDOWPLACEMENT);
        GetWindowPlacement(hTaskWindow, &wndpl);
        UINT showCmd = wndpl.showCmd;
        // no AttachThreadInput: with a program that stops answering it would block the input of the taskbar too
        SetWindowPos(hTaskWindow, HWND_TOP, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);

        if (GetClassLongPtr(hTaskWindow, GCL_STYLE) & CS_NOCLOSE)
            DeleteMenu(hmenu, SC_CLOSE, MF_BYCOMMAND);

        ENABLESYSMENUITEM(hmenu, SC_RESTORE, showCmd != SW_SHOWNORMAL);
        ENABLESYSMENUITEM(hmenu, SC_MOVE, showCmd == SW_SHOWNORMAL);
        ENABLESYSMENUITEM(hmenu, SC_SIZE, showCmd == SW_SHOWNORMAL);
        ENABLESYSMENUITEM(hmenu, SC_MINIMIZE, showCmd != SW_SHOWMINIMIZED);
        ENABLESYSMENUITEM(hmenu, SC_MAXIMIZE, showCmd != SW_SHOWMAXIMIZED);

        DWORD_PTR res;
        SendMessageTimeout(hTaskWindow, WM_INITMENUPOPUP, (WPARAM)hmenu, MAKELPARAM(0, TRUE), SMTO_ABORTIFHUNG, 200, &res);
        SendMessageTimeout(hTaskWindow, WM_INITMENU, (WPARAM)hmenu, 0, SMTO_ABORTIFHUNG, 200, &res);

        int cmd = TrackPopupMenu(hmenu, TPM_RETURNCMD | TPM_RECURSE, pt.x, pt.y, 0, _hwnd, NULL);

        if (cmd) {
            //ActivateApp(it, false, false);  // reactivate window after the context menu has closed
            PostMessage(hTaskWindow, WM_SYSCOMMAND, cmd, 0);
        }
    }
}


// Icon messages of one window: runs on the thread of the taskbar, so a busy program costs 200 ms once, not up to four
// seconds: after the first timeout it is not asked again.
struct IconQuery {
    HWND hwnd;
    bool dead;

    IconQuery(HWND h) : hwnd(h), dead(IsHungAppWindow(h) != FALSE) {}

    void ask(HICON &hIcon, UINT msg, WPARAM wparam)
    {
        if (hIcon || dead)
            return;
        DWORD_PTR res = 0;
        if (SendMessageTimeout(hwnd, msg, wparam, 0, SMTO_ABORTIFHUNG, 200, &res))
            hIcon = (HICON)res;
        else
            dead = true;
    }
};

HICON get_window_icon_small(HWND hwnd)
{
    HICON hIcon = 0;
    IconQuery query(hwnd);

    query.ask(hIcon, WM_GETICON, ICON_SMALL2);
    query.ask(hIcon, WM_GETICON, ICON_SMALL);
    query.ask(hIcon, WM_GETICON, ICON_BIG);

    if (!hIcon)
        hIcon = (HICON)GetClassLongPtr(hwnd, GCL_HICONSM);

    if (!hIcon)
        hIcon = (HICON)GetClassLongPtr(hwnd, GCL_HICON);

    query.ask(hIcon, WM_QUERYDRAGICON, 0);

    return hIcon;
}

HICON get_window_icon_big(HWND hwnd, bool allow_from_class)
{
    HICON hIcon = 0;
    IconQuery query(hwnd);

    query.ask(hIcon, WM_GETICON, ICON_BIG);
    query.ask(hIcon, WM_GETICON, ICON_SMALL2);
    query.ask(hIcon, WM_GETICON, ICON_SMALL);

    if (allow_from_class) {
        if (!hIcon)
            hIcon = (HICON)GetClassLongPtr(hwnd, GCL_HICON);

        if (!hIcon)
            hIcon = (HICON)GetClassLongPtr(hwnd, GCL_HICONSM);
    }

    query.ask(hIcon, WM_QUERYDRAGICON, 0);

    return hIcon;
}


static int isTopWindow(HWND hwnd)
{
    if (GetParent(hwnd)) return 0;
    if (GetWindow(hwnd, GW_OWNER)) return 0;
    return 1;
}

// program of a window and its button group: the program file; for the shell itself and WinPE-ShellUI also the window
// class (their windows are different tools: folder windows, Network, Display...)
static void WindowProgram(HWND hwnd, String &exe, String &group)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    TCHAR path[MAX_PATH] = TEXT(""), low[MAX_PATH], cls[128] = TEXT("");
    DWORD n = MAX_PATH;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (p) {
        if (!QueryFullProcessImageName(p, 0, path, &n))
            path[0] = 0;
        CloseHandle(p);
    }
    exe = path;
    lstrcpyn(low, path, MAX_PATH);
    CharLower(low);
    GetClassName(hwnd, cls, 128);
    if (!low[0])
        _sntprintf_s(low, _countof(low), _TRUNCATE, TEXT("pid:%lu"), pid);
    group = low;
    if (pid == GetCurrentProcessId() || !lstrcmpi(PathFindFileName(low), TEXT("winpe-shellui.exe"))) {
        group += TEXT("|");
        group += cls;
    }
}

// fill task bar with buttons for enumerated top level windows
BOOL CALLBACK TaskBar::EnumWndProc(HWND hwnd, LPARAM lparam)
{
    TaskBar *pThis = (TaskBar *)lparam;

    DWORD style = GetWindowStyle(hwnd);
    DWORD ex_style = GetWindowExStyle(hwnd);

    if ((style & WS_VISIBLE) && !(ex_style & WS_EX_TOOLWINDOW) &&
        ((ex_style & WS_EX_APPWINDOW) | isTopWindow(hwnd))) {
        TCHAR title[BUFFER_LEN] = {0};
        TCHAR strbuffer[BUFFER_LEN] = {0};

        if (!GetWindowText(hwnd, title, BUFFER_LEN))
            title[0] = '\0';

        //do not show 'Windows Shell Experience Host' Window
        //TODO:check not only titlename but processname
        String str_title = title;
        if (str_title.find(TEXT("Windows Shell Experience ")) != String::npos) {
            return TRUE;
        }

        //do not show 'Windows 10's Metro Window
        if (!GetClassName(hwnd, strbuffer, BUFFER_LEN))
            strbuffer[0] = '\0';
        str_title = strbuffer;
        if (str_title.find(TEXT("ApplicationFrameWindow")) != String::npos ||
            str_title.find(TEXT("Windows.UI.Core.CoreWindow")) != String::npos) {
            return TRUE;
        }

        TaskBarMap::iterator found = pThis->_map.find(hwnd);
        int last_id = 0;

        if (found != pThis->_map.end()) {
            last_id = found->second._id;

            if (!last_id)
                found->second._id = pThis->_next_id++;
        } else {
            HBITMAP hbmp;
            HICON hIcon = get_window_icon_big(hwnd);
            BOOL delete_icon = FALSE;

            if (!hIcon) {
                hIcon = LoadIcon(0, IDI_APPLICATION);
                delete_icon = TRUE;
            }

            HICON hIconCopy = 0;
            if (hIcon) {
                hbmp = create_bitmap_from_icon(hIcon, TASKBAR_BRUSH(), WindowCanvas(pThis->_htoolbar), TASKBAR_ICON_SIZE);
                if (W11_Enabled())  // the bitmap has the bar color baked in: keep the icon to draw it transparently
                    hIconCopy = (HICON)CopyImage(hIcon, IMAGE_ICON, TASKBAR_ICON_SIZE, TASKBAR_ICON_SIZE, 0);
                if (delete_icon)
                    DestroyIcon(hIcon); // some icons can be freed, some not - so ignore any error return of DestroyIcon()
            } else
                hbmp = 0;

            TBADDBITMAP ab = {0, (UINT_PTR)hbmp};
            int bmp_idx = (int)SendMessage(pThis->_htoolbar, TB_ADDBITMAP, 1, (LPARAM)&ab);

            TaskBarEntry entry;

            entry._id = pThis->_next_id++;
            entry._hbmp = hbmp;
            entry._hicon = hIconCopy;
            entry._bmp_idx = bmp_idx;
            entry._title = title;
            WindowProgram(hwnd, entry._exe, entry._group);

            pThis->_map[hwnd] = entry;
            found = pThis->_map.find(hwnd);
        }

        TBBUTTON btn = { -2/*I_IMAGENONE*/, 0, TBSTATE_ENABLED/*|TBSTATE_ELLIPSES*/, BTNS_BUTTON, {0, 0}, 0, 0};
        TaskBarEntry &entry = found->second;

        ++entry._used;
        btn.idCommand = entry._id;

        HWND foreground = GetForegroundWindow();
        HWND foreground_owner = GetWindow(foreground, GW_OWNER);

        entry._active = hwnd == foreground || hwnd == foreground_owner;
        if (entry._active) {
            btn.fsState |= TBSTATE_PRESSED | TBSTATE_CHECKED;
            pThis->_last_foreground_wnd = hwnd;
        }

        if (!last_id) {
            // create new toolbar buttons for new windows
            if (title[0])
                btn.iString = (INT_PTR)title;

            btn.iBitmap = entry._bmp_idx;
            entry._btn_idx = (int)SendMessage(pThis->_htoolbar, TB_BUTTONCOUNT, 0, 0);

            SendMessage(pThis->_htoolbar, TB_INSERTBUTTON, entry._btn_idx, (LPARAM)&btn);

            pThis->ResizeButtons();
        } else {
            // refresh attributes of existing buttons (grouped: GroupButtons sets the state, hidden ones included)
            if (pThis->_group_buttons)
                btn.fsState = entry._fsState;
            else if (btn.fsState != entry._fsState)
                SendMessage(pThis->_htoolbar, TB_SETSTATE, entry._id, MAKELONG(btn.fsState, 0));

            if (entry._title != title) {
                TBBUTTONINFO info;

                info.cbSize = sizeof(TBBUTTONINFO);
                info.dwMask = TBIF_TEXT;
                info.pszText = title;

                SendMessage(pThis->_htoolbar, TB_SETBUTTONINFO, entry._id, (LPARAM)&info);

                entry._title = title;
            }
        }

        entry._fsState = btn.fsState;

#ifdef __REACTOS__  // now handled by activating the ARW_HIDE flag with SystemParametersInfo(SPI_SETMINIMIZEDMETRICS)
        // move minimized windows out of sight
        if (IsIconic(hwnd)) {
            RECT rect;

            GetWindowRect(hwnd, &rect);

            if (rect.bottom > 0)
                SetWindowPos(hwnd, 0, -32000, -32000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
#endif
    }

    return TRUE;
}

void TaskBar::Refresh()
{
    for (TaskBarMap::iterator it = _map.begin(); it != _map.end(); ++it)
        it->second._used = 0;

    EnumWindows(EnumWndProc, (LPARAM)this);
    //EnumDesktopWindows(GetThreadDesktop(GetCurrentThreadId()), EnumWndProc, (LPARAM)_htoolbar);

    set<int> btn_idx_to_delete;
    vector<HWND> wnd_to_delete;

    for (TaskBarMap::iterator it = _map.begin(); it != _map.end(); ++it) {
        TaskBarEntry &entry = it->second;

        if (!entry._used && entry._id) {
            // store button indexes to remove
            btn_idx_to_delete.insert(entry._btn_idx);
            wnd_to_delete.push_back(it->first);
            entry._id = 0;
        }
    }

    if (!btn_idx_to_delete.empty()) {
        // remove buttons from right to left
        for (set<int>::reverse_iterator it = btn_idx_to_delete.rbegin(); it != btn_idx_to_delete.rend(); ++it) {
            int idx = *it;

            if (!SendMessage(_htoolbar, TB_DELETEBUTTON, idx, 0))
                LOG(TEXT("taskbar: failed to delete a button"));    // no message box: it would run in every refresh

            for (TaskBarMap::iterator it2 = _map.begin(); it2 != _map.end(); ++it2) {
                TaskBarEntry &entry = it2->second;

                // adjust button indexes
                if (entry._btn_idx > idx) {
                    --entry._btn_idx;
#if 0
                    --entry._bmp_idx;

                    TBBUTTONINFO info;

                    info.cbSize = sizeof(TBBUTTONINFO);
                    info.dwMask = TBIF_IMAGE;
                    info.iImage = entry._bmp_idx;

                    if (!SendMessage(_htoolbar, TB_SETBUTTONINFO, entry._id, (LPARAM)&info))
                        MessageBoxW(NULL, L"failed to set button info", NULL, MB_OK);
#endif
                }
            }

        }

        // by window and not by bitmap: an entry without a bitmap was never removed
        for (vector<HWND>::iterator w = wnd_to_delete.begin(); w != wnd_to_delete.end(); ++w) {
            TaskBarMap::iterator it = _map.find(*w);
            if (it == _map.end())
                continue;
            if (it->second._hbmp)
                DeleteObject(it->second._hbmp);
            if (it->second._hicon)
                DestroyIcon(it->second._hicon);
            _map.erase(it);
        }

        ResizeButtons();
    }

    GroupButtons();
    if (PreviewVisible() && _map.find_id(g_pv.ownerId) == _map.end())
        PreviewHide();

    if (W11_Enabled()) {
        int count = VisibleButtons();
        if (count != _last_btn_count) {
            _last_btn_count = count;
            if (W11_Center())   // the centered group (Start + buttons) changes its width
                PostMessage(GetParent(_hwnd), PM_RESIZE_CHILDREN, 0, 0);
        }
        // TB_SETSTATE already repaints a button whose state changed; repaint all only when the foreground window changed
        // (Refresh can run on every shell hook event, or every 200 ms without shell hooks)
        HWND fg = GetForegroundWindow();
        if (fg != _w11_last_fg) {
            _w11_last_fg = fg;
            InvalidateRect(_htoolbar, NULL, FALSE);
        }
    }
}

TaskBarMap::iterator TaskBarMap::find_id(int id)
{
    for (iterator it = begin(); it != end(); ++it)
        if (it->second._id == id)
            return it;

    return end();
}

int TaskBar::W11_MaxWidth = 0;

// button width for n buttons: full width, narrower (down to the minimum) when the space the bar can give is short
static int W11_ButtonWidthFor(int buttons, int space)
{
    int w = W11_TaskButtonWidth();
    if (buttons > 0 && space > 0)
        w = min(w, max((int)TASKBUTTONWIDTH_MIN, space / buttons));
    return w;
}

int TaskBar::W11_WidthFor(int buttons)
{
    return buttons * W11_ButtonWidthFor(buttons, W11_MaxWidth);
}

// button size = image + padding (TB_SETBUTTONSIZE alone is overridden by the toolbar's own calculation): the padding
// makes the buttons as high as the bar, so the rounded background and the indicator use the whole height
void TaskBar::W11_SetButtonMetrics(int width, int height)
{
    int ics = TASKBAR_ICON_SIZE;
    height = max(height, ics);
    SendMessage(_htoolbar, TB_SETPADDING, 0, MAKELPARAM(max(0, width - ics), max(0, height - ics)));
    SendMessage(_htoolbar, TB_SETBUTTONWIDTH, 0, MAKELONG(width, width));
    SendMessage(_htoolbar, TB_SETBUTTONSIZE, 0, MAKELONG(width, height));
    SendMessage(_htoolbar, TB_AUTOSIZE, 0, 0);
}

// win11 style: square-ish icon buttons, rounded background (hover / pressed / active window) and a small pill under
// the icon: long and in the accent color for the active window, short and gray for the others
int TaskBar::DrawW11Button(LPNMTBCUSTOMDRAW cd)
{
    HDC hdc = cd->nmcd.hdc;
    RECT rc = cd->nmcd.rc;
    UINT st = cd->nmcd.uItemState;
    FillRect(hdc, &rc, TASKBAR_BRUSH());

    TaskBarMap::iterator it = _map.find_id((int)cd->nmcd.dwItemSpec);
    bool active = (st & CDIS_CHECKED) || (it != _map.end() && (it->second._fsState & TBSTATE_CHECKED));

    RECT bg = { rc.left + DPI_SX(2), rc.top + DPI_SY(4), rc.right - DPI_SX(2), rc.bottom - DPI_SY(4) };
    int radius = DPI_SX(4);
    if (st & CDIS_SELECTED)
        W11_FillRound(hdc, bg, radius, W11_Color(W11C_PRESSED));
    else if (st & CDIS_HOT)
        W11_FillRound(hdc, bg, radius, W11_Color(W11C_HOVER));
    else if (active)
        W11_FillRound(hdc, bg, radius, W11_Color(W11C_ACTIVE));

    int ics = TASKBAR_ICON_SIZE;
    int x = (rc.left + rc.right - ics) / 2, y = (rc.top + rc.bottom - ics) / 2 - DPI_SY(1);
    HICON hicon = (it != _map.end()) ? it->second._hicon : 0;
    if (hicon)
        DrawIconEx(hdc, x, y, hicon, ics, ics, 0, NULL, DI_NORMAL);
    else if (it != _map.end() && it->second._hbmp) {
        MemCanvas mem;
        BitmapSelection sel(mem, it->second._hbmp);
        BitBlt(hdc, x, y, ics, ics, mem, 0, 0, SRCCOPY);
    }

    int pw = active ? DPI_SX(16) : DPI_SX(6), ph = max(2, DPI_SY(3));
    int cx = (rc.left + rc.right) / 2;
    bool group = it != _map.end() && it->second._groupCount > 1;
    if (group) cx -= DPI_SX(3);     // several windows: a second, short pill beside the first
    RECT pill = { cx - pw / 2, bg.bottom - ph - DPI_SY(1), cx - pw / 2 + pw, bg.bottom - DPI_SY(1) };
    W11_FillRound(hdc, pill, ph / 2, W11_Color(active ? W11C_ACCENT : W11C_INDICATOR));
    if (group) {
        RECT p2 = { pill.right + DPI_SX(2), pill.top, pill.right + DPI_SX(2) + DPI_SX(4), pill.bottom };
        W11_FillRound(hdc, p2, ph / 2, W11_Color(W11C_INDICATOR));
    }

    if (_task_close_button && (st & CDIS_HOT))
        DrawCloseGlyph(hdc, (int)cd->nmcd.dwItemSpec);

    return CDRF_SKIPDEFAULT;
}

void TaskBar::ResizeButtons()
{
    if (W11_Enabled()) {
        int btns = VisibleButtons();
        // centered: this window is sized to the buttons, so its current width is the OLD size when a window opens
        // (the first button got the minimum width for a moment): use the space the desktop bar can give instead
        int space = W11_Center() ? W11_MaxWidth : ClientRect(_hwnd).right;
        int w = W11_ButtonWidthFor(btns, space);   // many windows: buttons get narrower
        if (w != _last_btn_width) {
            _last_btn_width = w;
            W11_SetButtonMetrics(w, ClientRect(_hwnd).bottom);
        }
        return;
    }

    int btns = VisibleButtons();

    if (btns > 0) {
        int bar_width = ClientRect(_hwnd).right;
        int btn_width = (bar_width / btns) - 3;

        if (btn_width < TASKBUTTONWIDTH_MIN)
            btn_width = TASKBUTTONWIDTH_MIN;
        else if (btn_width > TASKBUTTONWIDTH_MAX)
            btn_width = TASKBUTTONWIDTH_MAX;

        if (btn_width != _last_btn_width) {
            _last_btn_width = btn_width;

            SendMessage(_htoolbar, TB_SETBUTTONWIDTH, 0, MAKELONG(btn_width, btn_width));
            SendMessage(_htoolbar, TB_AUTOSIZE, 0, 0);
        }
    }
}

// ======================================================================================================================
// Explorer-like behaviour: grouped buttons, previews, middle click, drag hover
// ======================================================================================================================

int TaskBar::VisibleButtons() const
{
    int n = (int)SendMessage(_htoolbar, TB_BUTTONCOUNT, 0, 0), v = 0;
    for (int i = 0; i < n; i++) {
        TBBUTTON b;
        if (SendMessage(_htoolbar, TB_GETBUTTON, i, (LPARAM)&b) && !(b.fsState & TBSTATE_HIDDEN))
            v++;
    }
    return v;
}

// one visible button per group (the first one), the others hidden; the visible one is "active" when any window of the
// group is in the foreground
void TaskBar::GroupButtons()
{
    std::map<String, TaskBarEntry *> lead;
    std::map<String, int> count;
    std::map<String, bool> active;
    for (TaskBarMap::iterator it = _map.begin(); it != _map.end(); ++it) {
        TaskBarEntry &e = it->second;
        if (!e._id) continue;
        String g = _group_buttons ? e._group : FmtString(TEXT("%p"), it->first);
        TaskBarEntry *&l = lead[g];
        if (!l || e._btn_idx < l->_btn_idx) l = &e;
        count[g]++;
        if (e._active) active[g] = true;
    }
    bool changed = false;
    for (TaskBarMap::iterator it = _map.begin(); it != _map.end(); ++it) {
        TaskBarEntry &e = it->second;
        if (!e._id) continue;
        String g = _group_buttons ? e._group : FmtString(TEXT("%p"), it->first);
        bool leader = lead[g] == &e;
        BYTE st = TBSTATE_ENABLED;
        if (!leader) st |= TBSTATE_HIDDEN;
        else if (active[g]) st |= TBSTATE_PRESSED | TBSTATE_CHECKED;
        int cnt = leader ? count[g] : 0;
        if (cnt != e._groupCount) {
            e._groupCount = cnt;
            InvalidateRect(_htoolbar, NULL, FALSE);
        }
        if (st != e._fsState) {
            if ((st ^ e._fsState) & TBSTATE_HIDDEN) changed = true;
            SendMessage(_htoolbar, TB_SETSTATE, e._id, MAKELONG(st, 0));
            e._fsState = st;
        }
    }
    if (changed) {
        ResizeButtons();
        if (W11_Enabled() && W11_Center())
            PostMessage(GetParent(_hwnd), PM_RESIZE_CHILDREN, 0, 0);
    }
}

// the windows behind a button: the group, in button order
void TaskBar::GroupWindows(TaskBarMap::iterator it, std::vector<HWND> &wins)
{
    wins.clear();
    if (!_group_buttons || it->second._groupCount <= 1) {
        wins.push_back(it->first);
        return;
    }
    std::vector<std::pair<int, HWND> > v;
    for (TaskBarMap::iterator j = _map.begin(); j != _map.end(); ++j)
        if (j->second._id && j->second._group == it->second._group)
            v.push_back(std::make_pair(j->second._btn_idx, j->first));
    std::sort(v.begin(), v.end());
    for (size_t i = 0; i < v.size(); i++)
        wins.push_back(v[i].second);
}

void TaskBar::ShowPreview(int id, bool sticky)
{
    TaskBarMap::iterator it = _map.find_id(id);
    RECT btn;
    if (it == _map.end() || !SendMessage(_htoolbar, TB_GETRECT, id, (LPARAM)&btn))
        return;
    MapWindowPoints(_htoolbar, NULL, (POINT *)&btn, 2);
    std::vector<HWND> wins;
    GroupWindows(it, wins);
    PreviewShow(_htoolbar, id, btn, wins, _previews, sticky);
    SetTimer(_hwnd, TIMER_PV_CHECK, 200, NULL);
}

// middle click: a new window of the program (Explorer); folder windows of the shell: a new folder window
void TaskBar::NewInstance(TaskBarMap::iterator it)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(it->first, &pid);
    PreviewHide();
    if (pid == GetCurrentProcessId()) {
        TCHAR cls[64] = TEXT("");
        GetClassName(it->first, cls, 64);
        LOG(FmtString(TEXT("taskbar: middle click on a shell window (%s)"), cls));
        explorer_open_frame(SW_SHOWNORMAL);
        return;
    }
    if (it->second._exe.empty())
        return;     // unknown program
    // programs that make no sense without their arguments, or that must not start twice (installers, consoles, the
    // tools of WinPE-Shell with one window each); programs that are not in X: (the disks of the PC that is examined)
    // are not started by a click either
    static const TCHAR *const skip[] = {
        TEXT("WinPE-ShellUI.exe"), TEXT("rundll32.exe"), TEXT("mmc.exe"), TEXT("dllhost.exe"), TEXT("conhost.exe"),
        TEXT("setup.exe"), TEXT("setupprep.exe"), TEXT("msiexec.exe"), TEXT("wpeinit.exe"), TEXT("winpeshl.exe"),
        TEXT("WinPE-Shell.exe"), TEXT("explorer.exe"), TEXT("osk.exe"), TEXT("dism.exe"), TEXT("sysprep.exe"),
    };
    const TCHAR *exe = it->second._exe.c_str(), *name = PathFindFileName(exe);
    for (size_t i = 0; i < _countof(skip); i++)
        if (!lstrcmpi(name, skip[i])) {
            LOG(FmtString(TEXT("taskbar: middle click: %s is not started again"), name));
            return;
        }
    TCHAR sysdrv[4] = TEXT("X:"), wd[MAX_PATH];
    if (GetWindowsDirectory(wd, MAX_PATH) >= 2) { sysdrv[0] = wd[0]; }
    if (_tcsnicmp(exe, sysdrv, 2)) {
        LOG(FmtString(TEXT("taskbar: middle click: %s is not on the WinPE drive, not started"), exe));
        return;
    }
    HINSTANCE r = ShellExecute(_hwnd, NULL, it->second._exe.c_str(), NULL, NULL, SW_SHOWNORMAL);
    LOG(FmtString(TEXT("taskbar: middle click: new instance of %s -> %d"), it->second._exe.c_str(), (int)(INT_PTR)r));
}

static int TaskButtonAt(HWND toolbar, POINT client)
{
    int idx = (int)SendMessage(toolbar, TB_HITTEST, 0, (LPARAM)&client);
    TBBUTTON b;
    if (idx < 0 || !SendMessage(toolbar, TB_GETBUTTON, idx, (LPARAM)&b))
        return 0;
    return b.idCommand;
}

LRESULT CALLBACK TaskBar::ToolbarSubclass(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref)
{
    TaskBar *self = (TaskBar *)ref;
    switch (msg) {
    case WM_MOUSEMOVE: {
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        int id = TaskButtonAt(hwnd, pt);
        if (id != self->_hover_id) {
            self->_hover_id = id;
            KillTimer(self->_hwnd, TIMER_PV_HOVER);
            if (id && self->_previews) {
                if (PreviewVisible() && g_pv.ownerId != id)
                    self->ShowPreview(id, false);       // already open: follows the mouse at once, as in Explorer
                else if (!PreviewVisible())
                    SetTimer(self->_hwnd, TIMER_PV_HOVER, 500, NULL);
            }
        }
        TRACKMOUSEEVENT t = { sizeof(t), TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&t);
        break;
    }
    case WM_MOUSELEAVE:
        self->_hover_id = 0;
        KillTimer(self->_hwnd, TIMER_PV_HOVER);
        break;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
        KillTimer(self->_hwnd, TIMER_PV_HOVER);
        if (PreviewVisible() && !g_pv.sticky) PreviewHide();
        break;
    case WM_MBUTTONDOWN:
        return 0;
    case WM_MBUTTONUP: {
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        TaskBarMap::iterator it = self->_map.find_id(TaskButtonAt(hwnd, pt));
        if (it != self->_map.end())
            self->NewInstance(it);
        return 0;
    }
    case WM_DESTROY:
        RevokeDragDrop(hwnd);       // the drop target has a pointer to the task bar
        break;
    case WM_NCDESTROY:
        RemoveWindowSubclass(hwnd, ToolbarSubclass, 1);
        break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

// a drag over the task buttons: nothing can be dropped there, but resting on a button brings its window to the front,
// so the drag can go on into it (Explorer)
DWORD TaskBar::DragOverCb(void *ctx, IDataObject *, DWORD, POINTL pt, bool)
{
    TaskBar *self = (TaskBar *)ctx;
    POINT p = { pt.x, pt.y };
    ScreenToClient(self->_htoolbar, &p);
    int id = TaskButtonAt(self->_htoolbar, p);
    if (id != self->_drag_id) {
        self->_drag_id = id;
        KillTimer(self->_hwnd, TIMER_DRAG);
        if (id) SetTimer(self->_hwnd, TIMER_DRAG, 700, NULL);
    }
    return DROPEFFECT_NONE;
}

void TaskBar::DragLeaveCb(void *ctx)
{
    TaskBar *self = (TaskBar *)ctx;
    self->_drag_id = 0;
    KillTimer(self->_hwnd, TIMER_DRAG);
}

DWORD TaskBar::DropCb(void *ctx, IDataObject *, DWORD, POINTL)
{
    DragLeaveCb(ctx);
    return DROPEFFECT_NONE;
}
