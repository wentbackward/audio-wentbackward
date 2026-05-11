// SPDX-License-Identifier: CC-BY-NC-4.0
// Copyright (c) 2026 wentbackward
//
// loopback_probe.cpp - smoke test for audio_wentbackward.dll WITHOUT registering it.
//
// LoadLibrary's the DLL, asks its class factory for the filter, finds the output
// pin and enumerates its media types. Enumerating media types is what lazily
// opens the WASAPI loopback stream on the default render device, so a non-empty
// list means the whole "open the active output device" path works.
//
// Build: it's wired into CMake -> build\Release\loopback_probe.exe
// Run from the dir containing audio_wentbackward.dll, or pass its path:
//   loopback_probe.exe [path\to\audio_wentbackward.dll]
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dshow.h>
#include <mmreg.h>
#include <cstdio>

#pragma comment(lib, "ole32.lib")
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

int main(int argc, char** argv) {
    const char* dllPath = (argc > 1) ? argv[1] : "audio_wentbackward.dll";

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
    printf("OK: filter instance created.\n");

    IEnumPins* pins = nullptr;
    if (FAILED(filter->EnumPins(&pins))) { printf("FAIL: EnumPins\n"); filter->Release(); return 1; }

    IPin* outPin = nullptr;
    IPin* pin = nullptr;
    while (pins->Next(1, &pin, nullptr) == S_OK) {
        PIN_DIRECTION dir = PINDIR_INPUT;
        pin->QueryDirection(&dir);
        PIN_INFO info{};
        if (SUCCEEDED(pin->QueryPinInfo(&info)) && info.pFilter) info.pFilter->Release();
        wprintf(L"  pin \"%s\" (%s)\n", info.achName, dir == PINDIR_OUTPUT ? L"output" : L"input");
        if (dir == PINDIR_OUTPUT && !outPin) { outPin = pin; continue; }
        pin->Release();
    }
    pins->Release();
    if (!outPin) { printf("FAIL: no output pin\n"); filter->Release(); return 1; }

    IEnumMediaTypes* types = nullptr;
    if (FAILED(outPin->EnumMediaTypes(&types))) { printf("FAIL: EnumMediaTypes (GetMediaType failed -> WASAPI loopback could not open)\n"); return 2; }

    int count = 0;
    AM_MEDIA_TYPE* mt = nullptr;
    while (types->Next(1, &mt, nullptr) == S_OK) {
        if (mt->formattype == FORMAT_WaveFormatEx && mt->pbFormat && mt->cbFormat >= sizeof(WAVEFORMATEX)) {
            auto* wf = reinterpret_cast<WAVEFORMATEX*>(mt->pbFormat);
            printf("  media type %d: PCM tag=%u  %u Hz  %u ch  %u-bit  (block=%u)\n",
                   count, wf->wFormatTag, wf->nSamplesPerSec, wf->nChannels, wf->wBitsPerSample, wf->nBlockAlign);
        } else {
            printf("  media type %d: (not WAVEFORMATEX)\n", count);
        }
        FreeMT(mt);
        mt = nullptr;
        ++count;
    }
    types->Release();
    outPin->Release();
    filter->Release();
    if (comInit) CoUninitialize();

    if (count == 0) { printf("FAIL: pin offered no media types -> WASAPI loopback did not open the default render device.\n"); return 2; }
    printf("OK: output pin offers %d media type(s); WASAPI loopback opened the default render endpoint.\n", count);
    return 0;
}
