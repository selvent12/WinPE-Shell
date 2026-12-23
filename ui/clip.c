/*
 * clip.c - background agent and clipboard history (Win+V), as in Windows 11. Own code, Win32/GDI.
 *
 *   WinPE-ShellUI.exe agent         started at boot (startup.ini), single instance:
 *                                   - hot keys Win+A (Quick settings) and Win+V (clipboard history);
 *                                   - records the clipboard (text and pictures, last 25 items, in memory only);
 *                                   - applies the settings kept on the boot stick (time zone, touchpad).
 *   WinPE-ShellUI.exe clipboard     shows the clipboard history (asks the agent; without an agent: a message)
 *
 * History window: at the mouse, items newest first (text: first lines; picture: thumbnail). Click or Enter = put the
 * item on the clipboard and paste it (Ctrl+V) into the window that had the focus; Delete or the "x" = remove the item;
 * "Clear all". Closes with Esc or when it loses the focus. Log: "agent: ...", "clipboard: ...".
 * Test hooks (WM_COMMAND to the agent window, class WinPE-Shell.Agent): 1 = show history, 2 = log the kind and size of
 * the items (never their text: the log is a plain file).
 */
#include "shellui.h"
#include <windowsx.h>
#include <wchar.h>
#include <stdio.h>
#include <stdlib.h>

#define AG_CLASS   L"WinPE-Shell.Agent"
#define AG_MUTEX   L"Local\\WinPE-Shell.Agent"
#define CH_CLASS   L"WinPE-Shell.ClipHistory"
#define MAXITEMS   25
#define MAXTEXT    (256 * 1024)          /* characters kept of one text item */
#define MAXPIC     (32 * 1024 * 1024)    /* bytes kept of one picture (DIB) */
#define MAXPICALL  (96 * 1024 * 1024)    /* all pictures together (X: is in RAM as well) */
enum { HK_QUICK = 1, HK_CLIP = 2 };

typedef struct {
    wchar_t *text;          /* CF_UNICODETEXT, or NULL */
    BYTE *dib; SIZE_T cbDib; /* CF_DIB (BITMAPINFO + bits), or NULL */
    HBITMAP thumb; int tw, th;
    RECT rc, close;         /* in the history window */
} ClipItem;

static struct {
    HWND agent, hist, target;   /* target: the window to paste into */
    ClipItem items[MAXITEMS];
    int n, hot, sel;
    BOOL hotClose;
    DWORD ownSeq;               /* clipboard sequence number of our own paste: not recorded */
    double s;
    HFONT font, smallf;
    int W, H, scroll, contentH;
    RECT clearAll;
} G;

static int GS(double v) { return (int)(v * G.s + 0.5); }

/* ---------------------------------------------------------------- history store */

/* the pixels of a CF_DIB, or NULL when the header does not describe a picture that fits in the data (any program can
   put anything on the clipboard: never trust it) */
static const BYTE *DibBits(const BYTE *dib, SIZE_T cb)
{
    const BITMAPINFOHEADER *h = (const BITMAPINFOHEADER *)dib;
    ULONGLONG off, stride, hh, colors;
    if (!dib || cb < sizeof(BITMAPINFOHEADER)) return NULL;
    if (h->biSize != sizeof(BITMAPINFOHEADER) && h->biSize != sizeof(BITMAPV4HEADER) && h->biSize != sizeof(BITMAPV5HEADER)) return NULL;
    if (h->biSize > cb || h->biPlanes != 1 || h->biWidth <= 0 || h->biWidth > 32768 || h->biHeight == 0) return NULL;
    hh = h->biHeight < 0 ? (ULONGLONG)(-(LONGLONG)h->biHeight) : (ULONGLONG)h->biHeight;
    if (hh > 32768) return NULL;
    switch (h->biBitCount) { case 1: case 4: case 8: case 16: case 24: case 32: break; default: return NULL; }
    if (h->biCompression != BI_RGB && h->biCompression != BI_BITFIELDS) return NULL;
    if (h->biCompression == BI_BITFIELDS && h->biBitCount != 16 && h->biBitCount != 32) return NULL;
    if (h->biSize == sizeof(BITMAPV5HEADER)) {      /* colour profile: never one in another file, never outside the data */
        const BITMAPV5HEADER *v5 = (const BITMAPV5HEADER *)dib;
        if (v5->bV5CSType == PROFILE_LINKED) return NULL;
        if (v5->bV5CSType == PROFILE_EMBEDDED && (ULONGLONG)v5->bV5ProfileData + v5->bV5ProfileSize > cb) return NULL;
    }
    if (h->biClrUsed > 256) return NULL;
    colors = h->biClrUsed ? h->biClrUsed : (h->biBitCount <= 8 ? (1u << h->biBitCount) : 0);
    off = h->biSize + colors * sizeof(RGBQUAD) + (h->biCompression == BI_BITFIELDS && h->biSize == sizeof(BITMAPINFOHEADER) ? 12 : 0);
    stride = (((ULONGLONG)h->biWidth * h->biBitCount + 31) / 32) * 4;
    if (off + stride * hh > cb) return NULL;
    return dib + off;
}

/* programs (password managers ...) mark secrets: not kept, as in Windows */
static BOOL ClipboardPrivate(void)
{
    static UINT excl, hist, ignore;
    if (!ignore) ignore = RegisterClipboardFormatW(L"Clipboard Viewer Ignore");     /* KeePass and older programs */
    if (ignore && IsClipboardFormatAvailable(ignore)) return TRUE;
    if (!excl) excl = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    if (!hist) hist = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
    if (excl && IsClipboardFormatAvailable(excl)) return TRUE;
    if (hist && IsClipboardFormatAvailable(hist)) {
        HANDLE h = GetClipboardData(hist);
        SIZE_T cb = h ? GlobalSize(h) : 0;
        const BYTE *v = cb ? (const BYTE *)GlobalLock(h) : NULL;
        BOOL yes = FALSE;       /* present but not readable: private */
        if (v) {
            SIZE_T i;
            for (i = 0; i < cb && i < sizeof(DWORD); i++) if (v[i]) yes = TRUE;
            GlobalUnlock(h);
        }
        if (!yes) return TRUE;
    }
    return FALSE;
}

static void FreeItem(ClipItem *it)
{
    free(it->text);
    free(it->dib);
    if (it->thumb) DeleteObject(it->thumb);
    ZeroMemory(it, sizeof(*it));
}

static void RemoveItem(int i)
{
    if (i < 0 || i >= G.n) return;
    FreeItem(&G.items[i]);
    memmove(&G.items[i], &G.items[i + 1], (G.n - i - 1) * sizeof(ClipItem));
    G.n--;
    ZeroMemory(&G.items[G.n], sizeof(ClipItem));
}

static BOOL SameItem(const ClipItem *a, const ClipItem *b)
{
    if (a->text && b->text) return !wcscmp(a->text, b->text);
    if (a->dib && b->dib) return a->cbDib == b->cbDib && !memcmp(a->dib, b->dib, a->cbDib);
    return FALSE;
}

static void AddItem(ClipItem *it)
{
    int i;
    for (i = 0; i < G.n; i++) if (SameItem(&G.items[i], it)) { RemoveItem(i); break; }   /* copied again: to the top */
    if (G.n == MAXITEMS) RemoveItem(MAXITEMS - 1);
    memmove(&G.items[1], &G.items[0], G.n * sizeof(ClipItem));
    G.items[0] = *it;
    G.n++;
    {   /* pictures together at most MAXPICALL: the oldest ones go */
        SIZE_T all = 0;
        for (i = 0; i < G.n; i++) all += G.items[i].cbDib;
        for (i = G.n - 1; i > 0 && all > MAXPICALL; i--) if (G.items[i].dib) { all -= G.items[i].cbDib; RemoveItem(i); }
    }
}

static void HistChanged(void);

static void Record(void)
{
    ClipItem it;
    ZeroMemory(&it, sizeof(it));
    if (G.ownSeq && GetClipboardSequenceNumber() == G.ownSeq) return;      /* our own paste from the history */
    if (!OpenClipboard(G.agent)) return;
    if (ClipboardPrivate()) { CloseClipboard(); Log(L"clipboard: item marked private, not kept"); return; }
    if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        HANDLE h = GetClipboardData(CF_UNICODETEXT);
        const wchar_t *p = h ? (const wchar_t *)GlobalLock(h) : NULL;
        if (p) {
            size_t n = wcsnlen(p, min(GlobalSize(h) / sizeof(wchar_t), (SIZE_T)MAXTEXT));   /* the end mark may be missing */
            if (n) {
                it.text = (wchar_t *)malloc((n + 1) * sizeof(wchar_t));
                if (it.text) { wmemcpy(it.text, p, n); it.text[n] = 0; }
            }
            GlobalUnlock(h);
        }
    } else if (IsClipboardFormatAvailable(CF_DIB)) {
        HANDLE h = GetClipboardData(CF_DIB);
        const BYTE *p = h ? (const BYTE *)GlobalLock(h) : NULL;
        SIZE_T cb = h ? GlobalSize(h) : 0;
        if (p && cb > sizeof(BITMAPINFOHEADER) && cb <= MAXPIC && DibBits(p, cb)) {
            it.dib = (BYTE *)malloc(cb);
            if (it.dib) { memcpy(it.dib, p, cb); it.cbDib = cb; }
        }
        if (p) GlobalUnlock(h);
    }
    CloseClipboard();
    if (it.text || it.dib) {
        AddItem(&it);
        Log(L"clipboard: recorded %s (%d items)", it.text ? L"text" : L"picture", G.n);
        HistChanged();
    }
}

/* the item back on the clipboard (not recorded again) */
static BOOL PutOnClipboard(const ClipItem *it)
{
    HGLOBAL g = NULL;
    void *p = NULL;
    UINT fmt = 0;
    if (it->text) {
        size_t cb = (wcslen(it->text) + 1) * sizeof(wchar_t);
        g = GlobalAlloc(GMEM_MOVEABLE, cb);
        p = g ? GlobalLock(g) : NULL;
        if (p) { memcpy(p, it->text, cb); GlobalUnlock(g); }
        fmt = CF_UNICODETEXT;
    } else if (it->dib) {
        g = GlobalAlloc(GMEM_MOVEABLE, it->cbDib);
        p = g ? GlobalLock(g) : NULL;
        if (p) { memcpy(p, it->dib, it->cbDib); GlobalUnlock(g); }
        fmt = CF_DIB;
    }
    if (!p || !OpenClipboard(G.agent)) { if (g) GlobalFree(g); return FALSE; }
    EmptyClipboard();
    if (!SetClipboardData(fmt, g)) { GlobalFree(g); CloseClipboard(); return FALSE; }
    CloseClipboard();
    G.ownSeq = GetClipboardSequenceNumber();
    return TRUE;
}

/* ---------------------------------------------------------------- history window */

static HBITMAP Thumb(const ClipItem *it, int maxw, int maxh, int *tw, int *th)
{
    const BITMAPINFO *bi = (const BITMAPINFO *)it->dib;
    const BITMAPINFOHEADER *h = &bi->bmiHeader;
    const BYTE *bits = DibBits(it->dib, it->cbDib);
    int w, hh;
    double s;
    HDC sdc, dc;
    HBITMAP b;
    HGDIOBJ o;
    if (!bits) return NULL;
    w = h->biWidth; hh = h->biHeight < 0 ? -h->biHeight : h->biHeight;
    s = min((double)maxw / w, (double)maxh / hh);
    if (s > 1) s = 1;
    *tw = max(1, (int)(w * s)); *th = max(1, (int)(hh * s));
    sdc = GetDC(NULL);
    dc = CreateCompatibleDC(sdc);
    b = CreateCompatibleBitmap(sdc, *tw, *th);
    o = SelectObject(dc, b);
    SetStretchBltMode(dc, HALFTONE);
    SetBrushOrgEx(dc, 0, 0, NULL);
    StretchDIBits(dc, 0, 0, *tw, *th, 0, 0, w, hh, bits, bi, DIB_RGB_COLORS, SRCCOPY);
    SelectObject(dc, o);
    DeleteDC(dc);
    ReleaseDC(NULL, sdc);
    return b;
}

static void HistLayout(void)
{
    int pad = GS(12), y = GS(48) - G.scroll, i, w = G.W - 2 * pad;
    for (i = 0; i < G.n; i++) {
        ClipItem *it = &G.items[i];
        int h = GS(64);
        if (it->dib) {
            if (!it->thumb) it->thumb = Thumb(it, w - GS(24), GS(110), &it->tw, &it->th);
            h = max(GS(64), it->th + GS(20));
        }
        SetRect(&it->rc, pad, y, pad + w, y + h);
        SetRect(&it->close, it->rc.right - GS(32), it->rc.top + GS(6), it->rc.right - GS(6), it->rc.top + GS(32));
        y += h + GS(8);
    }
    G.contentH = y + G.scroll + GS(4);
    SetRect(&G.clearAll, G.W - GS(100), GS(10), G.W - GS(12), GS(38));
}

/* items added or removed: positions, selection and scroll position stay inside the list */
static void HistChanged(void)
{
    RECT cr;
    if (!G.hist) return;
    GetClientRect(G.hist, &cr);
    HistLayout();
    G.scroll = max(0, min(G.scroll, G.contentH - cr.bottom));
    G.sel = max(0, min(G.sel, G.n - 1));
    if (G.hot >= G.n) G.hot = -1;
    HistLayout();
    InvalidateRect(G.hist, NULL, FALSE);
}

static void HistPaint(HDC wdc)
{
    RECT cr, r;
    HDC dc;
    HBITMAP bmp;
    HGDIOBJ ob, of;
    int i;
    GetClientRect(G.hist, &cr);
    dc = CreateCompatibleDC(wdc);
    bmp = CreateCompatibleBitmap(wdc, cr.right, cr.bottom);
    ob = SelectObject(dc, bmp);
    { HBRUSH b = CreateSolidBrush(RGB(36, 36, 36)); FillRect(dc, &cr, b); DeleteObject(b); }
    SetBkMode(dc, TRANSPARENT);
    of = SelectObject(dc, G.font);
    HistLayout();
    for (i = 0; i < G.n; i++) {
        ClipItem *it = &G.items[i];
        BOOL hot = G.hot == i, sel = G.sel == i;
        if (it->rc.bottom < GS(44) || it->rc.top > cr.bottom) continue;
        UiFillRound(dc, &it->rc, GS(6), hot ? RGB(66, 66, 66) : RGB(52, 52, 52));
        if (sel) {
            HPEN p = CreatePen(PS_SOLID, max(1, GS(2)), RGB(76, 194, 255));
            HGDIOBJ op = SelectObject(dc, p), obr = SelectObject(dc, GetStockObject(NULL_BRUSH));
            RoundRect(dc, it->rc.left, it->rc.top, it->rc.right, it->rc.bottom, GS(12), GS(12));
            SelectObject(dc, op); SelectObject(dc, obr); DeleteObject(p);
        }
        r = it->rc; InflateRect(&r, -GS(12), -GS(8)); r.right -= GS(28);
        if (it->text) {
            SetTextColor(dc, RGB(240, 240, 240));
            DrawTextW(dc, it->text, (int)wcsnlen(it->text, 512), &r, DT_WORDBREAK | DT_END_ELLIPSIS | DT_NOPREFIX | DT_EDITCONTROL);
        } else if (it->thumb) {
            HDC t = CreateCompatibleDC(dc);
            HGDIOBJ ot = SelectObject(t, it->thumb);
            BitBlt(dc, r.left, (it->rc.top + it->rc.bottom - it->th) / 2, it->tw, it->th, t, 0, 0, SRCCOPY);
            SelectObject(t, ot); DeleteDC(t);
        }
        if (hot) {
            RECT z = it->close;
            HPEN p = CreatePen(PS_SOLID, max(1, GS(1.4)), RGB(240, 240, 240));
            HGDIOBJ op;
            int in = GS(8);
            if (G.hotClose) UiFillRound(dc, &z, GS(4), RGB(90, 90, 90));
            op = SelectObject(dc, p);
            MoveToEx(dc, z.left + in, z.top + in, NULL); LineTo(dc, z.right - in, z.bottom - in);
            MoveToEx(dc, z.right - in - 1, z.top + in, NULL); LineTo(dc, z.left + in - 1, z.bottom - in);
            SelectObject(dc, op); DeleteObject(p);
        }
    }
    {   /* header over the scrolled items */
        RECT hd = { 0, 0, cr.right, GS(46) };
        HBRUSH b = CreateSolidBrush(RGB(36, 36, 36));
        FillRect(dc, &hd, b); DeleteObject(b);
        r = hd; r.left = GS(16);
        SetTextColor(dc, RGB(240, 240, 240));
        SelectObject(dc, G.font);
        DrawTextW(dc, L"Clipboard", -1, &r, DT_SINGLELINE | DT_VCENTER);
        if (G.n) {
            if (G.hot == -2) UiFillRound(dc, &G.clearAll, GS(4), RGB(62, 62, 62));
            SelectObject(dc, G.smallf);
            DrawTextW(dc, L"Clear all", -1, &G.clearAll, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
        }
    }
    if (!G.n) {
        r = cr; r.top = GS(60); InflateRect(&r, -GS(20), 0);
        SetTextColor(dc, RGB(170, 170, 170));
        SelectObject(dc, G.smallf);
        DrawTextW(dc, L"Nothing here yet.\n\nCopy text or a picture (Ctrl+C): it appears here. Press Win+V to paste an earlier item.", -1, &r, DT_WORDBREAK | DT_CENTER);
    }
    SelectObject(dc, of);
    BitBlt(wdc, 0, 0, cr.right, cr.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, ob);
    DeleteObject(bmp);
    DeleteDC(dc);
}

static int HistHit(POINT p, BOOL *close)
{
    int i;
    *close = FALSE;
    if (G.n && PtInRect(&G.clearAll, p)) return -2;
    if (p.y < GS(46)) return -1;
    for (i = 0; i < G.n; i++) if (PtInRect(&G.items[i].rc, p)) { *close = PtInRect(&G.items[i].close, p); return i; }
    return -1;
}

static void HistClose(void) { if (G.hist) DestroyWindow(G.hist); }

/* paste: the item on the clipboard, the focus back to the window it was opened from, Ctrl+V */
static void Paste(int i)
{
    HWND t = G.target;
    INPUT in[4];
    if (i < 0 || i >= G.n) return;
    if (!PutOnClipboard(&G.items[i])) { Log(L"clipboard: could not put item %d on the clipboard", i); return; }
    {   /* to the top, as in Windows */
        ClipItem it = G.items[i];
        memmove(&G.items[1], &G.items[0], i * sizeof(ClipItem));
        G.items[0] = it;
    }
    HistClose();
    if (!t || !IsWindow(t)) return;
    ForceForeground(t);
    Sleep(80);
    ZeroMemory(in, sizeof(in));
    in[0].type = in[1].type = in[2].type = in[3].type = INPUT_KEYBOARD;
    in[0].ki.wVk = VK_CONTROL; in[1].ki.wVk = 'V';
    in[2].ki.wVk = 'V'; in[2].ki.dwFlags = KEYEVENTF_KEYUP;
    in[3].ki.wVk = VK_CONTROL; in[3].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(4, in, sizeof(INPUT));
    Log(L"clipboard: pasted item %d into %p", i, (void *)t);
}

static void EnsureVisible(int i)
{
    RECT cr;
    if (i < 0 || i >= G.n) return;
    GetClientRect(G.hist, &cr);
    HistLayout();
    if (G.items[i].rc.top < GS(48)) G.scroll -= GS(48) - G.items[i].rc.top;
    else if (G.items[i].rc.bottom > cr.bottom - GS(8)) G.scroll += G.items[i].rc.bottom - (cr.bottom - GS(8));
    if (G.scroll < 0) G.scroll = 0;
}

static LRESULT CALLBACK HistProc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); HistPaint(dc); EndPaint(h, &ps); return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_MOUSEMOVE: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        BOOL cl;
        int i = HistHit(p, &cl);
        if (i != G.hot || cl != G.hotClose) {
            TRACKMOUSEEVENT t = { sizeof(t), TME_LEAVE, h, 0 };
            G.hot = i; G.hotClose = cl;
            TrackMouseEvent(&t);
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE: G.hot = -1; InvalidateRect(h, NULL, FALSE); return 0;
    case WM_LBUTTONUP: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        BOOL cl;
        int i = HistHit(p, &cl);
        if (i == -2) { while (G.n) RemoveItem(0); HistChanged(); Log(L"clipboard: cleared"); }
        else if (i >= 0 && cl) { RemoveItem(i); HistChanged(); }
        else if (i >= 0) Paste(i);
        return 0;
    }
    case WM_MOUSEWHEEL: {
        RECT cr;
        GetClientRect(h, &cr);
        G.scroll -= GET_WHEEL_DELTA_WPARAM(wp) / 2;
        if (G.scroll > G.contentH - cr.bottom) G.scroll = G.contentH - cr.bottom;
        if (G.scroll < 0) G.scroll = 0;
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) HistClose();
        else if (wp == VK_DOWN && G.sel < G.n - 1) { G.sel++; EnsureVisible(G.sel); InvalidateRect(h, NULL, FALSE); }
        else if (wp == VK_UP && G.sel > 0) { G.sel--; EnsureVisible(G.sel); InvalidateRect(h, NULL, FALSE); }
        else if (wp == VK_RETURN) Paste(G.sel);
        else if (wp == VK_DELETE && G.n) { RemoveItem(G.sel); HistChanged(); }
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE) PostMessageW(h, WM_CLOSE, 0, 0);
        return 0;
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY:
        G.hist = NULL;
        if (G.font) { DeleteObject(G.font); G.font = NULL; }
        if (G.smallf) { DeleteObject(G.smallf); G.smallf = NULL; }
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

static void ShowHistory(void)
{
    POINT pt;
    MONITORINFO mi;
    int x, y, i;
    if (G.hist) { HistClose(); return; }      /* Win+V again closes it */
    G.target = GetForegroundWindow();
    GetCursorPos(&pt);
    {   /* at the text cursor of the focused window when it has one, else at the mouse */
        GUITHREADINFO gi;
        gi.cbSize = sizeof(gi);
        if (GetGUIThreadInfo(0, &gi) && gi.hwndCaret) {
            POINT c = { gi.rcCaret.left, gi.rcCaret.bottom };
            ClientToScreen(gi.hwndCaret, &c);
            pt = c;
        }
    }
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi);
    G.hist = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, CH_CLASS, L"Clipboard", WS_POPUP, pt.x, pt.y, 10, 10, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!G.hist) return;
    G.s = WindowDpi(G.hist) / 96.0;
    G.font = UiFont(G.s, 14, FW_SEMIBOLD);
    G.smallf = UiFont(G.s, 12, FW_NORMAL);
    {   /* the item font: normal weight */
        DeleteObject(G.font);
        G.font = UiFont(G.s, 13, FW_NORMAL);
    }
    G.W = GS(360); G.H = GS(460);
    G.hot = -1; G.sel = 0; G.scroll = 0;
    x = min(pt.x, mi.rcWork.right - G.W - GS(8));
    y = pt.y + GS(8);
    if (y + G.H > mi.rcWork.bottom) y = max(mi.rcWork.top, pt.y - G.H - GS(8));
    x = max(x, mi.rcWork.left + GS(8));
    SetWindowPos(G.hist, HWND_TOPMOST, x, y, G.W, G.H, 0);
    {
        HRGN rg = CreateRoundRectRgn(0, 0, G.W + 1, G.H + 1, GS(16), GS(16));
        SetWindowRgn(G.hist, rg, FALSE);
    }
    ShowWindow(G.hist, SW_SHOW);
    ForceForeground(G.hist);
    for (i = 0; i < G.n; i++) if (G.items[i].thumb) { DeleteObject(G.items[i].thumb); G.items[i].thumb = NULL; }  /* DPI may differ */
    Log(L"clipboard: history shown (%d items, target %p)", G.n, (void *)G.target);
}

/* ---------------------------------------------------------------- agent */

static LRESULT CALLBACK AgentProc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    (void)lp;
    switch (m) {
    case WM_CLIPBOARDUPDATE:
        Record();
        return 0;
    case WM_HOTKEY:
        if (wp == HK_QUICK) UiRunSelf(L"quick");
        else if (wp == HK_CLIP) ShowHistory();
        return 0;
    case WM_COMMAND:
        if (LOWORD(wp) == 1) ShowHistory();
        else if (LOWORD(wp) == 2) {
            int i;
            Log(L"clipboard: %d items", G.n);
            for (i = 0; i < G.n; i++) Log(L"clipboard: [%d] %s, %llu %s", i, G.items[i].text ? L"text" : L"picture",
                                          (ULONGLONG)(G.items[i].text ? wcslen(G.items[i].text) : G.items[i].cbDib), G.items[i].text ? L"characters" : L"bytes");
        }
        return 0;
    case WM_CLOSE: return 0;
    case WM_DESTROY:
        RemoveClipboardFormatListener(h);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

/* X: is a RAM drive: a file deleted there would only move to X:\$Recycle.Bin and keep using memory. As Windows does for
   a drive without a Recycle Bin, Delete removes it at once (after the "permanently delete" question). */
static void RamDriveNoRecycle(void)
{
    wchar_t vol[64], key[200];
    HKEY k;
    DWORD one = 1;
    size_t n;
    if (!GetVolumeNameForVolumeMountPointW(L"X:\\", vol, _countof(vol))) { Log(L"agent: X: volume name unknown err=%lu", GetLastError()); return; }
    /* \\?\Volume{guid}\ -> {guid} */
    n = wcslen(vol);
    if (n && vol[n - 1] == L'\\') vol[--n] = 0;
    if (!wcschr(vol, L'{')) return;
    _snwprintf_s(key, _countof(key), _TRUNCATE, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\BitBucket\\Volume\\%s", wcschr(vol, L'{'));
    if (RegCreateKeyExW(HKEY_CURRENT_USER, key, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) == ERROR_SUCCESS) {
        RegSetValueExW(k, L"NukeOnDelete", 0, REG_DWORD, (const BYTE *)&one, sizeof(one));
        RegCloseKey(k);
        Log(L"agent: X: (RAM drive) deletes without the Recycle Bin");
    }
}

int AgentMain(int argc, wchar_t **argv)
{
    HANDLE mutex = CreateMutexW(NULL, TRUE, AG_MUTEX);
    HINSTANCE hi = GetModuleHandleW(NULL);
    WNDCLASSEXW wc;
    MSG msg;
    (void)argc; (void)argv;
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) { Log(L"agent: already running"); CloseHandle(mutex); return 0; }
    /* settings kept on the boot stick */
    DateTimeApplySaved();
    TouchpadApplySaved();
    PersonalizeApplySaved();
    RamDriveNoRecycle();
    ZeroMemory(&G, sizeof(G));
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc); wc.lpfnWndProc = AgentProc; wc.hInstance = hi; wc.lpszClassName = AG_CLASS;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = HistProc; wc.lpszClassName = CH_CLASS; wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW); wc.style = CS_DROPSHADOW;
    RegisterClassExW(&wc);
    G.agent = CreateWindowExW(WS_EX_TOOLWINDOW, AG_CLASS, L"WinPE-Shell agent", WS_POPUP, 0, 0, 0, 0, NULL, NULL, hi, NULL);
    if (!G.agent) { Log(L"agent: CreateWindow failed err=%lu", GetLastError()); if (mutex) CloseHandle(mutex); return 1; }
    if (!AddClipboardFormatListener(G.agent)) Log(L"agent: AddClipboardFormatListener failed err=%lu", GetLastError());
    Log(L"agent: started; hot keys Win+A %s, Win+V %s", RegisterHotKey(G.agent, HK_QUICK, MOD_WIN | MOD_NOREPEAT, 'A') ? L"ok" : L"FAILED",
        RegisterHotKey(G.agent, HK_CLIP, MOD_WIN | MOD_NOREPEAT, 'V') ? L"ok" : L"FAILED");
    while (GetMessageW(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    while (G.n) RemoveItem(0);
    if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
    return 0;
}

/* "clipboard": the history of the running agent */
int ClipboardCommand(int argc, wchar_t **argv)
{
    HWND a = FindWindowW(AG_CLASS, NULL);
    (void)argc; (void)argv;
    if (!a) { Message(L"The clipboard history is not running (WinPE-ShellUI.exe agent)."); return 1; }
    AllowSetForegroundWindow(ASFW_ANY);
    PostMessageW(a, WM_COMMAND, 1, 0);
    return 0;
}
