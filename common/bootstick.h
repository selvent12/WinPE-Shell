/*
 * bootstick.h - which drive is the boot stick (WinPE-Shell). Own code, GNU LGPL 2.1 or later. C and C++, header only:
 * used by the shell (src/), WinPE-ShellUI (ui/); winpe/Set-DisplayLayout.ps1 follows the same rules.
 *
 * Settings, Start menu entries and pins read from the stick are used with the rights of the shell (SYSTEM), so a file
 * <drive>\MyPE\mype-stick on the internal disk of the PC being serviced must not be enough. A drive counts only when
 *   - it is removable, on an external bus (USB, SD, MMC, FireWire), or the drive WinPE was started from
 *     (HKLM\SYSTEM\CurrentControlSet\Control, PEBootRamdiskSourceDrive), and
 *   - no part of the path is a junction or symbolic link (they could send our writes to another place).
 * Test VMs and "internal" boot disks: the environment variable WPS_STICK_ALLOW_FIXED=1 (startup.ini, [env]) accepts
 * every fixed drive, as before.
 */
#ifndef WPS_BOOTSTICK_H
#define WPS_BOOTSTICK_H
#include <windows.h>
#include <winioctl.h>
#include <wchar.h>

/* FALSE when an existing part of the path is a junction / symbolic link */
static __inline BOOL StickPathPlain(const wchar_t *path)
{
    wchar_t part[MAX_PATH];
    size_t i, n = wcslen(path);
    if (n < 4 || n >= MAX_PATH) return FALSE;
    for (i = 3; i <= n; i++) {
        DWORD a;
        if (path[i] != L'\\' && path[i] != 0) continue;
        wmemcpy(part, path, i);
        part[i] = 0;
        a = GetFileAttributesW(part);
        if (a == INVALID_FILE_ATTRIBUTES) return TRUE;      /* not there (yet): nothing below it either */
        if (a & FILE_ATTRIBUTE_REPARSE_POINT) return FALSE;
    }
    return TRUE;
}

static __inline BOOL StickIsBootSource(wchar_t letter)
{
    wchar_t v[64];
    DWORD cb = sizeof(v);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control", L"PEBootRamdiskSourceDrive", RRF_RT_REG_SZ, NULL, v, &cb) != ERROR_SUCCESS) return FALSE;
    return v[1] == L':' && towupper(v[0]) == towupper(letter);
}

/* the drive itself: may it be a boot stick? (letter: C..Z) */
static __inline BOOL StickDriveOk(wchar_t letter)
{
    wchar_t root[4], dev[7], v[8];
    HANDLE h;
    UINT t;
    BOOL ext = FALSE;
    root[0] = letter; root[1] = L':'; root[2] = L'\\'; root[3] = 0;
    t = GetDriveTypeW(root);
    if (t == DRIVE_REMOVABLE) return TRUE;
    if (t != DRIVE_FIXED) return FALSE;
    if (GetEnvironmentVariableW(L"WPS_STICK_ALLOW_FIXED", v, 8) == 1 && v[0] == L'1') return TRUE;
    if (StickIsBootSource(letter)) return TRUE;
    dev[0] = L'\\'; dev[1] = L'\\'; dev[2] = L'.'; dev[3] = L'\\'; dev[4] = letter; dev[5] = L':'; dev[6] = 0;
    h = CreateFileW(dev, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        STORAGE_PROPERTY_QUERY q;
        union { STORAGE_DEVICE_DESCRIPTOR d; BYTE b[1024]; } u;
        DWORD n = 0;
        ZeroMemory(&q, sizeof(q));
        ZeroMemory(&u, sizeof(u));
        q.PropertyId = StorageDeviceProperty; q.QueryType = PropertyStandardQuery;
        if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), &u, sizeof(u), &n, NULL) && n >= (DWORD)FIELD_OFFSET(STORAGE_DEVICE_DESCRIPTOR, RawPropertiesLength))
            ext = u.d.BusType == BusTypeUsb || u.d.BusType == BusTypeSd || u.d.BusType == BusTypeMmc || u.d.BusType == BusType1394;
        CloseHandle(h);
    }
    return ext;
}

/* drive + marker file (relative to the root, e.g. MyPE\mype-stick; NULL or "" = no marker needed) */
static __inline BOOL StickDriveMatches(wchar_t letter, const wchar_t *marker)
{
    DWORD old = 0;
    BOOL ok, mode;
    mode = SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &old);
    ok = StickDriveOk(letter);
    if (ok && marker && marker[0]) {
        wchar_t p[MAX_PATH];
        DWORD a;
        if (wcslen(marker) + 4 >= MAX_PATH) ok = FALSE;
        else {
            p[0] = letter; p[1] = L':'; p[2] = L'\\'; p[3] = 0;
            wcscat_s(p, MAX_PATH, marker);
            a = GetFileAttributesW(p);
            ok = a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY) && StickPathPlain(p);
        }
    }
    if (mode) SetThreadErrorMode(old, NULL);
    return ok;
}

/* the same, or the drive Windows runs from (X: in WinPE): that one is the image itself, not a disk of the PC */
static __inline BOOL StickOrSystemDrive(wchar_t letter, const wchar_t *marker)
{
    wchar_t w[MAX_PATH], p[MAX_PATH];
    if (GetSystemWindowsDirectoryW(w, MAX_PATH) && towupper(w[0]) == towupper(letter)) {
        DWORD a;
        if (!marker || !marker[0]) return TRUE;
        if (wcslen(marker) + 4 >= MAX_PATH) return FALSE;
        p[0] = letter; p[1] = L':'; p[2] = L'\\'; p[3] = 0;
        wcscat_s(p, MAX_PATH, marker);
        a = GetFileAttributesW(p);
        return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
    }
    return StickDriveMatches(letter, marker);
}
#endif
