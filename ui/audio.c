/*
 * audio.c - playback devices: list, default device (choice of the sound output), volume of the default device.
 * Own code, Core Audio (MMDevice API) in C. Used by the volume icon (vol.c, menu "Output device") and Quick settings.
 *
 * The default device is set the way the Sound control panel does it: IPolicyConfig::SetDefaultEndpoint (an interface
 * of the in-box CPolicyConfigClient, not in the SDK, stable since Windows 7) for the console, multimedia and
 * communications roles.
 */
#define COBJMACROS
#include "shellui.h"
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <propsys.h>
#include <wchar.h>

static const CLSID s_clsidEnum = { 0xBCDE0395, 0xE52F, 0x467C, { 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E } };
static const IID s_iidEnum = { 0xA95664D2, 0x9614, 0x4F35, { 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6 } };
static const IID s_iidVol = { 0x5CDF2C82, 0x841E, 0x4546, { 0x97, 0x22, 0x0C, 0xF7, 0x40, 0x78, 0x22, 0x9A } };
static const PROPERTYKEY s_pkeyName = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14 };
static const CLSID s_clsidPolicy = { 0x870af99c, 0x171d, 0x4f9e, { 0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9 } };
static const IID s_iidPolicy = { 0xf8679f50, 0x850a, 0x41cf, { 0x9c, 0x72, 0x43, 0x0f, 0x29, 0x02, 0x90, 0xc8 } };

/* IPolicyConfig (Windows 7 and later): only SetDefaultEndpoint is used; the other slots keep the vtable layout */
typedef struct IPolicyConfig IPolicyConfig;
typedef struct {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(IPolicyConfig *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(IPolicyConfig *);
    ULONG (STDMETHODCALLTYPE *Release)(IPolicyConfig *);
    void *GetMixFormat, *GetDeviceFormat, *ResetDeviceFormat, *SetDeviceFormat, *GetProcessingPeriod, *SetProcessingPeriod,
         *GetShareMode, *SetShareMode, *GetPropertyValue, *SetPropertyValue;
    HRESULT (STDMETHODCALLTYPE *SetDefaultEndpoint)(IPolicyConfig *, LPCWSTR id, ERole role);
    void *SetEndpointVisibility;
} IPolicyConfigVtbl;
struct IPolicyConfig { const IPolicyConfigVtbl *lpVtbl; };

static IMMDeviceEnumerator *Enumerator(void)
{
    IMMDeviceEnumerator *en = NULL;
    if (FAILED(CoCreateInstance(&s_clsidEnum, NULL, CLSCTX_ALL, &s_iidEnum, (void **)&en))) return NULL;
    return en;
}

static void DeviceName(IMMDevice *dev, wchar_t *out, size_t cch)
{
    IPropertyStore *ps = NULL;
    out[0] = 0;
    if (SUCCEEDED(IMMDevice_OpenPropertyStore(dev, STGM_READ, &ps)) && ps) {
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(IPropertyStore_GetValue(ps, &s_pkeyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal)
            wcsncpy_s(out, cch, pv.pwszVal, _TRUNCATE);
        PropVariantClear(&pv);
        IPropertyStore_Release(ps);
    }
}

/* active playback devices; *def = index of the default one (-1 none). COM must be initialised. */
int Aud_ListOutputs(AudDevice *d, int max, int *def)
{
    IMMDeviceEnumerator *en = Enumerator();
    IMMDeviceCollection *col = NULL;
    IMMDevice *dd = NULL;
    LPWSTR defId = NULL;
    UINT n = 0, i;
    int k = 0;
    *def = -1;
    if (!en) return 0;
    if (SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eConsole, &dd)) && dd) { IMMDevice_GetId(dd, &defId); IMMDevice_Release(dd); }
    if (SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(en, eRender, DEVICE_STATE_ACTIVE, &col)) && col) {
        IMMDeviceCollection_GetCount(col, &n);
        for (i = 0; i < n && k < max; i++) {
            IMMDevice *dev = NULL;
            LPWSTR id = NULL;
            if (FAILED(IMMDeviceCollection_Item(col, i, &dev)) || !dev) continue;
            if (SUCCEEDED(IMMDevice_GetId(dev, &id)) && id) {
                wcsncpy_s(d[k].id, _countof(d[k].id), id, _TRUNCATE);
                DeviceName(dev, d[k].name, _countof(d[k].name));
                if (!d[k].name[0]) wcscpy_s(d[k].name, _countof(d[k].name), L"Speakers");
                if (defId && !wcscmp(defId, id)) *def = k;
                CoTaskMemFree(id);
                k++;
            }
            IMMDevice_Release(dev);
        }
        IMMDeviceCollection_Release(col);
    }
    if (defId) CoTaskMemFree(defId);
    IMMDeviceEnumerator_Release(en);
    return k;
}

BOOL Aud_SetDefault(const wchar_t *id)
{
    IPolicyConfig *pc = NULL;
    HRESULT hr = CoCreateInstance(&s_clsidPolicy, NULL, CLSCTX_ALL, &s_iidPolicy, (void **)&pc), h1 = E_FAIL, h2 = E_FAIL, h3 = E_FAIL;
    if (SUCCEEDED(hr) && pc) {
        h1 = pc->lpVtbl->SetDefaultEndpoint(pc, id, eConsole);
        h2 = pc->lpVtbl->SetDefaultEndpoint(pc, id, eMultimedia);
        h3 = pc->lpVtbl->SetDefaultEndpoint(pc, id, eCommunications);
        pc->lpVtbl->Release(pc);
    }
    Log(L"audio: default output %s -> hr=0x%08lX console=0x%08lX multimedia=0x%08lX communications=0x%08lX", id,
        (unsigned long)hr, (unsigned long)h1, (unsigned long)h2, (unsigned long)h3);
    return SUCCEEDED(h1);
}

static IAudioEndpointVolume *DefaultVolume(void)
{
    IMMDeviceEnumerator *en = Enumerator();
    IMMDevice *dev = NULL;
    IAudioEndpointVolume *v = NULL;
    if (!en) return NULL;
    if (SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eConsole, &dev)) && dev) {
        if (FAILED(IMMDevice_Activate(dev, &s_iidVol, CLSCTX_ALL, NULL, (void **)&v))) v = NULL;
        IMMDevice_Release(dev);
    }
    IMMDeviceEnumerator_Release(en);
    return v;
}

/* 0..100, -1 = no playback device */
int Aud_GetVolume(BOOL *muted)
{
    IAudioEndpointVolume *v = DefaultVolume();
    float f = 0;
    BOOL m = FALSE;
    int r = -1;
    if (v) {
        if (SUCCEEDED(IAudioEndpointVolume_GetMasterVolumeLevelScalar(v, &f))) r = (int)(f * 100 + 0.5);
        IAudioEndpointVolume_GetMute(v, &m);
        IAudioEndpointVolume_Release(v);
    }
    if (muted) *muted = m;
    return r;
}

void Aud_SetVolume(int pct)
{
    IAudioEndpointVolume *v = DefaultVolume();
    if (!v) return;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    IAudioEndpointVolume_SetMasterVolumeLevelScalar(v, pct / 100.0f, NULL);
    if (pct > 0) IAudioEndpointVolume_SetMute(v, FALSE, NULL);
    IAudioEndpointVolume_Release(v);
}

void Aud_SetMute(BOOL mute)
{
    IAudioEndpointVolume *v = DefaultVolume();
    if (!v) return;
    IAudioEndpointVolume_SetMute(v, mute, NULL);
    IAudioEndpointVolume_Release(v);
}
