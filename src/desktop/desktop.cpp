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
// desktop.cpp
//
// Martin Fuchs, 09.08.2003
//


#include <precomp.h>
#include <olectl.h>
#include <ole2.h>
#include "../resource.h"

#include "../taskbar/desktopbar.h"
#include "../taskbar/taskbar.h" // for PM_GET_LAST_ACTIVE
#include "../../common/bootstick.h"
#include <vector>

static DWORD WINAPI ShellExitGuard(LPVOID);   // "Restart shell" (defined with the desktop menu entries)
bool g_restart_requested = false;

enum WallPaperStyle {
    STYLE_WP_STRETCH = 0,
    STYLE_WP_TILE,
    STYLE_WP_CENTER
};


static BOOL (WINAPI *SetShellWindow)(HWND);
static BOOL (WINAPI *SetShellWindowEx)(HWND, HWND);



static BOOL CALLBACK SwitchDesktopEnumFct(HWND hwnd, LPARAM lparam)
{
    WindowSet &windows = *(WindowSet *)lparam;

    if (hwnd != g_Globals._hwndDesktopBar && hwnd != g_Globals._hwndDesktop)
        if (IsWindowVisible(hwnd))
            windows.insert(hwnd);

    return TRUE;
}

//default ingore contextmenu,tooltips and Windows 10's Metro Window
#define DEF_IGNORE_WINDOW_TITLES TEXT("")
#define DEF_IGNORE_WINDOW_CLASSES TEXT(";#32768;tooltips_class32;ApplicationFrameWindow;Windows.UI.Core.CoreWindow")

// exact entry of a ";a;b;c" list: find() also matched parts of a name, and every window without a title
bool WpsListHasToken(const String &list, LPCTSTR name)
{
    if (!*name) return false;
    size_t l = _tcslen(name);
    for (size_t b = 0; b <= list.length();) {
        size_t e = list.find(TEXT(';'), b);
        if (e == string_t::npos) e = list.length();
        if (e - b == l && !list.compare(b, l, name)) return true;
        b = e + 1;
    }
    return false;
}

static BOOL IsIgnoredWindow(HWND hwnd)
{
    String ignore_window_titles = JCFG2_DEF("JS_HOTKEY", "IGNORE_WINDOW_TITLES", TEXT("")).ToString();
    String ignore_window_classes = JCFG2_DEF("JS_HOTKEY", "IGNORE_WINDOW_CLASSES", TEXT("")).ToString();
    ignore_window_classes.append(DEF_IGNORE_WINDOW_CLASSES);
    TCHAR strbuffer[BUFFER_LEN] = { 0 };
    if (!GetWindowText(hwnd, strbuffer, BUFFER_LEN))
        strbuffer[0] = '\0';
    if (WpsListHasToken(ignore_window_titles, strbuffer)) {
        return TRUE;
    }
    LOG(strbuffer);
    if (!GetClassName(hwnd, strbuffer, BUFFER_LEN))
        strbuffer[0] = '\0';
    if (WpsListHasToken(ignore_window_classes, strbuffer)) {
        return TRUE;
    }
    LOG(strbuffer);
    return FALSE;
}

static BOOL CALLBACK MinimizeWindowEnumFct(HWND hwnd, LPARAM lparam)
{
    BOOL rc = FALSE;
    list<MinimizeStruct> &minimized = *(list<MinimizeStruct> *)lparam;

    if (hwnd == g_Globals._hwndDesktopBar || hwnd == g_Globals._hwndDesktop) return TRUE;
    DWORD style = GetWindowStyle(hwnd);
    DWORD ex_style = GetWindowExStyle(hwnd);
    if (IsWindowVisible(hwnd) && !IsIconic(hwnd) && (style & WS_MINIMIZEBOX) && !(ex_style & WS_EX_TOPMOST)) {
        if (IsIgnoredWindow(hwnd)) return TRUE;
        RECT rect;
        if (GetWindowRect(hwnd, &rect)) {
            // a monitor left of or above the main one has negative coordinates
            if (rect.right > rect.left && rect.bottom > rect.top) {
                minimized.push_back(MinimizeStruct(hwnd, style));
            }
        }
    }
    return TRUE;
}

// flag = SW_SHOWMINIMIZED or SW_SHOWNORMAL
static void ToggleWindows(list<MinimizeStruct> *windows, int flag)
{
    BOOL rc = FALSE;
    if (windows->empty()) return;
    for (list<MinimizeStruct>::const_reverse_iterator it = windows->rbegin();
    it != windows->rend(); ++it) {
        if (IsHungAppWindow(it->first)) {   // ShowWindow would wait for it and block the taskbar
            ShowWindowAsync(it->first, flag == SW_SHOWMINIMIZED ? SW_SHOWMINNOACTIVE :
                            it->second & WS_MAXIMIZE ? SW_MAXIMIZE : SW_RESTORE);
            continue;
        }
        if (flag == SW_SHOWMINIMIZED) {
            rc = ShowWindow(it->first, SW_SHOWMINNOACTIVE);
            if (rc == FALSE) {  //Some apps like TaskManager can't be minimized by ShowWindowAsync()
                PostMessage(it->first, WM_SYSCOMMAND, SC_MINIMIZE, 0);
            }
        } else {
            rc = ShowWindow(it->first, it->second & WS_MAXIMIZE ? SW_MAXIMIZE : SW_RESTORE);
            if (rc == FALSE) {
                PostMessage(it->first, WM_SYSCOMMAND, it->second & WS_MAXIMIZE ? SC_MAXIMIZE : SC_RESTORE, 0);
            }
        }
        Sleep(20);
    }
}

// minimize/restore all windows on the desktop
void Desktop::ToggleMinimize()
{
    LONG iAnimate;
    ANIMATIONINFO ami;
    ami.cbSize = sizeof(ANIMATIONINFO);
    SystemParametersInfo(SPI_GETANIMATION, sizeof(ami), &ami, FALSE);
    iAnimate = ami.iMinAnimate;
    ami.iMinAnimate = FALSE;
    SystemParametersInfo(SPI_SETANIMATION, sizeof(ami), &ami, FALSE);

    list<MinimizeStruct> &minimized = _minimized;
    list<MinimizeStruct> new_minimized;
    EnumWindows(MinimizeWindowEnumFct, (LPARAM)&new_minimized);
    if (new_minimized.empty()) {
        //restore minimized windows
        ToggleWindows(&minimized, SW_SHOWNORMAL);
        minimized.clear();
    } else {
        ToggleWindows(&new_minimized, SW_SHOWMINIMIZED);
        minimized = new_minimized;
    }

    ami.iMinAnimate = iAnimate;
    SystemParametersInfo(SPI_SETANIMATION, sizeof(ami), &ami, FALSE);
}


BOOL IsAnyDesktopRunning()
{
    HINSTANCE hUser32 = GetModuleHandle(TEXT("user32"));

    SetShellWindow = (BOOL(WINAPI *)(HWND)) GetProcAddress(hUser32, "SetShellWindow");
    SetShellWindowEx = (BOOL(WINAPI *)(HWND, HWND)) GetProcAddress(hUser32, "SetShellWindowEx");

    return GetShellWindow() != 0;
}

/*
BackgroundWindow::BackgroundWindow(HWND hwnd)
 :  super(hwnd)
{
     // set background brush for the short moment of displaying the
     // background color while moving foreground windows
#ifdef _WIN64
    SetClassLongPtr(hwnd, GCLP_HBRBACKGROUND, COLOR_BACKGROUND+1);
#else
    SetClassLongPtr(hwnd, GCLP_HBRBACKGROUND, COLOR_BACKGROUND+1);
#endif

    _display_version = RegGetDWORDValue(HKEY_CURRENT_USER, TEXT("Control Panel\\Desktop"), TEXT("PaintDesktopVersion"), 1);
}


LRESULT BackgroundWindow::WndProc(UINT nmsg, WPARAM wparam, LPARAM lparam)
{
    switch(nmsg) {
      case WM_ERASEBKGND:
        DrawDesktopBkgnd((HDC)wparam);
        return TRUE;

      case WM_MBUTTONDBLCLK:
        // Imagelist icons are missing if MainFrame::Create() is called directly from here!
        // explorer_show_frame(SW_SHOWNORMAL);
        PostMessage(g_Globals._hwndDesktop, nmsg, wparam, lparam);
        break;

      case PM_DISPLAY_VERSION:
        if (lparam || wparam) {
            DWORD or_mask = wparam;
            DWORD reset_mask = LOWORD(lparam);
            DWORD xor_mask = HIWORD(lparam);
            _display_version = ((_display_version&~reset_mask) | or_mask) ^ xor_mask;
            RegSetDWORDValue(HKEY_CURRENT_USER, TEXT("Control Panel\\Desktop"), TEXT("PaintDesktopVersion"), _display_version);
            ///@todo Changing the PaintDesktopVersion-Flag needs a restart of the shell -> display a message box
            InvalidateRect(_hwnd, NULL, TRUE);
        }
        return _display_version;

      default:
        return super::WndProc(nmsg, wparam, lparam);
    }

    return 0;
}

void BackgroundWindow::DrawDesktopBkgnd(HDC hdc)
{
    PaintDesktop(hdc);
    return;

    //special solid background
    HBRUSH bkgndBrush = CreateSolidBrush(RGB(0,32,160));    // dark blue
    FillRect(hdc, &rect, bkgndBrush);
    DeleteBrush(bkgndBrush);

}
*/

static void NotifySetWorkArea() {
    int height = JCfg_GetDesktopBarHeight();
    RECT work_area = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) - height };
    SystemParametersInfo(SPI_SETWORKAREA, 0, &work_area, 0);
    PostMessage(HWND_BROADCAST, WM_SETTINGCHANGE, SPI_SETWORKAREA, 0);
    SendMessage(g_Globals._hwndShellView, WM_SETTINGCHANGE, SPI_SETWORKAREA, 0);
}

AM_DesktopShellWindow::AM_DesktopShellWindow(HWND hwnd)
    : super(hwnd)
{
}

HWND AM_DesktopShellWindow::Create()
{
    static WindowClass wcDesktopShellWindow(TEXT("ApplicationManager_DesktopShellWindow"));
    HWND hwndAM = Window::Create(WINDOW_CREATOR(AM_DesktopShellWindow),
        WS_EX_NOACTIVATE, wcDesktopShellWindow, TEXT(""), WS_POPUP,
        0, 0, 0, 0, 0);
    return hwndAM;
}

DesktopWindow::DesktopWindow(HWND hwnd)
    :  super(hwnd)
{
    _pShellView = NULL;
    _pFolderView = NULL;
    _hSHNotify = 0;
    _pDesktopShellView = NULL;
    _hAccel = LoadAccelerators(g_Globals._hInstance, MAKEINTRESOURCE(IDA_DESKTOP));
}

DesktopWindow::~DesktopWindow()
{
    RegisterHotkeys(TRUE);

    if (_hSHNotify != 0)
        SHChangeNotifyDeregister(_hSHNotify);
    if (_pShellView)
        _pShellView->Release();

    if (_pFolderView)
        _pFolderView->Release();
}


// The View settings of the desktop (icon size, auto arrange, align to grid, show icons) chosen in its menu are kept
// across a restart of the shell in HKCU\Software\WinPE-Shell\Desktop (HKCU lives in RAM: for this boot only).
#define DESKVIEW_KEY TEXT("Software\\WinPE-Shell\\Desktop")
static bool ReadDeskView(const TCHAR *name, DWORD &v)
{
    DWORD cb = sizeof(v);
    return RegGetValue(HKEY_CURRENT_USER, DESKVIEW_KEY, name, RRF_RT_REG_DWORD, NULL, &v, &cb) == ERROR_SUCCESS;
}

static void SaveDeskView(IShellView *view)
{
    HKEY k;
    if (RegCreateKeyEx(HKEY_CURRENT_USER, DESKVIEW_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) != ERROR_SUCCESS) return;
    IFolderView2 *fv = NULL;
    HRESULT hr = view ? view->QueryInterface(IID_IFolderView2, (void **)&fv) : E_POINTER;
    DWORD flags = 0;
    FOLDERVIEWMODE mode = FVM_ICON;
    int size = 0;
    if (SUCCEEDED(hr)) {
        hr = fv->GetCurrentFolderFlags(&flags);
        if (SUCCEEDED(hr)) hr = fv->GetViewModeAndIconSize(&mode, &size);
        fv->Release();
    }
    if (SUCCEEDED(hr)) {
        DWORD m = (DWORD)mode, s = (DWORD)size;
        RegSetValueEx(k, TEXT("viewflags"), 0, REG_DWORD, (const BYTE *)&flags, sizeof(flags));
        RegSetValueEx(k, TEXT("viewmode"), 0, REG_DWORD, (const BYTE *)&m, sizeof(m));
        RegSetValueEx(k, TEXT("iconsize"), 0, REG_DWORD, (const BYTE *)&s, sizeof(s));
        LOG(FmtString(TEXT("desktop: view kept (flags 0x%08x, mode %d, icon size %d)"), flags, (int)mode, size));
    }
    DWORD e = (DWORD)hr;    // 0 = kept; otherwise why not (diagnostics)
    RegSetValueEx(k, TEXT("result"), 0, REG_DWORD, (const BYTE *)&e, sizeof(e));
    RegCloseKey(k);
}

HWND DesktopWindow::Create()
{
    static IconWindowClass wcDesktop(TEXT("Progman"), IDI_WINXSHELL, CS_DBLCLKS);
    /* (disabled because of small ugly temporary artefacts when hiding start menu)
    wcDesktop.hbrBackground = (HBRUSH)(COLOR_BACKGROUND+1); */
    wcDesktop.hbrBackground = CreateSolidBrush(DESKTOP_BKCOLOR());

    int width = GetSystemMetrics(SM_CXSCREEN);
    int height = GetSystemMetrics(SM_CYSCREEN);

    HWND hwndDesktop = Window::Create(WINDOW_CREATOR(DesktopWindow),
                                      WS_EX_TOOLWINDOW, wcDesktop, TEXT("Program Manager"), WS_POPUP | WS_VISIBLE, //|WS_CLIPCHILDREN for SDI frames
                                      0, 0, width, height, 0);

    // work around to display desktop bar in Wine
    ShowWindow(GET_WINDOW(DesktopWindow, hwndDesktop)->_desktopBar, SW_SHOW);

    // work around for Windows NT, Win 98, ...
    // Without this the desktop has mysteriously only a size of 800x600 pixels.
    MoveWindow(hwndDesktop, 0, 0, width, height, TRUE);

    return hwndDesktop;
}

#define WM_SHNOTIFY  (WM_USER+0x1)

// size of the main display the desktop was made for: set at the start, so that the first change is noticed as well
static LPARAM s_lastSize = 0;

LRESULT DesktopWindow::Init(LPCREATESTRUCT pcs)
{
    if (super::Init(pcs))
        return 1;

    s_lastSize = MAKELPARAM(GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));

    HRESULT hr = GetDesktopFolder()->CreateViewObject(_hwnd, IID_IShellView, (void **)&_pShellView);
    /* also possible:
        SFV_CREATE sfv_create;

        sfv_create.cbSize = sizeof(SFV_CREATE);
        sfv_create.pshf = GetDesktopFolder();
        sfv_create.psvOuter = NULL;
        sfv_create.psfvcb = NULL;

        HRESULT hr = SHCreateShellFolderView(&sfv_create, &_pShellView);
    */
    HWND hWndView = 0;

    if (SUCCEEDED(hr)) {
        FOLDERSETTINGS fs;
        int defaultFlags = 0;
        fs.ViewMode = JCFG2_DEF("JS_DESKTOP", "viewmode", FVM_ICON).ToInt();
        defaultFlags = FWF_DESKTOP | FWF_ALIGNLEFT | FWF_NOCLIENTEDGE | FWF_NOSCROLL | FWF_BESTFITWINDOW | FWF_SNAPTOGRID; //|FWF_AUTOARRANGE;
        fs.fFlags = JCFG2_DEF("JS_DESKTOP", "viewflags", defaultFlags).ToInt();
        DWORD keptFlags = 0, keptMode = 0, keptSize = 0;
        bool kept = ReadDeskView(TEXT("viewflags"), keptFlags);
        if (kept) {   // the View menu of the last shell of this boot
            fs.fFlags = keptFlags;
            if (ReadDeskView(TEXT("viewmode"), keptMode)) fs.ViewMode = keptMode;
            ReadDeskView(TEXT("iconsize"), keptSize);
        }
        /* PositionIcons() need remove FWF_SNAPTOGRID flag, but set the flag after the
           view be created need use IFolderView2 interface in windows vista or later. */
        ClientRect rect(_hwnd);

        hr = _pShellView->CreateViewWindow(NULL, &fs, this, &rect, &hWndView);

        ///@todo use IShellBrowser::GetViewStateStream() to restore previous view state -> see SHOpenRegStream()

        if (SUCCEEDED(hr)) {
            g_Globals._hwndShellView = hWndView;

            int iconSize = JCFG2_DEF("JS_DESKTOP", "iconsize", 0).ToInt();
            if (kept && keptSize > 0) iconSize = (int)keptSize;
            if (iconSize > 0 || kept) {
                IFolderView2 *pFolderView = NULL;
                hr = _pShellView->QueryInterface(IID_IFolderView2, (void**)&pFolderView);
                if (SUCCEEDED(hr)) {
                    if (iconSize > 0) pFolderView->SetViewModeAndIconSize((FOLDERVIEWMODE)fs.ViewMode, iconSize);
                    // flags CreateViewWindow does not apply on its own (auto arrange, hide icons)
                    if (kept) pFolderView->SetCurrentFolderFlags(FWF_AUTOARRANGE | FWF_NOICONS | FWF_SNAPTOGRID, keptFlags);
                    pFolderView->Release();
                }
            }
            // subclass shellview window
            _pDesktopShellView = new DesktopShellView(hWndView, _pShellView);

            _pShellView->UIActivate(SVUIA_ACTIVATE_FOCUS);

            /*
                IShellView2* pShellView2;

                hr = _pShellView->QueryInterface(IID_IShellView2, (void**)&pShellView2);

                SV2CVW2_PARAMS params;
                params.cbSize = sizeof(SV2CVW2_PARAMS);
                params.psvPrev = _pShellView;
                params.pfs = &fs;
                params.psbOwner = this;
                params.prcView = &rect;
                params.pvid = params.pvid;//@@

                hr = pShellView2->CreateViewWindow2(&params);
                params.pvid;
            */
        }
    }

    if (JCFG2_DEF("JS_DESKTOP", "shellwindow", true).ToBool() != FALSE) {
        if (hWndView && SetShellWindowEx)
            SetShellWindowEx(_hwnd, hWndView);
        else if (SetShellWindow)
            SetShellWindow(_hwnd);
    }

    SHChangeNotifyEntry ps;
    LPITEMIDLIST pidlDesktop = NULL;
    SHGetSpecialFolderLocation(NULL, CSIDL_DESKTOP, &pidlDesktop);
    ps.pidl = pidlDesktop;
    ps.fRecursive = FALSE;
    int fSources = SHCNRF_ShellLevel;
    if (JCFG3_DEF("JS_DESKTOP", "cascademenu", "WinXNew", TEXT("")).ToString() != TEXT("")) {
        fSources |= SHCNRF_InterruptLevel;
    }
    _hSHNotify = SHChangeNotifyRegister(_hwnd, fSources,
                                        SHCNE_CREATE | SHCNE_MKDIR, WM_SHNOTIFY, 1, &ps);
    CoTaskMemFree(pidlDesktop);

    // create the explorer bar
    if (!JCFG_NOTASKBAR()) {
        _desktopBar = DesktopBar::Create();
        g_Globals._hwndDesktopBar = _desktopBar;
    } else {
        NotifySetWorkArea();
    }

    RegisterHotkeys();
    return 0;
}


#define AUTOREGISTERHOTKEY(unreg, hwnd, id,fsModifiers, vk)\
  if (!unreg) RegisterHotKey(hwnd, id,fsModifiers, vk);\
  else UnregisterHotKey(hwnd, id);

void DesktopWindow::RegisterHotkeys(BOOL unreg)
{
    // register hotkey WIN+E opening explorer
    AUTOREGISTERHOTKEY(unreg, _hwnd, IDHK_EXPLORER, MOD_WIN, 'E');
    AUTOREGISTERHOTKEY(unreg, _hwnd, IDHK_RUN, MOD_WIN, 'R');
    // no Win+L: WinPE has no logon session to lock or sign out of (it opened a log off dialog)
    if (g_Globals._hwndDesktopBar == (HWND)0 && !JCFG_NOSHOWDESKTOP()) {
        AUTOREGISTERHOTKEY(unreg, _hwnd, IDHK_DESKTOP, MOD_WIN, 'D');
    }
    // Print Screen runs JS_HOTKEY.printscreen (e.g. a screen snip tool); only when one is configured
    if (!JCFG3_DEF("JS_HOTKEY", "printscreen", "command", TEXT("")).ToString().empty()) {
        AUTOREGISTERHOTKEY(unreg, _hwnd, IDHK_PRINTSCREEN, 0, VK_SNAPSHOT);
    }
    ///@todo register all common hotkeys
}

void DesktopWindow::ProcessHotKey(int id_hotkey)
{
    switch (id_hotkey) {
    case IDHK_EXPLORER:
        explorer_open_frame(SW_SHOWNORMAL);
        break;

    case IDHK_RUN:
        if (!WpsNoRun())
            ShowLaunchDialog(_hwnd);
        break;

    case IDHK_DESKTOP:
         g_Globals._desktop.ToggleMinimize();
        break;

    case IDHK_PRINTSCREEN:
        WpsRunConfigured(_hwnd, TEXT("JS_HOTKEY"), TEXT("printscreen"));
        break;
    //@todo implement all common hotkeys
    }
}

int VK_WIN_HOOK()
{
    String winhotkey = JCFG2_DEF("JS_HOTKEY", "WIN", TEXT("")).ToString();
    if (winhotkey.empty()) return 0;

    winhotkey.toUpper();
    String key1, key2;
    size_t pos = winhotkey.find(TEXT("+"));
    if (pos == string_t::npos) return -1;
    key1 = winhotkey.substr(0, pos);
    key2 = winhotkey.substr(pos + 1, winhotkey.length() - pos - 1);

    BYTE bVkey1 = 0;
    if (key1 == TEXT("WIN")) {
        bVkey1 = VK_LWIN;
    } else if (key1 == TEXT("SHIFT")) {
        bVkey1 = VK_SHIFT;
    } else if (key1 == TEXT("CTRL")) {
        bVkey1 = VK_CONTROL;
    } else if (key1 == TEXT("ALT")) {
        bVkey1 = VK_MENU;
    }
    BYTE bVkey2 = 0;
    if (key2.length() >= 2 && key2.at(0) == TEXT('F')) {
        bVkey2 = (BYTE)(VK_F1 + _wtoi(key2.substr(1).c_str()));
        if (bVkey2 < VK_F1 || bVkey2 > VK_F12) bVkey2 = 0;
    } else {
        bVkey2 = (BYTE)(key2.at(0));
        if (bVkey2 < TEXT('A') || bVkey2 > TEXT('Z')) bVkey2 = 0;
    }
    if (bVkey1 == 0 || bVkey2 == 0) return -1;

    keybd_event(bVkey1, 0, 0, 0);
    keybd_event(bVkey2, 0, 0, 0);
    keybd_event(bVkey2, 0, KEYEVENTF_KEYUP, 0);
    keybd_event(bVkey1, 0, KEYEVENTF_KEYUP, 0);
    return 1;
}

static TCHAR *SHNotify_GetEventStr(UINT dwEventID)
{
    TCHAR *sEvent = NULL;

    switch (dwEventID) {
    case SHCNE_RENAMEITEM: sEvent = TEXT("SHCNE_RENAMEITEM");break;       //&H1
    case SHCNE_CREATE: sEvent = TEXT("SHCNE_CREATE");break;           //&H2
    case SHCNE_DELETE: sEvent = TEXT("SHCNE_DELETE");break;           //&H4
    case SHCNE_MKDIR: sEvent = TEXT("SHCNE_MKDIR");break;            //&H8
    case SHCNE_RMDIR: sEvent = TEXT("SHCNE_RMDIR");break;            //&H10
    case SHCNE_MEDIAINSERTED: sEvent = TEXT("SHCNE_MEDIAINSERTED");break;    //&H20
    case SHCNE_MEDIAREMOVED: sEvent = TEXT("SHCNE_MEDIAREMOVED");break;     //&H40
    case SHCNE_DRIVEREMOVED: sEvent = TEXT("SHCNE_DRIVEREMOVED");break;     //&H80
    case SHCNE_DRIVEADD: sEvent = TEXT("SHCNE_DRIVEADD");break;         //&H100
    case SHCNE_NETSHARE: sEvent = TEXT("SHCNE_NETSHARE");break;         //&H200
    case SHCNE_NETUNSHARE: sEvent = TEXT("SHCNE_NETUNSHARE");break;       //&H400
    case SHCNE_ATTRIBUTES: sEvent = TEXT("SHCNE_ATTRIBUTES");break;       //&H800
    case SHCNE_UPDATEDIR: sEvent = TEXT("SHCNE_UPDATEDIR");break;        //&H1000
    case SHCNE_UPDATEITEM: sEvent = TEXT("SHCNE_UPDATEITEM");break;       //&H2000
    case SHCNE_SERVERDISCONNECT: sEvent = TEXT("SHCNE_SERVERDISCONNECT");break; //&H4000
    case SHCNE_UPDATEIMAGE: sEvent = TEXT("SHCNE_UPDATEIMAGE");break;      //&H8000&
    case SHCNE_DRIVEADDGUI: sEvent = TEXT("SHCNE_DRIVEADDGUI");break;      //&H10000
    case SHCNE_RENAMEFOLDER: sEvent = TEXT("SHCNE_RENAMEFOLDER");break;     //&H20000
    case SHCNE_FREESPACE: sEvent = TEXT("SHCNE_FREESPACE");break;        //&H40000
    case SHCNE_EXTENDED_EVENT: sEvent = TEXT("SHCNE_EXTENDED_EVENT");break;   //&H4000000
    case SHCNE_ASSOCCHANGED: sEvent = TEXT("SHCNE_ASSOCCHANGED");break;     //&H8000000
    case SHCNE_DISKEVENTS: sEvent = TEXT("SHCNE_DISKEVENTS");break;       //&H2381F
    case SHCNE_GLOBALEVENTS: sEvent = TEXT("SHCNE_GLOBALEVENTS");break;     //&HC0581E0
    case SHCNE_ALLEVENTS: sEvent = TEXT("SHCNE_ALLEVENTS");break;        //&H7FFFFFFF
    case SHCNE_INTERRUPT: sEvent = TEXT("SHCNE_INTERRUPT");break;        //&H80000000
    }

    return sEvent;
}

typedef struct {
    LPITEMIDLIST dwItem1;    // dwItem1 contains the previous PIDL or name of the folder. 
    LPITEMIDLIST dwItem2;    // dwItem2 contains the new PIDL or name of the folder. 
} SHNOTIFYSTRUCT;

static void GetDisplayNameFromPIDL(LPITEMIDLIST pidl)
{
    SHFILEINFO psfi = { 0 };
    TCHAR buffer[MAX_PATH] = { 0 };
    if (!SHGetPathFromIDList(pidl, buffer)) return;
    _log_(buffer);
    SHGetFileInfo(buffer, 0, &psfi, sizeof(psfi), SHGFI_DISPLAYNAME);
    _log_(psfi.szDisplayName);
}


//handler create folder/file on Desktop,
//make it be renaming in the position where contextmenu showed.
void DesktopWindow::NotificationReceipt(WPARAM wparam, LPARAM lparam)
{
    if (!_pDesktopShellView || !_pShellView || !wparam) return;     // no desktop view, or already gone
    POINT pt = _pDesktopShellView->GetMenuCursorPos();
    if (pt.x == -1) return;

    HRESULT hr = S_OK;
    TCHAR *eventname = SHNotify_GetEventStr((UINT)lparam);
    _log_(eventname);
    SHNOTIFYSTRUCT shns;
    CopyMemory(&shns, (void *)wparam, sizeof(shns));
    if (shns.dwItem1) {
        GetDisplayNameFromPIDL(shns.dwItem1);
        if (_pFolderView == NULL) {
            IFolderView2 *pfv = NULL;
            hr = _pShellView->QueryInterface(IID_IFolderView2, (void**)&pfv);
            if (SUCCEEDED(hr)) {
                _pFolderView = pfv;
            }
        }
        int item = 0;

        if (_pFolderView) {
            hr = _pFolderView->GetSelectedItem(0, &item);
            if (hr != S_OK) {   // no desktop item selected
                _pFolderView->SelectAndPositionItems(1, (LPCITEMIDLIST *)&shns.dwItem1, &pt, SVSI_EDIT | SVSI_DESELECTOTHERS);
            }
        }
        _pDesktopShellView->SetMenuCursorPos(-1, -1);
    }
    if (shns.dwItem2)
        GetDisplayNameFromPIDL(shns.dwItem2);
}

LRESULT DesktopWindow::WndProc(UINT nmsg, WPARAM wparam, LPARAM lparam)
{
    //_log_(FmtString(TEXT("%d 0x%x 0x%x"), nmsg, wparam, lparam));
    switch (nmsg) {
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDBLCLK:
        explorer_show_frame(SW_SHOWNORMAL);
        break;

    case WM_HOTKEY:
        ProcessHotKey((int)wparam);
        break;

    case WM_DISPLAYCHANGE: {
        MoveWindow(_hwnd, 0, 0, LOWORD(lparam), HIWORD(lparam), TRUE);
        MoveWindow(g_Globals._hwndShellView, 0, 0, LOWORD(lparam), HIWORD(lparam), TRUE);
        MoveWindow(_desktopBar, 0, HIWORD(lparam) - DESKTOPBARBAR_HEIGHT, LOWORD(lparam), DESKTOPBARBAR_HEIGHT, TRUE);
        SendMessage(g_Globals._hwndShellView, WM_DISPLAYCHANGE, wparam, lparam);
        // a resolution change of the main display (Display window, or a program that switches the mode itself)
        // leaves black squares in the icons of the desktop and the taskbar (PC test 2026-11-27, 4K -> Full HD);
        // a shell restart redraws them. Debounced: several changes in a row (a layout apply) give one restart.
        if (lparam != s_lastSize && JCFG2_DEF("JS_DESKTOP", "restart_on_resolution_change", true).ToBool()) {
            _log_(FmtString(TEXT("WinPE-Shell: resolution %ux%u -> %ux%u, shell restart in 2 s"),
                            LOWORD(s_lastSize), HIWORD(s_lastSize), LOWORD(lparam), HIWORD(lparam)));
            SetTimer(_hwnd, ID_TIMER_RES_RESTART, 2000, NULL);
        }
        s_lastSize = lparam;
        break;
    }

    case WM_TIMER:
        if (wparam == ID_TIMER_RES_RESTART) {
            KillTimer(_hwnd, ID_TIMER_RES_RESTART);
            if (!g_restart_requested) PostMessage(_hwnd, PM_WPS_RESTART_SHELL, 0, 0);
            return 0;
        }
        return super::WndProc(nmsg, wparam, lparam);

    case WM_GETISHELLBROWSER:
        return (LRESULT)static_cast<IShellBrowser *>(this);

    case WM_DESTROY:

        SaveDeskView(_pShellView);

        if (SetShellWindow)
            SetShellWindow(0);
        break;

    case WM_CLOSE:   // also Alt+F4 on the desktop (SC_CLOSE -> WM_CLOSE): shutdown dialog (JS_STARTMENU.commands.shutdown)
        ShowExitWindowsDialog(_hwnd);
        break;

    case PM_WPS_RESTART_SHELL: {
        if (g_desktopDragging) {    // the drag loop runs on this thread and still uses the desktop view: later
            SetTimer(_hwnd, ID_TIMER_RES_RESTART, 1000, NULL);
            return 0;
        }
        // "Restart shell": clean exit (as the taskbar's terminate command), the launcher restarts the shell.
        g_restart_requested = true;     // exit code WPS_EXIT_RESTART_REQUESTED (explorer.cpp)
        HANDLE guard = CreateThread(NULL, 0, ShellExitGuard, NULL, 0, NULL);
        if (guard) CloseHandle(guard);
        _log_(TEXT("WinPE-Shell: restart shell requested - exiting"));
        if (g_Globals._hwndShellView) SaveDesktopLayout(::GetWindow(g_Globals._hwndShellView, GW_CHILD));   // the new shell puts it back
        SaveDeskView(_pShellView);      // View menu settings, also put back by the new shell
        if (g_Globals._hwndDesktopBar) DestroyWindow(g_Globals._hwndDesktopBar);   // its destructor posts WM_QUIT
        DestroyWindow(_hwnd);
        return 0;   // no member access after DestroyWindow
    }

    case WM_SYSCOMMAND:
        if (wparam == SC_TASKLIST) {
            if (VK_WIN_HOOK() == 0 && _desktopBar) {
                SendMessage(_desktopBar, nmsg, wparam, lparam);
            }
        }
        goto def;

    case WM_SYSCOLORCHANGE:
        // redraw background window - it's done by system
        //InvalidateRect(g_Globals._hwndShellView, NULL, TRUE);

        // forward message to common controls
        SendMessage(g_Globals._hwndShellView, WM_SYSCOLORCHANGE, 0, 0);
        SendMessage(_desktopBar, WM_SYSCOLORCHANGE, 0, 0);
        break;

    case WM_SETTINGCHANGE:
        SendMessage(g_Globals._hwndShellView, nmsg, wparam, lparam);
        break;

    case PM_TRANSLATE_MSG: {
        /* TranslateAccelerator is called for all explorer windows that are open
           so we have to decide if this is the correct recipient */
        LPMSG lpmsg = (LPMSG)lparam;
        HWND hwnd = lpmsg->hwnd;

        while (hwnd) {
            if (hwnd == _hwnd)
                break;

            hwnd = GetParent(hwnd);
        }

        if (hwnd) {
            int rc = TranslateAccelerator(g_Globals._hwndShellView, _hAccel, lpmsg);
            if (rc != 0) return true;
            return _pShellView && _pShellView->TranslateAccelerator(lpmsg) == S_OK;
        }
        return false;
    }
    case WM_SHNOTIFY: {
        NotificationReceipt(wparam, lparam);
        goto def;
    }
default: def:
        return super::WndProc(nmsg, wparam, lparam);
    }

    return 0;
}

CRITICAL_SECTION wpcs;

extern int OpenShellFolders(HWND hwnd, LPIDA pida);
HRESULT DesktopWindow::OnDefaultCommand(LPIDA pida)
{
#ifndef ROSSHELL    // in shell-only-mode fall through and let shell32 handle the command
    if (OpenShellFolders(NULL, pida))
        return S_OK;
#endif
    return E_NOTIMPL;
}

#define ICON_ALGORITHM_DEF 0
#define ID_TIMER_ADJUST_ICONPOSITION 815

// Desktop icon spacing: the shell view takes it from the system icon metrics, which do not follow a live scale change
// (icons overlapped, labels cut off). The cell is computed here from the real icon size and label font instead, and
// replaces every spacing the shell view sets.
static IShellView *s_deskShellView = NULL;     // the view of the desktop list (set by DesktopShellView)

static LPARAM DesktopIconSpacing(HWND lv)
{
    int cx = 0, cy = 0;
    // the icon size of the view (View menu, Ctrl+Shift+1..4; logical pixels): the image list of the list does not follow
    // a size changed while the desktop runs (medium icons got the cell of 46 px icons, VM test 2026-12-09)
    if (s_deskShellView) {
        IFolderView2 *fv = NULL;
        FOLDERVIEWMODE mode;
        int size = 0;
        if (SUCCEEDED(s_deskShellView->QueryInterface(IID_IFolderView2, (void **)&fv))) {
            if (SUCCEEDED(fv->GetViewModeAndIconSize(&mode, &size)) && size > 0 && size <= 256)
                cx = cy = DPI_SX(size);
            fv->Release();
        }
    }
    HIMAGELIST il = cx > 0 ? NULL : ListView_GetImageList(lv, LVSIL_NORMAL);
    if (cx <= 0 && (!il || !ImageList_GetIconSize(il, &cx, &cy) || cx <= 0 || cy <= 0)) {
        cx = GetSystemMetrics(SM_CXICON);
        cy = GetSystemMetrics(SM_CYICON);
    }

    int line = cy / 3;      // label line height
    HDC hdc = GetDC(lv);
    if (hdc) {
        HFONT font = (HFONT)SendMessage(lv, WM_GETFONT, 0, 0);
        HGDIOBJ old = font ? SelectObject(hdc, font) : NULL;
        TEXTMETRIC tm;
        if (GetTextMetrics(hdc, &tm)) line = tm.tmHeight;
        if (old) SelectObject(hdc, old);
        ReleaseDC(lv, hdc);
    }
    // width: room for a label wider than the icon; height: icon + two label lines + a gap
    return MAKELPARAM(cx * 7 / 4, cy + 2 * line + cy / 3);
}

// Icon positions across a refresh (F5, Refresh in the menu): the shell view empties its list and fills it again with every
// icon in a free place, so icons the user moved went back. A refresh is WM_SETREDRAW(FALSE) with the icons still there,
// the list emptied, WM_SETREDRAW(TRUE): the positions are taken at the first message and put back (by name) once the
// list is full again. Other redraw pauses (a sort chosen in the menu, new items) do not empty the list and stay as they are.
// The same at a shell restart (display scale or resolution changed, Restart shell): the layout is saved when the shell
// exits and put back when the new desktop is full, for each icon cell size and screen size (a layout made at 150% does not
// fit 175%: going back to 150% brings the 150% layout back). In the registry, i.e. in RAM until the PE restarts.
#define ID_TIMER_RESTORE_POSITIONS 816
// icon size changed in the View menu (or Ctrl+Shift+1..4): the view changes it through the IListView interface of the
// list, without any window message, and the list takes the system spacing for it (medium icons in 80 px cells, VM test
// 2026-12-09). After the list painted, the cell is checked against the icon size of the view and set again, and the
// icons are put on the grid of the new cell.
#define ID_TIMER_SPACING_RECHECK 817
static std::map<std::wstring, POINT> s_refreshPos;
bool g_desktopDragging = false;
static bool s_refreshArmed = false, s_refreshEmptied = false;
static bool s_layoutPending = false;    // new desktop: take the positions from the saved layout
static bool s_restorePending = false;   // the restore timer runs: the view may still fill the list in batches
static std::wstring s_layoutKey;        // cell and screen size the positions in the list were made for ("": none)
static DWORD s_appliedCell = 0;         // icon cell this code gave the list last
static int s_refreshTicks = 0, s_refreshLastCount = -1;

// item keys: the label, a tab and a number for the 2nd, 3rd ... item with the same label (a.txt / a.lnk with extensions
// hidden, a shortcut on the user and on the public desktop): a file name has no tab
static std::vector<std::wstring> DesktopItemKeys(HWND lv)
{
    std::vector<std::wstring> keys;
    std::map<std::wstring, int> seen;
    int n = ListView_GetItemCount(lv);
    WCHAR name[MAX_PATH];
    for (int i = 0; i < n; ++i) {
        name[0] = 0;
        ListView_GetItemText(lv, i, 0, name, MAX_PATH);
        std::wstring k = name;
        int c = name[0] ? ++seen[k] : 0;
        if (c > 1) k += L"\t" + std::to_wstring(c);
        keys.push_back(k);
    }
    return keys;
}

static std::wstring DesktopLayoutKey(HWND lv)
{
    DWORD sp = ListView_GetItemSpacing(lv, FALSE);
    RECT rc = { 0 };
    GetClientRect(lv, &rc);
    WCHAR key[160];
    swprintf_s(key, L"Software\\MyPE\\WinPE-Shell\\Desktop\\Positions\\%ux%u-%dx%d", LOWORD(sp), HIWORD(sp), rc.right, rc.bottom);
    return key;
}

// New item from New > ... in the desktop menu: the view starts renaming it (LVM_EDITLABEL); it goes where the menu was
// opened, as in Explorer (the view does not know that point: the menu is the shell's)
static POINT s_newItemPt;
static DWORD s_newItemUntil = 0;
static int s_newItemCount = 0;

void ExpectNewDesktopItemAt(HWND lv, POINT screen)
{
    s_newItemPt = screen;
    ScreenToClient(lv, &s_newItemPt);
    s_newItemCount = ListView_GetItemCount(lv);
    s_newItemUntil = GetTickCount() + 5000;
}

// at LVN_BEGINLABELEDIT (the list places the rename box on the item afterwards)
void PlaceNewDesktopItem(HWND lv, int item)
{
    bool expected = s_newItemUntil && (int)(s_newItemUntil - GetTickCount()) > 0 && ListView_GetItemCount(lv) > s_newItemCount;
    s_newItemUntil = 0;
    POINT pos;
    RECT icon;
    if (!expected || item < 0 || !ListView_GetItemPosition(lv, item, &pos) || !ListView_GetItemRect(lv, item, &icon, LVIR_ICON))
        return;
    // icon centre on the point, then on the grid (the item is in a free grid cell now): placed off the grid, the list put
    // the rename box there and moved the icon onto the grid only afterwards, away from its box
    int x = s_newItemPt.x - ((icon.left + icon.right) / 2 - pos.x);
    int y = s_newItemPt.y - ((icon.top + icon.bottom) / 2 - pos.y);
    DWORD sp = ListView_GetItemSpacing(lv, FALSE);
    int cx = LOWORD(sp), cy = HIWORD(sp);
    if (cx > 0 && cy > 0) {
        int ox = ((pos.x % cx) + cx) % cx, oy = ((pos.y % cy) + cy) % cy;
        x = ox + (int)floor((double)(x - ox) / cx + 0.5) * cx;
        y = oy + (int)floor((double)(y - oy) / cy + 0.5) * cy;
    }
    ListView_SetItemPosition32(lv, item, x, y);
    DesktopLayoutChanged(lv);
}

// called before the cell size or the list size changes (key of the old layout) and when the shell restarts
// Only when the positions in the list were made for the current cell and screen size: after a change the list keeps the
// old positions until the user moves an icon (DesktopLayoutChanged), and they must not replace the layout of the new size.
void SaveDesktopLayout(HWND lv)
{
    if (!lv || s_layoutPending || ListView_GetItemCount(lv) <= 0)   // pending: the saved layout is not back yet
        return;
    std::wstring key = DesktopLayoutKey(lv);
    if (key != s_layoutKey)
        return;
    RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str());
    HKEY hk;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, NULL, 0, KEY_SET_VALUE, NULL, &hk, NULL) != ERROR_SUCCESS)
        return;
    std::vector<std::wstring> keys = DesktopItemKeys(lv);
    for (int i = 0; i < (int)keys.size(); ++i) {
        POINT pt;
        if (!keys[i].empty() && ListView_GetItemPosition(lv, i, &pt))
            RegSetValueExW(hk, keys[i].c_str(), 0, REG_BINARY, (const BYTE *)&pt, sizeof(pt));
    }
    RegCloseKey(hk);
}

// the user placed icons: the positions now belong to the current cell and screen size
void DesktopLayoutChanged(HWND lv)
{
    if (!s_layoutPending)
        s_layoutKey = DesktopLayoutKey(lv);
}

static void LoadDesktopLayout(HWND lv, std::map<std::wstring, POINT> &pos)
{
    HKEY hk;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, DesktopLayoutKey(lv).c_str(), 0, KEY_QUERY_VALUE, &hk) != ERROR_SUCCESS)
        return;
    WCHAR name[MAX_PATH];
    for (DWORD i = 0;; ++i) {
        DWORD cn = MAX_PATH, type = 0, cb = sizeof(POINT);
        POINT pt;
        if (RegEnumValueW(hk, i, name, &cn, NULL, &type, (BYTE *)&pt, &cb) != ERROR_SUCCESS)
            break;
        if (type == REG_BINARY && cb == sizeof(POINT))
            pos[name] = pt;
    }
    RegCloseKey(hk);
}

static void SnapshotIconPositions(HWND lv)
{
    s_refreshPos.clear();
    std::vector<std::wstring> keys = DesktopItemKeys(lv);
    for (int i = 0; i < (int)keys.size(); ++i) {
        POINT pt;
        if (!keys[i].empty() && ListView_GetItemPosition(lv, i, &pt))
            s_refreshPos[keys[i]] = pt;
    }
}

// once the item count is stable again (the view may still be adding items)
static void RestoreIconPositions(HWND lv)
{
    int n = ListView_GetItemCount(lv);
    if ((n <= 0 || n != s_refreshLastCount) && ++s_refreshTicks < 40) {   // up to 10 s
        s_refreshLastCount = n;
        return;
    }
    KillTimer(lv, ID_TIMER_RESTORE_POSITIONS);
    s_restorePending = false;
    s_refreshArmed = false;     // also after a WM_SETREDRAW(FALSE) that never got its TRUE
    if (s_layoutPending) {      // the cell size is final now
        s_layoutPending = false;
        s_refreshPos.clear();
        LoadDesktopLayout(lv, s_refreshPos);
        s_layoutKey = DesktopLayoutKey(lv);     // the saved layout of this size, or the first arrangement of the view
    }
    std::vector<std::wstring> keys = DesktopItemKeys(lv);
    for (int i = 0; i < (int)keys.size(); ++i) {
        auto it = s_refreshPos.find(keys[i]);
        POINT cur;
        if (it != s_refreshPos.end() && ListView_GetItemPosition(lv, i, &cur) && (cur.x != it->second.x || cur.y != it->second.y))
            ListView_SetItemPosition32(lv, i, it->second.x, it->second.y);
    }
    s_refreshPos.clear();
}

static void StartRestoreTimer(HWND lv)
{
    s_refreshTicks = 0;
    s_refreshLastCount = -1;
    s_restorePending = true;
    SetTimer(lv, ID_TIMER_RESTORE_POSITIONS, 250, NULL);
}

static LRESULT CALLBACK DesktopListProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR)
{
    switch (msg) {
    case WM_SETREDRAW: {
        int n = ListView_GetItemCount(hwnd);
        if (s_restorePending) {
            // the view still fills the list (in batches): the positions to put back were taken before, keep them
        } else if (!wp) {
            if (!s_refreshArmed && n > 0) {
                SnapshotIconPositions(hwnd);
                s_refreshArmed = true;
                s_refreshEmptied = false;
            } else if (s_refreshArmed && n == 0) {
                s_refreshEmptied = true;
            }
        } else if (s_refreshArmed) {
            s_refreshArmed = false;
            if (s_refreshEmptied || n == 0) {
                StartRestoreTimer(hwnd);
            } else {
                s_refreshPos.clear();
            }
        }
        break;
    }
    case WM_TIMER:
        if (wp == ID_TIMER_RESTORE_POSITIONS) {
            RestoreIconPositions(hwnd);
            return 0;
        }
        if (wp == ID_TIMER_SPACING_RECHECK) {
            KillTimer(hwnd, ID_TIMER_SPACING_RECHECK);
            static DWORD forced = 0, forcedOver = 0;     // once per change: a list that keeps another spacing is left alone
            DWORD want = (DWORD)DesktopIconSpacing(hwnd), have = (DWORD)SendMessage(hwnd, LVM_GETITEMSPACING, FALSE, 0);
            if (want != have && !(want == forced && have == forcedOver)) {
                forced = want; forcedOver = have;
                SendMessage(hwnd, LVM_SETICONSPACING, 0, 0);
                if (!s_restorePending)
                    SendMessage(hwnd, LVM_ARRANGE, LVA_SNAPTOGRID, 0);
            }
            return 0;
        }
        break;
    case WM_WINDOWPOSCHANGING: {   // new screen size: keep the layout made for the old one
        const WINDOWPOS *wpos = (const WINDOWPOS *)lp;
        RECT rc;
        if (!(wpos->flags & SWP_NOSIZE) && GetClientRect(hwnd, &rc) && (wpos->cx != rc.right || wpos->cy != rc.bottom)) {
            SaveDesktopLayout(hwnd);
            s_layoutKey.clear();        // the positions are those of the old size now
        }
        break;
    }
    case LVM_SETICONSPACING: {
        LPARAM cell = DesktopIconSpacing(hwnd);
        // compared with the cell given last, not with the list's spacing: the list goes back to the system spacing at
        // every WM_SETTINGCHANGE, and nothing changed for the icons then
        bool changed = s_appliedCell && (DWORD)cell != s_appliedCell;
        if (changed) {
            SaveDesktopLayout(hwnd);    // layout of the old cell size (display scale changed)
            s_layoutKey.clear();
        }
        s_appliedCell = (DWORD)cell;
        SetTimer(hwnd, ID_TIMER_SPACING_RECHECK, 300, NULL);
        LRESULT res = DefSubclassProc(hwnd, msg, wp, cell);
        // the list does not erase the icons drawn at the old positions
        if (changed)
            RedrawWindow(GetParent(hwnd), NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
        return res;
    }
    case LVM_SETIMAGELIST:
    case WM_SETFONT:            // icon size or label font changed: new cell size
    case WM_SETTINGCHANGE: {    // the list takes the spacing from the system metrics again, without LVM_SETICONSPACING
        LRESULT res = DefSubclassProc(hwnd, msg, wp, lp);
        if (msg != LVM_SETIMAGELIST || wp == LVSIL_NORMAL) SendMessage(hwnd, LVM_SETICONSPACING, 0, 0);
        return res;
    }
    case WM_PAINT:
        SetTimer(hwnd, ID_TIMER_SPACING_RECHECK, 300, NULL);
        break;
    case WM_NCDESTROY:
        KillTimer(hwnd, ID_TIMER_SPACING_RECHECK);
        RemoveWindowSubclass(hwnd, DesktopListProc, id);
        break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

DesktopShellView::DesktopShellView(HWND hwnd, IShellView *pShellView)
    :  super(hwnd),
       _pShellView(pShellView)
{
    _hwndListView = GetNextWindow(hwnd, GW_CHILD);
    s_deskShellView = pShellView;
    ShowWindow(_hwndListView, SW_HIDE);
    // work around for Windows NT, Win 98, ...
    // Without this the desktop has mysteriously only a size of 800x600 pixels.
    ClientRect rect(hwnd);
    MoveWindow(_hwndListView, 0, 0, rect.right, rect.bottom, TRUE);

    // subclass background window
    //new BackgroundWindow(_hwndListView);
    if (_hwndListView && SetWindowSubclass(_hwndListView, DesktopListProc, 1, 0)) {
        // the layout of the shell that ran before (restart), once the view has filled the list
        s_layoutPending = true;
        SendMessage(_hwndListView, LVM_SETICONSPACING, 0, 0);
        StartRestoreTimer(_hwndListView);
    }

    _menu_pt = {-1, -1};
    //refresh();
    // the view does not register a drop target on its list itself: without this nothing can be dropped on the desktop
    InitDragDrop();

    _work_area = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    SystemParametersInfo(SPI_GETWORKAREA, 0, &_work_area, 0);

    _hbmWallp = NULL;
    _hbrWallp = NULL;
    _szBMPName[0] = '\0';
    SetRect(&_rcWp, 0, 0, 0, 0);
    SetRect(&_rcBitmapWp, 0, 0, 0, 0);
    InitializeCriticalSection(&wpcs);
    LoadWallpaper(TRUE);
    _icon_algo = ICON_ALGORITHM_DEF;    // default icon arrangement (top/left)
    //SetTimer(_hwnd, ID_TIMER_ADJUST_ICONPOSITION, 1000, NULL);

}


static void DestroyMonitorWallpapers();     // windows of the other monitors (below)

DesktopShellView::~DesktopShellView()
{
    if (s_deskShellView == _pShellView) s_deskShellView = NULL;
    DestroyMonitorWallpapers();
    DeleteCriticalSection(&wpcs);
    if (_hbmWallp) {
        DeleteObject(_hbmWallp);
        _hbmWallp = NULL;
    }

    if (_hbrWallp) {
        DeleteObject(_hbrWallp);
        _hbrWallp = NULL;
    }
}


// Drop target of the desktop list: the shell view's, except while desktop icons are dragged to an empty place of the
// desktop (or onto themselves): there the view would move the files into their own folder ("The source and destination
// file names are the same"), so only the icons are moved. The drag image is kept with the drag/drop helper.
struct DesktopDropTarget : public IDropTarget {
    DesktopDropTarget(IDropTarget *inner, DesktopShellView *view, HWND hwnd) : _inner(inner), _view(view), _hwnd(hwnd)
    {
        if (FAILED(CoCreateInstance(CLSID_DragDropHelper, NULL, CLSCTX_INPROC_SERVER, IID_IDropTargetHelper, (void **)&_helper)))
            _helper = NULL;
    }
    ~DesktopDropTarget()
    {
        if (_data) _data->Release();
        if (_helper) _helper->Release();
        _inner->Release();
    }

    STDMETHODIMP QueryInterface(REFIID riid, void **ppv)
    {
        if (riid == IID_IUnknown || riid == IID_IDropTarget) {
            *ppv = static_cast<IDropTarget *>(this);
            AddRef();
            return S_OK;
        }
        *ppv = NULL;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() { return InterlockedIncrement(&_ref); }
    STDMETHODIMP_(ULONG) Release()
    {
        ULONG r = InterlockedDecrement(&_ref);
        if (!r) delete this;
        return r;
    }

    STDMETHODIMP DragEnter(IDataObject *pdo, DWORD keys, POINTL pt, DWORD *eff)
    {
        if (_data) _data->Release();
        _data = pdo;
        if (_data) _data->AddRef();
        _innerIn = false;
        return Over(keys, pt, eff, true);
    }
    STDMETHODIMP DragOver(DWORD keys, POINTL pt, DWORD *eff) { return Over(keys, pt, eff, false); }
    STDMETHODIMP DragLeave()
    {
        Leave();
        if (_data) { _data->Release(); _data = NULL; }
        return S_OK;
    }
    STDMETHODIMP Drop(IDataObject *pdo, DWORD keys, POINTL pt, DWORD *eff)
    {
        HRESULT hr = S_OK;
        if (_view->IsIconMoveDrop(pt, keys)) {
            Leave();
            if (_helper) { POINT p = { pt.x, pt.y }; _helper->Drop(pdo, &p, DROPEFFECT_MOVE); }
            _view->MoveDraggedIcons(pt);
            *eff = DROPEFFECT_NONE;     // no file operation: the source must not delete anything
        } else if (_view->IsRightIconDrop(pt)) {
            if (_helperIn && _helper) { _helper->DragLeave(); _helperIn = false; }
            HMENU m = CreatePopupMenu();
            AppendMenu(m, MF_STRING, 1, TEXT("&Move here"));
            AppendMenu(m, MF_STRING, 2, TEXT("&Copy here"));
            AppendMenu(m, MF_STRING, 3, TEXT("Create &shortcuts here"));
            AppendMenu(m, MF_SEPARATOR, 0, NULL);
            AppendMenu(m, MF_STRING, 4, TEXT("Cancel"));
            SetMenuDefaultItem(m, 1, FALSE);
            UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt.x, pt.y, 0, _hwnd, NULL);
            DestroyMenu(m);
            if (cmd == 2 || cmd == 3) {     // the view copies ("x - Copy") or makes the shortcuts
                DWORD k = MK_LBUTTON | MK_CONTROL | (cmd == 3 ? MK_SHIFT : 0), e = *eff;
                if (!_innerIn) _inner->DragEnter(pdo, k, pt, &e);
                else _inner->DragOver(k, pt, &e);
                _innerIn = false;
                *eff &= (cmd == 2 ? DROPEFFECT_COPY : DROPEFFECT_LINK);
                hr = *eff ? _inner->Drop(pdo, k, pt, eff) : (_inner->DragLeave(), S_OK);
            } else {
                Leave();
                if (cmd == 1) _view->MoveDraggedIcons(pt);
                *eff = DROPEFFECT_NONE;
            }
        } else {
            if (!_innerIn) {
                if (_helperIn && _helper) { _helper->DragLeave(); _helperIn = false; }
                DWORD e = *eff;
                _inner->DragEnter(pdo, keys, pt, &e);
            }
            _innerIn = false;
            hr = _inner->Drop(pdo, keys, pt, eff);
        }
        if (_data) { _data->Release(); _data = NULL; }
        return hr;
    }

private:
    HRESULT Over(DWORD keys, POINTL pt, DWORD *eff, bool enter)
    {
        if (_view->IsIconMoveDrop(pt, keys) || _view->IsRightIconDrop(pt)) {   // the drop is ours: the view would refuse (same folder)
            if (_innerIn) { _inner->DragLeave(); _innerIn = false; }
            *eff &= DROPEFFECT_MOVE;
            POINT p = { pt.x, pt.y };
            if (_helper) {
                if (!_helperIn) { _helper->DragEnter(_hwnd, _data, &p, *eff); _helperIn = true; }
                else _helper->DragOver(&p, *eff);
            }
            return S_OK;
        }
        if (_helperIn && _helper) { _helper->DragLeave(); _helperIn = false; }
        if (!_innerIn) {
            _innerIn = true;
            return _inner->DragEnter(_data, keys, pt, eff);
        }
        return _inner->DragOver(keys, pt, eff);
    }
    void Leave()
    {
        if (_innerIn) { _inner->DragLeave(); _innerIn = false; }
        if (_helperIn && _helper) { _helper->DragLeave(); _helperIn = false; }
    }

    LONG _ref = 1;
    IDropTarget *_inner;
    DesktopShellView *_view;
    HWND _hwnd;
    IDropTargetHelper *_helper = NULL;
    IDataObject *_data = NULL;
    bool _innerIn = false;      // the shell view's target has seen DragEnter
    bool _helperIn = false;     // the drag image helper has seen DragEnter
};

bool DesktopShellView::InitDragDrop()
{
    CONTEXT("DesktopShellView::InitDragDrop()");
    IDropTarget *dt;
    HRESULT hr = _pShellView->QueryInterface(IID_IDropTarget, (void **)&dt);
    if (SUCCEEDED(hr)) {
        RevokeDragDrop(_hwndListView); // just in case
        DesktopDropTarget *own = new DesktopDropTarget(dt, this, _hwndListView);   // takes the reference of dt
        RegisterDragDrop(_hwndListView, own);   // OLE keeps its own reference until RevokeDragDrop / window end
        own->Release();
        return true;
    }
    return false;
}

// Ctrl (copy) or Alt (shortcut) held: the view's drop makes "x - Copy" or a shortcut, as in Explorer
bool DesktopShellView::IsIconMoveDrop(POINTL pt, DWORD keys)
{
    if (!_dragSelf || _dragRight || (keys & (MK_RBUTTON | MK_CONTROL | MK_ALT)))
        return false;
    return IsIconSpot(pt);
}

// a right drag of desktop icons ends here: on an empty place (or on the dragged items) the menu of Explorer, where
// "Move here" only moves the icons; the view would move the files into their own folder
bool DesktopShellView::IsRightIconDrop(POINTL pt)
{
    return _dragSelf && _dragRight && IsIconSpot(pt);
}

bool DesktopShellView::IsIconSpot(POINTL pt)
{
    POINT cl = { pt.x, pt.y };
    ScreenToClient(_hwndListView, &cl);
    LVHITTESTINFO hit = { 0 };
    hit.pt = cl;
    int item = ListView_HitTest(_hwndListView, &hit);
    return item < 0 || (ListView_GetItemState(_hwndListView, item, LVIS_SELECTED) & LVIS_SELECTED);
}

void DesktopShellView::MoveDraggedIcons(POINTL pt)
{
    if (_dragPidls.empty())
        return;
    POINT cl = { pt.x, pt.y };
    ScreenToClient(_hwndListView, &cl);
    std::vector<POINT> pts = _dragPts;
    for (POINT &p : pts) {
        p.x += cl.x - _dragStart.x;
        p.y += cl.y - _dragStart.y;
    }
    IFolderView *fv = NULL;
    if (SUCCEEDED(_pShellView->QueryInterface(IID_IFolderView, (void **)&fv)) && fv) {
        fv->SelectAndPositionItems((UINT)_dragPidls.size(), (LPCITEMIDLIST *)_dragPidls.data(), pts.data(), SVSI_POSITIONITEM);
        fv->Release();
    }
    _pShellView->SaveViewState();   // into DesktopWindow::GetViewStateStream: kept by a refresh
    DesktopLayoutChanged(_hwndListView);
}


void DesktopShellView::Refresh()
{
    _pShellView->Refresh();
}

// Function LoadAnImage: accepts a file name(JPG/GIF/BMP) and returns a HBITMAP.
// On error, it returns 0.

static HBITMAP LoadAnImage(LPCTSTR szFileName)
{
    // Use IPicture stuff to use JPG / GIF files
    IPicture *pIPic = NULL;
    IStream *pIStream = NULL;
    HGLOBAL hGB;
    HANDLE hFile;
    LARGE_INTEGER fileSize;
    DWORD dwFileSize, dwRead = 0;

    // Read file in memory
    hFile = CreateFile(szFileName, GENERIC_READ, FILE_SHARE_READ,
                       NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) {
        return NULL;
    }
    if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart <= 0 || fileSize.QuadPart > 256 * 1024 * 1024) {
        CloseHandle(hFile);
        return NULL;
    }
    dwFileSize = fileSize.LowPart;
    hGB = GlobalAlloc(GMEM_MOVEABLE, dwFileSize);       // CreateStreamOnHGlobal needs a movable block
    LPVOID data = hGB ? GlobalLock(hGB) : NULL;
    BOOL ok = data && ReadFile(hFile, data, dwFileSize, &dwRead, NULL) && dwRead == dwFileSize;
    if (data) GlobalUnlock(hGB);
    CloseHandle(hFile);
    if (!ok) {
        if (hGB) GlobalFree(hGB);
        return NULL;
    }

    CreateStreamOnHGlobal(hGB, false, &pIStream);
    if (!pIStream) {
        GlobalFree(hGB);
        return NULL;
    }

    OleLoadPicture(pIStream, 0, false, IID_IPicture, (void**)&pIPic);

    if (!pIPic) {
        pIStream->Release();
        GlobalFree(hGB);
        return NULL;
    }
    pIStream->Release();
    GlobalFree(hGB);

    // the handle is 32 bits wide (OLE_HANDLE), an icon or a metafile is not a bitmap
    OLE_HANDLE handle = 0;
    SHORT type = PICTYPE_UNINITIALIZED;
    HBITMAP hretbmp = 0;

    // Copy the image. Necessary, because upon pIPic's release,
    // the handle is destroyed (so never the original, as LR_COPYRETURNORG allows).
    if (SUCCEEDED(pIPic->get_Type(&type)) && type == PICTYPE_BITMAP && SUCCEEDED(pIPic->get_Handle(&handle)) && handle)
        hretbmp = (HBITMAP)CopyImage((HBITMAP)LongToHandle((LONG)handle), IMAGE_BITMAP, 0, 0, 0);
    pIPic->Release();
    return hretbmp;
}

HBITMAP
DesktopShellView::SHLoadDIBitmap(LPCTSTR szFileName, int *pnWidth, int *pnHeight)
{
    HBITMAP hbmp = LoadAnImage(szFileName);

    if (hbmp){
        BITMAP bmp = {0};
        GetObject(hbmp, sizeof(BITMAP), (LPBYTE)&bmp);
        *pnWidth = bmp.bmWidth;
        *pnHeight = bmp.bmHeight;
    }
    return hbmp;
}


static
HBITMAP GetSrcBit(HDC hDC, DWORD dstBitWidth, DWORD dstBitHeight, DWORD srcBitWidth, DWORD srcBitHeight)
{
    HBITMAP hbmp = CreateCompatibleBitmap(hDC, dstBitWidth, dstBitHeight);
    MemCanvas dstCanvas(hDC);
    BitmapSelection bmpSel(dstCanvas, hbmp);
    SetStretchBltMode(dstCanvas, HALFTONE);
    SetBrushOrgEx(dstCanvas, 0, 0, NULL);
    BOOL ret = StretchBlt(dstCanvas, 0, 0, dstBitWidth, dstBitHeight, hDC, 0, 0, srcBitWidth, srcBitHeight, SRCCOPY);
    return hbmp;
}

HBITMAP
DesktopShellView::StretchWallpaper()
{
    if (!_hbmWallp) return _hbmWallp;

    int width = GetSystemMetrics(SM_CXSCREEN);
    int height = GetSystemMetrics(SM_CYSCREEN);

    if (_fStyleWallp == STYLE_WP_CENTER) {
        _rcWp.left = max(0, (width - _rcBitmapWp.right) / 2);
        _rcWp.top = max(0, (height - _rcBitmapWp.bottom) / 2);
        _rcWp.right = _rcWp.left + _rcBitmapWp.right;
        _rcWp.bottom = _rcWp.top + _rcBitmapWp.bottom;
        return _hbmWallp;
    }

    if (_fStyleWallp != STYLE_WP_STRETCH) {
        return _hbmWallp;
    }

    MemCanvas srcCanvas;
    BitmapSelection srcBmp(srcCanvas, _hbmWallp);

    HBITMAP hbmp = GetSrcBit((HDC)srcCanvas, width, height, _rcBitmapWp.right, _rcBitmapWp.bottom);
    if (hbmp) {
        return hbmp;
    }
    return _hbmWallp;
}

// JS_DESKTOP.wallpaper: one path, or a list of candidates - the first existing file wins, e.g.
//   [ "*:\\MyPE\\config\\wallpaper.jpg", "X:\\MyPE\\wallpaper.jpg" ]
// "*:\" = that file on every fixed / removable drive that contains JS_DESKTOP.wallpaper_marker (default:
// JS_STARTMENU.extra_folders_marker), i.e. only the boot stick, never the disk of the PC being examined.
static String ResolveWallpaperPath()
{
    Value v = JCFG2("JS_DESKTOP", "wallpaper");
    if (v.GetType() != ArrayVal) return v.ToString();
    std::wstring marker = JCFG2_DEF("JS_DESKTOP", "wallpaper_marker", TEXT("")).ToString(std::wstring());
    if (marker.empty()) marker = JCFG2_DEF("JS_STARTMENU", "extra_folders_marker", TEXT("")).ToString(std::wstring());
    while (!marker.empty() && (marker[0] == L'\\' || marker[0] == L'/')) marker.erase(0, 1);
    DWORD oldMode = 0;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &oldMode);  // no "insert a disk" boxes
    std::wstring found;
    for (size_t i = 0; i < v.size() && found.empty(); i++) {
        std::wstring p = v[i].ToString(std::wstring());
        wchar_t buf[MAX_PATH * 2];
        if (p.empty()) continue;
        if (ExpandEnvironmentStringsW(p.c_str(), buf, MAX_PATH * 2) && wcslen(buf) < MAX_PATH) p = buf;
        if (p.size() > 3 && p[0] == L'*' && p[1] == L':' && p[2] == L'\\') {
            DWORD drives = GetLogicalDrives();
            for (int d = 2; d < 26 && found.empty(); d++) {          // C: .. Z:
                if (!(drives & (1u << d))) continue;
                wchar_t root[4] = {(wchar_t)(L'A' + d), L':', L'\\', 0};
                if (!StickOrSystemDrive(root[0], marker.c_str())) continue;
                std::wstring f = std::wstring(root, 2) + p.substr(2);
                DWORD a = GetFileAttributesW(f.c_str());
                if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) found = f;
            }
        } else {
            DWORD a = GetFileAttributesW(p.c_str());
            if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) found = p;
        }
    }
    SetThreadErrorMode(oldMode, NULL);
    if (!found.empty()) LOG((TEXT("wallpaper: ") + found).c_str());
    return String(found.c_str());
}

// The desktop window covers the main display only: every other monitor gets a bottom-most window of its own with
// the wallpaper drawn for its size (same style as the main display: stretch, tile or center on the background colour).
namespace {
const TCHAR MONWP_CLASS[] = TEXT("WinPE-Shell.MonitorWallpaper");
std::vector<HWND> g_monWp;

LRESULT CALLBACK MonWpProc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        HBITMAP b = (HBITMAP)GetWindowLongPtr(h, GWLP_USERDATA);
        RECT rc;
        GetClientRect(h, &rc);
        if (b) {
            HDC mdc = CreateCompatibleDC(dc);
            HGDIOBJ o = SelectObject(mdc, b);
            BitBlt(dc, 0, 0, rc.right, rc.bottom, mdc, 0, 0, SRCCOPY);
            SelectObject(mdc, o);
            DeleteDC(mdc);
        } else {
            HBRUSH br = CreateSolidBrush(DESKTOP_BKCOLOR());
            FillRect(dc, &rc, br);
            DeleteObject(br);
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_WINDOWPOSCHANGING: {   // stays under every window
        WINDOWPOS *p = (WINDOWPOS *)lp;
        p->hwndInsertAfter = HWND_BOTTOM;
        p->flags &= ~SWP_NOZORDER;
        p->flags |= SWP_NOACTIVATE;
        return 0;
    }
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_NCDESTROY: {
        HBITMAP b = (HBITMAP)SetWindowLongPtr(h, GWLP_USERDATA, 0);
        if (b) DeleteObject(b);
        break;
    }
    }
    return DefWindowProc(h, m, wp, lp);
}

BOOL CALLBACK MonWpEnum(HMONITOR hm, HDC, LPRECT, LPARAM lp)
{
    MONITORINFO mi = { sizeof(mi) };
    if (GetMonitorInfo(hm, &mi) && !(mi.dwFlags & MONITORINFOF_PRIMARY)) ((std::vector<RECT> *)lp)->push_back(mi.rcMonitor);
    return TRUE;
}

HBITMAP MonWpRender(int w, int h, HBITMAP src, int sw, int sh, int style)
{
    HDC sdc = GetDC(NULL);
    HDC dc = CreateCompatibleDC(sdc);
    HBITMAP b = CreateCompatibleBitmap(sdc, w, h);
    HGDIOBJ o = SelectObject(dc, b);
    RECT rc = { 0, 0, w, h };
    HBRUSH bk = CreateSolidBrush(DESKTOP_BKCOLOR());
    FillRect(dc, &rc, bk);
    DeleteObject(bk);
    if (src && sw > 0 && sh > 0) {
        if (style == STYLE_WP_TILE) {
            HBRUSH pb = CreatePatternBrush(src);
            SetBrushOrgEx(dc, 0, 0, NULL);
            FillRect(dc, &rc, pb);
            DeleteObject(pb);
        } else {
            HDC s = CreateCompatibleDC(sdc);
            HGDIOBJ os = SelectObject(s, src);
            if (style == STYLE_WP_CENTER) {
                BitBlt(dc, (w - sw) / 2, (h - sh) / 2, sw, sh, s, 0, 0, SRCCOPY);
            } else {
                SetStretchBltMode(dc, HALFTONE);
                SetBrushOrgEx(dc, 0, 0, NULL);
                StretchBlt(dc, 0, 0, w, h, s, 0, 0, sw, sh, SRCCOPY);
            }
            SelectObject(s, os);
            DeleteDC(s);
        }
    }
    SelectObject(dc, o);
    DeleteDC(dc);
    ReleaseDC(NULL, sdc);
    return b;
}

void MonWpUpdate(HBITMAP src, int sw, int sh, int style)
{
    static bool registered = false;
    if (!registered) {
        WNDCLASSEX wc = { sizeof(wc) };
        wc.lpfnWndProc = MonWpProc;
        wc.hInstance = g_Globals._hInstance;
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.lpszClassName = MONWP_CLASS;
        registered = RegisterClassEx(&wc) != 0;
    }
    for (HWND h : g_monWp) DestroyWindow(h);
    g_monWp.clear();
    std::vector<RECT> mons;
    EnumDisplayMonitors(NULL, NULL, MonWpEnum, (LPARAM)&mons);
    for (const RECT &r : mons) {
        int w = r.right - r.left, h = r.bottom - r.top;
        HWND wnd = CreateWindowEx(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, MONWP_CLASS, TEXT(""), WS_POPUP,
                                  r.left, r.top, w, h, NULL, NULL, g_Globals._hInstance, NULL);
        if (!wnd) continue;
        SetWindowLongPtr(wnd, GWLP_USERDATA, (LONG_PTR)MonWpRender(w, h, src, sw, sh, style));
        SetWindowPos(wnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        g_monWp.push_back(wnd);
    }
    if (!mons.empty()) LOG(FmtString(TEXT("wallpaper: %d other monitor(s)"), (int)mons.size()));
}
}   // namespace

static void DestroyMonitorWallpapers()
{
    for (HWND h : g_monWp) DestroyWindow(h);
    g_monWp.clear();
}

LRESULT DesktopShellView::LoadWallpaper(BOOL fInitial)
{
    EnterCriticalSection(&wpcs);
    if (fInitial) {
        if (_hbmWallp) {
            DeleteObject(_hbmWallp);
            _hbmWallp = NULL;
        }
        if (_hbrWallp) {
            DeleteObject(_hbrWallp);
            _hbrWallp = NULL;
        }
        SetRect(&_rcWp, 0, 0, 0, 0);
        SetRect(&_rcBitmapWp, 0, 0, 0, 0);

        String wallpaper_path = ResolveWallpaperPath();
        _fStyleWallp = JCFG2("JS_DESKTOP", "wallpaperstyle").ToInt();
        DWORD len = ExpandEnvironmentStrings(wallpaper_path, _szBMPName, MAX_PATH);
        if (!len || len > MAX_PATH) _szBMPName[0] = '\0';
        int x = 0, y = 0;
        _hbmWallp = SHLoadDIBitmap(_szBMPName, &x, &y);
        // the picture really shown, for Personalize (SPI_GETDESKWALLPAPER still names the WinPE default)
        RegSetKeyValue(HKEY_CURRENT_USER, DESKVIEW_KEY, TEXT("wallpaper"), REG_SZ, _szBMPName, (DWORD)((lstrlen(_szBMPName) + 1) * sizeof(TCHAR)));
        if (_hbmWallp) {
            _rcBitmapWp.right = x;
            _rcBitmapWp.bottom = y;
        }
    }

    if (_hbmWallp) {
        HBITMAP hbmp = StretchWallpaper();
        if (_hbrWallp) DeleteObject(_hbrWallp);
        _hbrWallp = CreatePatternBrush(hbmp);
        if (hbmp != _hbmWallp) DeleteObject(hbmp);
    }
    MonWpUpdate(_hbmWallp, _rcBitmapWp.right, _rcBitmapWp.bottom, _fStyleWallp);
    LeaveCriticalSection(&wpcs);

    // need to repaint whole thing, so invalidate entire desktop window
    //InvalidateRect(_hwnd, NULL, TRUE);
    return TRUE;
}

static void DrawDesktopWallpaper(HDC hdc, HBRUSH hbrWallp, RECT rc, RECT work_area, RECT rcWp = { 0,0,0,0 })
{
    RECT rc1 = { 0,0,0,0 }, rc2 = { 0,0,0,0 };
    if (rc.top >= work_area.bottom && rc.bottom >= work_area.bottom) {
        rc2 = rc;
    }
    else if (rc.bottom > work_area.bottom) {
        rc1 = rc;rc2 = rc;
        rc1.bottom = work_area.bottom;
        rc2.top = work_area.bottom + 1;
    } else {
        rc1 = rc;
    }

    if (rc1.top != 0 || rc1.bottom != 0) {
        SetBrushOrgEx(hdc, rcWp.left - rc.left, rcWp.top - rc.top, NULL);
        FillRect(hdc, &rc1, hbrWallp);
    }

    if (rc2.top != 0 || rc2.bottom != 0) {
        SetBrushOrgEx(hdc, rcWp.left, rcWp.top, NULL);
        FillRect(hdc, &rc2, hbrWallp);
    }
}

void DesktopShellView::DrawDesktopBkgnd(HDC hdc)
{
    RECT rc;
    GetClipBox(hdc, &rc);
    EnterCriticalSection(&wpcs);
    if (!_hbrWallp || _fStyleWallp == STYLE_WP_CENTER) {
        HBRUSH hBkBrush = CreateSolidBrush(DESKTOP_BKCOLOR());
        FillRect(hdc, &rc, hBkBrush);
        DeleteObject(hBkBrush);
    }

    if (_hbrWallp) {
        if (_fStyleWallp == STYLE_WP_CENTER) {
            if ((rc.right >= _rcWp.left && rc.bottom >= _rcWp.top) &&
                (rc.left <= _rcWp.right && rc.top <= _rcWp.bottom)) {
                DrawDesktopWallpaper(hdc, _hbrWallp, rc, _work_area, _rcWp);
            }
        } else {
            DrawDesktopWallpaper(hdc, _hbrWallp, rc, _work_area);
        }
    }
    LeaveCriticalSection(&wpcs);
}

// SPI_SETDESKWALLPAPER (Personalize, "Set as desktop background"): the picture and its fit from
// HKCU\Control Panel\Desktop (TileWallpaper 1 = tile; WallpaperStyle 0 = center, otherwise stretched)
static BOOL UpdateWallpaper()
{
    static TCHAR lastWPPath[MAX_PATH] = { 0 };
    static int lastStyle = -1;
    TCHAR wpPath[MAX_PATH] = { 0 };
    if (!SystemParametersInfo(SPI_GETDESKWALLPAPER, MAX_PATH, wpPath, 0) || !wpPath[0]) {
        DWORD cb = sizeof(wpPath);
        if (RegGetValue(HKEY_CURRENT_USER, TEXT("Control Panel\\Desktop"), TEXT("Wallpaper"), RRF_RT_REG_SZ, NULL, wpPath, &cb) != ERROR_SUCCESS)
            return FALSE;
    }
    TCHAR st[8] = { 0 }, tile[8] = { 0 };
    DWORD cb = sizeof(st);
    RegGetValue(HKEY_CURRENT_USER, TEXT("Control Panel\\Desktop"), TEXT("WallpaperStyle"), RRF_RT_REG_SZ, NULL, st, &cb);
    cb = sizeof(tile);
    RegGetValue(HKEY_CURRENT_USER, TEXT("Control Panel\\Desktop"), TEXT("TileWallpaper"), RRF_RT_REG_SZ, NULL, tile, &cb);
    int style = !lstrcmp(tile, TEXT("1")) ? STYLE_WP_TILE : !lstrcmp(st, TEXT("0")) ? STYLE_WP_CENTER : STYLE_WP_STRETCH;
    if (lstrcmpi(lastWPPath, wpPath) == 0 && style == lastStyle) return FALSE;   // the message comes twice
    _tcsncpy_s(lastWPPath, _countof(lastWPPath), wpPath, _TRUNCATE);
    lastStyle = style;
    LOG(FmtString(TEXT("wallpaper set: %s (style %d)"), wpPath, style));
    String strWallpaper(wpPath);
    SET_JCFG2("JS_DESKTOP", "wallpaper") = strWallpaper;
    SET_JCFG2("JS_DESKTOP", "wallpaperstyle") = style;
    return TRUE;
}

LRESULT DesktopShellView::WndProc(UINT nmsg, WPARAM wparam, LPARAM lparam)
{
    switch (nmsg) {
    case WM_DESTROY:
        if (_hwndListView) RevokeDragDrop(_hwndListView);   // releases DesktopDropTarget and the view's drop target
        return super::WndProc(nmsg, wparam, lparam);        // the shell view has its own clean up
    case WM_TIMER: {
        UINT tid = (UINT)wparam;
        if (tid == ID_TIMER_ADJUST_ICONPOSITION) {
            KillTimer(_hwnd, tid);
            if (_hwndListView) {
                PositionIcons();
                return 0;
            }
        }
        return super::WndProc(nmsg, wparam, lparam);
    }
    case WM_SETTINGCHANGE: {
        if (!HandleEnvChangeBroadcast(lparam)) {
            switch (wparam) {
            case SPI_SETWORKAREA:
                RECT work_area;
                //UINT nWorkArea;
                //ListView_GetNumberOfWorkAreas(_hwndListView, &nWorkArea);
                SystemParametersInfo(SPI_GETWORKAREA, 0, &work_area, 0);
                _work_area = work_area;
                ListView_SetWorkAreas(_hwndListView, 1, &work_area);
                break;
            case SPI_SETDESKWALLPAPER:
                //I don't know why get this message twice
                if (!UpdateWallpaper()) return 0;
                LoadWallpaper(TRUE);
                break;
            }
        }
        //make cause WM_ERASEBKGND after wallpaper changed
        return super::WndProc(nmsg, wparam, lparam);
    }
    case WM_DISPLAYCHANGE: {
        LoadWallpaper(FALSE);
        if (JCFG_NOTASKBAR()) {
            NotifySetWorkArea();
        }
        return super::WndProc(nmsg, wparam, lparam);
    }
    case WM_ERASEBKGND:
        DrawDesktopBkgnd((HDC)wparam);
        break;
    case WM_CONTEXTMENU:
        if (!DoContextMenu(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)))
            DoDesktopContextMenu(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
        break;

    case PM_SET_ICON_ALGORITHM:
        _icon_algo = (int)wparam;
        PositionIcons();
        break;

    case PM_GET_ICON_ALGORITHM:
        return _icon_algo;

    case WM_MBUTTONDBLCLK:
        /* Imagelist icons are missing if MainFrame::Create() is called directly from here!
        explorer_show_frame(SW_SHOWNORMAL); */
        PostMessage(g_Globals._hwndDesktop, nmsg, wparam, lparam);
        break;
    default:
        return super::WndProc(nmsg, wparam, lparam);
    }

    return 0;
}

int DesktopShellView::Command(int id, int code)
{
    switch (id) {
    case ID_REFRESH:
        Refresh();
        break;
    default:
        return super::Command(id, code);
    }

    return 0;
}

int DesktopShellView::Notify(int id, NMHDR *pnmh)
{
    // The shell view ignores a drag that starts on the desktop when it is not hosted by Explorer: start it here
    if ((pnmh->code == LVN_BEGINDRAG || pnmh->code == LVN_BEGINRDRAG) && pnmh->hwndFrom == _hwndListView) {
        DragSelection(((NMLISTVIEW *)pnmh)->ptAction, pnmh->code == LVN_BEGINRDRAG);
        return 0;
    }
    if (pnmh->code == LVN_BEGINLABELEDITW && pnmh->hwndFrom == _hwndListView)   // New > ...: where the menu was opened
        PlaceNewDesktopItem(_hwndListView, ((NMLVDISPINFOW *)pnmh)->item.iItem);
    return super::Notify(id, pnmh);
}

// Drags the selected desktop items (files, shortcuts, This PC, Recycle Bin ...) as Explorer does: the drop target does the
// work (copy / move into a folder, another program, the Recycle Bin). On an empty place of the desktop, or on the dragged
// items themselves, only the icons move (DesktopDropTarget, IsIconMoveDrop, MoveDraggedIcons).
void DesktopShellView::DragSelection(POINT start, bool right)
{
    if (_dragSelf)
        return;
    IDataObject *pdo = NULL;
    if (FAILED(_pShellView->GetItemObject(SVGIO_SELECTION, IID_IDataObject, (void **)&pdo)) || !pdo)
        return;

    // the items and where they are now
    IFolderView *fv = NULL;
    IEnumIDList *en = NULL;
    if (SUCCEEDED(_pShellView->QueryInterface(IID_IFolderView, (void **)&fv)) && fv) {
        if (SUCCEEDED(fv->Items(SVGIO_SELECTION, IID_IEnumIDList, (void **)&en)) && en) {
            LPITEMIDLIST pidl;
            ULONG n;
            while (en->Next(1, &pidl, &n) == S_OK) {
                POINT pt = { 0, 0 };
                if (SUCCEEDED(fv->GetItemPosition(pidl, &pt))) {
                    _dragPidls.push_back(pidl);
                    _dragPts.push_back(pt);
                } else {
                    CoTaskMemFree(pidl);
                }
            }
            en->Release();
        }
        fv->Release();
    }

    _dragStart = start;
    _dragSelf = true;
    _dragRight = right;     // right button: a menu at the drop (Move / Copy / Create shortcuts here)
    g_desktopDragging = true;   // a shell restart waits: the drag loop still uses this object
    DWORD effect = DROPEFFECT_NONE;
    SHDoDragDrop(_hwnd, pdo, NULL, DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, &effect);
    g_desktopDragging = false;
    _dragSelf = _dragRight = false;
    pdo->Release();
    for (LPITEMIDLIST p : _dragPidls)
        CoTaskMemFree(p);
    _dragPidls.clear();
    _dragPts.clear();
}

bool DesktopShellView::DoContextMenu(int x, int y)
{
    IDataObject *selection;

    HRESULT hr = _pShellView->GetItemObject(SVGIO_SELECTION, IID_IDataObject, (void **)&selection);
    if (FAILED(hr))
        return false;

    PIDList pidList;

    hr = pidList.GetData(selection);
    if (FAILED(hr)) {
        selection->Release();
#ifdef _DEBUG
        CHECKERROR(hr);
#endif
        return false;
    }

    LPIDA pida = pidList;
    if (!pida->cidl) {
        selection->Release();
        return false;
    }

    LPCITEMIDLIST parent_pidl = (LPCITEMIDLIST)((LPBYTE)pida + pida->aoffset[0]);

    LPCITEMIDLIST *apidl = (LPCITEMIDLIST *) alloca(pida->cidl * sizeof(LPCITEMIDLIST));

    for (int i = pida->cidl; i > 0; --i)
        apidl[i - 1] = (LPCITEMIDLIST)((LPBYTE)pida + pida->aoffset[i]);

    hr = ShellFolderContextMenu(ShellFolder(parent_pidl), _hwnd, pida->cidl, apidl, x, y, _cm_ifs, _pShellView);

    selection->Release();

    if (SUCCEEDED(hr)) {
        //refresh();
    } else {
#ifdef _DEBUG
        CHECKERROR(hr);
#endif
    }

    return true;
}

static void SetContextMenuSite(IContextMenu *pcm, IUnknown *site)
{
    IObjectWithSite *ows = NULL;
    if (pcm && SUCCEEDED(pcm->QueryInterface(IID_IObjectWithSite, (void **)&ows))) {
        ows->SetSite(site);
        ows->Release();
    }
}

static bool IsSubmenuCommand(HMENU hmenu, UINT id)
{
    for (int i = 0, n = GetMenuItemCount(hmenu); i < n; ++i) {
        HMENU sub = GetSubMenu(hmenu, i);
        if (sub && GetMenuState(sub, id, MF_BYCOMMAND) != (UINT)-1)
            return true;
    }
    return false;
}

static HRESULT DoInvokeCommand(HWND hwnd, IContextMenu *pcm, UINT idCmd)
{
    if (!pcm || idCmd < FCIDM_SHVIEWFIRST) return E_INVALIDARG;
    static char sDesktopPath[MAX_PATH + 1] = {0};
    if (sDesktopPath[0] == '\0') {
        SHGetSpecialFolderPathA(0, sDesktopPath, CSIDL_DESKTOPDIRECTORY, FALSE);
    }
    // no CMIC_MASK_PTINVOKE: the view took that point for the first place on the desktop and moved the other icons down;
    // a new item goes where the menu was opened through ExpectNewDesktopItemAt instead
    CMINVOKECOMMANDINFO cmi = { 0 };
    cmi.cbSize = sizeof(cmi);
    if (GetKeyState(VK_CONTROL) < 0) cmi.fMask |= CMIC_MASK_CONTROL_DOWN;
    if (GetKeyState(VK_SHIFT) < 0) cmi.fMask |= CMIC_MASK_SHIFT_DOWN;
    cmi.hwnd = hwnd;
    cmi.lpVerb = (LPCSTR)(INT_PTR)(idCmd - FCIDM_SHVIEWFIRST);
    cmi.lpDirectory = sDesktopPath;
    cmi.nShow = SW_SHOWNORMAL;

    HRESULT hr = pcm->InvokeCommand(&cmi);
    return hr;
}

POINT DesktopShellView::GetMenuCursorPos()
{
    return _menu_pt;
}

void DesktopShellView::SetMenuCursorPos(LONG x, LONG y)
{
    _menu_pt = { x, y };
}

void AddClassKeyToArray(const TCHAR *szClass, HKEY *array, UINT *cKeys)
{
    if (*cKeys >= 16)
        return;

    HKEY hkey;
    LSTATUS result = RegOpenKeyEx(HKEY_CLASSES_ROOT, szClass, 0, KEY_READ | KEY_QUERY_VALUE, &hkey);
    if (result != ERROR_SUCCESS)
        return;

    array[*cKeys] = hkey;
    *cKeys += 1;
}

HRESULT CreateDefaultContextMenu(HWND hwnd, IContextMenu **ppcm, HKEY *aKeys, UINT cKeys)
{
    DEFCONTEXTMENU dcm;
    dcm.hwnd = hwnd;
    dcm.pcmcb = NULL;
    dcm.pidlFolder = NULL;
    dcm.psf = GetDesktopFolder();
    dcm.cidl = 0;
    dcm.apidl = NULL;
    dcm.cKeys = cKeys;
    dcm.aKeys = aKeys;
    dcm.punkAssociationInfo = NULL;
    return SHCreateDefaultContextMenu(&dcm, IID_IContextMenu, (void **)ppcm);
}

#define FCIDM_WINXNEW 2001   // WinPE-Shell: moved up (used by GetWinXNewContextMenu)

HMENU DesktopShellView::GetShellViewContextMenu()
{
    CtxMenuInterfaces *pcm_ifs = _pcmMap[TEXT("SV")];
    IContextMenu *pcm = NULL;
    HMENU hmenu = CreatePopupMenu();
    if (!hmenu) {
        return NULL;
    }

    HRESULT hr = E_FAIL;
    String cm = JCFG2_DEF("JS_DESKTOP", "ContextMenu", TEXT("")).ToString();
    if (cm.empty()) {
        hr = _pShellView->GetItemObject(SVGIO_BACKGROUND, IID_IContextMenu, (LPVOID *)&pcm);
    } else if (cm == TEXT("view")) {
        hr = _pShellView->GetItemObject(SVGIO_FLAG_VIEWORDER, IID_IContextMenu, (LPVOID *)&pcm);
    } else if (cm == TEXT("basic")) {
        hr = DesktopFolder()->CreateViewObject(_hwnd, IID_IContextMenu, (LPVOID *)&pcm);
    } else if (cm == TEXT("origin")) {
        hr = DesktopFolder()->GetUIObjectOf(_hwnd, 0, NULL, IID_IContextMenu, NULL, (LPVOID*)&pcm);
    }
    if (cm == TEXT("none") || FAILED(hr)) {
        DestroyMenu(hmenu);
        return NULL;
    }
    pcm = pcm_ifs->query_interfaces(pcm);
    // WinPE-Shell: the view as site, as when the view shows this menu itself: New > Folder / Text Document then selects
    // the new item at the clicked point and starts renaming it (it finds the view through the site)
    SetContextMenuSite(pcm, _pShellView);
    // WinPE-Shell: idCmdLast below WPS_IDM_FIRST (own desktop menu entries, desktop.h)
    hr = pcm->QueryContextMenu(hmenu, 0, FCIDM_SHVIEWFIRST, WPS_SV_IDLAST, CMF_NORMAL | CMF_EXTENDEDVERBS);
    if (FAILED(hr)) {
        pcm_ifs->reset();
        pcm->Release();
        DestroyMenu(hmenu);
        return NULL;
    }
    return hmenu;
}

HMENU DesktopShellView::GetWinXNewContextMenu()
{
    HKEY hKeys[16];
    UINT cKeys = 0;
    CtxMenuInterfaces *pcm_ifs = _pcmMap[TEXT("New")];
    IContextMenu *pcm = NULL;

    String menukey = JCFG3_DEF("JS_DESKTOP", "cascademenu", "WinXNew", TEXT("")).ToString();
    if (menukey == TEXT("")) {
        return NULL;
    }

    HMENU hmenu = CreatePopupMenu();
    if (!hmenu) {
        return NULL;
    }

    AddClassKeyToArray(menukey.c_str(), hKeys, &cKeys);
    HRESULT hr = CreateDefaultContextMenu(_hwnd, &pcm, hKeys, cKeys);
    for (UINT i = 0; i < cKeys; i++)    // the menu has its own copies
        RegCloseKey(hKeys[i]);
    if (FAILED(hr)) {
        DestroyMenu(hmenu);
        return NULL;
    }
    pcm = pcm_ifs->query_interfaces(pcm);
    // WinPE-Shell: merged at +FCIDM_WINXNEW (SetNewSubMenu), so the merged IDs stay below WPS_IDM_FIRST
    hr = pcm->QueryContextMenu(hmenu, 0, FCIDM_SHVIEWFIRST, WPS_SV_IDLAST - FCIDM_WINXNEW, CMF_NORMAL | CMF_ITEMMENU | CMF_ASYNCVERBSTATE | CMF_SYNCCASCADEMENU);
    if (FAILED(hr)) {
        pcm_ifs->reset();
        pcm->Release();
        DestroyMenu(hmenu);
        return NULL;
    }
    return hmenu;
}

void PrintMenuInfo(HMENU hmenu, IContextMenu *pcm, const TCHAR *space)
{
    MENUITEMINFO mmi = {0};
    mmi.cbSize = sizeof(MENUITEMINFO);
    mmi.fMask = MIIM_ID | MIIM_SUBMENU;
    int count = GetMenuItemCount(hmenu);
    TCHAR verbbuffer[MAX_PATH + 1] = { 0 };
    TCHAR namebuffer[MAX_PATH + 1] = { 0 };
    for (int i = 0; i < count; i++)
    {
        if (GetMenuItemInfo(hmenu, i, TRUE, &mmi)) {
            pcm->GetCommandString(i, GCS_VERBW, NULL, (char *)verbbuffer, MAX_PATH);
            GetMenuString(hmenu, mmi.wID, namebuffer, MAX_PATH, MF_BYCOMMAND);
            _log_(FmtString(TEXT("%s%d |%s|%s| %p"), space, mmi.wID, verbbuffer, namebuffer, mmi.hSubMenu));
            if (mmi.hSubMenu) {
                PrintMenuInfo(mmi.hSubMenu, pcm, L" ");
            }
        }
    }
}

void SetNewSubMenu(HMENU hmenu, HMENU hnewmenu, IContextMenu *pcm)
{
    MENUITEMINFO mmi = { 0 };
    mmi.cbSize = sizeof(MENUITEMINFO);
    mmi.fMask = MIIM_ID | MIIM_SUBMENU;
    int count = GetMenuItemCount(hmenu);
    TCHAR verbbuffer[MAX_PATH + 1] = { 0 };
    TCHAR namebuffer[MAX_PATH + 1] = { 0 };
    for (int i = 0; i < count; i++)
    {
        GetMenuItemInfo(hmenu, i, TRUE, &mmi);
        if (mmi.hSubMenu) {
            pcm->GetCommandString(mmi.wID, GCS_VERBW, NULL, (char *)verbbuffer, MAX_PATH);
            if (wcscmp(verbbuffer, TEXT("WinXNew")) == 0) {
                Shell_MergeMenus(mmi.hSubMenu, hnewmenu, 1, FCIDM_WINXNEW, WPS_SV_IDLAST, 0);   // WinPE-Shell: max below own IDs
                RemoveMenu(mmi.hSubMenu, 0, MF_BYPOSITION);
                break;
                /*
                DestroyMenu(mmi.hSubMenu);
                mmi.hSubMenu = hnewmenu;
                SetMenuItemInfo(hmenu, i, TRUE, &mmi);
                */
            }
        }
    }
}

void SetSubMenuMap(HMENU hmenu, CtxMenuInterfaces *pcm_ifs, map<HMENU, CtxMenuInterfaces *> *pcmMenuMap, int index)
{
    MENUITEMINFO mmi = { 0 };
    mmi.cbSize = sizeof(MENUITEMINFO);
    mmi.fMask = MIIM_ID | MIIM_SUBMENU;
    int count = GetMenuItemCount(hmenu);
    for (int i = index; i < count; i++)
    {
        GetMenuItemInfo(hmenu, i, TRUE, &mmi);
        if (mmi.hSubMenu) {
            (*pcmMenuMap)[mmi.hSubMenu] = pcm_ifs;
        }
    }
}

// ---- desktop menu entries (README.md) ----
// Configuration (WinXShell.jcfg), every field optional:
//   "JS_DESKTOP": { "menu": { "<key>": { "command": "...", "parameters": "...", "text": "...", "hide": false } } }
// keys: display, personalize, sysprops, cmdhere, restartshell, restart, shutdown. Without "command", restart / shutdown use the
// shell's restart / shutdown dialogs (JS_STARTMENU.commands.reboot / shutdown) and restartshell ends the shell process
// (the launcher restarts it).
struct ShellMenuItem {
    UINT id;
    int group;               // a separator is inserted between groups
    const TCHAR *key;
    const TCHAR *text;
    const TCHAR *defcmd;     // NULL: built-in action
    const TCHAR *defparams;
};

static const ShellMenuItem s_shell_menu[] = {
    { WPS_IDM_DISPLAY,      0, TEXT("display"),      TEXT("Display settings"),         TEXT("ms-settings:display"), TEXT("") },
    { WPS_IDM_PERSONALIZE,  0, TEXT("personalize"),  TEXT("Personalize"),              TEXT("ms-settings:personalization"), TEXT("") },
    { WPS_IDM_SYSPROPS,     0, TEXT("sysprops"),     TEXT("System properties"),        TEXT("control.exe"),         TEXT("sysdm.cpl") },
    { WPS_IDM_CMDHERE,      0, TEXT("cmdhere"),      TEXT("Open command window here"), TEXT("cmd.exe"),             TEXT("") },
    { WPS_IDM_RESTARTSHELL, 1, TEXT("restartshell"), TEXT("Restart shell"),            NULL,                        NULL },
    { WPS_IDM_RESTART,      1, TEXT("restart"),      TEXT("Restart..."),               NULL,                        NULL },
    { WPS_IDM_SHUTDOWN,     1, TEXT("shutdown"),     TEXT("Shut down..."),             NULL,                        NULL },
};

static Value ShellMenuCfg(const TCHAR *key, const TCHAR *field, Value defval)
{
    return JCfg_GetValue(&g_JCfg, TEXT("JS_DESKTOP"), TEXT("menu"), key, field, defval);
}

static void AppendShellMenu(HMENU hmenu)
{
    int group = -1;
    for (size_t i = 0; i < _countof(s_shell_menu); i++) {
        const ShellMenuItem &it = s_shell_menu[i];
        if (ShellMenuCfg(it.key, TEXT("hide"), Value(false)).ToBool())
            continue;
        if (it.group != group) {
            int n = GetMenuItemCount(hmenu);
            MENUITEMINFO mii = { 0 };
            mii.cbSize = sizeof(mii);
            mii.fMask = MIIM_FTYPE;
            // no double separator if the shell view menu already ends with one
            if (n > 0 && !(GetMenuItemInfo(hmenu, n - 1, TRUE, &mii) && (mii.fType & MFT_SEPARATOR)))
                AppendMenu(hmenu, MF_SEPARATOR, 0, NULL);
            group = it.group;
        }
        string_t text = ShellMenuCfg(it.key, TEXT("text"), Value(it.text)).ToString();
        AppendMenu(hmenu, MF_STRING, it.id, text.c_str());
    }
}

static DWORD WINAPI ShellExitGuard(LPVOID)
{
    // "Restart shell": if the clean exit (windows destroyed -> message loop ends) hangs, end the process anyway.
    Sleep(WPS_SHELL_EXIT_TIMEOUT);
    _log_(TEXT("WinPE-Shell: clean shell exit timed out - TerminateProcess"));
    TerminateProcess(GetCurrentProcess(), 0x7F05);
    return 0;
}

static void RunShellMenu(HWND hwnd, UINT id)
{
    const ShellMenuItem *it = NULL;
    for (size_t i = 0; i < _countof(s_shell_menu); i++)
        if (s_shell_menu[i].id == id) it = &s_shell_menu[i];
    if (!it)
        return;

    string_t cmd = ShellMenuCfg(it->key, TEXT("command"), Value(it->defcmd ? it->defcmd : TEXT(""))).ToString();
    if (cmd.empty()) {
        switch (id) {
        case WPS_IDM_RESTART:
            ShowRestartWindowsDialog(g_Globals._hwndDesktop);
            break;
        case WPS_IDM_SHUTDOWN:
            ShowExitWindowsDialog(g_Globals._hwndDesktop);
            break;
        case WPS_IDM_RESTARTSHELL:
            PostMessage(g_Globals._hwndDesktop, PM_WPS_RESTART_SHELL, 0, 0);
            break;
        }
        return;
    }

    string_t params = ShellMenuCfg(it->key, TEXT("parameters"), Value(it->defparams ? it->defparams : TEXT(""))).ToString();
    TCHAR desktop[MAX_PATH] = { 0 };
    if (!SHGetSpecialFolderPath(hwnd, desktop, CSIDL_DESKTOPDIRECTORY, TRUE))
        desktop[0] = TEXT('\0');
    // "Open command window here" = the Desktop folder
    WpsRunCommand(hwnd, cmd, params, desktop[0] ? desktop : NULL, FmtString(TEXT("desktop menu '%s'"), it->key));
}

// Runs a configured command (desktop menu, JS_HOTKEY.printscreen, JS_TASKBAR.clock_command): a program with
// parameters, or a URI ("ms-settings:display"). Logs and shows a message box when it cannot be started.
bool WpsRunCommand(HWND hwnd, const string_t &cmd, const string_t &params, const TCHAR *dir, const string_t &what)
{
    if (cmd.empty())
        return false;
    TCHAR program[MAX_PATH];
    SHELLEXECUTEINFO sei = { 0 };
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
    sei.hwnd = hwnd;
    sei.lpFile = ResolveSystemProgram(cmd.c_str(), program, COUNTOF(program)) ? program : cmd.c_str();
    sei.lpParameters = params.empty() ? NULL : params.c_str();
    sei.lpDirectory = dir;
    sei.nShow = SW_SHOWNORMAL;
    // URI commands ("ms-settings:display"): pass the scheme as class. In WinPE, ShellExecuteEx with a bare URI goes
    // through the URL parser, which needs the Internet Shortcut handler (ieframe.dll, not in the image) and fails;
    // with SEE_MASK_CLASSNAME the protocol's shell\open\command is used directly (VM test 2026-11-23).
    string_t scheme;
    size_t colon = cmd.find(TEXT(':'));
    if (colon != string_t::npos && colon > 1 && cmd.find_first_of(TEXT("\\/ \"")) > colon) {
        scheme = cmd.substr(0, colon);
        sei.fMask |= SEE_MASK_CLASSNAME;
        sei.lpClass = scheme.c_str();
    }
    if (!ShellExecuteEx(&sei)) {
        DWORD err = GetLastError();
        _log_(FmtString(TEXT("WinPE-Shell: %s failed (%lu): %s %s"), what.c_str(), err, cmd.c_str(), params.c_str()));
        MessageBox(hwnd, FmtString(TEXT("Could not start:\n%s %s\n\nError %lu."), cmd.c_str(), params.c_str(), err),
                   ResString(IDS_TITLE), MB_OK | MB_ICONERROR);
        return false;
    }
    return true;
}

bool WpsNoRun()
{
    return JCFG2_DEF("JS_STARTMENU", "norun", false).ToBool(false) || SHRestricted(REST_NORUN);
}

// a { "command": "...", "parameters": "..." } object of the configuration (JS_HOTKEY.printscreen, ...)
bool WpsRunConfigured(HWND hwnd, const TCHAR *section, const TCHAR *key)
{
    string_t cmd = JCfg_GetValue(&g_JCfg, section, key, TEXT("command"), Value(TEXT(""))).ToString();
    if (cmd.empty())
        return false;
    string_t params = JCfg_GetValue(&g_JCfg, section, key, TEXT("parameters"), Value(TEXT(""))).ToString();
    return WpsRunCommand(hwnd, cmd, params, NULL, FmtString(TEXT("%s.%s"), section, key));
}

HRESULT DesktopShellView::DoDesktopContextMenu(int x, int y)
{
    CtxMenuInterfaces cmSV_ifs;
    CtxMenuInterfaces cmNew_ifs;

    _pcmMap[TEXT("SV")] = &cmSV_ifs;
    _pcmMap[TEXT("New")] = &cmNew_ifs;
    HMENU hmenu = NULL, hmenuSV = NULL, hmenuNew = NULL;
    
    hmenuSV = GetShellViewContextMenu();
    if (!hmenuSV) {
        _pcmMap.clear();        // pointers to the objects on this stack
        return S_FALSE;
    }
    _cm_ifs = cmSV_ifs;

#if _DEBUG
    _log_(TEXT("SV"));
    PrintMenuInfo(hmenuSV, cmSV_ifs._pctxmenu, L"");
#endif

    if (JCFG3_DEF("JS_DESKTOP", "cascademenu", "WinXNew", TEXT("")).ToString() != TEXT("")) {
        hmenuNew = GetWinXNewContextMenu();
        if (!hmenuNew) {
            _pcmMap.clear();
            SetContextMenuSite(_cm_ifs._pctxmenu, NULL);
            _cm_ifs._pctxmenu->Release();
            _cm_ifs.reset();    // the window procedure forwards menu messages to it
            if (cmNew_ifs._pctxmenu) cmNew_ifs._pctxmenu->Release();
            DestroyMenu(hmenuSV);
            return S_FALSE;
        }
        _pcmMenuMap[hmenuNew] = &cmNew_ifs;

#if _DEBUG
        _log_(FmtString(TEXT("NewMenu 0x%x"), hmenuNew));
        _log_(TEXT("New"));
        PrintMenuInfo(hmenuNew, cmNew_ifs._pctxmenu, L"");
#endif

        SetNewSubMenu(hmenuSV, hmenuNew, cmSV_ifs._pctxmenu);
    }

    hmenu = hmenuSV;
    AppendShellMenu(hmenu);

    SetMenuCursorPos(x, y);
    SetMenuDefaultItem(hmenu, -1, FALSE);
    if (GetKeyState(VK_SHIFT) < 0) {
        AppendMenu(hmenu, MF_SEPARATOR, 0, NULL);
        AppendMenu(hmenu, 0, FCIDM_SHVIEWLAST - 1, ResString(IDS_ABOUT_EXPLORER));
    }
    UINT idCmd = TrackPopupMenu(hmenu, TPM_LEFTALIGN | TPM_RETURNCMD | TPM_RIGHTBUTTON, x, y, 0, _hwnd, NULL);

    if (idCmd == FCIDM_SHVIEWLAST - 1) {
        SetMenuCursorPos(-1, -1);
        explorer_about(_hwnd);
    } else if (idCmd >= WPS_IDM_FIRST && idCmd <= WPS_IDM_LAST) {
        SetMenuCursorPos(-1, -1);
        RunShellMenu(_hwnd, idCmd);
    } else if (idCmd) {
        UINT idCmd0 = idCmd;
        IContextMenu *pcm = _cm_ifs._pctxmenu;
        String menuname;
        WCHAR namebuffer[MAX_PATH + 1] = { 0 };
        if (idCmd >= FCIDM_WINXNEW && cmNew_ifs._pctxmenu) {
            pcm = cmNew_ifs._pctxmenu;
            idCmd -= FCIDM_WINXNEW;
        }
        // New > ... (a submenu command; Paste, Undo ... are on the first level): the new item goes where the menu was
        // opened with the mouse, (-1, -1) from the keyboard
        POINT pt = { x, y };
        if ((x != -1 || y != -1) && IsSubmenuCommand(hmenu, idCmd0))
            ExpectNewDesktopItemAt(_hwndListView, pt);
        DoInvokeCommand(_hwnd, pcm, idCmd);
        if (pcm != cmNew_ifs._pctxmenu) {
            SetMenuCursorPos(-1, -1);
        }
    }

    _pcmMap.clear();
    _pcmMenuMap.clear();
    SetContextMenuSite(_cm_ifs._pctxmenu, NULL);   // the site holds a reference to the view
    _cm_ifs._pctxmenu->Release();
    _cm_ifs.reset();
    if (cmNew_ifs._pctxmenu) cmNew_ifs._pctxmenu->Release();

    DestroyMenu(hmenu);
    if (hmenuNew) DestroyMenu(hmenuNew);

    return S_OK;
}


#define ARRANGE_BORDER_DOWN  8
#define ARRANGE_BORDER_HV    9
#define ARRANGE_ROUNDABOUT  10

static const POINTS s_align_start[] = {
    {0, 0}, // left/top
    {0, 0},
    {1, 0}, // right/top
    {1, 0},
    {0, 1}, // left/bottom
    {0, 1},
    {1, 1}, // right/bottom
    {1, 1},

    {0, 0}, // left/top
    {0, 0},
    {0, 0}
};

static const POINTS s_align_dir1[] = {
    { 0, +1},   // down
    { +1,  0},  // right
    { -1,  0},  // left
    { 0, +1},   // down
    { 0, -1},   // up
    { +1,  0},  // right
    { -1,  0},  // left
    { 0, -1},   // up

    { 0, +1},   // down
    { +1,  0},  // right
    { +1,  0}   // right
};

static const POINTS s_align_dir2[] = {
    { +1,  0},  // right
    { 0, +1},   // down
    { 0, +1},   // down
    { -1,  0},  // left
    { +1,  0},  // right
    { 0, -1},   // up
    { 0, -1},   // up
    { -1,  0},  // left

    { +1,  0},  // right
    { 0, +1},   // down
    { 0, +1}    // down
};

typedef pair<int, int> IconPos;
typedef map<IconPos, int> IconMap;

void DesktopShellView::PositionIcons(int dir)
{
    DWORD spacing = ListView_GetItemSpacing(_hwndListView, FALSE);

    RECT work_area;
    SystemParametersInfo(SPI_GETWORKAREA, 0, &work_area, 0);

    const POINTS &dir1 = s_align_dir1[_icon_algo];
    const POINTS &dir2 = s_align_dir2[_icon_algo];
    const POINTS &start_pos = s_align_start[_icon_algo];

    int dir_x1 = dir1.x;
    int dir_y1 = dir1.y;
    int dir_x2 = dir2.x;
    int dir_y2 = dir2.y;

    int cx = LOWORD(spacing);
    int cy = HIWORD(spacing);

    int dx1 = dir_x1 * cx;
    int dy1 = dir_y1 * cy;
    int dx2 = dir_x2 * cx;
    int dy2 = dir_y2 * cy;

    int xoffset = (cx - GetSystemMetrics(SM_CXICON)) / 2;
    int yoffset = (cy - GetSystemMetrics(SM_CYICON)) / 2;

    int start_x = start_pos.x * (work_area.right - cx) + xoffset;
    int start_y = start_pos.y * (work_area.bottom - cy) + yoffset;

    int x = start_x;
    int y = start_y;

    int all = ListView_GetItemCount(_hwndListView);
    if (all == 0) return; //no icon


    /* disable default allignment */
    // SetWindowStyle(_hwndListView, GetWindowStyle(_hwndListView)&~LVS_ALIGNMASK);//|LVS_ALIGNTOP|LVS_AUTOARRANGE);
    /* remove LVS_EX_SNAPTOGRID externded style before call SetItemPosition32 */
    DWORD ext_style = ListView_GetExtendedListViewStyle(_hwndListView);

    BOOL n = ext_style & LVS_EX_SNAPTOGRID;
    if ((ext_style & LVS_EX_SNAPTOGRID) == LVS_EX_SNAPTOGRID) {
        ListView_SetExtendedListViewStyle(_hwndListView, ext_style & ~LVS_EX_SNAPTOGRID);
    }

    int i1, i2;

    if (dir > 0) {
        i1 = 0;
        i2 = all;
    } else {
        i1 = all - 1;
        i2 = -1;
    }

    IconMap pos_idx;
    int cnt = 0;
    int xhv = start_x;
    int yhv = start_y;

    for (int idx = i1; idx != i2; idx += dir) {
        pos_idx[IconPos(y, x)] = idx;

        if (_icon_algo == ARRANGE_BORDER_DOWN) {
            if (++cnt & 1)
                x = work_area.right - x - cx + 2 * xoffset;
            else {
                y += dy1;

                if (y + cy - 2 * yoffset > work_area.bottom) {
                    y = start_y;
                    start_x += dx2;
                    x = start_x;
                }
            }

            continue;
        } else if (_icon_algo == ARRANGE_BORDER_HV) {
            if (++cnt & 1)
                x = work_area.right - x - cx + 2 * xoffset;
            else if (cnt & 2) {
                yhv += cy;
                y = yhv;
                x = start_x;

                if (y + cy - 2 * yoffset > work_area.bottom) {
                    start_x += cx;
                    xhv = start_x;
                    x = xhv;
                    start_y += cy;
                    yhv = start_y;
                    y = yhv;
                }
            } else {
                xhv += cx;
                x = xhv;
                y = start_y;

                if (x + cx - 2 * xoffset > work_area.right) {
                    start_x += cx;
                    xhv = start_x;
                    x = xhv;
                    start_y += cy;
                    yhv = start_y;
                    y = yhv;
                }
            }

            continue;
        } else if (_icon_algo == ARRANGE_ROUNDABOUT) {

            ///@todo

        }

        x += dx1;
        y += dy1;

        if (x < 0 || x + cx - 2 * xoffset > work_area.right) {
            x = start_x;
            y += dy2;
        } else if (y < 0 || y + cy - 2 * yoffset > work_area.bottom) {
            y = start_y;
            x += dx2;
        }
    }

    for (IconMap::const_iterator it = pos_idx.begin(); it != pos_idx.end(); ++it) {
        const IconPos &pos = it->first;

        ListView_SetItemPosition32(_hwndListView, it->second, pos.second, pos.first);
    }

    if ((ext_style & LVS_EX_SNAPTOGRID) == LVS_EX_SNAPTOGRID) {
        ListView_SetExtendedListViewStyle(_hwndListView, ext_style);
    }
    //ListView_RedrawItems(_hwndListView, 0,all - 1);
    //UpdateWindow(_hwndListView);
}
