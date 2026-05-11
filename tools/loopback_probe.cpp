// SPDX-License-Identifier: CC-BY-NC-4.0
// Copyright (c) 2026 wentbackward
//
// loopback_probe.cpp - smoke test for audio_wentbackward.
//
// Two modes:
//
//   loopback_probe.exe [path\to\audio_wentbackward.dll]
//       LoadLibrary's the DLL directly, asks its class factory for the filter,
//       finds the output pin, enumerates its media types (which lazily opens the
//       WASAPI loopback stream). No registration needed.
//
//   loopback_probe.exe --moniker ["Friendly Name"]      (default: "Audio Wentbackward")
//       Does what ffmpeg's dshow demuxer does: CoInitialize as an STA, walk the
//       AudioInputDeviceCategory via ICreateDevEnum, find the device by friendly
//       name, BindToObject -> IBaseFilter, EnumPins, EnumMediaTypes. Use this to
//       reproduce / diagnose "Could not find output pin from audio only capture
//       device". Needs the filter to be registered (regsvr32 / install.ps1).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dshow.h>
#include <ocidl.h>      // IPropertyBag
#include <mmreg.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "strmiids.lib")

// Must match guids.h.  {51E28485-8C52-4A3D-878C-4A5A4198B9F1}
static const GUID CLSID_AudioWentBackwardSource =
    { 0x51e28485, 0x8c52, 0x4a3d, { 0x87, 0x8c, 0x4a, 0x5a, 0x41, 0x98, 0xb9, 0xf1 } };

typedef HRESULT (WINAPI *PFN_DllGetClassObject)(REFCLSID, REFIID, void**);

static void FreeMT(AM_MEDIA_TYPE* mt) {
    if (!mt) return;
    if (mt->cbFormat && mt->pbFormat) CoTaskMemFree(mt->pbFormat);
    if (mt->pUnk) mt->pUnk->Release();
    CoTaskMemFree(mt);
}

// Walk the output pin: print direction, whether it offers IAMStreamConfig, and
// every media type. Returns the number of MEDIATYPE_Audio media types seen.
static int WalkOutputPinAndTypes(IBaseFilter* filter) {
    IEnumPins* pins = nullptr;
    if (FAILED(filter->EnumPins(&pins))) { printf("  FAIL: EnumPins\n"); return -1; }
    IPin* outPin = nullptr;
    IPin* pin = nullptr;
    while (pins->Next(1, &pin, nullptr) == S_OK) {
        PIN_DIRECTION dir = PINDIR_INPUT;
        pin->QueryDirection(&dir);
        PIN_INFO info{};
        if (SUCCEEDED(pin->QueryPinInfo(&info)) && info.pFilter) info.pFilter->Release();
        IAMStreamConfig* sc = nullptr;
        bool hasSc = SUCCEEDED(pin->QueryInterface(__uuidof(IAMStreamConfig), reinterpret_cast<void**>(&sc))) && sc;
        if (sc) sc->Release();
        wprintf(L"  pin \"%s\"  dir=%s  IAMStreamConfig=%s\n",
                info.achName, dir == PINDIR_OUTPUT ? L"output" : L"input", hasSc ? L"yes" : L"no");
        if (dir == PINDIR_OUTPUT && !outPin) { outPin = pin; continue; }
        pin->Release();
    }
    pins->Release();
    if (!outPin) { printf("  FAIL: no output pin  <-- this is exactly what ffmpeg reports\n"); return -1; }

    IEnumMediaTypes* types = nullptr;
    if (FAILED(outPin->EnumMediaTypes(&types))) { printf("  FAIL: EnumMediaTypes\n"); outPin->Release(); return -1; }
    int total = 0, audio = 0;
    AM_MEDIA_TYPE* mt = nullptr;
    while (types->Next(1, &mt, nullptr) == S_OK) {
        const bool isAudio = (mt->majortype == MEDIATYPE_Audio);
        if (isAudio) ++audio;
        if (mt->formattype == FORMAT_WaveFormatEx && mt->pbFormat && mt->cbFormat >= sizeof(WAVEFORMATEX)) {
            auto* wf = reinterpret_cast<WAVEFORMATEX*>(mt->pbFormat);
            printf("  media type %d: %s  PCM tag=%u  %u Hz  %u ch  %u-bit  (block=%u)\n",
                   total, isAudio ? "MEDIATYPE_Audio" : "(not audio!)",
                   wf->wFormatTag, wf->nSamplesPerSec, wf->nChannels, wf->wBitsPerSample, wf->nBlockAlign);
        } else {
            printf("  media type %d: %s  (formattype != WaveFormatEx)\n", total, isAudio ? "MEDIATYPE_Audio" : "(not audio!)");
        }
        FreeMT(mt); mt = nullptr; ++total;
    }
    types->Release();
    outPin->Release();
    return audio;
}

static int ProbeViaDll(const char* dllPath) {
    HMODULE mod = LoadLibraryA(dllPath);
    if (!mod) { printf("FAIL: LoadLibrary(%s) -> error %lu\n", dllPath, GetLastError()); return 1; }
    auto pGetClassObject = reinterpret_cast<PFN_DllGetClassObject>(GetProcAddress(mod, "DllGetClassObject"));
    if (!pGetClassObject) { printf("FAIL: no DllGetClassObject export\n"); return 1; }

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool comInit = SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE;

    IClassFactory* factory = nullptr;
    hr = pGetClassObject(CLSID_AudioWentBackwardSource, IID_IClassFactory, reinterpret_cast<void**>(&factory));
    if (FAILED(hr)) { printf("FAIL: DllGetClassObject -> 0x%08lX\n", hr); return 1; }
    IBaseFilter* filter = nullptr;
    hr = factory->CreateInstance(nullptr, IID_IBaseFilter, reinterpret_cast<void**>(&filter));
    factory->Release();
    if (FAILED(hr)) { printf("FAIL: CreateInstance(IBaseFilter) -> 0x%08lX\n", hr); return 1; }
    printf("OK: filter instance created (via DllGetClassObject in %s).\n", dllPath);

    int audio = WalkOutputPinAndTypes(filter);
    filter->Release();
    if (comInit) CoUninitialize();
    if (audio <= 0) { printf("FAIL: no MEDIATYPE_Audio media types.\n"); return 2; }
    printf("OK: output pin offers %d audio media type(s).\n", audio);
    return 0;
}

static int ProbeViaMoniker(const wchar_t* wantName) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);   // STA, like ffmpeg
    const bool comInit = SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE;

    ICreateDevEnum* devEnum = nullptr;
    hr = CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER,
                          IID_ICreateDevEnum, reinterpret_cast<void**>(&devEnum));
    if (FAILED(hr)) { printf("FAIL: CoCreateInstance(SystemDeviceEnum) -> 0x%08lX\n", hr); return 1; }

    IEnumMoniker* mons = nullptr;
    hr = devEnum->CreateClassEnumerator(CLSID_AudioInputDeviceCategory, &mons, 0);
    devEnum->Release();
    if (hr != S_OK || !mons) { printf("FAIL: CreateClassEnumerator(AudioInputDeviceCategory) -> 0x%08lX (S_FALSE = empty)\n", hr); return 1; }

    wprintf(L"Looking for audio capture device \"%s\":\n", wantName);
    IBaseFilter* filter = nullptr;
    IMoniker* mon = nullptr;
    while (!filter && mons->Next(1, &mon, nullptr) == S_OK) {
        wchar_t name[256] = L"<no FriendlyName>";
        IPropertyBag* bag = nullptr;
        if (SUCCEEDED(mon->BindToStorage(nullptr, nullptr, __uuidof(IPropertyBag), reinterpret_cast<void**>(&bag))) && bag) {
            VARIANT v; VariantInit(&v);
            if (SUCCEEDED(bag->Read(L"FriendlyName", &v, nullptr)) && v.vt == VT_BSTR && v.bstrVal)
                wcsncpy_s(name, v.bstrVal, _TRUNCATE);
            VariantClear(&v);
            bag->Release();
        }
        wprintf(L"  device: \"%s\"\n", name);
        if (_wcsicmp(name, wantName) == 0) {
            hr = mon->BindToObject(nullptr, nullptr, IID_IBaseFilter, reinterpret_cast<void**>(&filter));
            if (FAILED(hr) || !filter) { printf("    FAIL: IMoniker::BindToObject(IBaseFilter) -> 0x%08lX\n", hr); filter = nullptr; }
            else printf("    BindToObject OK\n");
        }
        mon->Release(); mon = nullptr;
    }
    mons->Release();
    if (!filter) { wprintf(L"FAIL: did not bind a filter named \"%s\".\n", wantName); return 2; }

    int audio = WalkOutputPinAndTypes(filter);
    filter->Release();
    if (comInit) CoUninitialize();
    if (audio <= 0) { printf("FAIL: bound filter, but its output pin has no MEDIATYPE_Audio media types -> this is why ffmpeg says 'audio only capture device' with no usable pin.\n"); return 2; }
    printf("OK: ffmpeg-style walk succeeded - %d audio media type(s). If ffmpeg still fails, it's an ffmpeg-side quirk (e.g. it wants IAMStreamConfig).\n", audio);
    return 0;
}

int main(int argc, char** argv) {
    if (argc > 1 && _stricmp(argv[1], "--moniker") == 0) {
        wchar_t wbuf[256] = L"Audio Wentbackward";
        if (argc > 2) { size_t n = 0; mbstowcs_s(&n, wbuf, _countof(wbuf), argv[2], _TRUNCATE); }
        return ProbeViaMoniker(wbuf);
    }
    return ProbeViaDll((argc > 1) ? argv[1] : "audio_wentbackward.dll");
}
