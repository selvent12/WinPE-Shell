/*
 * openwith.c - "Open with" ("How do you want to open this file?"). Own code, Win32.
 *
 *   WinPE-ShellUI.exe openwith <file>   the dialog (file menu "Open with...", files without a program)
 *
 * The Windows 11 dialog (OpenWith.exe, shell32 OpenAs_RunDLL) does not run in WinPE (it ends at once with
 * E_INVALIDARG). Listed: the programs registered for the extension (OpenWithProgids, OpenWithList, the current default),
 * then the programs of the Start menu (shortcuts to .exe files), and "Browse..." for any other program. "Always use this
 * app to open .ext files" makes it the default in HKCU\Software\Classes (the RAM registry: for this boot).
 * Log: "openwith: ...".
 */
#include "shellui.h"
#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <wchar.h>
#include <stdio.h>
#include <stdlib.h>

#define OW_CLASS L"WinPE-Shell.OpenWith"
#define MAXAPPS  200
enum { IDO_TEXT = 1201, IDO_LIST, IDO_ALWAYS, IDO_BROWSE, IDO_OK, IDO_CANCEL };

/* plain: cmd was made here from the path of the program ("exe" "%1"), nothing in it is a variable */
typedef struct { wchar_t exe[MAX_PATH]; wchar_t name[128]; wchar_t cmd[MAX_PATH * 2]; BOOL suggested, plain; } OwApp;

static struct {
    HWND hwnd, list;
    double s;
    HFONT font, bold;
    HIMAGELIST il;
    OwApp *apps; int n;
    wchar_t file[MAX_PATH], ext[64];
    int rc;
} O;

static int OS(double v) { return (int)(v * O.s + 0.5); }

/* ExpandEnvironmentStrings that fails (and leaves an empty text) when the result does not fit */
static BOOL Expand(const wchar_t *src, wchar_t *dst, DWORD cch)
{
    DWORD n;
    dst[0] = 0;
    n = ExpandEnvironmentStringsW(src, dst, cch);
    if (n && n <= cch) return TRUE;
    dst[0] = 0;
    return FALSE;
}

static BOOL IsFile(const wchar_t *p)
{
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

/* the exe of a command line ("C:\x\a.exe" "%1" / C:\x\a.exe %1 / %SystemRoot%\...) */
static BOOL CmdExe(const wchar_t *cmd, wchar_t *exe, size_t cch)
{
    wchar_t buf[MAX_PATH * 2], *p = buf, *e;
    if (!Expand(cmd, buf, _countof(buf))) return FALSE;
    while (*p == L' ') p++;
    if (*p == L'"') { p++; e = wcschr(p, L'"'); if (e) *e = 0; }
    else {
        /* ".exe" at the end of a word (not in "C:\x.exe.d\y.exe") */
        for (e = StrStrIW(p, L".exe"); e && e[4] && !iswspace(e[4]); e = StrStrIW(e + 4, L".exe")) { }
        if (e) e[4] = 0;
        else if ((e = wcschr(p, L' ')) != NULL) *e = 0;
    }
    if (!*p) return FALSE;
    if (!wcschr(p, L'\\')) {   /* a bare name: search the PATH */
        wchar_t full[MAX_PATH];
        if (!SearchPathW(NULL, p, NULL, MAX_PATH, full, NULL)) return FALSE;
        wcsncpy_s(exe, cch, full, _TRUNCATE);
    } else wcsncpy_s(exe, cch, p, _TRUNCATE);
    return _wcsicmp(PathFindExtensionW(exe), L".exe") == 0 && IsFile(exe);
}

static void AppName(const wchar_t *exe, wchar_t *name, size_t cch)
{
    DWORD h, sz = GetFileVersionInfoSizeW(exe, &h);
    name[0] = 0;
    if (sz) {
        BYTE *vi = (BYTE *)malloc(sz);
        struct { WORD lang, cp; } *tr;
        UINT n;
        if (vi && GetFileVersionInfoW(exe, 0, sz, vi) && VerQueryValueW(vi, L"\\VarFileInfo\\Translation", (void **)&tr, &n) && n >= 4) {
            wchar_t q[80], *d;
            _snwprintf_s(q, _countof(q), _TRUNCATE, L"\\StringFileInfo\\%04x%04x\\FileDescription", tr->lang, tr->cp);
            if (VerQueryValueW(vi, q, (void **)&d, &n) && n > 1) wcsncpy_s(name, cch, d, _TRUNCATE);
        }
        free(vi);
    }
    if (!name[0]) { wcsncpy_s(name, cch, PathFindFileNameW(exe), _TRUNCATE); PathRemoveExtensionW(name); }
}

static void Add(const wchar_t *exe, const wchar_t *name, const wchar_t *cmd, BOOL suggested)
{
    int i;
    OwApp *a;
    if (O.n >= MAXAPPS || !exe[0]) return;
    if (!_wcsicmp(PathFindFileNameW(exe), L"WinPE-ShellUI.exe") || !_wcsicmp(PathFindFileNameW(exe), L"OpenWith.exe")) return;
    for (i = 0; i < O.n; i++) if (!_wcsicmp(O.apps[i].exe, exe)) { if (suggested) O.apps[i].suggested = TRUE; return; }
    a = &O.apps[O.n++];
    wcsncpy_s(a->exe, _countof(a->exe), exe, _TRUNCATE);
    if (name && name[0]) wcsncpy_s(a->name, _countof(a->name), name, _TRUNCATE); else AppName(exe, a->name, _countof(a->name));
    if (cmd && cmd[0]) wcsncpy_s(a->cmd, _countof(a->cmd), cmd, _TRUNCATE);
    else { _snwprintf_s(a->cmd, _countof(a->cmd), _TRUNCATE, L"\"%s\" \"%%1\"", exe); a->plain = TRUE; }
    a->suggested = suggested;
}

/* the open command of a ProgID / Applications\x.exe */
static void AddClass(const wchar_t *cls, BOOL suggested)
{
    wchar_t key[300], cmd[MAX_PATH * 2], exe[MAX_PATH], verb[64] = L"open";
    DWORD cb = sizeof(verb);
    _snwprintf_s(key, _countof(key), _TRUNCATE, L"%s\\shell", cls);
    if (RegGetValueW(HKEY_CLASSES_ROOT, key, NULL, RRF_RT_REG_SZ, NULL, verb, &cb) != ERROR_SUCCESS || !verb[0]) wcscpy_s(verb, _countof(verb), L"open");
    verb[wcscspn(verb, L", ")] = 0;         /* the default can be a list of verbs: the first one */
    _snwprintf_s(key, _countof(key), _TRUNCATE, L"%s\\shell\\%s\\command", cls, verb);
    cb = sizeof(cmd);
    if (RegGetValueW(HKEY_CLASSES_ROOT, key, NULL, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, NULL, cmd, &cb) != ERROR_SUCCESS) {
        _snwprintf_s(key, _countof(key), _TRUNCATE, L"%s\\shell\\open\\command", cls);
        cb = sizeof(cmd);
        if (RegGetValueW(HKEY_CLASSES_ROOT, key, NULL, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, NULL, cmd, &cb) != ERROR_SUCCESS) return;
    }
    if (CmdExe(cmd, exe, _countof(exe))) Add(exe, NULL, cmd, suggested);
}

static void LoadRegistered(void)
{
    wchar_t key[200], name[260], def[200];
    DWORD i, cch, cb;
    HKEY k;
    cb = sizeof(def);
    if (O.ext[0] && RegGetValueW(HKEY_CLASSES_ROOT, O.ext, NULL, RRF_RT_REG_SZ, NULL, def, &cb) == ERROR_SUCCESS && def[0]) AddClass(def, TRUE);
    _snwprintf_s(key, _countof(key), _TRUNCATE, L"%s\\OpenWithProgids", O.ext);
    if (O.ext[0] && RegOpenKeyExW(HKEY_CLASSES_ROOT, key, 0, KEY_READ, &k) == ERROR_SUCCESS) {
        for (i = 0; cch = _countof(name), RegEnumValueW(k, i, name, &cch, NULL, NULL, NULL, NULL) == ERROR_SUCCESS; i++) if (name[0]) AddClass(name, TRUE);
        RegCloseKey(k);
    }
    _snwprintf_s(key, _countof(key), _TRUNCATE, L"%s\\OpenWithList", O.ext);
    if (O.ext[0] && RegOpenKeyExW(HKEY_CLASSES_ROOT, key, 0, KEY_READ, &k) == ERROR_SUCCESS) {
        for (i = 0; cch = _countof(name), RegEnumKeyExW(k, i, name, &cch, NULL, NULL, NULL, NULL) == ERROR_SUCCESS; i++) {
            wchar_t app[300];
            _snwprintf_s(app, _countof(app), _TRUNCATE, L"Applications\\%s", name);
            AddClass(app, TRUE);
        }
        RegCloseKey(k);
    }
    /* text and unknown files: Notepad is always a choice */
    {
        wchar_t np[MAX_PATH];
        GetSystemDirectoryW(np, MAX_PATH);
        wcscat_s(np, MAX_PATH, L"\\notepad.exe");
        if (GetFileAttributesW(np) != INVALID_FILE_ATTRIBUTES) Add(np, NULL, NULL, !_wcsicmp(O.ext, L".txt") || !_wcsicmp(O.ext, L".log") || !_wcsicmp(O.ext, L".ini"));
    }
}

/* the programs of the Start menu: shortcuts to .exe files */
static void ScanLinks(const wchar_t *dir, IShellLinkW *sl, IPersistFile *pf, int depth)
{
    wchar_t pat[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    if (depth > 4) return;
    _snwprintf_s(pat, _countof(pat), _TRUNCATE, L"%s\\*", dir);
    h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        wchar_t p[MAX_PATH];
        if (fd.cFileName[0] == L'.') continue;
        _snwprintf_s(p, _countof(p), _TRUNCATE, L"%s\\%s", dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ScanLinks(p, sl, pf, depth + 1);
        else if (!_wcsicmp(PathFindExtensionW(fd.cFileName), L".lnk") && SUCCEEDED(pf->lpVtbl->Load(pf, p, STGM_READ))) {
            wchar_t t[MAX_PATH], args[64] = L"", name[128];
            if (SUCCEEDED(sl->lpVtbl->GetPath(sl, t, MAX_PATH, NULL, SLGP_RAWPATH)) && !_wcsicmp(PathFindExtensionW(t), L".exe")) {
                wchar_t x[MAX_PATH];
                sl->lpVtbl->GetArguments(sl, args, _countof(args));
                if (args[0]) continue;     /* "cmd /k ...", "WinPE-ShellUI snip": not file viewers */
                if (!Expand(t, x, MAX_PATH)) continue;
                wcsncpy_s(name, _countof(name), fd.cFileName, _TRUNCATE);
                PathRemoveExtensionW(name);
                if (IsFile(x)) Add(x, name, NULL, FALSE);
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static void LoadStartMenu(void)
{
    IShellLinkW *sl = NULL;
    IPersistFile *pf = NULL;
    wchar_t d[MAX_PATH];
    if (FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&sl))) return;
    if (SUCCEEDED(sl->lpVtbl->QueryInterface(sl, &IID_IPersistFile, (void **)&pf))) {
        if (SHGetSpecialFolderPathW(NULL, d, CSIDL_COMMON_PROGRAMS, FALSE)) ScanLinks(d, sl, pf, 0);
        if (SHGetSpecialFolderPathW(NULL, d, CSIDL_PROGRAMS, FALSE)) ScanLinks(d, sl, pf, 0);
        if (SHGetSpecialFolderPathW(NULL, d, CSIDL_COMMON_DESKTOPDIRECTORY, FALSE)) ScanLinks(d, sl, pf, 3);
        if (SHGetSpecialFolderPathW(NULL, d, CSIDL_DESKTOPDIRECTORY, FALSE)) ScanLinks(d, sl, pf, 3);
        pf->lpVtbl->Release(pf);
    }
    sl->lpVtbl->Release(sl);
}

static int AppCmp(const void *a, const void *b)
{
    const OwApp *x = (const OwApp *)a, *y = (const OwApp *)b;
    if (x->suggested != y->suggested) return x->suggested ? -1 : 1;
    return _wcsicmp(x->name, y->name);
}

static void Fill(void)
{
    int i;
    LVITEMW it;
    ListView_DeleteAllItems(O.list);
    ImageList_RemoveAll(O.il);
    qsort(O.apps, O.n, sizeof(OwApp), AppCmp);
    for (i = 0; i < O.n; i++) {
        SHFILEINFOW fi;
        int img = -1;
        if (SHGetFileInfoW(O.apps[i].exe, 0, &fi, sizeof(fi), SHGFI_ICON | SHGFI_LARGEICON)) { img = ImageList_AddIcon(O.il, fi.hIcon); DestroyIcon(fi.hIcon); }
        ZeroMemory(&it, sizeof(it));
        it.mask = LVIF_TEXT | LVIF_IMAGE | LVIF_PARAM;
        it.iItem = i; it.pszText = O.apps[i].name; it.iImage = img; it.lParam = i;
        ListView_InsertItem(O.list, &it);
    }
    if (O.n) { ListView_SetItemState(O.list, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED); }
}

/* programs and shortcuts: "always" would replace how Windows starts them */
static BOOL IsProgramExt(const wchar_t *ext)
{
    static const wchar_t *no[] = { L".exe", L".com", L".bat", L".cmd", L".lnk", L".scr", L".pif", L"." };
    int i;
    for (i = 0; i < _countof(no); i++) if (!_wcsicmp(ext, no[i])) return TRUE;
    return FALSE;
}

/* the command line of a program for the file: %1 / %L / %V = the file; %* %2..%9 %I %D ... have no value here; a command
   without the file gets it at the end. An unquoted %1 gets quotes (a path with spaces is one argument) - except for
   rundll32, whose functions take the rest of the line as it is (shimgvw.dll,ImageView_Fullscreen %1). FALSE: too long */
static BOOL BuildCmd(const wchar_t *tpl, const wchar_t *file, BOOL raw, wchar_t *cmd, size_t cch)
{
    const wchar_t *p, *q;
    size_t o = 0;
    BOOL put = FALSE, in = FALSE;
    size_t fl = wcslen(file);
    BOOL bs = fl && file[fl - 1] == L'\\';      /* a trailing backslash would escape the closing quote */
#define PUTC(c) do { if (o + 1 >= cch) return FALSE; cmd[o++] = (c); } while (0)
#pragma warning(push)
#pragma warning(disable: 4127)
    for (p = tpl; *p; p++) {
        if (*p == L'%' && p[1] && wcschr(L"1LlVv", p[1])) {
            BOOL own = !in && !raw;
            if (own) PUTC(L'"');
            for (q = file; *q; q++) PUTC(*q);
            if (bs && (own || (in && p[2] == L'"'))) PUTC(L'\\');
            if (own) PUTC(L'"');
            p++; put = TRUE;
        } else if (*p == L'%' && p[1] == L'%') { PUTC(L'%'); p++; }
        else if (*p == L'%' && p[1] && wcschr(L"*23456789IiDdHhWwSs~", p[1])) p++;
        else { if (*p == L'"') in = !in; PUTC(*p); }
    }
    if (!put) {
        PUTC(L' '); PUTC(L'"');
        for (q = file; *q; q++) PUTC(*q);
        if (bs) PUTC(L'\\');
        PUTC(L'"');
    }
#pragma warning(pop)
#undef PUTC
    cmd[o] = 0;
    return TRUE;
}

/* runs the program with the file; "always": the default for the extension (HKCU\Software\Classes) */
static BOOL OpenWithApp(const OwApp *a, BOOL always)
{
    wchar_t cmd[MAX_PATH * 3], dir[MAX_PATH];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    wchar_t tpl[MAX_PATH * 3];
    BOOL fits;
    /* the variables of the command first: a file name with %...% in it stays as it is */
    if (a->plain) fits = _snwprintf_s(cmd, _countof(cmd), _TRUNCATE, L"\"%s\" \"%s\"", a->exe, O.file) > 0;
    else fits = Expand(a->cmd, tpl, _countof(tpl)) && BuildCmd(tpl, O.file, !_wcsicmp(PathFindFileNameW(a->exe), L"rundll32.exe"), cmd, _countof(cmd));
    if (!fits) {
        Log(L"openwith: command of %s too long", a->exe);
        MessageBoxW(O.hwnd, L"The command of this program is too long.", L"Open with", MB_OK | MB_ICONERROR);
        return FALSE;
    }
    /* the folder of the program, not the one of the file: a DLL next to a document must not be loaded */
    wcsncpy_s(dir, _countof(dir), a->exe, _TRUNCATE);
    PathRemoveFileSpecW(dir);
    ZeroMemory(&si, sizeof(si)); si.cb = sizeof(si);
    if (!CreateProcessW(a->exe, cmd, NULL, NULL, FALSE, 0, NULL, dir[0] ? dir : NULL, &si, &pi)) {
        wchar_t m[400];
        _snwprintf_s(m, _countof(m), _TRUNCATE, L"%s could not be started (error %lu).", a->name, GetLastError());
        MessageBoxW(O.hwnd, m, L"Open with", MB_OK | MB_ICONERROR);
        return FALSE;
    }
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    Log(L"openwith: %s -> %s", O.file, cmd);
    if (always && O.ext[0] && !IsProgramExt(O.ext)) {
        wchar_t prog[200], key[300], c2[MAX_PATH * 2];
        HKEY k;
        /* one class for each extension: rundll32 / mmc open different types with different arguments */
        _snwprintf_s(prog, _countof(prog), _TRUNCATE, L"WinPE-Shell.OpenWith%s.%s", O.ext, PathFindFileNameW(a->exe));
        _snwprintf_s(key, _countof(key), _TRUNCATE, L"Software\\Classes\\%s\\shell\\open\\command", prog);
        /* the registered command keeps its arguments (rundll32 ...dll,Entry %1, mmc ...); a program without one gets "%1" */
        if (a->cmd[0] && (StrStrIW(a->cmd, L"%1") || StrStrIW(a->cmd, L"%L") || StrStrIW(a->cmd, L"%V")))
            wcsncpy_s(c2, _countof(c2), a->cmd, _TRUNCATE);
        else
            _snwprintf_s(c2, _countof(c2), _TRUNCATE, L"\"%s\" \"%%1\"", a->exe);
        if (RegCreateKeyExW(HKEY_CURRENT_USER, key, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) == ERROR_SUCCESS) {
            RegSetValueExW(k, NULL, 0, a->plain ? REG_SZ : REG_EXPAND_SZ, (const BYTE *)c2, (DWORD)((wcslen(c2) + 1) * sizeof(wchar_t)));
            RegCloseKey(k);
        }
        _snwprintf_s(key, _countof(key), _TRUNCATE, L"Software\\Classes\\%s", O.ext);
        if (RegCreateKeyExW(HKEY_CURRENT_USER, key, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) == ERROR_SUCCESS) {
            RegSetValueExW(k, NULL, 0, REG_SZ, (const BYTE *)prog, (DWORD)((wcslen(prog) + 1) * sizeof(wchar_t)));
            RegCloseKey(k);
        }
        /* a UserChoice of Windows would win over the class */
        _snwprintf_s(key, _countof(key), _TRUNCATE, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\%s\\UserChoice", O.ext);
        RegDeleteKeyW(HKEY_CURRENT_USER, key);
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
        Log(L"openwith: %s files now open with %s", O.ext, a->exe);
    }
    return TRUE;
}

static void Browse(void)
{
    OPENFILENAMEW of;
    wchar_t f[MAX_PATH] = L"";
    ZeroMemory(&of, sizeof(of));
    of.lStructSize = sizeof(of); of.hwndOwner = O.hwnd;
    of.lpstrFilter = L"Programs (*.exe)\0*.exe\0";
    of.lpstrFile = f; of.nMaxFile = MAX_PATH; of.lpstrTitle = L"Open with...";
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_EXPLORER;
    if (!GetOpenFileNameW(&of)) return;
    Add(f, NULL, NULL, TRUE);
    Fill();
    {   /* select it */
        int i;
        for (i = 0; i < O.n; i++) if (!_wcsicmp(O.apps[i].exe, f)) {
            LVFINDINFOW fi; int at;
            fi.flags = LVFI_PARAM; fi.lParam = i;
            at = ListView_FindItem(O.list, -1, &fi);
            ListView_SetItemState(O.list, at, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            ListView_EnsureVisible(O.list, at, FALSE);
        }
    }
}

static void Ok(void)
{
    int sel = ListView_GetNextItem(O.list, -1, LVNI_SELECTED);
    LVITEMW it;
    if (sel < 0) return;
    ZeroMemory(&it, sizeof(it)); it.mask = LVIF_PARAM; it.iItem = sel;
    ListView_GetItem(O.list, &it);
    if (OpenWithApp(&O.apps[it.lParam], IsDlgButtonChecked(O.hwnd, IDO_ALWAYS) == BST_CHECKED)) { O.rc = 0; DestroyWindow(O.hwnd); }
}

static LRESULT CALLBACK OwProc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    LRESULT r;
    if (UiCtlColor(m, wp, lp, &r)) return r;
    switch (m) {
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDO_OK: case IDOK: Ok(); return 0;
        case IDO_CANCEL: case IDCANCEL: DestroyWindow(h); return 0;
        case IDO_BROWSE: Browse(); return 0;
        }
        return 0;
    case WM_NOTIFY: {
        NMHDR *n = (NMHDR *)lp;
        if (n->idFrom == IDO_LIST && n->code == NM_DBLCLK) { Ok(); return 0; }
        if (n->idFrom == IDO_LIST && n->code == LVN_ITEMCHANGED) EnableWindow(GetDlgItem(h, IDO_OK), ListView_GetNextItem(O.list, -1, LVNI_SELECTED) >= 0);
        return 0;
    }
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

static HWND Ctl(const wchar_t *cls, const wchar_t *text, DWORD style, DWORD ex, int id, int x, int y, int w, int hh)
{
    return CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, OS(x), OS(y), OS(w), OS(hh), O.hwnd, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
}

static BOOL CALLBACK SetFontCb(HWND c, LPARAM f) { SendMessageW(c, WM_SETFONT, (WPARAM)f, TRUE); return TRUE; }

/* ---------------------------------------------------------------- in place of the COM server of OpenWith.exe

   The shell runs "open" of a file without a program through the DelegateExecute class of Unknown\shell\Open
   ({e44e9428-...}, the local server OpenWith.exe -Embedding). With OpenWith.exe sent here (Image File Execution Options)
   this process must serve that class, otherwise the shell shows "Server execution failed" (VM test 2026-12-09): it takes
   the file from IObjectWithSelection, and Execute starts the dialog in a process of its own. */

static const CLSID CLSID_OpenWithExec = { 0xe44e9428, 0xbdbc, 0x4987, { 0xa0, 0x99, 0x40, 0xdc, 0x8f, 0xd2, 0x55, 0xe7 } };

static struct {
    IExecuteCommand ec;
    IObjectWithSelection ows;
    IClassFactory cf;
    LONG ref;
    IShellItemArray *sel;
    wchar_t file[MAX_PATH];
    DWORD thread;
    BOOL done, tooLong;
} X;

static HRESULT XQuery(REFIID riid, void **ppv)
{
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IExecuteCommand)) *ppv = &X.ec;
    else if (IsEqualIID(riid, &IID_IObjectWithSelection)) *ppv = &X.ows;
    else { *ppv = NULL; return E_NOINTERFACE; }
    InterlockedIncrement(&X.ref);
    return S_OK;
}
static ULONG XAddRef(void) { return (ULONG)InterlockedIncrement(&X.ref); }
static ULONG XRelease(void) { LONG r = InterlockedDecrement(&X.ref); return (ULONG)(r < 0 ? 0 : r); }

static HRESULT STDMETHODCALLTYPE EcQI(IExecuteCommand *t, REFIID r, void **p) { (void)t; return XQuery(r, p); }
static ULONG STDMETHODCALLTYPE EcAddRef(IExecuteCommand *t) { (void)t; return XAddRef(); }
static ULONG STDMETHODCALLTYPE EcRelease(IExecuteCommand *t) { (void)t; return XRelease(); }
static HRESULT STDMETHODCALLTYPE EcKeyState(IExecuteCommand *t, DWORD k) { (void)t; (void)k; return S_OK; }
static HRESULT STDMETHODCALLTYPE EcParams(IExecuteCommand *t, LPCWSTR p) { (void)t; (void)p; return S_OK; }
static HRESULT STDMETHODCALLTYPE EcPos(IExecuteCommand *t, POINT p) { (void)t; (void)p; return S_OK; }
static HRESULT STDMETHODCALLTYPE EcShow(IExecuteCommand *t, int s) { (void)t; (void)s; return S_OK; }
static HRESULT STDMETHODCALLTYPE EcNoUI(IExecuteCommand *t, BOOL n) { (void)t; (void)n; return S_OK; }
static HRESULT STDMETHODCALLTYPE EcDir(IExecuteCommand *t, LPCWSTR d) { (void)t; (void)d; return S_OK; }
static HRESULT STDMETHODCALLTYPE EcExecute(IExecuteCommand *t)
{
    IShellItem *it = NULL;
    wchar_t *path = NULL;
    (void)t;
    if (X.sel && SUCCEEDED(X.sel->lpVtbl->GetItemAt(X.sel, 0, &it)) && it) {
        if (SUCCEEDED(it->lpVtbl->GetDisplayName(it, SIGDN_FILESYSPATH, &path)) && path) {
            if (wcslen(path) < _countof(X.file)) wcscpy_s(X.file, _countof(X.file), path);
            else { X.tooLong = TRUE; Log(L"openwith: path too long: %s", path); }     /* never another file */
            CoTaskMemFree(path);
        }
        it->lpVtbl->Release(it);
    }
    X.done = TRUE;
    PostThreadMessageW(X.thread, WM_QUIT, 0, 0);
    return S_OK;
}
static IExecuteCommandVtbl EcVtbl = { EcQI, EcAddRef, EcRelease, EcKeyState, EcParams, EcPos, EcShow, EcNoUI, EcDir, EcExecute };

static HRESULT STDMETHODCALLTYPE OsQI(IObjectWithSelection *t, REFIID r, void **p) { (void)t; return XQuery(r, p); }
static ULONG STDMETHODCALLTYPE OsAddRef(IObjectWithSelection *t) { (void)t; return XAddRef(); }
static ULONG STDMETHODCALLTYPE OsRelease(IObjectWithSelection *t) { (void)t; return XRelease(); }
static HRESULT STDMETHODCALLTYPE OsSet(IObjectWithSelection *t, IShellItemArray *a)
{
    (void)t;
    if (a) a->lpVtbl->AddRef(a);
    if (X.sel) X.sel->lpVtbl->Release(X.sel);
    X.sel = a;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE OsGet(IObjectWithSelection *t, REFIID r, void **p)
{
    (void)t;
    if (!p) return E_POINTER;
    *p = NULL;
    return X.sel ? X.sel->lpVtbl->QueryInterface(X.sel, r, p) : E_FAIL;
}
static IObjectWithSelectionVtbl OsVtbl = { OsQI, OsAddRef, OsRelease, OsSet, OsGet };

static HRESULT STDMETHODCALLTYPE CfQI(IClassFactory *t, REFIID r, void **p)
{
    if (!p) return E_POINTER;
    if (IsEqualIID(r, &IID_IUnknown) || IsEqualIID(r, &IID_IClassFactory)) { *p = t; return S_OK; }
    *p = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE CfAddRef(IClassFactory *t) { (void)t; return 2; }
static ULONG STDMETHODCALLTYPE CfRelease(IClassFactory *t) { (void)t; return 1; }
static HRESULT STDMETHODCALLTYPE CfCreate(IClassFactory *t, IUnknown *outer, REFIID r, void **p)
{
    (void)t;
    if (outer) { if (p) *p = NULL; return CLASS_E_NOAGGREGATION; }
    return XQuery(r, p);
}
static HRESULT STDMETHODCALLTYPE CfLock(IClassFactory *t, BOOL l) { (void)t; (void)l; return S_OK; }
static IClassFactoryVtbl CfVtbl = { CfQI, CfAddRef, CfRelease, CfCreate, CfLock };

static int OpenWithComServer(void)
{
    DWORD cookie = 0;
    MSG msg;
    HRESULT hr;
    ZeroMemory(&X, sizeof(X));
    X.ec.lpVtbl = &EcVtbl; X.ows.lpVtbl = &OsVtbl; X.cf.lpVtbl = &CfVtbl;
    X.thread = GetCurrentThreadId();
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    hr = CoRegisterClassObject(&CLSID_OpenWithExec, (IUnknown *)&X.cf, CLSCTX_LOCAL_SERVER, REGCLS_SINGLEUSE, &cookie);
    if (FAILED(hr)) { Log(L"openwith: COM server not registered (0x%08lx)", (unsigned long)hr); CoUninitialize(); return 1; }
    SetTimer(NULL, 0, 30000, NULL);                 /* the shell calls within a moment; never stay behind */
    while (!X.done && GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (msg.message == WM_TIMER && !msg.hwnd) break;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CoRevokeClassObject(cookie);
    if (X.sel) { X.sel->lpVtbl->Release(X.sel); X.sel = NULL; }
    CoUninitialize();
    Log(L"openwith: COM call of the shell for '%s'", X.file[0] ? X.file : L"-");
    if (X.tooLong) { Message(L"The path of the file is too long to open it with another program."); return 1; }
    if (X.file[0]) {
        wchar_t exe[MAX_PATH], cmd[MAX_PATH * 2 + 32];
        STARTUPINFOW si;
        PROCESS_INFORMATION pi;
        if (!GetModuleFileNameW(NULL, exe, MAX_PATH)) return 1;
        _snwprintf_s(cmd, _countof(cmd), _TRUNCATE, L"\"%s\" openwith \"%s\"", exe, X.file);
        ZeroMemory(&si, sizeof(si)); si.cb = sizeof(si);
        if (CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    }
    return 0;
}

int OpenWithWindow(int argc, wchar_t **argv)
{
    HINSTANCE hi = GetModuleHandleW(NULL);
    WNDCLASSEXW wc;
    INITCOMMONCONTROLSEX icc;
    MONITORINFO mi;
    POINT pt;
    RECT rc;
    MSG msg;
    wchar_t title[MAX_PATH + 64];
    LVCOLUMNW col;
    int cx;
    const wchar_t *arg = NULL;
    BOOL viaIfeo = FALSE;
    int a;
    ZeroMemory(&O, sizeof(O));
    O.rc = 1;
    /* also the Debugger of OpenWith.exe (Image File Execution Options, set by the MyPE builder): Windows runs
       OpenWith.exe "<file>" for files without a program and OpenWith.exe -override "<file>" for "Choose another app";
       that program ends with E_INVALIDARG in WinPE, so the system starts "WinPE-ShellUI.exe openwith <OpenWith.exe> ..." */
    for (a = 2; a < argc; a++) {
        const wchar_t *n = PathFindFileNameW(argv[a]);
        if (a == 2 && !_wcsicmp(n, L"OpenWith.exe")) { viaIfeo = TRUE; continue; }
        if (viaIfeo && (!_wcsicmp(argv[a], L"-Embedding") || !_wcsicmp(argv[a], L"/Embedding")))
            return OpenWithComServer();                             /* started by COM: the file comes from the shell */
        if (viaIfeo && (argv[a][0] == L'-' || argv[a][0] == L'/')) continue;     /* -override ... */
        if (argv[a][0]) { arg = argv[a]; break; }
    }
    if (!arg) {
        if (viaIfeo) { Log(L"openwith: OpenWith.exe started without a file (ignored)"); return 0; }
        Message(L"WinPE-ShellUI.exe openwith <file>");
        return 2;
    }
    if (viaIfeo) Log(L"openwith: in place of OpenWith.exe");
    {
        DWORD n = GetFullPathNameW(arg, MAX_PATH, O.file, NULL);
        if (!n) wcsncpy_s(O.file, _countof(O.file), arg, _TRUNCATE);
        else if (n >= MAX_PATH) { Message(L"The path of the file is too long to open it with another program."); return 1; }
    }
    wcsncpy_s(O.ext, _countof(O.ext), PathFindExtensionW(O.file), _TRUNCATE);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    O.apps = (OwApp *)calloc(MAXAPPS, sizeof(OwApp));
    if (!O.apps) return 1;
    LoadRegistered();
    LoadStartMenu();
    icc.dwSize = sizeof(icc); icc.dwICC = ICC_LISTVIEW_CLASSES;
    InitCommonControlsEx(&icc);
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc); wc.lpfnWndProc = OwProc; wc.hInstance = hi; wc.lpszClassName = OW_CLASS;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW); wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    RegisterClassExW(&wc);
    GetCursorPos(&pt);
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi);
    O.hwnd = CreateWindowExW(WS_EX_CONTROLPARENT | WS_EX_DLGMODALFRAME, OW_CLASS, L"Open with", WS_POPUP | WS_CAPTION | WS_SYSMENU,
                             0, 0, 100, 100, NULL, NULL, hi, NULL);
    if (!O.hwnd) { free(O.apps); CoUninitialize(); return 1; }
    O.s = WindowDpi(O.hwnd) / 96.0;
    O.font = UiFont(O.s, 13, FW_NORMAL);
    O.bold = UiFont(O.s, 16, FW_SEMIBOLD);
    _snwprintf_s(title, _countof(title), _TRUNCATE, L"How do you want to open %s?", PathFindFileNameW(O.file));
    Ctl(L"STATIC", title, SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS, 0, IDO_TEXT, 16, 14, 408, 26);
    O.list = Ctl(WC_LISTVIEWW, L"", LVS_REPORT | LVS_NOCOLUMNHEADER | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_SHAREIMAGELISTS | WS_TABSTOP | WS_VSCROLL, WS_EX_CLIENTEDGE, IDO_LIST, 16, 48, 408, 300);
    _snwprintf_s(title, _countof(title), _TRUNCATE, L"Always use this app to open %s files", O.ext[0] ? O.ext : L"these");
    Ctl(L"BUTTON", title, BS_AUTOCHECKBOX | WS_TABSTOP, 0, IDO_ALWAYS, 16, 356, 408, 22);
    if (!O.ext[0] || IsProgramExt(O.ext)) EnableWindow(GetDlgItem(O.hwnd, IDO_ALWAYS), FALSE);
    Ctl(L"BUTTON", L"Browse...", WS_TABSTOP, 0, IDO_BROWSE, 16, 390, 100, 28);
    Ctl(L"BUTTON", L"OK", BS_DEFPUSHBUTTON | WS_TABSTOP, 0, IDO_OK, 228, 390, 94, 28);
    Ctl(L"BUTTON", L"Cancel", WS_TABSTOP, 0, IDO_CANCEL, 330, 390, 94, 28);
    EnumChildWindows(O.hwnd, SetFontCb, (LPARAM)O.font);
    SendDlgItemMessageW(O.hwnd, IDO_TEXT, WM_SETFONT, (WPARAM)O.bold, TRUE);
    ListView_SetExtendedListViewStyle(O.list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    cx = GetSystemMetrics(SM_CXICON);
    O.il = ImageList_Create(cx, cx, ILC_COLOR32 | ILC_MASK, 16, 16);
    ListView_SetImageList(O.list, O.il, LVSIL_SMALL);
    ZeroMemory(&col, sizeof(col));
    col.mask = LVCF_WIDTH; col.cx = OS(408) - GetSystemMetrics(SM_CXVSCROLL) - 6;
    ListView_InsertColumn(O.list, 0, &col);
    Fill();
    UiDarkWindow(O.hwnd);
    rc.left = 0; rc.top = 0; rc.right = OS(440); rc.bottom = OS(432);
    AdjustWindowRectEx(&rc, WS_POPUP | WS_CAPTION | WS_SYSMENU, FALSE, WS_EX_CONTROLPARENT | WS_EX_DLGMODALFRAME);
    SetWindowPos(O.hwnd, HWND_TOP, mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - (rc.right - rc.left)) / 2,
                 mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - (rc.bottom - rc.top)) / 2, rc.right - rc.left, rc.bottom - rc.top, 0);
    ShowWindow(O.hwnd, SW_SHOW);
    ForceForeground(O.hwnd);
    SetFocus(O.list);
    Log(L"openwith: %s (%d programs)", O.file, O.n);
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (IsDialogMessageW(O.hwnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (O.il) ImageList_Destroy(O.il);
    if (O.font) DeleteObject(O.font);
    if (O.bold) DeleteObject(O.bold);
    free(O.apps);
    CoUninitialize();
    return O.rc;
}
