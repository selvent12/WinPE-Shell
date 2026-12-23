/*
 * ipcfg.c - "Internet Protocol Version 4 (TCP/IPv4) Properties" of a network adapter, as in Windows (own code, Win32).
 *
 *   Network window: adapter list > Properties... (or double click)
 *   WinPE-ShellUI.exe net ip <adapter> show|dhcp|static ... [/save] [/quiet]     (adapter = interface index, MAC or name)
 *       dhcp   [dns=auto|a,b,...] [suffix=x]
 *       static <ip>/<prefix|mask>[,<ip>/<mask>...] [gw=<g>[:<metric>][,...]] [dns=a,b,...] [metric=auto|N] [suffix=x]
 *
 * The current settings: addresses (manual ones) and static default routes of the interface, DNS servers and suffix from
 * the adapter's TCP/IP key (HKLM\SYSTEM\CurrentControlSet\Services\Tcpip\Parameters\Interfaces\{guid}: NameServer,
 * Domain) and the interface metric (GetIpInterfaceEntry).
 * They are applied with "netsh interface ipv4 set|add address" (the documented way to switch DHCP off; netsh output is
 * logged to net-commands.log, only its exit code is used), SetInterfaceDnsSettings for DNS (netsh as fallback) and
 * SetIpInterfaceEntry for the interface metric. All of it lives in the RAM registry: gone at reboot, unless
 * "Keep these settings on the boot stick" writes them to <stick>\MyPE\config\network.ini (section = permanent MAC
 * address); "net on" applies them again (IpCfgApplySaved).
 * Only while the network is ON: "net off" disables the adapters, so they do not exist then.
 */
#include "shellui.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <commctrl.h>
#include <shellapi.h>
#include <objbase.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define MAXIP   8
#define IPCFG_CLASS  L"WinPE-Shell.IpCfg"
#define IPADV_CLASS  L"WinPE-Shell.IpAdv"
#define IPIN_CLASS   L"WinPE-Shell.IpInput"
#define TCPIP_IFKEY  L"SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters\\Interfaces\\"

/* net.c */
DWORD NetRun(const wchar_t *cmdline, DWORD timeoutMs);
HANDLE NetOpLock(void);
void NetOpUnlock(HANDLE m);

typedef struct {
    BOOL dhcp;
    int nIp;  DWORD ip[MAXIP], mask[MAXIP];
    int nGw;  DWORD gw[MAXIP], gwMetric[MAXIP];   /* gateway metric 0 = automatic */
    BOOL dnsAuto;
    int nDns; DWORD dns[MAXIP];
    BOOL autoMetric; DWORD metric;
    wchar_t suffix[128];
} IpSet;

typedef struct {
    DWORD ifIndex;
    NET_LUID luid;
    GUID guid;
    wchar_t guidStr[48], name[96], desc[160], mac[24];
    BOOL up;
} IpAd;

/* ======================================================================================================== */
/* addresses                                                                                                 */
/* ======================================================================================================== */

/* "a.b.c.d" (exactly four decimal parts 0..255) -> host order a<<24|b<<16|c<<8|d */
static BOOL IpParse(const wchar_t *s, DWORD *out)
{
    DWORD v = 0;
    int part;
    while (*s == L' ') s++;
    for (part = 0; part < 4; part++) {
        DWORD n = 0;
        int digits = 0;
        while (*s >= L'0' && *s <= L'9') { n = n * 10 + (DWORD)(*s - L'0'); if (++digits > 3) return FALSE; s++; }
        if (!digits || n > 255) return FALSE;
        v = (v << 8) | n;
        if (part < 3) { if (*s != L'.') return FALSE; s++; }
    }
    while (*s == L' ') s++;
    if (*s) return FALSE;
    *out = v;
    return TRUE;
}

static void IpStr(DWORD a, wchar_t *o, size_t cch)
{
    _snwprintf_s(o, cch, _TRUNCATE, L"%lu.%lu.%lu.%lu", (a >> 24) & 255, (a >> 16) & 255, (a >> 8) & 255, a & 255);
}

static DWORD MaskFromPrefix(int p) { return p <= 0 ? 0 : (p >= 32 ? 0xFFFFFFFFu : ~((1u << (32 - p)) - 1)); }
static int PrefixFromMask(DWORD m)
{
    int p = 0;
    while (p < 32 && (m & (0x80000000u >> p))) p++;
    return (MaskFromPrefix(p) == m) ? p : -1;      /* -1: not contiguous */
}

/* "a.b.c.d/24" or "a.b.c.d/255.255.255.0" */
static BOOL IpParseCidr(const wchar_t *s, DWORD *ip, DWORD *mask)
{
    wchar_t buf[64], *sl;
    wcsncpy_s(buf, _countof(buf), s, _TRUNCATE);
    sl = wcschr(buf, L'/');
    if (!sl) return FALSE;
    *sl++ = 0;
    if (!IpParse(buf, ip)) return FALSE;
    if (wcschr(sl, L'.')) return IpParse(sl, mask);
    {
        wchar_t *end;
        long p = wcstol(sl, &end, 10);
        if (*end || p < 1 || p > 32) return FALSE;
        *mask = MaskFromPrefix((int)p);
    }
    return TRUE;
}

/* "a.b.c.d a.b.c.d" / "a,b" -> list */
static int IpParseList(const wchar_t *s, DWORD *out, int max)
{
    wchar_t buf[512], *tok, *ctx = NULL;
    int n = 0;
    wcsncpy_s(buf, _countof(buf), s, _TRUNCATE);
    for (tok = wcstok_s(buf, L", ;", &ctx); tok && n < max; tok = wcstok_s(NULL, L", ;", &ctx))
        if (IpParse(tok, &out[n])) n++;
    return n;
}

/* ======================================================================================================== */
/* adapters                                                                                                  */
/* ======================================================================================================== */

static IP_ADAPTER_ADDRESSES *IpAdapters(void)
{
    ULONG sz = 32768, rc;
    int k;
    for (k = 0; k < 3; k++) {
        IP_ADAPTER_ADDRESSES *buf = (IP_ADAPTER_ADDRESSES *)malloc(sz);
        if (!buf) return NULL;
        rc = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_ANYCAST, NULL, buf, &sz);
        if (rc == ERROR_SUCCESS) return buf;
        free(buf);
        if (rc != ERROR_BUFFER_OVERFLOW) return NULL;
    }
    return NULL;
}

static void MacStr(const IP_ADAPTER_ADDRESSES *p, wchar_t *o, size_t cch)
{
    ULONG i;
    o[0] = 0;
    for (i = 0; i < p->PhysicalAddressLength && i < 8; i++) {
        wchar_t b[4];
        _snwprintf_s(b, _countof(b), _TRUNCATE, i ? L"-%02X" : L"%02X", p->PhysicalAddress[i]);
        wcscat_s(o, cch, b);
    }
}

static void FillAd(const IP_ADAPTER_ADDRESSES *p, IpAd *ad)
{
    ZeroMemory(ad, sizeof(*ad));
    ad->ifIndex = p->IfIndex;
    ad->luid = p->Luid;
    ad->up = p->OperStatus == IfOperStatusUp;
    MultiByteToWideChar(CP_ACP, 0, p->AdapterName, -1, ad->guidStr, _countof(ad->guidStr));
    CLSIDFromString(ad->guidStr, &ad->guid);
    wcsncpy_s(ad->name, _countof(ad->name), p->FriendlyName ? p->FriendlyName : L"", _TRUNCATE);
    wcsncpy_s(ad->desc, _countof(ad->desc), p->Description ? p->Description : L"", _TRUNCATE);
    MacStr(p, ad->mac, _countof(ad->mac));
}

static BOOL MacEqual(const wchar_t *a, const wchar_t *b)
{
    for (;;) {
        while (*a == L'-' || *a == L':') a++;
        while (*b == L'-' || *b == L':') b++;
        if (towupper(*a) != towupper(*b)) return FALSE;
        if (!*a) return TRUE;
        a++; b++;
    }
}

/* adapter by interface index, MAC address or name */
static BOOL IpFindAdapter(const wchar_t *key, IpAd *ad)
{
    IP_ADAPTER_ADDRESSES *buf = IpAdapters(), *p;
    wchar_t *end;
    unsigned long idx = wcstoul(key, &end, 10);
    BOOL found = FALSE;
    if (!buf) return FALSE;
    for (p = buf; p && !found; p = p->Next) {
        wchar_t mac[24];
        if (p->IfType == IF_TYPE_SOFTWARE_LOOPBACK || p->IfType == IF_TYPE_TUNNEL) continue;
        MacStr(p, mac, _countof(mac));
        if ((key[0] && !*end && idx > 0 && idx == p->IfIndex) || (mac[0] && MacEqual(mac, key)) || (p->FriendlyName && !_wcsicmp(p->FriendlyName, key))) {
            FillAd(p, ad);
            found = TRUE;
        }
    }
    free(buf);
    return found;
}

/* ======================================================================================================== */
/* read the configuration: addresses and gateways from the interface, DNS from the adapter's TCP/IP key        */
/* ======================================================================================================== */

static void IpRead(const IpAd *ad, IpSet *s)
{
    wchar_t key[160], ns[512];
    HKEY k;
    DWORD cb, type;
    MIB_IPINTERFACE_ROW row;

    ZeroMemory(s, sizeof(*s));
    s->dhcp = TRUE; s->dnsAuto = TRUE; s->autoMetric = TRUE;
    /* addresses and gateways: the live state of the interface (netsh no longer writes IPAddress / SubnetMask /
       DefaultGateway to the TCP/IP key: the VM showed empty fields for a static address, 2026-12-08) */
    {
        IP_ADAPTER_ADDRESSES *buf = IpAdapters(), *p;
        for (p = buf; p; p = p->Next) {
            IP_ADAPTER_UNICAST_ADDRESS *u;
            if (p->IfIndex != ad->ifIndex) continue;
            s->dhcp = p->Dhcpv4Enabled;
            for (u = p->FirstUnicastAddress; u && !s->dhcp && s->nIp < MAXIP; u = u->Next) {
                const SOCKADDR_IN *sa = (const SOCKADDR_IN *)u->Address.lpSockaddr;
                if (!sa || sa->sin_family != AF_INET || u->PrefixOrigin != IpPrefixOriginManual) continue;
                s->ip[s->nIp] = ntohl(sa->sin_addr.s_addr);
                s->mask[s->nIp++] = MaskFromPrefix(u->OnLinkPrefixLength);
            }
        }
        free(buf);
    }
    if (!s->dhcp) {
        MIB_IPFORWARD_TABLE2 *ft = NULL;
        ULONG i;
        if (GetIpForwardTable2(AF_INET, &ft) == NO_ERROR && ft) {
            for (i = 0; i < ft->NumEntries && s->nGw < MAXIP; i++) {
                const MIB_IPFORWARD_ROW2 *r = &ft->Table[i];
                if (r->InterfaceIndex != ad->ifIndex || r->DestinationPrefix.PrefixLength != 0 || r->Protocol != MIB_IPPROTO_NETMGMT) continue;
                if (r->NextHop.si_family != AF_INET || !r->NextHop.Ipv4.sin_addr.s_addr) continue;
                s->gw[s->nGw] = ntohl(r->NextHop.Ipv4.sin_addr.s_addr);
                s->gwMetric[s->nGw++] = r->Metric;
            }
            FreeMibTable(ft);
        }
    }
    _snwprintf_s(key, _countof(key), _TRUNCATE, TCPIP_IFKEY L"%s", ad->guidStr);
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key, 0, KEY_QUERY_VALUE, &k) == ERROR_SUCCESS) {
        cb = sizeof(ns) - sizeof(wchar_t); ZeroMemory(ns, sizeof(ns));
        if (RegQueryValueExW(k, L"NameServer", NULL, &type, (BYTE *)ns, &cb) == ERROR_SUCCESS && type == REG_SZ && ns[0]) {
            s->nDns = IpParseList(ns, s->dns, MAXIP);
            s->dnsAuto = s->nDns == 0;
        }
        cb = sizeof(s->suffix) - sizeof(wchar_t);
        if (RegQueryValueExW(k, L"Domain", NULL, &type, (BYTE *)s->suffix, &cb) != ERROR_SUCCESS || type != REG_SZ) s->suffix[0] = 0;
        RegCloseKey(k);
    }
    if (!s->dhcp) s->dnsAuto = FALSE;
    InitializeIpInterfaceEntry(&row);
    row.Family = AF_INET; row.InterfaceLuid = ad->luid;
    if (GetIpInterfaceEntry(&row) == NO_ERROR) { s->autoMetric = row.UseAutomaticMetric; s->metric = row.Metric; }
}

/* settings as text for the log and "net ip show"; a longer text is cut, never an error */
#define DESC_CCH 1024
static void Cat(wchar_t *o, size_t cch, const wchar_t *t) { wcsncat_s(o, cch, t, _TRUNCATE); }
static void IpDescribe(const IpSet *s, wchar_t *o, size_t cch)
{
    wchar_t a[24], b[24];
    int i;
    o[0] = 0;
    if (s->dhcp) Cat(o, cch, L"IP=dhcp");
    else for (i = 0; i < s->nIp; i++) {
        wchar_t one[64];
        IpStr(s->ip[i], a, _countof(a));
        _snwprintf_s(one, _countof(one), _TRUNCATE, L"%s%s/%d", i ? L"," : L"IP=", a, PrefixFromMask(s->mask[i]));
        Cat(o, cch, one);
    }
    for (i = 0; i < s->nGw; i++) {
        wchar_t one[64];
        IpStr(s->gw[i], b, _countof(b));
        _snwprintf_s(one, _countof(one), _TRUNCATE, L"%s%s:%lu", i ? L"," : L" gateway=", b, s->gwMetric[i]);
        Cat(o, cch, one);
    }
    if (s->dnsAuto) Cat(o, cch, L" DNS=auto");
    else for (i = 0; i < s->nDns; i++) { IpStr(s->dns[i], a, _countof(a)); Cat(o, cch, i ? L"," : L" DNS="); Cat(o, cch, a); }
    if (!s->autoMetric) { wchar_t one[32]; _snwprintf_s(one, _countof(one), _TRUNCATE, L" metric=%lu", s->metric); Cat(o, cch, one); }
    if (s->suffix[0]) { Cat(o, cch, L" suffix="); Cat(o, cch, s->suffix); }
}

/* ======================================================================================================== */
/* checks (the questions and messages of Windows' dialog)                                                    */
/* ======================================================================================================== */

enum { CK_ERROR = 1, CK_ASK, CK_WARN };

#pragma warning(push)
#pragma warning(disable: 4127)   /* IPCHECK_ISSUE tests its constant kind */
/* returns TRUE when the settings may be applied; owner = NULL: no dialogs (command line), questions = yes */
static BOOL IpCheck(HWND owner, const IpAd *ad, const IpSet *s)
{
    wchar_t msg[600], pmsg[600], a[24], b[24];
    int i, kind = 0, pend = 0;
    /* an error stops at once; a question or a warning is kept and asked only when no error follows, so that a "Yes"
       does not skip the checks of the other gateways and the DNS servers */
#define IPCHECK_ISSUE(k, ...) do { \
        if ((k) == CK_ERROR) { kind = (k); _snwprintf_s(msg, _countof(msg), _TRUNCATE, __VA_ARGS__); goto report; } \
        if (!pend) { pend = (k); _snwprintf_s(pmsg, _countof(pmsg), _TRUNCATE, __VA_ARGS__); } \
    } while (0)
    if (!s->dhcp) {
        if (s->nIp == 0) IPCHECK_ISSUE(CK_ERROR, L"The adapter requires at least one IP address. Please enter one.");
        for (i = 0; i < s->nIp; i++) {
            DWORD ip = s->ip[i], m = s->mask[i], first = ip >> 24;
            int p = PrefixFromMask(m);
            int j;
            IpStr(ip, a, _countof(a));
            for (j = 0; j < i; j++) if (s->ip[j] == ip) IPCHECK_ISSUE(CK_ERROR, L"The IP address %s is already in the list.", a);
            if (!m) IPCHECK_ISSUE(CK_ERROR, L"You must enter a subnet mask for the IP address %s.", a);
            if (p < 0) IPCHECK_ISSUE(CK_ERROR, L"The subnet mask entered for %s is not valid. Please enter a valid subnet mask.", a);
            if (first == 127) IPCHECK_ISSUE(CK_ERROR, L"IP addresses starting with 127 are not valid because they are reserved for loopback addresses. Specify some other valid value between 1 and 223 for the first field.");
            if (first == 0 || first >= 224) IPCHECK_ISSUE(CK_ERROR, L"%lu is not a valid entry. Please specify a value between 1 and 223 for the first field.", first);
            if (p < 31 && (ip & ~m) == 0) IPCHECK_ISSUE(CK_ERROR, L"The combination of IP address and subnet mask is invalid. All of the bits in the host address portion of the IP address are set to 0. Please enter a valid combination of IP address and subnet mask.");
            if (p < 31 && (ip & ~m) == ~m) IPCHECK_ISSUE(CK_ERROR, L"The combination of IP address and subnet mask is invalid. All of the bits in the host address portion of the IP address are set to 1. Please enter a valid combination of IP address and subnet mask.");
        }
        /* the same address on another adapter */
        {
            IP_ADAPTER_ADDRESSES *buf = IpAdapters(), *p;
            for (p = buf; p; p = p->Next) {
                IP_ADAPTER_UNICAST_ADDRESS *u;
                if (p->IfIndex == ad->ifIndex) continue;
                for (u = p->FirstUnicastAddress; u; u = u->Next) {
                    const SOCKADDR_IN *sa = (const SOCKADDR_IN *)u->Address.lpSockaddr;
                    if (!sa || sa->sin_family != AF_INET) continue;
                    for (i = 0; i < s->nIp; i++) if (ntohl(sa->sin_addr.s_addr) == s->ip[i]) {
                        wchar_t other[96];      /* the name is inside buf */
                        IpStr(s->ip[i], a, _countof(a));
                        wcsncpy_s(other, _countof(other), p->FriendlyName ? p->FriendlyName : L"", _TRUNCATE);
                        free(buf);
                        IPCHECK_ISSUE(CK_ERROR, L"The IP address %s you have entered for this network adapter is already assigned to another adapter (%s). Please enter another address.", a, other);
                    }
                }
            }
            free(buf);
        }
        for (i = 0; i < s->nGw; i++) {
            int j, ok = 0;
            DWORD g = s->gw[i];
            IpStr(g, b, _countof(b));
            if ((g >> 24) == 0 || (g >> 24) == 127 || (g >> 24) >= 224) IPCHECK_ISSUE(CK_ERROR, L"The default gateway %s is not a valid address.", b);
            for (j = 0; j < i; j++) if (s->gw[j] == g) IPCHECK_ISSUE(CK_ERROR, L"The default gateway %s is already in the list.", b);
            if (s->gwMetric[i] > 9999) IPCHECK_ISSUE(CK_ERROR, L"The metric of the default gateway %s must be a number between 1 and 9999.", b);
            for (j = 0; j < s->nIp; j++) if ((g & s->mask[j]) == (s->ip[j] & s->mask[j])) ok = 1;
            if (!ok) IPCHECK_ISSUE(CK_ASK, L"The default gateway %s is not on the same network segment (subnet) that is defined by the IP address and subnet mask.\n\nDo you want to save this configuration?", b);
        }
    }
    for (i = 0; i < (s->dnsAuto ? 0 : s->nDns); i++) {
        int j;
        IpStr(s->dns[i], a, _countof(a));
        if ((s->dns[i] >> 24) == 0 || (s->dns[i] >> 24) == 127 || (s->dns[i] >> 24) >= 224) IPCHECK_ISSUE(CK_ERROR, L"The DNS server address %s is not valid.", a);
        for (j = 0; j < i; j++) if (s->dns[j] == s->dns[i]) IPCHECK_ISSUE(CK_ERROR, L"The DNS server %s is already in the list.", a);
    }
    if (!s->autoMetric && (s->metric < 1 || s->metric > 9999)) IPCHECK_ISSUE(CK_ERROR, L"The interface metric must be a number between 1 and 9999.");
    for (i = 0; s->suffix[i]; i++)
        if (s->suffix[i] <= L' ' || s->suffix[i] == L'"') IPCHECK_ISSUE(CK_ERROR, L"The DNS suffix contains characters that are not valid.");
    for (i = 0; i < (s->dhcp ? 0 : s->nIp); i++)
        if ((s->ip[i] >> 16) == 0xA9FE) {   /* 169.254.x.x */
            IpStr(s->ip[i], a, _countof(a));
            IPCHECK_ISSUE(CK_WARN, L"The IP address %s is in the range of Automatic Private IP Addressing (169.254.x.x), which Windows uses when no DHCP server answers. Other devices may not be reachable.", a);
        }
    if (!pend) return TRUE;
    kind = pend;
    wcscpy_s(msg, _countof(msg), pmsg);
report:
    Log(L"ipcfg: check on '%s': %s", ad->name, msg);
    if (!owner) return kind != CK_ERROR;
    if (kind == CK_ERROR) { MessageBoxW(owner, msg, L"Microsoft TCP/IP", MB_OK | MB_ICONERROR); return FALSE; }
    if (kind == CK_ASK) return MessageBoxW(owner, msg, L"Microsoft TCP/IP", MB_YESNO | MB_ICONWARNING) == IDYES;
    MessageBoxW(owner, msg, L"Microsoft TCP/IP", MB_OK | MB_ICONWARNING);
    return TRUE;
#undef IPCHECK_ISSUE
}
#pragma warning(pop)

/* ======================================================================================================== */
/* apply                                                                                                     */
/* ======================================================================================================== */

static DWORD Netsh(const wchar_t *args)
{
    wchar_t cmd[700], sys[MAX_PATH];
    DWORD rc;
    GetSystemDirectoryW(sys, MAX_PATH);
    _snwprintf_s(cmd, _countof(cmd), _TRUNCATE, L"\"%s\\netsh.exe\" %s", sys, args);
    rc = NetRun(cmd, 60000);
    Log(L"ipcfg: netsh %s -> rc=%ld", args, (long)rc);
    return rc;
}

static BOOL ApplyDns(const IpAd *ad, const IpSet *s)
{
    DNS_INTERFACE_SETTINGS d;
    wchar_t list[300] = L"", a[24], suffix[128];
    DWORD rc;
    int i;
    for (i = 0; i < (s->dnsAuto ? 0 : s->nDns); i++) { IpStr(s->dns[i], a, _countof(a)); if (list[0]) wcscat_s(list, _countof(list), L","); wcscat_s(list, _countof(list), a); }
    wcsncpy_s(suffix, _countof(suffix), s->suffix, _TRUNCATE);
    ZeroMemory(&d, sizeof(d));
    d.Version = DNS_INTERFACE_SETTINGS_VERSION1;
    d.Flags = DNS_SETTING_NAMESERVER | DNS_SETTING_DOMAIN;
    d.NameServer = list;        /* "" = obtain automatically */
    d.Domain = suffix;
    rc = SetInterfaceDnsSettings(ad->guid, &d);
    Log(L"ipcfg: SetInterfaceDnsSettings '%s' servers=[%s] suffix=[%s] -> %lu", ad->name, list, suffix, rc);
    if (rc == NO_ERROR) return TRUE;
    /* fallback: netsh */
    {
        wchar_t args[300];
        if (s->dnsAuto || !s->nDns) {
            _snwprintf_s(args, _countof(args), _TRUNCATE, L"interface ipv4 set dnsservers name=%lu source=%s", ad->ifIndex, s->dnsAuto ? L"dhcp" : L"static address=none");
            return Netsh(args) == 0;
        }
        for (i = 0; i < s->nDns; i++) {
            IpStr(s->dns[i], a, _countof(a));
            if (i == 0) _snwprintf_s(args, _countof(args), _TRUNCATE, L"interface ipv4 set dnsservers name=%lu source=static address=%s register=none validate=no", ad->ifIndex, a);
            else _snwprintf_s(args, _countof(args), _TRUNCATE, L"interface ipv4 add dnsservers name=%lu address=%s index=%d validate=no", ad->ifIndex, a, i + 1);
            if (Netsh(args)) return FALSE;
        }
        return TRUE;
    }
}

/* returns 0, or an error text in err */
static int IpApply(const IpAd *ad, const IpSet *s, wchar_t *err, size_t cch)
{
    wchar_t args[400], a[24], m[24], g[24], desc[DESC_CCH];
    int i;
    MIB_IPINTERFACE_ROW row;
    err[0] = 0;
    IpDescribe(s, desc, _countof(desc));
    Log(L"ipcfg: apply to '%s' (index %lu, %s): %s", ad->name, ad->ifIndex, ad->mac, desc);
    if (s->dhcp) {
        IpSet cur;
        IpRead(ad, &cur);
        if (!cur.dhcp) {
            _snwprintf_s(args, _countof(args), _TRUNCATE, L"interface ipv4 set address name=%lu source=dhcp", ad->ifIndex);
            if (Netsh(args)) { _snwprintf_s(err, cch, _TRUNCATE, L"Automatic IP address could not be set (netsh failed, see logs\\net-commands.log)."); return 1; }
        }
    } else {
        IpStr(s->ip[0], a, _countof(a)); IpStr(s->mask[0], m, _countof(m));
        if (s->nGw) {
            IpStr(s->gw[0], g, _countof(g));
            _snwprintf_s(args, _countof(args), _TRUNCATE, L"interface ipv4 set address name=%lu source=static address=%s mask=%s gateway=%s gwmetric=%lu", ad->ifIndex, a, m, g, s->gwMetric[0]);
        } else
            _snwprintf_s(args, _countof(args), _TRUNCATE, L"interface ipv4 set address name=%lu source=static address=%s mask=%s gateway=none", ad->ifIndex, a, m);
        if (Netsh(args)) { _snwprintf_s(err, cch, _TRUNCATE, L"The IP address could not be set (netsh failed, see logs\\net-commands.log)."); return 1; }
        for (i = 1; i < s->nIp; i++) {
            IpStr(s->ip[i], a, _countof(a)); IpStr(s->mask[i], m, _countof(m));
            _snwprintf_s(args, _countof(args), _TRUNCATE, L"interface ipv4 add address name=%lu address=%s mask=%s", ad->ifIndex, a, m);
            if (Netsh(args)) { _snwprintf_s(err, cch, _TRUNCATE, L"The IP address %s could not be added.", a); return 1; }
        }
        for (i = 1; i < s->nGw; i++) {
            IpStr(s->gw[i], g, _countof(g));
            _snwprintf_s(args, _countof(args), _TRUNCATE, L"interface ipv4 add address name=%lu gateway=%s gwmetric=%lu", ad->ifIndex, g, s->gwMetric[i]);
            if (Netsh(args)) { _snwprintf_s(err, cch, _TRUNCATE, L"The default gateway %s could not be added.", g); return 1; }
        }
    }
    if (!ApplyDns(ad, s)) { _snwprintf_s(err, cch, _TRUNCATE, L"The DNS servers could not be set (see logs\\winpe-shellui.log)."); return 1; }
    InitializeIpInterfaceEntry(&row);
    row.Family = AF_INET; row.InterfaceLuid = ad->luid;
    if (GetIpInterfaceEntry(&row) == NO_ERROR && (row.UseAutomaticMetric != s->autoMetric || (!s->autoMetric && row.Metric != s->metric))) {
        DWORD rc;
        row.SitePrefixLength = 0;      /* must be 0 for IPv4 in SetIpInterfaceEntry */
        row.UseAutomaticMetric = (BOOLEAN)s->autoMetric;
        if (!s->autoMetric) row.Metric = s->metric;
        rc = SetIpInterfaceEntry(&row);
        Log(L"ipcfg: interface metric %s%lu -> %lu", s->autoMetric ? L"automatic " : L"", s->metric, rc);
    }
    {   /* DNS cache: the new servers at once */
        wchar_t cmd[MAX_PATH + 32], sys[MAX_PATH];
        GetSystemDirectoryW(sys, MAX_PATH);
        _snwprintf_s(cmd, _countof(cmd), _TRUNCATE, L"\"%s\\ipconfig.exe\" /flushdns", sys);
        NetRun(cmd, 15000);
    }
    /* address conflict (duplicate address detection), up to 3 s */
    if (!s->dhcp && ad->up) {
        int t;
        for (t = 0; t < 12; t++) {
            MIB_UNICASTIPADDRESS_ROW u;
            BOOL pending = FALSE;
            for (i = 0; i < s->nIp; i++) {
                InitializeUnicastIpAddressEntry(&u);
                u.InterfaceLuid = ad->luid;
                u.Address.si_family = AF_INET;
                u.Address.Ipv4.sin_addr.s_addr = htonl(s->ip[i]);
                if (GetUnicastIpAddressEntry(&u) != NO_ERROR) { pending = TRUE; continue; }
                if (u.DadState == IpDadStateDuplicate) {
                    IpStr(s->ip[i], a, _countof(a));
                    _snwprintf_s(err, cch, _TRUNCATE, L"Another device on this network already uses the IP address %s (IP address conflict). The settings were saved, but this address does not work until the conflict is solved.", a);
                    Log(L"ipcfg: address conflict %s", a);
                    return 2;
                }
                if (u.DadState == IpDadStateTentative) pending = TRUE;
            }
            if (!pending) break;
            Sleep(250);
        }
    }
    Log(L"ipcfg: applied to '%s'", ad->name);
    return 0;
}

/* ======================================================================================================== */
/* boot stick: <stick>\MyPE\config\network.ini, one section per permanent MAC address                       */
/* ======================================================================================================== */

static BOOL StickIni(wchar_t *path, size_t cch)
{
    return UiStickFile(L"network.ini", path, cch);
}

static BOOL StickHas(const IpAd *ad)
{
    wchar_t ini[MAX_PATH], v[16];
    if (!ad->mac[0] || !StickIni(ini, _countof(ini))) return FALSE;
    return GetPrivateProfileStringW(ad->mac, L"ip", L"", v, _countof(v), ini) > 0;
}

static BOOL StickLoad(const wchar_t *ini, const wchar_t *mac, IpSet *s)
{
    wchar_t v[600], *tok, *ctx = NULL;
    ZeroMemory(s, sizeof(*s));
    if (!GetPrivateProfileStringW(mac, L"ip", L"", v, _countof(v), ini)) return FALSE;
    s->dhcp = !_wcsicmp(v, L"dhcp");
    if (!s->dhcp)
        for (tok = wcstok_s(v, L",", &ctx); tok && s->nIp < MAXIP; tok = wcstok_s(NULL, L",", &ctx))
            if (IpParseCidr(tok, &s->ip[s->nIp], &s->mask[s->nIp])) s->nIp++;
    GetPrivateProfileStringW(mac, L"gateway", L"", v, _countof(v), ini); ctx = NULL;
    for (tok = wcstok_s(v, L",", &ctx); tok && s->nGw < MAXIP; tok = wcstok_s(NULL, L",", &ctx)) {
        wchar_t *c = wcschr(tok, L':');
        if (c) *c++ = 0;
        if (IpParse(tok, &s->gw[s->nGw])) { s->gwMetric[s->nGw] = c ? wcstoul(c, NULL, 10) : 0; s->nGw++; }
    }
    GetPrivateProfileStringW(mac, L"dns", L"auto", v, _countof(v), ini);
    s->dnsAuto = !_wcsicmp(v, L"auto");
    if (!s->dnsAuto) s->nDns = IpParseList(v, s->dns, MAXIP);
    GetPrivateProfileStringW(mac, L"metric", L"auto", v, _countof(v), ini);
    s->autoMetric = !_wcsicmp(v, L"auto");
    if (!s->autoMetric) s->metric = wcstoul(v, NULL, 10);
    GetPrivateProfileStringW(mac, L"suffix", L"", s->suffix, _countof(s->suffix), ini);
    return s->dhcp || s->nIp > 0;
}

/* keep = FALSE removes the adapter's section; written to a copy, then the file is replaced */
static BOOL StickSave(const IpAd *ad, const IpSet *s, BOOL keep, wchar_t *err, size_t cch)
{
    wchar_t ini[MAX_PATH], tmp[MAX_PATH + 8], dir[MAX_PATH], v[600], a[24], m[24];
    int i;
    BOOL ok = TRUE;
    err[0] = 0;
    if (!ad->mac[0]) { wcsncpy_s(err, cch, L"This adapter has no MAC address.", _TRUNCATE); return FALSE; }
    if (!StickIni(ini, _countof(ini))) {
        if (!keep) return TRUE;
        wcsncpy_s(err, cch, L"The boot stick (a drive with MyPE\\mype-stick) was not found.", _TRUNCATE);
        return FALSE;
    }
    wcsncpy_s(dir, _countof(dir), ini, _TRUNCATE);
    *wcsrchr(dir, L'\\') = 0;
    CreateDirectoryW(dir, NULL);
    _snwprintf_s(tmp, _countof(tmp), _TRUNCATE, L"%s.tmp", ini);
    if (GetFileAttributesW(ini) != INVALID_FILE_ATTRIBUTES) {
        if (!CopyFileW(ini, tmp, FALSE)) { _snwprintf_s(err, cch, _TRUNCATE, L"%s could not be copied (error %lu).", ini, GetLastError()); return FALSE; }
    } else DeleteFileW(tmp);
    WritePrivateProfileStringW(ad->mac, NULL, NULL, tmp);
    if (keep) {
        ok = WritePrivateProfileStringW(ad->mac, L"name", ad->name, tmp);
        v[0] = 0;
        if (s->dhcp) wcscpy_s(v, _countof(v), L"dhcp");
        else for (i = 0; i < s->nIp; i++) {
            wchar_t one[64];
            IpStr(s->ip[i], a, _countof(a)); IpStr(s->mask[i], m, _countof(m));
            _snwprintf_s(one, _countof(one), _TRUNCATE, L"%s%s/%s", i ? L"," : L"", a, m);
            wcscat_s(v, _countof(v), one);
        }
        ok = WritePrivateProfileStringW(ad->mac, L"ip", v, tmp) && ok;
        v[0] = 0;
        for (i = 0; i < s->nGw; i++) {
            wchar_t one[64];
            IpStr(s->gw[i], a, _countof(a));
            _snwprintf_s(one, _countof(one), _TRUNCATE, L"%s%s:%lu", i ? L"," : L"", a, s->gwMetric[i]);
            wcscat_s(v, _countof(v), one);
        }
        ok = WritePrivateProfileStringW(ad->mac, L"gateway", v, tmp) && ok;
        v[0] = 0;
        if (s->dnsAuto) wcscpy_s(v, _countof(v), L"auto");
        else for (i = 0; i < s->nDns; i++) { IpStr(s->dns[i], a, _countof(a)); if (v[0]) wcscat_s(v, _countof(v), L","); wcscat_s(v, _countof(v), a); }
        ok = WritePrivateProfileStringW(ad->mac, L"dns", v, tmp) && ok;
        if (s->autoMetric) wcscpy_s(v, _countof(v), L"auto"); else _snwprintf_s(v, _countof(v), _TRUNCATE, L"%lu", s->metric);
        ok = WritePrivateProfileStringW(ad->mac, L"metric", v, tmp) && ok;
        ok = WritePrivateProfileStringW(ad->mac, L"suffix", s->suffix, tmp) && ok;
        if (!ok) {      /* stick full or pulled out: the old file stays */
            _snwprintf_s(err, cch, _TRUNCATE, L"%s could not be written (error %lu). Is the stick write-protected or full?", tmp, GetLastError());
            WritePrivateProfileStringW(NULL, NULL, NULL, tmp);
            DeleteFileW(tmp);
            return FALSE;
        }
    }
    WritePrivateProfileStringW(NULL, NULL, NULL, tmp);     /* flush the profile cache */
    if (GetFileAttributesW(tmp) == INVALID_FILE_ATTRIBUTES) return TRUE;   /* nothing to keep, no file before */
    if (!MoveFileExW(tmp, ini, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        _snwprintf_s(err, cch, _TRUNCATE, L"%s could not be written (error %lu). Is the stick write-protected?", ini, GetLastError());
        DeleteFileW(tmp);
        return FALSE;
    }
    Log(L"ipcfg: boot stick %s: %s section [%s]", ini, keep ? L"saved" : L"removed", ad->mac);
    return TRUE;
}

/* "net on": the settings kept on the boot stick, for the adapters present (caller holds the network lock) */
void IpCfgApplySaved(void)
{
    wchar_t ini[MAX_PATH], err[300];
    IP_ADAPTER_ADDRESSES *buf, *p;
    if (!StickIni(ini, _countof(ini)) || GetFileAttributesW(ini) == INVALID_FILE_ATTRIBUTES) return;
    if (!(buf = IpAdapters())) return;
    for (p = buf; p; p = p->Next) {
        IpAd ad;
        IpSet s;
        if (p->IfType == IF_TYPE_SOFTWARE_LOOPBACK || p->IfType == IF_TYPE_TUNNEL) continue;
        FillAd(p, &ad);
        if (!ad.mac[0] || !StickLoad(ini, ad.mac, &s)) continue;
        Log(L"ipcfg: '%s' (%s): settings from the boot stick", ad.name, ad.mac);
        if (IpCheck(NULL, &ad, &s) && IpApply(&ad, &s, err, _countof(err)) == 1) Log(L"ipcfg: '%s': %s", ad.name, err);
    }
    free(buf);
}

/* ======================================================================================================== */
/* windows                                                                                                   */
/* ======================================================================================================== */

typedef struct { HWND hwnd; double s; HFONT font; BOOL done; int result; } Modal;

static int MS(const Modal *m, double v) { return (int)(v * m->s + 0.5); }
static BOOL CALLBACK SetFontCb(HWND c, LPARAM f) { SendMessageW(c, WM_SETFONT, (WPARAM)f, TRUE); return TRUE; }

static HWND Ctl(Modal *m, const wchar_t *cls, const wchar_t *text, DWORD style, int id, int x, int y, int w, int h)
{
    return CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, MS(m, x), MS(m, y), MS(m, w), MS(m, h), m->hwnd, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
}

static HWND ModalCreate(Modal *m, HWND owner, const wchar_t *cls, WNDPROC proc, const wchar_t *title, int w, int h, void *self)
{
    WNDCLASSEXW wc;
    RECT r, o;
    HINSTANCE hi = GetModuleHandleW(NULL);
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc); wc.lpfnWndProc = proc; wc.hInstance = hi; wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1); wc.lpszClassName = cls;
    RegisterClassExW(&wc);
    m->s = (owner ? WindowDpi(owner) : 96) / 96.0;
    m->font = CreateFontW(-MS(m, 12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    r.left = 0; r.top = 0; r.right = MS(m, w); r.bottom = MS(m, h);
    AdjustWindowRectEx(&r, WS_POPUP | WS_CAPTION | WS_SYSMENU, FALSE, WS_EX_DLGMODALFRAME);
    if (owner) GetWindowRect(owner, &o); else SystemParametersInfoW(SPI_GETWORKAREA, 0, &o, 0);
    m->hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT, cls, title, WS_POPUP | WS_CAPTION | WS_SYSMENU,
                              o.left + ((o.right - o.left) - (r.right - r.left)) / 2, o.top + max(0, ((o.bottom - o.top) - (r.bottom - r.top)) / 3),
                              r.right - r.left, r.bottom - r.top, owner, NULL, hi, self);
    return m->hwnd;
}

static int ModalRun(Modal *m, HWND owner, HWND first)
{
    MSG msg;
    BOOL quit = FALSE;
    ZeroMemory(&msg, sizeof(msg));
    EnumChildWindows(m->hwnd, SetFontCb, (LPARAM)m->font);
    if (owner) EnableWindow(owner, FALSE);
    UiDarkWindow(m->hwnd);
    ShowWindow(m->hwnd, SW_SHOW);
    ForceForeground(m->hwnd);
    if (first) SetFocus(first);
    while (!m->done) {
        BOOL g = GetMessageW(&msg, NULL, 0, 0);
        if (g <= 0) { quit = g == 0; m->result = 0; break; }
        if (IsDialogMessageW(m->hwnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (owner) { EnableWindow(owner, TRUE); SetForegroundWindow(owner); }
    if (IsWindow(m->hwnd)) DestroyWindow(m->hwnd);
    if (m->font) DeleteObject(m->font);
    if (quit) PostQuitMessage((int)msg.wParam);     /* WM_QUIT belongs to the outer message loop */
    return m->result;
}

static void IpCtlSet(HWND c, DWORD a) { if (a) SendMessageW(c, IPM_SETADDRESS, 0, (LPARAM)a); else SendMessageW(c, IPM_CLEARADDRESS, 0, 0); }
/* returns 0 = blank, 1 = complete, -1 = partly filled */
static int IpCtlGet(HWND c, DWORD *a)
{
    DWORD v = 0;
    LRESULT n = SendMessageW(c, IPM_GETADDRESS, 0, (LPARAM)&v);
    *a = v;
    if (n == 0) return 0;
    return n == 4 ? 1 : -1;
}

/* ---- small input dialog: TCP/IP address (IP + mask), gateway (+ metric) or one DNS server ---- */

enum { IN_IPADDR = 1, IN_IPGW, IN_IPDNS };
enum { IDI_A = 601, IDI_B, IDI_AUTO, IDI_METRIC, IDI_OK, IDI_CANCEL };
typedef struct { Modal m; int kind; DWORD a, b, metric; BOOL autoMetric; } InDlg;

static LRESULT CALLBACK InProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
{ LRESULT ctlc_; if (UiCtlColor(msg, wp, lp, &ctlc_)) return ctlc_; }
    InDlg *d = (InDlg *)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (msg == WM_NCCREATE) { SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTW *)lp)->lpCreateParams); return DefWindowProcW(h, msg, wp, lp); }
    if (!d) return DefWindowProcW(h, msg, wp, lp);
    switch (msg) {
    case WM_COMMAND:
        if (LOWORD(wp) == IDI_AUTO) { EnableWindow(GetDlgItem(h, IDI_METRIC), IsDlgButtonChecked(h, IDI_AUTO) != BST_CHECKED); return 0; }
        if (LOWORD(wp) == IDI_A && HIWORD(wp) == EN_KILLFOCUS && d->kind == IN_IPADDR) {
            DWORD a, b;
            if (IpCtlGet(GetDlgItem(h, IDI_A), &a) == 1 && IpCtlGet(GetDlgItem(h, IDI_B), &b) == 0)
                IpCtlSet(GetDlgItem(h, IDI_B), (a >> 24) < 128 ? 0xFF000000u : ((a >> 24) < 192 ? 0xFFFF0000u : 0xFFFFFF00u));
            return 0;
        }
        if (LOWORD(wp) == IDI_OK || LOWORD(wp) == IDOK) {
            if (IpCtlGet(GetDlgItem(h, IDI_A), &d->a) != 1) { MessageBoxW(h, d->kind == IN_IPGW ? L"Please enter a gateway address." : L"Please enter a complete IP address.", L"Microsoft TCP/IP", MB_OK | MB_ICONERROR); return 0; }
            if (d->kind == IN_IPADDR && (IpCtlGet(GetDlgItem(h, IDI_B), &d->b) != 1 || PrefixFromMask(d->b) <= 0)) { MessageBoxW(h, L"The subnet mask you have entered is not valid. Please enter a valid subnet mask.", L"Microsoft TCP/IP", MB_OK | MB_ICONERROR); return 0; }
            if (d->kind == IN_IPGW) {
                wchar_t t[16];
                d->autoMetric = IsDlgButtonChecked(h, IDI_AUTO) == BST_CHECKED;
                GetDlgItemTextW(h, IDI_METRIC, t, _countof(t));
                d->metric = d->autoMetric ? 0 : wcstoul(t, NULL, 10);
                if (!d->autoMetric && (d->metric < 1 || d->metric > 9999)) { MessageBoxW(h, L"The metric must be a number between 1 and 9999.", L"Microsoft TCP/IP", MB_OK | MB_ICONERROR); return 0; }
            }
            d->m.result = 1; d->m.done = TRUE; return 0;
        }
        if (LOWORD(wp) == IDI_CANCEL || LOWORD(wp) == IDCANCEL) { d->m.done = TRUE; return 0; }
        return 0;
    case WM_CLOSE: d->m.done = TRUE; return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static BOOL InputDialog(HWND owner, int kind, DWORD *a, DWORD *b, DWORD *metric)
{
    InDlg d;
    HWND first;
    int h = kind == IN_IPDNS ? 96 : 130;
    ZeroMemory(&d, sizeof(d));
    d.kind = kind;
    if (!ModalCreate(&d.m, owner, IPIN_CLASS, InProc, kind == IN_IPADDR ? L"TCP/IP Address" : (kind == IN_IPGW ? L"TCP/IP Gateway Address" : L"TCP/IP DNS Server"), 300, h, &d)) return FALSE;
    Ctl(&d.m, L"STATIC", kind == IN_IPADDR ? L"IP address:" : (kind == IN_IPGW ? L"Gateway:" : L"DNS server:"), SS_LEFT, -1, 14, 18, 110, 18);
    first = Ctl(&d.m, WC_IPADDRESSW, L"", WS_TABSTOP, IDI_A, 130, 14, 150, 24);
    IpCtlSet(first, *a);
    if (kind == IN_IPADDR) {
        Ctl(&d.m, L"STATIC", L"Subnet mask:", SS_LEFT, -1, 14, 52, 110, 18);
        IpCtlSet(Ctl(&d.m, WC_IPADDRESSW, L"", WS_TABSTOP, IDI_B, 130, 48, 150, 24), *b);
    } else if (kind == IN_IPGW) {
        wchar_t t[16];
        HWND c = Ctl(&d.m, L"BUTTON", L"Automatic metric", BS_AUTOCHECKBOX | WS_TABSTOP, IDI_AUTO, 14, 48, 150, 22);
        Ctl(&d.m, L"STATIC", L"Metric:", SS_LEFT, -1, 170, 52, 50, 18);
        _snwprintf_s(t, _countof(t), _TRUNCATE, L"%lu", *metric ? *metric : 1);
        Ctl(&d.m, L"EDIT", t, ES_NUMBER | ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, IDI_METRIC, 222, 48, 58, 24);
        SendMessageW(c, BM_SETCHECK, *metric ? BST_UNCHECKED : BST_CHECKED, 0);
        EnableWindow(GetDlgItem(d.m.hwnd, IDI_METRIC), *metric != 0);
    }
    Ctl(&d.m, L"BUTTON", L"OK", BS_DEFPUSHBUTTON | WS_TABSTOP, IDI_OK, 120, h - 38, 76, 26);
    Ctl(&d.m, L"BUTTON", L"Cancel", BS_PUSHBUTTON | WS_TABSTOP, IDI_CANCEL, 204, h - 38, 76, 26);
    if (!ModalRun(&d.m, owner, first)) return FALSE;
    *a = d.a;
    if (b) *b = d.b;
    if (metric) *metric = d.metric;
    return TRUE;
}

/* ---- Advanced TCP/IP Settings ---- */

enum {
    IDA_IPLIST = 701, IDA_IPADD, IDA_IPEDIT, IDA_IPDEL, IDA_GWLIST, IDA_GWADD, IDA_GWEDIT, IDA_GWDEL, IDA_AUTOMETRIC, IDA_METRIC,
    IDA_DNSLIST, IDA_DNSADD, IDA_DNSEDIT, IDA_DNSDEL, IDA_DNSUP, IDA_DNSDOWN, IDA_SUFFIX, IDA_OK, IDA_CANCEL
};
typedef struct { Modal m; IpSet s; } AdvDlg;

static void AdvFill(AdvDlg *d)
{
    HWND ip = GetDlgItem(d->m.hwnd, IDA_IPLIST), gw = GetDlgItem(d->m.hwnd, IDA_GWLIST), dns = GetDlgItem(d->m.hwnd, IDA_DNSLIST);
    wchar_t a[24], b[24];
    LVITEMW it;
    int i;
    ListView_DeleteAllItems(ip); ListView_DeleteAllItems(gw);
    SendMessageW(dns, LB_RESETCONTENT, 0, 0);
    ZeroMemory(&it, sizeof(it));
    it.mask = LVIF_TEXT;
    if (d->s.dhcp) { it.iItem = 0; it.pszText = L"DHCP Enabled"; ListView_InsertItem(ip, &it); }
    for (i = 0; !d->s.dhcp && i < d->s.nIp; i++) {
        IpStr(d->s.ip[i], a, _countof(a)); IpStr(d->s.mask[i], b, _countof(b));
        it.iItem = i; it.pszText = a; ListView_InsertItem(ip, &it); ListView_SetItemText(ip, i, 1, b);
    }
    for (i = 0; i < d->s.nGw; i++) {
        IpStr(d->s.gw[i], a, _countof(a));
        if (d->s.gwMetric[i]) _snwprintf_s(b, _countof(b), _TRUNCATE, L"%lu", d->s.gwMetric[i]); else wcscpy_s(b, _countof(b), L"Automatic");
        it.iItem = i; it.pszText = a; ListView_InsertItem(gw, &it); ListView_SetItemText(gw, i, 1, b);
    }
    for (i = 0; !d->s.dnsAuto && i < d->s.nDns; i++) { IpStr(d->s.dns[i], a, _countof(a)); SendMessageW(dns, LB_ADDSTRING, 0, (LPARAM)a); }
    EnableWindow(ip, !d->s.dhcp);
    EnableWindow(GetDlgItem(d->m.hwnd, IDA_IPADD), !d->s.dhcp && d->s.nIp < MAXIP);
    EnableWindow(GetDlgItem(d->m.hwnd, IDA_IPEDIT), !d->s.dhcp && d->s.nIp > 0);
    EnableWindow(GetDlgItem(d->m.hwnd, IDA_IPDEL), !d->s.dhcp && d->s.nIp > 0);
    EnableWindow(gw, !d->s.dhcp);
    EnableWindow(GetDlgItem(d->m.hwnd, IDA_GWADD), !d->s.dhcp && d->s.nGw < MAXIP);
    EnableWindow(GetDlgItem(d->m.hwnd, IDA_GWEDIT), !d->s.dhcp && d->s.nGw > 0);
    EnableWindow(GetDlgItem(d->m.hwnd, IDA_GWDEL), !d->s.dhcp && d->s.nGw > 0);
    EnableWindow(dns, !d->s.dnsAuto);
    EnableWindow(GetDlgItem(d->m.hwnd, IDA_DNSADD), !d->s.dnsAuto && d->s.nDns < MAXIP);
    EnableWindow(GetDlgItem(d->m.hwnd, IDA_DNSEDIT), !d->s.dnsAuto && d->s.nDns > 0);
    EnableWindow(GetDlgItem(d->m.hwnd, IDA_DNSDEL), !d->s.dnsAuto && d->s.nDns > 0);
    EnableWindow(GetDlgItem(d->m.hwnd, IDA_DNSUP), !d->s.dnsAuto && d->s.nDns > 1);
    EnableWindow(GetDlgItem(d->m.hwnd, IDA_DNSDOWN), !d->s.dnsAuto && d->s.nDns > 1);
}

static void Remove(DWORD *arr, DWORD *arr2, int *n, int i)
{
    int k;
    for (k = i; k < *n - 1; k++) { arr[k] = arr[k + 1]; if (arr2) arr2[k] = arr2[k + 1]; }
    (*n)--;
}

static LRESULT CALLBACK AdvProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
{ LRESULT ctlc_; if (UiCtlColor(msg, wp, lp, &ctlc_)) return ctlc_; }
    AdvDlg *d = (AdvDlg *)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (msg == WM_NCCREATE) { SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTW *)lp)->lpCreateParams); return DefWindowProcW(h, msg, wp, lp); }
    if (!d) return DefWindowProcW(h, msg, wp, lp);
    switch (msg) {
    case WM_NOTIFY: {
        NMHDR *n = (NMHDR *)lp;
        if (n->code == NM_DBLCLK && n->idFrom == IDA_IPLIST) SendMessageW(h, WM_COMMAND, IDA_IPEDIT, 0);
        if (n->code == NM_DBLCLK && n->idFrom == IDA_GWLIST) SendMessageW(h, WM_COMMAND, IDA_GWEDIT, 0);
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp);
        int ipSel = ListView_GetNextItem(GetDlgItem(h, IDA_IPLIST), -1, LVNI_SELECTED);
        int gwSel = ListView_GetNextItem(GetDlgItem(h, IDA_GWLIST), -1, LVNI_SELECTED);
        int dnsSel = (int)SendMessageW(GetDlgItem(h, IDA_DNSLIST), LB_GETCURSEL, 0, 0);
        DWORD a = 0, b = 0, mt = 0;
        switch (id) {
        case IDA_IPADD: if (d->s.nIp < MAXIP && InputDialog(h, IN_IPADDR, &a, &b, NULL)) { d->s.ip[d->s.nIp] = a; d->s.mask[d->s.nIp++] = b; AdvFill(d); } break;
        case IDA_IPEDIT: if (ipSel < 0 && d->s.nIp) ipSel = 0;
            if (ipSel >= 0 && ipSel < d->s.nIp) { a = d->s.ip[ipSel]; b = d->s.mask[ipSel]; if (InputDialog(h, IN_IPADDR, &a, &b, NULL)) { d->s.ip[ipSel] = a; d->s.mask[ipSel] = b; AdvFill(d); } }
            break;
        case IDA_IPDEL: if (ipSel >= 0 && ipSel < d->s.nIp) { Remove(d->s.ip, d->s.mask, &d->s.nIp, ipSel); AdvFill(d); } break;
        case IDA_GWADD: if (d->s.nGw < MAXIP && InputDialog(h, IN_IPGW, &a, NULL, &mt)) { d->s.gw[d->s.nGw] = a; d->s.gwMetric[d->s.nGw++] = mt; AdvFill(d); } break;
        case IDA_GWEDIT: if (gwSel < 0 && d->s.nGw) gwSel = 0;
            if (gwSel >= 0 && gwSel < d->s.nGw) { a = d->s.gw[gwSel]; mt = d->s.gwMetric[gwSel]; if (InputDialog(h, IN_IPGW, &a, NULL, &mt)) { d->s.gw[gwSel] = a; d->s.gwMetric[gwSel] = mt; AdvFill(d); } }
            break;
        case IDA_GWDEL: if (gwSel >= 0 && gwSel < d->s.nGw) { Remove(d->s.gw, d->s.gwMetric, &d->s.nGw, gwSel); AdvFill(d); } break;
        case IDA_AUTOMETRIC: EnableWindow(GetDlgItem(h, IDA_METRIC), IsDlgButtonChecked(h, IDA_AUTOMETRIC) != BST_CHECKED); break;
        case IDA_DNSADD: if (d->s.nDns < MAXIP && InputDialog(h, IN_IPDNS, &a, NULL, NULL)) { d->s.dns[d->s.nDns++] = a; AdvFill(d); } break;
        case IDA_DNSEDIT: if (dnsSel >= 0 && dnsSel < d->s.nDns) { a = d->s.dns[dnsSel]; if (InputDialog(h, IN_IPDNS, &a, NULL, NULL)) { d->s.dns[dnsSel] = a; AdvFill(d); } } break;
        case IDA_DNSDEL: if (dnsSel >= 0 && dnsSel < d->s.nDns) { Remove(d->s.dns, NULL, &d->s.nDns, dnsSel); AdvFill(d); } break;
        case IDA_DNSUP: case IDA_DNSDOWN: {
            int to = id == IDA_DNSUP ? dnsSel - 1 : dnsSel + 1;
            if (dnsSel >= 0 && to >= 0 && to < d->s.nDns) {
                DWORD t = d->s.dns[dnsSel]; d->s.dns[dnsSel] = d->s.dns[to]; d->s.dns[to] = t;
                AdvFill(d);
                SendMessageW(GetDlgItem(h, IDA_DNSLIST), LB_SETCURSEL, to, 0);
            }
            break;
        }
        case IDA_OK: case IDOK: {
            wchar_t t[16];
            d->s.autoMetric = IsDlgButtonChecked(h, IDA_AUTOMETRIC) == BST_CHECKED;
            GetDlgItemTextW(h, IDA_METRIC, t, _countof(t));
            d->s.metric = wcstoul(t, NULL, 10);
            if (!d->s.autoMetric && (d->s.metric < 1 || d->s.metric > 9999)) { MessageBoxW(h, L"The interface metric must be a number between 1 and 9999.", L"Microsoft TCP/IP", MB_OK | MB_ICONERROR); break; }
            GetDlgItemTextW(h, IDA_SUFFIX, d->s.suffix, _countof(d->s.suffix));
            d->m.result = 1; d->m.done = TRUE;
            break;
        }
        case IDA_CANCEL: case IDCANCEL: d->m.done = TRUE; break;
        }
        return 0;
    }
    case WM_CLOSE: d->m.done = TRUE; return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static BOOL AdvancedDialog(HWND owner, IpSet *s)
{
    AdvDlg d;
    HWND l;
    LVCOLUMNW col;
    wchar_t t[16];
    ZeroMemory(&d, sizeof(d));
    d.s = *s;
    if (!ModalCreate(&d.m, owner, IPADV_CLASS, AdvProc, L"Advanced TCP/IP Settings", 440, 560, &d)) return FALSE;
    Ctl(&d.m, L"BUTTON", L"IP addresses", BS_GROUPBOX, -1, 10, 8, 420, 132);
    l = Ctl(&d.m, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_BORDER | WS_TABSTOP, IDA_IPLIST, 22, 28, 396, 72);
    ListView_SetExtendedListViewStyle(l, LVS_EX_FULLROWSELECT);
    ZeroMemory(&col, sizeof(col)); col.mask = LVCF_TEXT | LVCF_WIDTH;
    col.cx = MS(&d.m, 190); col.pszText = L"IP address"; ListView_InsertColumn(l, 0, &col);
    col.cx = MS(&d.m, 190); col.pszText = L"Subnet mask"; ListView_InsertColumn(l, 1, &col);
    Ctl(&d.m, L"BUTTON", L"Add...", WS_TABSTOP, IDA_IPADD, 162, 106, 80, 26);
    Ctl(&d.m, L"BUTTON", L"Edit...", WS_TABSTOP, IDA_IPEDIT, 250, 106, 80, 26);
    Ctl(&d.m, L"BUTTON", L"Remove", WS_TABSTOP, IDA_IPDEL, 338, 106, 80, 26);
    Ctl(&d.m, L"BUTTON", L"Default gateways", BS_GROUPBOX, -1, 10, 146, 420, 160);
    l = Ctl(&d.m, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_BORDER | WS_TABSTOP, IDA_GWLIST, 22, 166, 396, 64);
    ListView_SetExtendedListViewStyle(l, LVS_EX_FULLROWSELECT);
    col.cx = MS(&d.m, 190); col.pszText = L"Gateway"; ListView_InsertColumn(l, 0, &col);
    col.cx = MS(&d.m, 190); col.pszText = L"Metric"; ListView_InsertColumn(l, 1, &col);
    Ctl(&d.m, L"BUTTON", L"Add...", WS_TABSTOP, IDA_GWADD, 162, 236, 80, 26);
    Ctl(&d.m, L"BUTTON", L"Edit...", WS_TABSTOP, IDA_GWEDIT, 250, 236, 80, 26);
    Ctl(&d.m, L"BUTTON", L"Remove", WS_TABSTOP, IDA_GWDEL, 338, 236, 80, 26);
    Ctl(&d.m, L"BUTTON", L"Automatic metric", BS_AUTOCHECKBOX | WS_TABSTOP, IDA_AUTOMETRIC, 22, 272, 150, 22);
    Ctl(&d.m, L"STATIC", L"Interface metric:", SS_LEFT, -1, 200, 275, 110, 18);
    _snwprintf_s(t, _countof(t), _TRUNCATE, L"%lu", s->metric ? s->metric : 25);
    Ctl(&d.m, L"EDIT", t, ES_NUMBER | ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, IDA_METRIC, 318, 270, 100, 24);
    CheckDlgButton(d.m.hwnd, IDA_AUTOMETRIC, s->autoMetric ? BST_CHECKED : BST_UNCHECKED);
    EnableWindow(GetDlgItem(d.m.hwnd, IDA_METRIC), !s->autoMetric);
    Ctl(&d.m, L"BUTTON", L"DNS", BS_GROUPBOX, -1, 10, 312, 420, 200);
    Ctl(&d.m, L"STATIC", L"DNS server addresses, in order of use:", SS_LEFT, -1, 22, 330, 300, 18);
    Ctl(&d.m, L"LISTBOX", L"", LBS_NOTIFY | WS_BORDER | WS_VSCROLL | WS_TABSTOP, IDA_DNSLIST, 22, 350, 300, 84);
    Ctl(&d.m, L"BUTTON", L"Up", WS_TABSTOP, IDA_DNSUP, 332, 350, 86, 26);
    Ctl(&d.m, L"BUTTON", L"Down", WS_TABSTOP, IDA_DNSDOWN, 332, 382, 86, 26);
    Ctl(&d.m, L"BUTTON", L"Add...", WS_TABSTOP, IDA_DNSADD, 162, 440, 80, 26);
    Ctl(&d.m, L"BUTTON", L"Edit...", WS_TABSTOP, IDA_DNSEDIT, 250, 440, 80, 26);
    Ctl(&d.m, L"BUTTON", L"Remove", WS_TABSTOP, IDA_DNSDEL, 338, 440, 80, 26);
    Ctl(&d.m, L"STATIC", L"DNS suffix for this connection:", SS_LEFT, -1, 22, 480, 190, 18);
    Ctl(&d.m, L"EDIT", s->suffix, ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, IDA_SUFFIX, 214, 476, 204, 24);
    Ctl(&d.m, L"BUTTON", L"OK", BS_DEFPUSHBUTTON | WS_TABSTOP, IDA_OK, 262, 524, 80, 26);
    Ctl(&d.m, L"BUTTON", L"Cancel", WS_TABSTOP, IDA_CANCEL, 350, 524, 80, 26);
    AdvFill(&d);
    if (!ModalRun(&d.m, owner, GetDlgItem(d.m.hwnd, d.s.dhcp ? IDA_DNSLIST : IDA_IPLIST))) return FALSE;
    *s = d.s;
    return TRUE;
}

/* ---- Internet Protocol Version 4 (TCP/IPv4) Properties ---- */

enum {
    IDP_IPAUTO = 801, IDP_IPSTATIC, IDP_IP, IDP_MASK, IDP_GW, IDP_DNSAUTO, IDP_DNSSTATIC, IDP_DNS1, IDP_DNS2, IDP_KEEP,
    IDP_ADVANCED, IDP_OK, IDP_CANCEL, IDP_STATUS, IDP_LIP, IDP_LMASK, IDP_LGW, IDP_LDNS1, IDP_LDNS2
};
#define WM_APP_APPLIED (WM_APP + 40)
typedef struct { Modal m; IpAd ad; IpSet s; BOOL keepWas; HANDLE worker; int rc; wchar_t err[400], stickErr[300]; } PropDlg;

static void PropEnable(PropDlg *d)
{
    HWND h = d->m.hwnd;
    BOOL ipStatic = IsDlgButtonChecked(h, IDP_IPSTATIC) == BST_CHECKED, dnsStatic;
    int k;
    if (ipStatic) { CheckDlgButton(h, IDP_DNSAUTO, BST_UNCHECKED); CheckDlgButton(h, IDP_DNSSTATIC, BST_CHECKED); }
    dnsStatic = IsDlgButtonChecked(h, IDP_DNSSTATIC) == BST_CHECKED;
    EnableWindow(GetDlgItem(h, IDP_DNSAUTO), !ipStatic);
    for (k = IDP_IP; k <= IDP_GW; k++) EnableWindow(GetDlgItem(h, k), ipStatic);
    for (k = IDP_LIP; k <= IDP_LGW; k++) EnableWindow(GetDlgItem(h, k), ipStatic);
    EnableWindow(GetDlgItem(h, IDP_DNS1), dnsStatic); EnableWindow(GetDlgItem(h, IDP_DNS2), dnsStatic);
    EnableWindow(GetDlgItem(h, IDP_LDNS1), dnsStatic); EnableWindow(GetDlgItem(h, IDP_LDNS2), dnsStatic);
}

static void PropShow(PropDlg *d)
{
    HWND h = d->m.hwnd;
    CheckRadioButton(h, IDP_IPAUTO, IDP_IPSTATIC, d->s.dhcp ? IDP_IPAUTO : IDP_IPSTATIC);
    CheckRadioButton(h, IDP_DNSAUTO, IDP_DNSSTATIC, d->s.dnsAuto ? IDP_DNSAUTO : IDP_DNSSTATIC);
    IpCtlSet(GetDlgItem(h, IDP_IP), !d->s.dhcp && d->s.nIp ? d->s.ip[0] : 0);
    IpCtlSet(GetDlgItem(h, IDP_MASK), !d->s.dhcp && d->s.nIp ? d->s.mask[0] : 0);
    IpCtlSet(GetDlgItem(h, IDP_GW), !d->s.dhcp && d->s.nGw ? d->s.gw[0] : 0);
    IpCtlSet(GetDlgItem(h, IDP_DNS1), !d->s.dnsAuto && d->s.nDns > 0 ? d->s.dns[0] : 0);
    IpCtlSet(GetDlgItem(h, IDP_DNS2), !d->s.dnsAuto && d->s.nDns > 1 ? d->s.dns[1] : 0);
    PropEnable(d);
}

/* the fields into d->s (first IP / gateway, first two DNS servers; the rest comes from Advanced) */
static BOOL PropRead(PropDlg *d, BOOL quietPartial)
{
    HWND h = d->m.hwnd;
    DWORD ip, mask, gw, d1, d2, rest[MAXIP];
    int rIp = IpCtlGet(GetDlgItem(h, IDP_IP), &ip), rMask = IpCtlGet(GetDlgItem(h, IDP_MASK), &mask), rGw = IpCtlGet(GetDlgItem(h, IDP_GW), &gw);
    int r1 = IpCtlGet(GetDlgItem(h, IDP_DNS1), &d1), r2 = IpCtlGet(GetDlgItem(h, IDP_DNS2), &d2), nRest = 0, i;
    d->s.dhcp = IsDlgButtonChecked(h, IDP_IPAUTO) == BST_CHECKED;
    d->s.dnsAuto = IsDlgButtonChecked(h, IDP_DNSAUTO) == BST_CHECKED;
    if (!quietPartial) {
        if (!d->s.dhcp && (rIp < 0 || rMask < 0 || rGw < 0)) { MessageBoxW(h, L"An IP address field is not complete. Please enter all four numbers.", L"Microsoft TCP/IP", MB_OK | MB_ICONERROR); return FALSE; }
        if (!d->s.dnsAuto && (r1 < 0 || r2 < 0)) { MessageBoxW(h, L"A DNS server address is not complete. Please enter all four numbers.", L"Microsoft TCP/IP", MB_OK | MB_ICONERROR); return FALSE; }
        if (!d->s.dhcp && rIp == 1 && rMask == 0) { MessageBoxW(h, L"You must enter a subnet mask for the IP address.", L"Microsoft TCP/IP", MB_OK | MB_ICONERROR); return FALSE; }
    }
    if (!d->s.dhcp) {
        if (rIp == 1) { if (!d->s.nIp) d->s.nIp = 1; d->s.ip[0] = ip; d->s.mask[0] = rMask == 1 ? mask : 0; }
        else if (d->s.nIp) Remove(d->s.ip, d->s.mask, &d->s.nIp, 0);
        if (rGw == 1) { if (!d->s.nGw) { d->s.nGw = 1; d->s.gwMetric[0] = 0; } d->s.gw[0] = gw; }
        else if (d->s.nGw) Remove(d->s.gw, d->s.gwMetric, &d->s.nGw, 0);
    }
    if (!d->s.dnsAuto) {
        for (i = 2; i < d->s.nDns; i++) rest[nRest++] = d->s.dns[i];
        d->s.nDns = 0;
        if (r1 == 1) d->s.dns[d->s.nDns++] = d1;
        if (r2 == 1) d->s.dns[d->s.nDns++] = d2;     /* only the alternate one filled: it becomes the preferred one */
        for (i = 0; i < nRest; i++) d->s.dns[d->s.nDns++] = rest[i];
    }
    return TRUE;
}

static DWORD WINAPI PropWorker(LPVOID p)
{
    PropDlg *d = (PropDlg *)p;
    HANDLE lock = NetOpLock();
    if (!lock) { d->rc = 1; wcsncpy_s(d->err, _countof(d->err), L"A network operation is running (network turning on or off). Please wait and try again.", _TRUNCATE); }
    else { d->rc = IpApply(&d->ad, &d->s, d->err, _countof(d->err)); NetOpUnlock(lock); }
    PostMessageW(d->m.hwnd, WM_APP_APPLIED, 0, 0);
    return 0;
}

static LRESULT CALLBACK PropProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
{ LRESULT ctlc_; if (UiCtlColor(msg, wp, lp, &ctlc_)) return ctlc_; }
    PropDlg *d = (PropDlg *)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (msg == WM_NCCREATE) { SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTW *)lp)->lpCreateParams); return DefWindowProcW(h, msg, wp, lp); }
    if (!d) return DefWindowProcW(h, msg, wp, lp);
    switch (msg) {
    case WM_COMMAND:
        if (d->worker) return 0;
        switch (LOWORD(wp)) {
        case IDP_IPAUTO: case IDP_IPSTATIC: case IDP_DNSAUTO: case IDP_DNSSTATIC: PropEnable(d); break;
        case IDP_IP:
            if (HIWORD(wp) == EN_KILLFOCUS) {    /* Windows fills the mask from the address class */
                DWORD a, m;
                if (IpCtlGet(GetDlgItem(h, IDP_IP), &a) == 1 && IpCtlGet(GetDlgItem(h, IDP_MASK), &m) == 0)
                    IpCtlSet(GetDlgItem(h, IDP_MASK), (a >> 24) < 128 ? 0xFF000000u : ((a >> 24) < 192 ? 0xFFFF0000u : 0xFFFFFF00u));
            }
            break;
        case IDP_ADVANCED:
            PropRead(d, TRUE);
            if (AdvancedDialog(h, &d->s)) PropShow(d);
            break;
        case IDP_OK: case IDOK: {
            int k;
            if (!PropRead(d, FALSE) || !IpCheck(h, &d->ad, &d->s)) break;
            for (k = IDP_IPAUTO; k <= IDP_CANCEL; k++) EnableWindow(GetDlgItem(h, k), FALSE);
            SetDlgItemTextW(h, IDP_STATUS, L"Applying the settings...");
            d->worker = CreateThread(NULL, 0, PropWorker, d, 0, NULL);
            if (!d->worker) { SetDlgItemTextW(h, IDP_STATUS, L""); for (k = IDP_IPAUTO; k <= IDP_CANCEL; k++) EnableWindow(GetDlgItem(h, k), TRUE); PropEnable(d); }
            break;
        }
        case IDP_CANCEL: case IDCANCEL: d->m.done = TRUE; break;
        }
        return 0;
    case WM_APP_APPLIED: {
        int k;
        BOOL keep = IsDlgButtonChecked(h, IDP_KEEP) == BST_CHECKED;
        WaitForSingleObject(d->worker, INFINITE);
        CloseHandle(d->worker); d->worker = NULL;
        SetDlgItemTextW(h, IDP_STATUS, L"");
        if (d->rc == 1) {
            MessageBoxW(h, d->err, L"Microsoft TCP/IP", MB_OK | MB_ICONERROR);
            for (k = IDP_IPAUTO; k <= IDP_CANCEL; k++) EnableWindow(GetDlgItem(h, k), TRUE);
            PropEnable(d);
            return 0;
        }
        if ((keep || d->keepWas) && !StickSave(&d->ad, &d->s, keep, d->stickErr, _countof(d->stickErr)))
            MessageBoxW(h, d->stickErr, L"Boot stick", MB_OK | MB_ICONWARNING);
        if (d->rc == 2) MessageBoxW(h, d->err, L"IP address conflict", MB_OK | MB_ICONWARNING);
        d->m.result = 1; d->m.done = TRUE;
        return 0;
    }
    case WM_CLOSE: if (!d->worker) d->m.done = TRUE; return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* "Properties" of an adapter in the Network window; TRUE when settings were applied */
BOOL IpCfgDialog(HWND owner, DWORD ifIndex)
{
    PropDlg *d = (PropDlg *)calloc(1, sizeof(PropDlg));
    wchar_t key[16], title[200];
    INITCOMMONCONTROLSEX icc;
    BOOL ok;
    if (!d) return FALSE;
    _snwprintf_s(key, _countof(key), _TRUNCATE, L"%lu", ifIndex);
    if (!IpFindAdapter(key, &d->ad)) { MessageBoxW(owner, L"This adapter is no longer present.", WPS_MSG_TITLE, MB_OK | MB_ICONWARNING); free(d); return FALSE; }
    icc.dwSize = sizeof(icc); icc.dwICC = ICC_INTERNET_CLASSES | ICC_LISTVIEW_CLASSES;
    InitCommonControlsEx(&icc);
    IpRead(&d->ad, &d->s);
    d->keepWas = StickHas(&d->ad);
    _snwprintf_s(title, _countof(title), _TRUNCATE, L"Internet Protocol Version 4 (TCP/IPv4) Properties - %s", d->ad.name);
    if (!ModalCreate(&d->m, owner, IPCFG_CLASS, PropProc, title, 420, 470, d)) { free(d); return FALSE; }
    Ctl(&d->m, L"STATIC", L"You can get IP settings assigned automatically if your network supports this capability. Otherwise, you need to ask your network administrator for the appropriate IP settings.",
        SS_LEFT, -1, 14, 12, 392, 48);
    Ctl(&d->m, L"BUTTON", L"&Obtain an IP address automatically", BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP, IDP_IPAUTO, 14, 66, 380, 22);
    Ctl(&d->m, L"BUTTON", L"", BS_GROUPBOX, -1, 10, 92, 400, 116);
    Ctl(&d->m, L"BUTTON", L"U&se the following IP address:", BS_AUTORADIOBUTTON, IDP_IPSTATIC, 18, 90, 210, 20);
    Ctl(&d->m, L"STATIC", L"&IP address:", SS_LEFT, IDP_LIP, 26, 122, 150, 18);
    Ctl(&d->m, L"SysIPAddress32", L"", WS_TABSTOP | WS_GROUP, IDP_IP, 230, 118, 168, 24);
    Ctl(&d->m, L"STATIC", L"S&ubnet mask:", SS_LEFT, IDP_LMASK, 26, 152, 150, 18);
    Ctl(&d->m, L"SysIPAddress32", L"", WS_TABSTOP, IDP_MASK, 230, 148, 168, 24);
    Ctl(&d->m, L"STATIC", L"&Default gateway:", SS_LEFT, IDP_LGW, 26, 182, 150, 18);
    Ctl(&d->m, L"SysIPAddress32", L"", WS_TABSTOP, IDP_GW, 230, 178, 168, 24);
    Ctl(&d->m, L"BUTTON", L"O&btain DNS server address automatically", BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP, IDP_DNSAUTO, 14, 218, 380, 22);
    Ctl(&d->m, L"BUTTON", L"", BS_GROUPBOX, -1, 10, 244, 400, 86);
    Ctl(&d->m, L"BUTTON", L"Us&e the following DNS server addresses:", BS_AUTORADIOBUTTON, IDP_DNSSTATIC, 18, 242, 270, 20);
    Ctl(&d->m, L"STATIC", L"&Preferred DNS server:", SS_LEFT, IDP_LDNS1, 26, 274, 180, 18);
    Ctl(&d->m, L"SysIPAddress32", L"", WS_TABSTOP | WS_GROUP, IDP_DNS1, 230, 270, 168, 24);
    Ctl(&d->m, L"STATIC", L"&Alternate DNS server:", SS_LEFT, IDP_LDNS2, 26, 304, 180, 18);
    Ctl(&d->m, L"SysIPAddress32", L"", WS_TABSTOP, IDP_DNS2, 230, 300, 168, 24);
    Ctl(&d->m, L"BUTTON", L"&Keep these settings on the boot stick (applied again when the network is turned on)", BS_AUTOCHECKBOX | BS_MULTILINE | WS_TABSTOP | WS_GROUP, IDP_KEEP, 14, 340, 300, 40);
    Ctl(&d->m, L"BUTTON", L"Ad&vanced...", WS_TABSTOP, IDP_ADVANCED, 318, 346, 92, 26);
    Ctl(&d->m, L"STATIC", d->ad.up ? L"" : L"The adapter is not connected: the settings are used when it is.", SS_LEFT, IDP_STATUS, 14, 392, 396, 32);
    Ctl(&d->m, L"BUTTON", L"OK", BS_DEFPUSHBUTTON | WS_TABSTOP, IDP_OK, 230, 432, 86, 28);
    Ctl(&d->m, L"BUTTON", L"Cancel", WS_TABSTOP, IDP_CANCEL, 324, 432, 86, 28);
    CheckDlgButton(d->m.hwnd, IDP_KEEP, d->keepWas ? BST_CHECKED : BST_UNCHECKED);
    PropShow(d);
    Log(L"ipcfg: properties of '%s' (index %lu, %s)", d->ad.name, d->ad.ifIndex, d->ad.mac);
    ok = ModalRun(&d->m, owner, GetDlgItem(d->m.hwnd, d->s.dhcp ? IDP_IPAUTO : IDP_IPSTATIC)) != 0;
    if (d->worker) {    /* the loop ended (WM_QUIT) while the settings were being applied: the thread still uses d */
        WaitForSingleObject(d->worker, INFINITE);
        CloseHandle(d->worker);
    }
    free(d);
    return ok;
}

/* ======================================================================================================== */
/* command line: net ip <adapter> show|dhcp|static ...                                                      */
/* ======================================================================================================== */

/* a metric on the command line: 1..9999 */
static BOOL ParseMetric(const wchar_t *t, DWORD *out)
{
    wchar_t *end;
    unsigned long v = wcstoul(t, &end, 10);
    if (*t < L'0' || *t > L'9' || *end || v < 1 || v > 9999) return FALSE;
    *out = v;
    return TRUE;
}

/* "key=value" (argument i) into s; FALSE: not valid (nothing is applied then) */
static BOOL ParseOption(const wchar_t *a, IpSet *s)
{
    wchar_t buf[300], *tok, *ctx = NULL;
    const wchar_t *v = wcschr(a, L'=');
    if (!v || wcslen(++v) >= _countof(buf)) return FALSE;
    wcscpy_s(buf, _countof(buf), v);
    if (!_wcsnicmp(a, L"gw=", 3)) {
        s->nGw = 0;
        for (tok = wcstok_s(buf, L",", &ctx); tok; tok = wcstok_s(NULL, L",", &ctx)) {
            wchar_t *c = wcschr(tok, L':');
            if (c) *c++ = 0;
            if (s->nGw >= MAXIP || !IpParse(tok, &s->gw[s->nGw])) return FALSE;
            s->gwMetric[s->nGw] = 0;
            if (c && wcscmp(c, L"0") && !ParseMetric(c, &s->gwMetric[s->nGw])) return FALSE;
            s->nGw++;
        }
        return TRUE;
    }
    if (!_wcsnicmp(a, L"dns=", 4)) {
        s->dnsAuto = !_wcsicmp(v, L"auto");
        s->nDns = 0;
        for (tok = s->dnsAuto ? NULL : wcstok_s(buf, L", ;", &ctx); tok; tok = wcstok_s(NULL, L", ;", &ctx)) {
            if (s->nDns >= MAXIP || !IpParse(tok, &s->dns[s->nDns])) return FALSE;
            s->nDns++;
        }
        return TRUE;
    }
    if (!_wcsnicmp(a, L"metric=", 7)) {
        s->autoMetric = !_wcsicmp(v, L"auto");
        return s->autoMetric || ParseMetric(v, &s->metric);
    }
    if (!_wcsnicmp(a, L"suffix=", 7)) return wcscpy_s(s->suffix, _countof(s->suffix), wcslen(v) < _countof(s->suffix) ? v : L"") == 0 && wcslen(v) < _countof(s->suffix);
    return FALSE;
}

int IpCfgCommand(int argc, wchar_t **argv)
{
    IpAd ad;
    IpSet s;
    BOOL quiet = FALSE, save = FALSE, keep;
    wchar_t err[400], desc[DESC_CCH];
    const wchar_t *mode;
    int i, rc;
    HANDLE lock;
    for (i = 3; i < argc; i++) {
        if (!_wcsicmp(argv[i], L"/quiet")) quiet = TRUE;
        else if (!_wcsicmp(argv[i], L"/save")) save = TRUE;
    }
    if (argc < 5) {
        if (!quiet) Message(L"WinPE-ShellUI.exe net ip <adapter> show | dhcp [dns=auto|a,b] | static <ip>/<prefix>[,...] [gw=<g>[:<metric>]] [dns=a,b] [metric=auto|N] [suffix=x] [/save] [/quiet]");
        return 2;
    }
    if (!IpFindAdapter(argv[3], &ad)) { Log(L"net ip: adapter '%s' not found", argv[3]); if (!quiet) Message(L"Network adapter '%s' not found (the network must be ON).", argv[3]); return 5; }
    IpRead(&ad, &s);
    mode = argv[4];
    if (!_wcsicmp(mode, L"show")) {
        IpDescribe(&s, desc, _countof(desc));
        Log(L"net ip: '%s' (index %lu, %s): %s%s", ad.name, ad.ifIndex, ad.mac, desc, StickHas(&ad) ? L" [kept on the boot stick]" : L"");
        if (!quiet) Message(L"%s (%s)\n%s", ad.name, ad.mac, desc);
        return 0;
    }
    keep = StickHas(&ad);
    if (!_wcsicmp(mode, L"dhcp")) { s.dhcp = TRUE; s.nIp = 0; s.nGw = 0; s.dnsAuto = TRUE; s.nDns = 0; }
    else if (!_wcsicmp(mode, L"static")) {
        wchar_t buf[300], *tok, *ctx = NULL;
        if (argc < 6) return 2;
        s.dhcp = FALSE; s.nIp = 0; s.nGw = 0; s.dnsAuto = FALSE;
        if (wcslen(argv[5]) >= _countof(buf)) return 8;
        wcscpy_s(buf, _countof(buf), argv[5]);
        for (tok = wcstok_s(buf, L",", &ctx); tok; tok = wcstok_s(NULL, L",", &ctx))
            if (s.nIp < MAXIP && IpParseCidr(tok, &s.ip[s.nIp], &s.mask[s.nIp])) s.nIp++;
            else { Log(L"net ip: '%s' is not an address/prefix", tok); if (!quiet) Message(L"'%s' is not an address with a prefix (e.g. 192.168.1.10/24).", tok); return 8; }
    } else return 2;
    for (i = s.dhcp ? 5 : 6; i < argc; i++) {
        if (argv[i][0] == L'/') continue;       /* /save, /quiet */
        if (!ParseOption(argv[i], &s)) {
            Log(L"net ip: '%s' is not valid", argv[i]);
            if (!quiet) Message(L"'%s' is not a valid setting.", argv[i]);
            return 8;
        }
    }
    if (!s.dhcp) s.dnsAuto = FALSE;
    if (!IpCheck(NULL, &ad, &s)) { if (!quiet) Message(L"The settings are not valid (see logs\\winpe-shellui.log)."); return 8; }
    if (!(lock = NetOpLock())) { Log(L"net ip: another network operation is running"); return 4; }
    rc = IpApply(&ad, &s, err, _countof(err));
    NetOpUnlock(lock);
    if ((save || keep) && rc != 1 && !StickSave(&ad, &s, save || keep, err, _countof(err))) Log(L"net ip: boot stick: %s", err);
    if (rc == 1) { Log(L"net ip: %s", err); if (!quiet) Message(L"%s", err); return 9; }
    if (rc == 2 && !quiet) Message(L"%s", err);
    return rc == 2 ? 10 : 0;
}
