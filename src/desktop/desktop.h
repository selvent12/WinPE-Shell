/* Modified for WinPE-Shell, 2026-11-22 and later, by selvent12: see the git history and the change list in README.md. */
/*
 * Copyright 2003, 2004 Martin Fuchs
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
// desktop.h
//
// Martin Fuchs, 09.08.2003
//
#include "utility/shellbrowserimpl.h"
#include <map>

#ifndef string_t
#ifdef UNICODE
#define string_t std::wstring
#else
#define string_t string
#endif
#endif

#define PM_SET_ICON_ALGORITHM   (WM_APP+0x19)
#define PM_GET_ICON_ALGORITHM   (WM_APP+0x1A)
#define PM_WPS_RESTART_SHELL   (WM_APP+0x30)   // WinPE-Shell: desktop menu "Restart shell" (shell exits, WinPE-ShellStart restarts it)

// desktop background menu entries (README.md). The shell view and "New" menus get IDs below
// WPS_IDM_FIRST only, so these never collide with shell verbs.
#define WPS_IDM_FIRST          0x7F00
#define WPS_IDM_DISPLAY        0x7F00
#define WPS_IDM_CMDHERE        0x7F01
#define WPS_IDM_RESTART        0x7F02
#define WPS_IDM_SHUTDOWN       0x7F03
#define WPS_IDM_SYSPROPS       0x7F04
#define WPS_IDM_RESTARTSHELL   0x7F05
#define WPS_IDM_PERSONALIZE    0x7F06
#define WPS_IDM_LAST           0x7F06
#define WPS_SV_IDLAST          (WPS_IDM_FIRST - 1)
#define WPS_SHELL_EXIT_TIMEOUT 8000            // ms: clean exit for "Restart shell", then TerminateProcess
#define WPS_EXIT_RESTART_REQUESTED 0x7F04      // process exit code after a requested restart (guard: 0x7F05)
extern bool g_restart_requested;
// configured commands: a program + parameters or a URI (desktop menu, JS_HOTKEY.printscreen, JS_TASKBAR.clock_command)
bool WpsRunCommand(HWND hwnd, const string_t &cmd, const string_t &params, const TCHAR *dir, const string_t &what);
bool WpsRunConfigured(HWND hwnd, const TCHAR *section, const TCHAR *key);
// exact entry of a "a;b;c" list (names of windows to ignore); never for an empty name
bool WpsListHasToken(const String &list, LPCTSTR name);
// JS_STARTMENU.norun or the NoRun policy: no Run dialog, no commands typed in the Start menu search
bool WpsNoRun();
#define IDHK_PRINTSCREEN       5                // JS_HOTKEY.printscreen { "command", "parameters" }
#define ID_TIMER_RES_RESTART   0x7F10           // resolution changed -> shell restart (JS_DESKTOP.restart_on_resolution_change)

struct AM_DesktopShellWindow : public Window {
    typedef Window super;
    AM_DesktopShellWindow(HWND hwnd);
    static HWND Create();
};

/*
 /// subclassed background window behind the visible desktop window
struct BackgroundWindow : public SubclassedWindow
{
    typedef SubclassedWindow super;

    BackgroundWindow(HWND hwnd);

protected:
    LRESULT WndProc(UINT nmsg, WPARAM wparam, LPARAM lparam);

    void    DrawDesktopBkgnd(HDC hdc);

    int     _display_version;
};
*/

/// subclassed ShellView window
// desktop icon layout (desktop.cpp): saved per icon cell size and screen size, put back by a new desktop
void SaveDesktopLayout(HWND hwndList);
// the next item renamed right after a New > ... command of the desktop menu goes to this screen point
void ExpectNewDesktopItemAt(HWND hwndList, POINT screen);
void PlaceNewDesktopItem(HWND hwndList, int item);
void DesktopLayoutChanged(HWND hwndList);
extern bool g_desktopDragging;      // icons are being dragged from the desktop (SHDoDragDrop loop)

typedef struct DesktopShellView : public ExtMultiContextMenuHandlerT<SubclassedWindow> {
    typedef ExtMultiContextMenuHandlerT<SubclassedWindow> super;

    DesktopShellView(HWND hwnd, IShellView *pShellView);
    ~DesktopShellView();

    POINT   GetMenuCursorPos();
    void    SetMenuCursorPos(LONG x, LONG y);

    // drag of desktop icons started here (DragSelection): a drop on an empty place of the desktop or on the dragged
    // items themselves only moves the icons (DesktopDropTarget asks), any other drop goes to the shell view
    bool    IsIconMoveDrop(POINTL pt, DWORD keys);
    bool    IsRightIconDrop(POINTL pt);
    void    MoveDraggedIcons(POINTL pt);
protected:
    bool    IsIconSpot(POINTL pt);
    bool    _dragSelf = false;
    bool    _dragRight = false;
    POINT   _dragStart = { 0, 0 };
    std::vector<LPITEMIDLIST> _dragPidls;
    std::vector<POINT> _dragPts;

    IShellView *_pShellView;

    LRESULT WndProc(UINT nmsg, WPARAM wparam, LPARAM lparam);
    int     Command(int id, int code);
    int     Notify(int id, NMHDR *pnmh);
    bool    InitDragDrop();
    void    DragSelection(POINT start, bool right);
    void    Refresh();
    bool    DoContextMenu(int x, int y);
    HBITMAP SHLoadDIBitmap(LPCTSTR szFileName, int *pnWidth, int *pnHeight);
    LRESULT LoadWallpaper(BOOL fInitial);
    HBITMAP StretchWallpaper();
    void    DrawDesktopBkgnd(HDC hdc);
    HRESULT DoDesktopContextMenu(int x, int y);
    void    PositionIcons(int dir = 1);
    HMENU   GetShellViewContextMenu();
    HMENU   GetWinXNewContextMenu();

    HWND    _hwndListView;
    int     _icon_algo;
    POINT   _menu_pt;
    DWORD   _fStyleWallp;
    HBITMAP _hbmWallp;
    HBRUSH  _hbrWallp;
    RECT     _work_area;
    RECT    _rcWp;
    RECT    _rcBitmapWp;
    TCHAR   _szBMPName[MAX_PATH + 1];
}DesktopShellView, *PDesktopShellView;


/// Implementation of the Explorer desktop window
struct DesktopWindow : public PreTranslateWindow, public IShellBrowserImpl {
    typedef PreTranslateWindow super;

    DesktopWindow(HWND hwnd);
    ~DesktopWindow();

    static HWND Create();

    virtual HRESULT STDMETHODCALLTYPE GetWindow(HWND *lphwnd)
    {
        *lphwnd = _hwnd;
        return S_OK;
    }

    virtual HRESULT STDMETHODCALLTYPE QueryActiveShellView(IShellView **ppshv)
    {
        _pShellView->AddRef();
        *ppshv = _pShellView;
        return S_OK;
    }

    virtual HRESULT STDMETHODCALLTYPE GetControlWindow(UINT id, HWND *lphwnd)
    {
        return E_NOTIMPL;
    }

    // the shell view keeps its state here (icon positions moved by the user, view settings); without it a refresh put
    // every icon back in its first place. In the registry, so in RAM: gone when the PE restarts.
    virtual HRESULT STDMETHODCALLTYPE GetViewStateStream(DWORD grfMode, LPSTREAM *ppStrm)
    {
        // per display scale and screen size: pixel positions of one do not fit another
        HDC dc = ::GetDC(NULL);
        WCHAR name[64];
        swprintf_s(name, L"ViewState-%d-%dx%d", dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
        if (dc) ::ReleaseDC(NULL, dc);
        *ppStrm = SHOpenRegStream2W(HKEY_CURRENT_USER, L"Software\\MyPE\\WinPE-Shell\\Desktop", name, grfMode);
        return *ppStrm ? S_OK : E_FAIL;
    }

    virtual HRESULT STDMETHODCALLTYPE SendControlMsg(UINT id, UINT uMsg, WPARAM wParam, LPARAM lParam, LRESULT *pret)
    {
        return E_NOTIMPL;
    }

protected:
    LRESULT Init(LPCREATESTRUCT pcs);
    LRESULT WndProc(UINT nmsg, WPARAM wparam, LPARAM lparam);
    void NotificationReceipt(WPARAM wparam, LPARAM lparam);

    ULONG _hSHNotify;
    PDesktopShellView _pDesktopShellView;
    IShellView *_pShellView;
    IFolderView2 *_pFolderView;
    WindowHandle _desktopBar;
    HACCEL _hAccel;
    virtual HRESULT OnDefaultCommand(LPIDA pida);
    void    RegisterHotkeys(BOOL unreg = FALSE);
    void    ProcessHotKey(int id_hotkey);
};
