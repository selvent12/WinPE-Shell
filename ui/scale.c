/*
 * scale.c - live display scale (see scale.h). Own code.
 * DisplayConfigGetDeviceInfo / DisplayConfigSetDeviceInfo with the undocumented device info types -3 (get DPI scale)
 * and -4 (set DPI scale), the interface the Settings app uses. The scale is relative to the display's recommended
 * one, in steps of g_scaleSteps; min/max say how far Windows lets it go (e.g. 1920x1080: 100..175 %).
 */
#include "shellui.h"
#include "scale.h"
#include <stdlib.h>
#include <string.h>

const int g_scaleSteps[SCALE_MAXSTEPS] = { 100, 125, 150, 175, 200, 225, 250, 300, 350, 400, 450, 500 };

typedef struct { DISPLAYCONFIG_DEVICE_INFO_HEADER h; INT32 minRel, curRel, maxRel; } ScaleGet;
typedef struct { DISPLAYCONFIG_DEVICE_INFO_HEADER h; INT32 rel; } ScaleSetInfo;

typedef struct { LUID adapter; UINT32 id; BOOL primary; } ScaleSrc;

static int Paths(ScaleSrc *out, int max)
{
    UINT32 np = 0, nm = 0, i;
    DISPLAYCONFIG_PATH_INFO *paths;
    DISPLAYCONFIG_MODE_INFO *modes;
    int n = 0;
    LONG rc;
    int tries;
    paths = NULL; modes = NULL;
    /* right after a topology change the sizes can change between the two calls: retry (ERROR_INSUFFICIENT_BUFFER) */
    for (tries = 0; tries < 4; tries++) {
        free(paths); free(modes); paths = NULL; modes = NULL;
        rc = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm);
        if (rc != ERROR_SUCCESS) { Log(L"scale: GetDisplayConfigBufferSizes rc=%ld", rc); return 0; }
        paths = (DISPLAYCONFIG_PATH_INFO *)calloc(np ? np : 1, sizeof(*paths));
        modes = (DISPLAYCONFIG_MODE_INFO *)calloc(nm ? nm : 1, sizeof(*modes));
        if (!paths || !modes) { free(paths); free(modes); return 0; }
        rc = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths, &nm, modes, NULL);
        if (rc != ERROR_INSUFFICIENT_BUFFER) break;
        Sleep(200);
    }
    if (rc != ERROR_SUCCESS) { Log(L"scale: QueryDisplayConfig rc=%ld", rc); np = 0; }
    for (i = 0; i < np && n < max; i++) {
        UINT32 mi = paths[i].sourceInfo.modeInfoIdx;
        int k, dup = 0;
        for (k = 0; k < n; k++)     /* duplicate mode: two paths, one source */
            if (out[k].id == paths[i].sourceInfo.id && !memcmp(&out[k].adapter, &paths[i].sourceInfo.adapterId, sizeof(LUID))) dup = 1;
        if (dup) continue;
        out[n].adapter = paths[i].sourceInfo.adapterId;
        out[n].id = paths[i].sourceInfo.id;
        out[n].primary = mi < nm && modes[mi].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE &&
                         modes[mi].sourceMode.position.x == 0 && modes[mi].sourceMode.position.y == 0;
        n++;
    }
    free(paths);
    free(modes);
    return n;
}

static BOOL Get(const ScaleSrc *s, ScaleGet *g)
{
    LONG rc;
    ZeroMemory(g, sizeof(*g));
    g->h.type = (DISPLAYCONFIG_DEVICE_INFO_TYPE)-3;
    g->h.size = sizeof(*g);
    g->h.adapterId = s->adapter;
    g->h.id = s->id;
    rc = DisplayConfigGetDeviceInfo(&g->h);
    if (rc != ERROR_SUCCESS) { Log(L"scale: get source %u rc=%ld", s->id, rc); return FALSE; }
    return TRUE;
}

/* step index of the recommended scale, current and maximum; current is unknown (-1) before the first change on
   some systems (curRel holds a placeholder then): the caller falls back to the effective DPI */
static void Steps(const ScaleGet *g, int *rec, int *cur, int *max)
{
    *rec = -g->minRel;
    if (*rec < 0 || *rec >= SCALE_MAXSTEPS) *rec = 0;
    *cur = *rec + g->curRel;
    if (g->curRel < g->minRel || g->curRel > g->maxRel || *cur < 0 || *cur >= SCALE_MAXSTEPS) *cur = -1;
    *max = *rec + g->maxRel;
    if (*max >= SCALE_MAXSTEPS) *max = SCALE_MAXSTEPS - 1;
    if (*max < *rec) *max = *rec;
}

/* effective DPI of a source's monitor (GetDpiForMonitor through the source's GDI name), as a step index; -1 unknown.
   Used when Windows reports no current scale (placeholder before the first change in the session). */
typedef HRESULT (WINAPI *DpiForMonitorFn)(HMONITOR, int, UINT *, UINT *);
static DpiForMonitorFn DpiForMonitor(void)      /* shcore.dll, loaded once; NULL = not available */
{
    static DpiForMonitorFn fn = NULL;
    static BOOL tried = FALSE;
    if (!tried) {
        HMODULE sh = LoadLibraryExW(L"shcore.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        fn = sh ? (DpiForMonitorFn)(void *)GetProcAddress(sh, "GetDpiForMonitor") : NULL;
        tried = TRUE;
    }
    return fn;
}
typedef struct { const wchar_t *gdi; HMONITOR found; } MonFind;
static BOOL CALLBACK FindMon(HMONITOR m, HDC dc, LPRECT r, LPARAM lp)
{
    MonFind *f = (MonFind *)lp;
    MONITORINFOEXW mi;
    (void)dc; (void)r;
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(m, (MONITORINFO *)&mi) && !_wcsicmp(mi.szDevice, f->gdi)) { f->found = m; return FALSE; }
    return TRUE;
}
static int EffectiveStep(const ScaleSrc *s)
{
    DISPLAYCONFIG_SOURCE_DEVICE_NAME sn;
    MonFind f;
    UINT dx = 0, dy = 0;
    int k, best = 0, pct;
    DpiForMonitorFn fn = DpiForMonitor();
    ZeroMemory(&sn, sizeof(sn));
    sn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    sn.header.size = sizeof(sn);
    sn.header.adapterId = s->adapter;
    sn.header.id = s->id;
    if (!fn || DisplayConfigGetDeviceInfo(&sn.header) != ERROR_SUCCESS) return -1;
    f.gdi = sn.viewGdiDeviceName; f.found = NULL;
    EnumDisplayMonitors(NULL, NULL, FindMon, (LPARAM)&f);
    if (!f.found || FAILED(fn(f.found, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy)) || !dx) return -1;
    pct = (int)(dx * 100 / 96);
    for (k = 1; k < SCALE_MAXSTEPS; k++) if (abs(g_scaleSteps[k] - pct) < abs(g_scaleSteps[best] - pct)) best = k;
    return best;
}

int Scale_Nearest(int pct)
{
    int k, best = 0;
    for (k = 1; k < SCALE_MAXSTEPS; k++)
        if (abs(g_scaleSteps[k] - pct) < abs(g_scaleSteps[best] - pct)) best = k;
    return g_scaleSteps[best];
}

/* The scale stays the SAME on every display: the shell is system DPI aware (one DPI for the taskbar, the Start menu
   and the desktop window that spans all displays), so displays with different scales would draw some of it blurry.
   The limit is therefore the smallest maximum of all displays (4K + 1920x1080: 175 %). */
BOOL Scale_Query(int *curPct, int *maxPct)
{
    ScaleSrc src[16];
    int n = Paths(src, 16), i, best = 1000, found = 0;
    *curPct = 0; *maxPct = 0;
    for (i = 0; i < n; i++) {
        ScaleGet g;
        int rec, cur, max;
        if (!Get(&src[i], &g)) continue;
        Steps(&g, &rec, &cur, &max);
        found = 1;
        if (g_scaleSteps[max] < best) best = g_scaleSteps[max];
        if (cur >= 0 && (src[i].primary || !*curPct)) *curPct = g_scaleSteps[cur];
    }
    if (!found) return FALSE;
    *maxPct = best;
    if (!*curPct) {     /* no change yet in this session: the effective DPI of the main display */
        POINT pt = { 0, 0 };
        HMONITOR m = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
        DpiForMonitorFn f = DpiForMonitor();
        UINT dx = 0, dy = 0;
        if (f && SUCCEEDED(f(m, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy)) && dx) *curPct = Scale_Nearest((int)(dx * 100 / 96));
        else { HDC dc = GetDC(NULL); *curPct = Scale_Nearest(GetDeviceCaps(dc, LOGPIXELSX) * 100 / 96); ReleaseDC(NULL, dc); }
    }
    return TRUE;
}

/* Desktop icon spacing for a scale: the desktop's shell view takes it from the system icon metrics, which Windows
   computes once for the session's DPI, so after a live scale change icons and labels grew but kept the old spacing and
   overlapped (PC test 2026-11-27, 4K at 175 %). Windows' default is 75 px per icon cell at 100 %. */
/* Windows keeps the spacing in twips, converted from the pixels given with THIS process's system DPI, and the desktop
   turns it back into pixels with the session's DPI (LogPixels, fixed at logon) - VM 2026-11-27: 113 px set from a
   process started at 100 % gave 170 px on the desktop. So the pixels passed here are
   75 * scale * (this process's system DPI) / (session DPI). */
static void IconSpacing(int pct)
{
    typedef UINT (WINAPI *Fn)(void);
    HMODULE u = GetModuleHandleW(L"user32.dll");
    Fn f = u ? (Fn)(void *)GetProcAddress(u, "GetDpiForSystem") : NULL;
    UINT sys = f ? f() : 96, logPx = 96;
    DWORD v = 0, cb = sizeof(v);
    int px;
    BOOL h, vv;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"LogPixels", RRF_RT_REG_DWORD, NULL, &v, &cb) == ERROR_SUCCESS && v >= 96) logPx = v;
    if (!sys) sys = 96;
    px = MulDiv(75 * pct, (int)sys, 100 * (int)logPx);
    h = SystemParametersInfoW(SPI_ICONHORIZONTALSPACING, (UINT)px, NULL, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
    vv = SystemParametersInfoW(SPI_ICONVERTICALSPACING, (UINT)px, NULL, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
    Log(L"scale: desktop icon spacing for %d%%: %d px at this process's %u dpi, session %u dpi (horizontal %s, vertical %s)",
        pct, px, sys, logPx, h ? L"ok" : L"FAILED", vv ? L"ok" : L"FAILED");
}

BOOL Scale_SetAll(int pct, BOOL *changed)
{
    ScaleSrc src[16];
    int n = Paths(src, 16), i, want = -1, k;
    BOOL ok = n > 0;
    *changed = FALSE;
    for (k = 0; k < SCALE_MAXSTEPS; k++) if (g_scaleSteps[k] == pct) want = k;
    if (want < 0) { Log(L"scale: %d%% is not a valid scale", pct); return FALSE; }
    {   /* same scale everywhere: not above the smallest maximum (see Scale_Query) */
        int cur, lim;
        if (Scale_Query(&cur, &lim) && pct > lim) {
            Log(L"scale: %d%% -> %d%% (the largest scale every display accepts)", pct, lim);
            for (k = 0; k < SCALE_MAXSTEPS; k++) if (g_scaleSteps[k] == lim) want = k;
            pct = lim;
        }
    }
    for (i = 0; i < n; i++) {
        ScaleGet g;
        ScaleSetInfo s;
        int rec, cur, max, step;
        LONG rc;
        if (!Get(&src[i], &g)) { ok = FALSE; continue; }
        Steps(&g, &rec, &cur, &max);
        if (cur < 0) cur = EffectiveStep(&src[i]);   /* placeholder: compare with what the display really uses */
        step = want > max ? max : want;
        if (step == cur) { Log(L"scale: source %u already %d%%", src[i].id, g_scaleSteps[step]); continue; }
        ZeroMemory(&s, sizeof(s));
        s.h.type = (DISPLAYCONFIG_DEVICE_INFO_TYPE)-4;
        s.h.size = sizeof(s);
        s.h.adapterId = src[i].adapter;
        s.h.id = src[i].id;
        s.rel = step - rec;
        rc = DisplayConfigSetDeviceInfo(&s.h);
        Log(L"scale: source %u%s %d%% -> %d%% (asked %d%%, max %d%%) rc=%ld", src[i].id, src[i].primary ? L" (main)" : L"",
            cur >= 0 ? g_scaleSteps[cur] : -1, g_scaleSteps[step], pct, g_scaleSteps[max], rc);
        if (rc == ERROR_SUCCESS) *changed = TRUE; else ok = FALSE;
    }
    IconSpacing(pct);   /* also when nothing changed: the start-up default scale sets it once */
    return ok;
}
