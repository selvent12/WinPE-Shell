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
// Explorer and Desktop clone
//
// taskbar.h
//
// Martin Fuchs, 16.08.2003
//


//#include "shellhook.h"


#pragma once

#define CLASSNAME_TASKBAR       TEXT("MSTaskSwWClass")
#define TITLE_TASKBAR           TEXT("Running Applications")

#define IDC_FIRST_APP   0x2000

//#define TASKBAR_AT_TOP

#define TASKBUTTONWIDTH_MIN     DPI_SX(38)
#define TASKBUTTONWIDTH_MAX     DPI_SX(160)


#define IDW_TASKTOOLBAR 100


#define PM_GET_LAST_ACTIVE  (WM_APP+0x1D)


/// internal task bar button management entry
struct TaskBarEntry {
    TaskBarEntry();

    int     _id;    // ID for WM_COMMAND
    HBITMAP _hbmp;
    HICON   _hicon; // win11 style: own copy of the window icon (drawn over the rounded button background)
    int     _bmp_idx;
    int     _used;
    int     _btn_idx;
    String  _title;
    BYTE    _fsState;
    String  _exe;           // program of the window (middle click: new instance)
    String  _group;         // windows of one program share one button (JS_TASKBAR.group_buttons)
    int     _groupCount;    // on the visible button of a group: number of windows
    bool    _active;        // the window (or its owned window) is in the foreground
};

/// small IDropTarget calling back its owner (task buttons: hover activates the window; quick launch: drop pins)
struct SimpleDropTarget : public IDropTarget {
    typedef DWORD (*OverFn)(void *ctx, IDataObject *data, DWORD keys, POINTL pt, bool enter);  // returns the effect
    typedef void (*LeaveFn)(void *ctx);
    typedef DWORD (*DropFn)(void *ctx, IDataObject *data, DWORD keys, POINTL pt);
    SimpleDropTarget(HWND hwnd, void *ctx, OverFn over, LeaveFn leave, DropFn drop);
    ~SimpleDropTarget();
    STDMETHODIMP QueryInterface(REFIID riid, void **ppv);
    STDMETHODIMP_(ULONG) AddRef();
    STDMETHODIMP_(ULONG) Release();
    STDMETHODIMP DragEnter(IDataObject *pdo, DWORD keys, POINTL pt, DWORD *eff);
    STDMETHODIMP DragOver(DWORD keys, POINTL pt, DWORD *eff);
    STDMETHODIMP DragLeave();
    STDMETHODIMP Drop(IDataObject *pdo, DWORD keys, POINTL pt, DWORD *eff);
    static void Register(HWND hwnd, void *ctx, OverFn over, LeaveFn leave, DropFn drop);
private:
    LONG _ref = 1;
    HWND _hwnd;
    void *_ctx;
    OverFn _fnOver; LeaveFn _fnLeave; DropFn _fnDrop;
    IDropTargetHelper *_helper = NULL;
    IDataObject *_data = NULL;
};

/// map for managing the task bar buttons, mapped by application window handle
struct TaskBarMap : public map<HWND, TaskBarEntry> {
    ~TaskBarMap();

    iterator find_id(int id);
};


/// Taskbar window
struct TaskBar : public Window {
    typedef Window super;

    TaskBar(HWND hwnd);
    ~TaskBar();

    static HWND Create(HWND hwndParent);

protected:
    WindowHandle _htoolbar;
    TaskBarMap  _map;
    int         _next_id;
    WindowHandle _last_foreground_wnd;
    int         _last_btn_width;
    bool        _task_close_button;     ///< JS_TASKBAR.task_close_button: "x" on the hovered task button
    int         _last_btn_count;
    MINIMIZEDMETRICS _mmMetrics_org;

    const UINT WM_SHELLHOOK;

    LRESULT Init(LPCREATESTRUCT pcs);
    LRESULT WndProc(UINT nmsg, WPARAM wparam, LPARAM lparam);
    int     Command(int id, int code);
    int     Notify(int id, NMHDR *pnmh);

    void    ActivateApp(TaskBarMap::iterator it, bool can_minimize = true, bool can_restore = true);
    void    ShowAppSystemMenu(TaskBarMap::iterator it);

    static BOOL CALLBACK EnumWndProc(HWND hwnd, LPARAM lparam);

    void    Refresh();
    void    ResizeButtons();
    int     DrawW11Button(LPNMTBCUSTOMDRAW cd);
    bool    CloseZone(int id, RECT *zone) const;    ///< the "x" area of a task button (toolbar client coords)
    void    DrawCloseGlyph(HDC hdc, int id);
    void    W11_SetButtonMetrics(int width, int height);

    HWND        _w11_last_fg = 0;   // win11: foreground window at the last repaint (repaint only on a change)

    // Explorer-like behaviour (README): grouped buttons, window previews, middle click, drag hover
    bool        _group_buttons = true;  ///< JS_TASKBAR.group_buttons
    bool        _previews = true;       ///< JS_TASKBAR.previews: thumbnails of the windows when a button is hovered
    int         _hover_id = 0;          ///< task button under the mouse
    int         _drag_id = 0;           ///< task button under a drag (OLE drag and drop)
    void    GroupButtons();
    int     VisibleButtons() const;
    void    GroupWindows(TaskBarMap::iterator it, std::vector<HWND> &wins);
    void    ShowPreview(int id, bool sticky);
    void    NewInstance(TaskBarMap::iterator it);
    static LRESULT CALLBACK ToolbarSubclass(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref);
    static DWORD DragOverCb(void *ctx, IDataObject *data, DWORD keys, POINTL pt, bool enter);
    static void DragLeaveCb(void *ctx);
    static DWORD DropCb(void *ctx, IDataObject *data, DWORD keys, POINTL pt);

public:
    static int W11_WidthFor(int buttons);     // width the task buttons need (win11 style)
    static int W11_MaxWidth;                  // space the desktop bar can give the task buttons (set in its Resize)
};
