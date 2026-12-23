// Modified for WinPE-Shell, 2026-11-22 and later, by selvent12: see the git history and the change list in README.md.


#include <precomp.h>
#include <Dwmapi.h>

#include "../resource.h" /* IDI_EXPLORER */
#include "fileexplorer.h"

#pragma comment(lib, "Dwmapi.lib")

#define CLSID_MyComputerName     TEXT("::{20D04FE0-3AEA-1069-A2D8-08002B30309D}")
#define CLSID_RecycleBinName     TEXT("::{645FF040-5081-101B-9F08-00AA002F954E}")
#define CLSID_UsersFilesName     TEXT("::{59031A47-3F72-44A7-89C5-5595FE6B30EE}")
#define CLSID_MyDocumentsName    TEXT("::"STR_MYDOCS_CLSID)
//"{450D8FBA-AD25-11D0-98A8-0800361B1103}"

#define DEF_GUID(name, l, w1, w2, b1, b2, b3, b4, b5, b6, b7, b8) \
        EXTERN_C const GUID DECLSPEC_SELECTANY name \
                = { l, w1, w2, { b1, b2,  b3,  b4,  b5,  b6,  b7,  b8 } }

DEF_GUID(CLSID_UsersFiles, 0x59031a47, 0x3f72, 0x44a7, 0x89, 0xc5, 0x55, 0x95, 0xfe, 0x6b, 0x30, 0xee);//59031A47-3F72-44A7-89c5-5595fe6b30ee
DEF_GUID(CLSID_MyDocuments, 0x450d8fba, 0xad25, 0x11d0, 0x98, 0xa8, 0x08, 0x00, 0x36, 0x1b, 0x11, 0x03);//450d8fba-ad25-11d0-98a8-0800361b1103

//#include "../utility/window.h"

/*
#ifndef _WIN64
typedef BOOL(WINAPI *LPFN_ISWOW64PROCESS) (HANDLE, PBOOL);
LPFN_ISWOW64PROCESS fnIsWow64Process;
BOOL IsWow64()
{
    BOOL bIsWow64 = FALSE;

    //IsWow64Process is not available on all supported versions of Windows.
    //Use GetModuleHandle to get a handle to the DLL that contains the function
    //and GetProcAddress to get a pointer to the function if available.

    fnIsWow64Process = (LPFN_ISWOW64PROCESS)GetProcAddress(
        GetModuleHandle(TEXT("kernel32")), "IsWow64Process");

    if (NULL != fnIsWow64Process) {
        if (!fnIsWow64Process(GetCurrentProcess(), &bIsWow64)) {
            //handle error
        }
    }
    return bIsWow64;
}
#endif
*/

HHOOK FileExplorerWindow::HookHandle = NULL;
FileExplorerWindow::FileExplorerWindow(HWND hwnd)
    : super(hwnd)
{
}

FileExplorerWindow::~FileExplorerWindow()
{
    // don't exit desktop when closing file manager window
    if (!g_Globals._desktop_mode) {
        ReleaseHook();
        PostQuitMessage(0);
    }
}

void FileExplorerWindow::ReleaseHook()
{
    if (HookHandle) {
        UnhookWindowsHookEx(HookHandle);
        HookHandle = NULL;
    }
}

#define WM_OPENDIALOG (WM_USER+1)
#define WM_CUSTOMDIALOG (WM_USER+2)

HWND FileExplorerWindow::Create()
{
    static IconWindowClass wcFileExplorer(FILEEXPLORERWINDOWCLASSNAME, IDI_EXPLORER);
    HWND hFrame = Window::Create(WINDOW_CREATOR(FileExplorerWindow), 0,
        wcFileExplorer, TEXT("File Explorer"),
        WS_OVERLAPPEDWINDOW, //WS_VISIBLE | WS_CHILD | SS_SIMPLE,
        CW_USEDEFAULT, CW_USEDEFAULT, 100, 100, 0);
    //ShowWindow(hFrame, SW_SHOW);
    return hFrame;
}

#define FILEEXPLORER_MAGICID 0x5758534d //'W', 'X', 'S', 'M' WinXShell Mark
static int isFileExplorerWindow(HWND hwnd)
{
    LONG_PTR mark = GetWindowLongPtr(hwnd, GWLP_USERDATA);
    if (mark == FILEEXPLORER_MAGICID) return 1;
    return 0;
}

#define MINBUTTON_CLICKED MAKELONG(HTMINBUTTON, WM_LBUTTONDOWN)
#define MINBUTTON_MOUSEMOVED MAKELONG(HTMINBUTTON, WM_MOUSEMOVE)

LRESULT WINAPI MinButtonHooker(int code, WPARAM wParam, LPARAM lParam)
{
    static int seq = 0;
    if (code == HC_ACTION) {
        CWPSTRUCT *pData = (CWPSTRUCT*)lParam;
        if (pData->message == WM_SETCURSOR) {
            if (pData->lParam == MINBUTTON_CLICKED) {
                if (isFileExplorerWindow(pData->hwnd)) {
                    LOG(TEXT("MINBUTTON_DOWN"));
                    seq = 1;
                }
            } else if (seq == 2 && HIWORD(pData->lParam) == WM_MOUSEMOVE) {
                seq = 0;
                if (LOWORD(pData->lParam) == HTMINBUTTON) {
                    LOG(TEXT("MINBUTTON_UP"));
                    ShowWindow(pData->hwnd, SW_SHOWMINNOACTIVE);
                }
            }
        } else if (seq == 1 && pData->message == WM_CAPTURECHANGED) {
            seq = 2;
        }
    }
    return CallNextHookEx(NULL, code, wParam, lParam);
}

HWND FileExplorerWindow::Create(HWND hwnd, String path)
{
    HWND hFrame = Create();
    if (!hFrame) {
        // without a window nobody ends the message loop of a separate folder process
        if (!g_Globals._desktop_mode)
            PostQuitMessage(1);
        return 0;
    }
    BOOL dwmEnabled = FALSE;

    BOOL minbutton_hook = JCFG2_DEF("JS_FILEEXPLORER", "minbutton_hook", false).ToBool();

    DwmGetWindowAttribute(hFrame, DWMWA_NCRENDERING_ENABLED, &dwmEnabled, sizeof(BOOL));
    if (!minbutton_hook && dwmEnabled) {
        TCHAR sysPathBuff[MAX_PATH] = { 0 };
        GetWindowsDirectory(sysPathBuff, MAX_PATH);
        String dwmPath = sysPathBuff;
        LOG(TEXT("dwmEnabled:TRUE"));
#ifdef _WIN64
        dwmPath.append(_T("\\System32\\dwm.exe"));
#else
        dwmPath.append(_T("\\SysNative\\dwm.exe"));
#endif
        if (!PathFileExists(dwmPath)) {
            LOG(TEXT("!FileExists(dwm.exe) => dwmEnabled:FALSE"));
            dwmEnabled = FALSE;
        }
    }

    //fix issue that can't minimize window when clicking minimizebox if dwm is enabled.
    if (FileExplorerWindow::HookHandle == NULL && (minbutton_hook || dwmEnabled)) {
        LOG(TEXT("MinButtonHooker:ON"));
        HookHandle = SetWindowsHookEx(WH_CALLWNDPROC,
            (HOOKPROC)MinButtonHooker, (HINSTANCE)NULL, (DWORD)GetCurrentThreadId());
    }

    String *dirpath = new String(path);
    if (!PostMessage(hFrame, WM_OPENDIALOG, (WPARAM)hFrame, (LPARAM)dirpath)) {
        delete dirpath;
        DestroyWindow(hFrame);
        return 0;
    }
    return hFrame;
}

LRESULT FileExplorerWindow::WndProc(UINT nmsg, WPARAM wparam, LPARAM lparam)
{
    //_log_(FmtString(TEXT("0x%x"), nmsg));
    LRESULT res = 0;
    if (nmsg == WM_OPENDIALOG) {
        String *path = (String *)lparam;
        OpenDialog((HWND)wparam, *path);
        delete path;
        PostMessage((HWND)wparam, WM_CLOSE, 0, 0);
        return S_OK;
    } else if (nmsg == WM_SETTINGCHANGE) {
        HandleEnvChangeBroadcast(lparam);
    }
    return super::WndProc(nmsg, wparam, lparam);
}


int FileExplorerWindow::OpenDialog(HWND hwnd, String path)
{
    HRESULT hr;
    IFileOpenDialog *pDlg = NULL;
    COMDLG_FILTERSPEC aFileTypes[] = {
        { L"All files", L"*.*" }
    };
    // Create the file-open dialog COM object.
    hr = CoCreateInstance(CLSID_FileOpenDialog,
        NULL,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&pDlg));

    if (FAILED(hr))
        return 0;

    // Set the dialog's caption text and the available file types.
    // NOTE: Error handling omitted here for clarity.
    //pDlg->SetFileTypes(_countof(aFileTypes), aFileTypes);
    pDlg->SetTitle(path.c_str());
    pDlg->SetOptions(FOS_NOVALIDATE | FOS_ALLNONSTORAGEITEMS | FOS_ALLOWMULTISELECT | FOS_NODEREFERENCELINKS);

    IShellItem *psi = NULL;
    //LPITEMIDLIST pidlControlPanel;
    //SHGetSpecialFolderLocation(NULL, CSIDL_CONTROLS, &pidlControlPanel);
    //hr = SHCreateItemFromIDList(pidlControlPanel, IID_PPV_ARGS(&psi));
    //hr = SHCreateItemInKnownFolder(CLSID_ControlPanel, 0, NULL, IID_PPV_ARGS(&psi));
    hr = SHCreateItemFromParsingName(path.c_str(), NULL, IID_PPV_ARGS(&psi));
    if (SUCCEEDED(hr)) {
        pDlg->SetFolder(psi);
        psi->Release();
    }

    // Create an event handling object, and hook it up to the dialog.
    IFileDialogEvents *pfde = NULL;
    hr = CFileDialogEventHandler_CreateInstance(IID_PPV_ARGS(&pfde));
    if (SUCCEEDED(hr)) {
        DWORD dwCookie = 0;
        hr = pDlg->Advise(pfde, &dwCookie);
        if (SUCCEEDED(hr)) {
            //PostMessage(hwnd, WM_CUSTOMDIALOG, (WPARAM)pDlg, (LPARAM)0);
            // Show the dialog.
            hr = pDlg->Show(hwnd);

            // Unhook the event handler
            pDlg->Unadvise(dwCookie);
        }
        pfde->Release();
    }
    pDlg->Release();
    return 0;
}

static int CustomFileDialog(IFileOpenDialog *pfd)
{
    IOleWindow *pWindow = NULL;
    HRESULT hr = pfd->QueryInterface(IID_PPV_ARGS(&pWindow));

    if (FAILED(hr)) return -1;
    HWND hwndDialog;
    hr = pWindow->GetWindow(&hwndDialog);
    pWindow->Release();
    if (FAILED(hr)) return 0;

    // Disable non-client area rendering on the window.
    //DWMNCRENDERINGPOLICY ncrp = DWMNCRP_DISABLED;
    //DwmSetWindowAttribute(hwndDialog, DWMWA_NCRENDERING_POLICY, &ncrp, sizeof(ncrp));

    LONG lStyle = 0;
    lStyle = GetWindowLong(hwndDialog, GWL_EXSTYLE);
    SetWindowExStyle(hwndDialog, lStyle & ~WS_EX_DLGMODALFRAME & ~WS_EX_CONTROLPARENT |
        WS_EX_OVERLAPPEDWINDOW | WS_EX_APPWINDOW);
    lStyle = GetWindowStyle(hwndDialog);
    SetWindowStyle(hwndDialog, lStyle | WS_OVERLAPPEDWINDOW);
    // Set magic id for MinButtonHooker() function
    SetWindowLongPtr(hwndDialog, GWLP_USERDATA, FILEEXPLORER_MAGICID);

    //_log_(FmtString(TEXT("0x%x"), lStyle | ~WS_EX_DLGMODALFRAME | ~WS_EX_CONTROLPARENT));
    //SetWindowExStyle(hwndDialog, 0x110 | WS_EX_APPWINDOW);
    RECT rc;
    GetWindowRect(hwndDialog, &rc);
    SetWindowPos(hwndDialog, HWND_NOTOPMOST, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, SWP_DRAWFRAME);

    static int height = JCFG2_DEF("JS_FILEEXPLORER", "padding-bottom", 20).ToInt();
    if (height == 0) return 1;

    /* hide filename label */
    HWND item = GetDlgItem(hwndDialog, 0x442);
    ShowWindow(item, SW_HIDE);

    /* hide filename combox */
    item = GetDlgItem(hwndDialog, 0x47C);
    ShowWindow(item, SW_HIDE);

    /* hide filename filter combox */
    item = GetDlgItem(hwndDialog, 0x470);
    ShowWindow(item, SW_HIDE);

    /* hide OK button */
    item = GetDlgItem(hwndDialog, 1);
    ShowWindow(item, SW_HIDE);
    GetWindowRect(item, &rc);

    /* move OK button to adjust the listview height */
    MoveWindow(item, rc.left, ((rc.bottom - rc.top) * 15 - height), rc.right - rc.left, rc.bottom - rc.top, FALSE);

    /* hide Cancel button */
    item = GetDlgItem(hwndDialog, 2);
    ShowWindow(item, SW_HIDE);

    return 1;
}


extern std::wstring s2w(const std::string& str, UINT cp = CP_ACP);
extern std::string w2s(const std::wstring& wstr);
extern std::string w2s(const wchar_t *wstr);

#ifndef LOGA
extern void _logA_(LPCSTR txt);

#define LOGA(txt) _logA_(txt)
#endif

IFACEMETHODIMP CFileDialogEventHandler::OnFolderChanging(IFileDialog *pDlg, IShellItem *pItem)
{
    LPOLESTR pwsz = NULL;
    HRESULT hr = pItem->GetDisplayName(SIGDN_PARENTRELATIVEFORUI, &pwsz);
    if (SUCCEEDED(hr)) {
        LOGA(w2s(pwsz).c_str());
        CoTaskMemFree(pwsz);
        pwsz = NULL;
    }

    hr = pItem->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &pwsz);
    if (SUCCEEDED(hr)) {
       string abspath = w2s(pwsz);
       const char *ptr = abspath.c_str();
        LOGA(ptr);
        if (strcmp(ptr, "::{20D04FE0-3AEA-1069-A2D8-08002B30309D}\\::{21EC2020-3AEA-1069-A2DD-08002B30309D}") == 0 ||
            strcmp(ptr, "::{26EE0668-A00A-44D7-9371-BEB064C98683}") == 0) {
            launch_file(g_Globals._hwndDesktop, TEXT("control.exe"));
        }
        CoTaskMemFree(pwsz);
    }
    return S_OK; 
}

IFACEMETHODIMP CFileDialogEventHandler::OnFolderChange(IFileDialog *pDlg)
{
    if (!m_DialogInited) {
        CustomFileDialog((IFileOpenDialog *)pDlg);
        m_DialogInited = TRUE;
    }
    IShellItem *pItem = NULL;
    HRESULT hr = pDlg->GetFolder(&pItem);
    if (FAILED(hr)) return S_OK;
    LPOLESTR pwsz = NULL;
    hr = pItem->GetDisplayName(SIGDN_NORMALDISPLAY, &pwsz);
    pItem->Release();
    if (FAILED(hr)) return S_OK;
    pDlg->SetTitle(pwsz);
    CoTaskMemFree(pwsz);
    return S_OK;
}

IFACEMETHODIMP CFileDialogEventHandler::OnFileOk(IFileDialog *pDlg)
{
    TCHAR path[MAX_PATH] = {0};
    IShellItem *pItem = NULL;
    HRESULT hr = pDlg->GetCurrentSelection(&pItem);
    if (SUCCEEDED(hr)) {
        LPOLESTR pwsz = NULL;
        hr = pItem->GetDisplayName(SIGDN_FILESYSPATH, &pwsz);
        if (SUCCEEDED(hr)) {
            LOG(pwsz);
            //PathCchRemoveFileSpec
            _tcsncpy_s(path, _countof(path), pwsz, _TRUNCATE);
            PathRemoveFileSpec(path);
            // only the new program gets this directory: the shell itself must not sit in a folder of a stick
            // (it could not be removed, and programs would be searched there)
            launch_file(g_Globals._hwndDesktop, pwsz, SW_SHOWNORMAL, NULL, path);
            CoTaskMemFree(pwsz);
        }
        pItem->Release();
    }
    return S_FALSE;
}

//
//   FUNCTION: CFileDialogEventHandler_CreateInstance(REFIID, void**)
//
//   PURPOSE:  CFileDialogEventHandler instance creation helper function.
//
HRESULT CFileDialogEventHandler_CreateInstance(REFIID riid, void **ppv)
{
    *ppv = NULL;
    CFileDialogEventHandler* pFileDialogEventHandler =
        new CFileDialogEventHandler();
    HRESULT hr = pFileDialogEventHandler ? S_OK : E_OUTOFMEMORY;
    if (SUCCEEDED(hr)) {
        hr = pFileDialogEventHandler->QueryInterface(riid, ppv);
        pFileDialogEventHandler->Release();
    }
    return hr;
}

#ifndef ROSSHELL
void explorer_show_frame(int cmdShow, LPTSTR lpCmdLine)
{
    ExplorerCmd cmd;

    if (g_Globals._hMainWnd) {
        if (IsIconic(g_Globals._hMainWnd))
            ShowWindow(g_Globals._hMainWnd, SW_RESTORE);
        else
            SetForegroundWindow(g_Globals._hMainWnd);

        return;
    }

    g_Globals._prescan_nodes = false;

    cmd._mdi = true;
    cmd._cmdShow = cmdShow;

    if (lpCmdLine)
        cmd.ParseCmdLine(lpCmdLine);

    // create main window
    FileExplorerWindow::Create(NULL, cmd._path.c_str());
}
#endif

// "%s" in an ..._arguments setting is replaced by the text itself. The setting is not a printf format: any other % in it
// would read the stack ("%%" stays a way to write "%"). A folder is put between quotes if it has a blank or a comma (the
// command line of the shell is split at commas) and the setting does not already do it.
static String ExpandOpenArguments(const String &pattern, LPCTSTR arg, bool is_path, bool third_party)
{
    String res;

    if (!arg)
        arg = TEXT("");

    for (size_t i = 0; i < pattern.length(); i++) {
        if (pattern[i] != '%' || i + 1 >= pattern.length()) {
            res += pattern[i];
        } else if (pattern[i + 1] == '%') {
            res += '%';
            ++i;
        } else if (pattern[i + 1] != 's') {
            res += '%';
        } else {
            bool quoted = i > 0 && pattern[i - 1] == '"';
            bool quote = is_path && !quoted && _tcspbrk(arg, TEXT(" \t,"));
            size_t l = _tcslen(arg);

            if (quote)
                res += '"';
            res += arg;
            // "D:\" : the usual argument parser would take \" as a quote character
            if (is_path && third_party && (quoted || quote) && l && arg[l - 1] == '\\')
                res += '\\';
            if (quote)
                res += '"';
            ++i;
        }
    }
    return res;
}

int explorer_open_frame(int cmdShow, LPTSTR lpCmdLine, int mode)
{
    String explorer_path = JCFG2_DEF("JS_FILEEXPLORER", "3rd_filename", TEXT("")).ToString();
    BOOL seperate_mode = JCFG2_DEF("JS_FILEEXPLORER", "seperate_mode", true).ToBool();
    String explorer_open;
    String explorer_parameters;
    if (lpCmdLine == NULL) lpCmdLine = TEXT("");
    explorer_parameters = lpCmdLine;
    if (explorer_path.empty()) {
        if (!g_Globals._desktop_mode || !seperate_mode) {
            explorer_show_frame(cmdShow, lpCmdLine);
            return 1;
        }

        explorer_path = JVAR("JVAR_MODULEPATH").ToString() + TEXT("\\") + JVAR("JVAR_MODULENAME").ToString();

        if (mode == EXPLORER_OPEN_NORMAL) {
            explorer_open = JCFG2_DEF("JS_FILEEXPLORER", "open_arguments", TEXT("%s")).ToString();
        }
        else if (mode == EXPLORER_OPEN_QUICKLAUNCH) {
            explorer_open = JCFG2_DEF("JS_QUICKLAUNCH", "open_arguments", TEXT("")).ToString();
        }
        explorer_parameters = ExpandOpenArguments(explorer_open, lpCmdLine, false, false);
        launch_file(g_Globals._hwndDesktop, explorer_path.c_str(), cmdShow, explorer_parameters.c_str());
        return 1;
    }

    if (mode == EXPLORER_OPEN_NORMAL) {
        explorer_open = JCFG2_DEF("JS_FILEEXPLORER", "3rd_open_arguments", TEXT("%s")).ToString();
    }
    else if (mode == EXPLORER_OPEN_QUICKLAUNCH) {
        explorer_open = JCFG2_DEF("JS_QUICKLAUNCH", "3rd_open_arguments", TEXT("")).ToString();
    }

    explorer_parameters = ExpandOpenArguments(explorer_open, lpCmdLine, false, false);
    launch_file(g_Globals._hwndDesktop, explorer_path.c_str(), cmdShow, explorer_parameters.c_str());
    return 0;
}

int OpenShellFolders(HWND hwnd, LPIDA pida)
{
    int cnt = 0;

    LPCITEMIDLIST parent_pidl = (LPCITEMIDLIST)((LPBYTE)pida + pida->aoffset[0]);
    ShellFolder parentfolder(parent_pidl);
    LOG(FmtString(TEXT("FileExplorer::OpenShellFolders(): parent_pidl=%s"), (LPCTSTR)FileSysShellPath(parent_pidl)));

    for (int i = pida->cidl; i > 0; --i) {
        LPCITEMIDLIST pidl = (LPCITEMIDLIST)((LPBYTE)pida + pida->aoffset[i]);

        SFGAOF attribs = SFGAO_FOLDER;
        HRESULT hr = parentfolder->GetAttributesOf(1, &pidl, &attribs);

        String explorer_path = JCFG2_DEF("JS_FILEEXPLORER", "3rd_filename", TEXT("")).ToString();
        int mutil_open_interval = JCFG2_DEF("JS_FILEEXPLORER", "open_interval", 500).ToInt();
        String explorer_open;
        bool third_party = !explorer_path.empty();
        // JS_DESKTOP can have its own arguments; otherwise the ones of JS_FILEEXPLORER, as the README says
        if (third_party) {
            explorer_open = JCFG2_DEF("JS_FILEEXPLORER", "3rd_open_arguments", TEXT("%s")).ToString();
            explorer_open = JCFG2_DEF("JS_DESKTOP", "3rd_open_arguments", explorer_open.c_str()).ToString();
        } else {
            explorer_open = JCFG2_DEF("JS_FILEEXPLORER", "open_arguments", TEXT("%s")).ToString();
            explorer_open = JCFG2_DEF("JS_DESKTOP", "open_arguments", explorer_open.c_str()).ToString();
        }

        if (SUCCEEDED(hr)) {
            if (attribs & SFGAO_FOLDER) {
                try {
                    ShellPath pidl_abs = ShellPath(pidl).create_absolute_pidl(parent_pidl);
                    LOG(FmtString(TEXT("FileExplorer::OpenShellFolders(): pidl_abs=%s"), (LPCTSTR)FileSysShellPath(pidl_abs)));

                    String folder;
                    SHDESCRIPTIONID desc = { 0 };
                    SHGetDataFromIDList(parentfolder, pidl, SHGDFIL_DESCRIPTIONID, &desc, sizeof(desc));
                    if (desc.dwDescriptionId == SHDID_ROOT_REGITEM) {
                        /*LPOLESTR strclsid = NULL;
                        StringFromCLSID(desc.clsid, &strclsid);
                        CoTaskMemFree(strclsid);*/
                        if (IsEqualCLSID(desc.clsid, CLSID_MyComputer)) {
                            folder = CLSID_MyComputerName;
                        }
                        else if (IsEqualCLSID(desc.clsid, CLSID_RecycleBin)) {
                            folder = CLSID_RecycleBinName;
                        }
                        else if (IsEqualCLSID(desc.clsid, CLSID_MyDocuments)) {
                            folder = CLSID_MyDocumentsName;
                        }
                        else if (IsEqualCLSID(desc.clsid, CLSID_UsersFiles)) {
                            folder = CLSID_UsersFilesName;
                        }
                    } else {
                        folder = (LPCTSTR)FileSysShellPath(pidl_abs);
                    }
                    if (folder.empty()) {   // a virtual folder: its parsing name ("::{...}")
                        LPWSTR name = NULL;
                        if (SUCCEEDED(SHGetNameFromIDList(pidl_abs, SIGDN_DESKTOPABSOLUTEPARSING, &name))) {
                            folder = name;
                            CoTaskMemFree(name);
                        }
                    }
                    BOOL seperate_mode = JCFG2_DEF("JS_FILEEXPLORER", "seperate_mode", true).ToBool();
                    if (explorer_path.empty() && seperate_mode) {
                        explorer_path = JVAR("JVAR_MODULEPATH").ToString() + TEXT("\\") + JVAR("JVAR_MODULENAME").ToString();
                    }
                    if (!explorer_path.empty()) {
                        String explorer_parameters = ExpandOpenArguments(explorer_open, folder, true, third_party);
                        launch_file(g_Globals._hwndDesktop, explorer_path.c_str(), SW_SHOWNORMAL, explorer_parameters.c_str());
                    } else {
                        FileExplorerWindow::Create(hwnd, folder);
                        if (i > 1) Sleep(mutil_open_interval);
                    }
                    ++cnt;
                } catch (COMException &e) {
                    HandleException(e, g_Globals._hMainWnd);
                }
            }
        }
    }
    return cnt;
}

