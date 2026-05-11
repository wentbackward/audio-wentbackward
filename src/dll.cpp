// SPDX-License-Identifier: CC-BY-NC-4.0
// Copyright (c) 2026 wentbackward
//
// dll.cpp - DirectShow filter DLL plumbing: factory tables, DllMain, and
// (un)registration that also lists the filter under the audio capture category
// so `ffmpeg -f dshow -list_devices true -i dummy` shows it.
#include <streams.h>
#include "LoopbackFilter.h"    // pulls in <mmdeviceapi.h>/<audioclient.h>/<uuids.h> (extern GUIDs)

// <initguid.h> must come AFTER every other GUID-declaring header, and right
// before our own GUID header, so ONLY CLSID_AudioWentBackwardSource is *defined*
// in this translation unit (everything else stays linked from strmiids/uuid).
#include <initguid.h>
#include "guids.h"

// ---- setup data: one source filter, one output pin ------------------------
const AMOVIESETUP_MEDIATYPE sudPinTypes =
    { &MEDIATYPE_Audio, &MEDIASUBTYPE_PCM };

const AMOVIESETUP_PIN sudOutputPin =
{
    const_cast<LPWSTR>(L"Capture"),  // pin name
    FALSE,                           // bRendered
    TRUE,                            // bOutput
    FALSE,                           // bZero  (at least one instance)
    FALSE,                           // bMany
    &CLSID_NULL,                     // connects-to filter
    nullptr,                         // connects-to pin
    1,                               // media type count
    &sudPinTypes
};

const AMOVIESETUP_FILTER sudFilter =
{
    &CLSID_AudioWentBackwardSource,
    AUDIO_WENTBACKWARD_NAME,
    MERIT_DO_NOT_USE,                // don't let intelligent-connect auto-pick us
    1,
    &sudOutputPin
};

// ---- COM factory table ----------------------------------------------------
CFactoryTemplate g_Templates[] =
{
    {
        AUDIO_WENTBACKWARD_NAME,
        &CLSID_AudioWentBackwardSource,
        LoopbackFilter::CreateInstance,
        nullptr,
        &sudFilter
    }
};
int g_cTemplates = sizeof(g_Templates) / sizeof(g_Templates[0]);

// ---- registration ---------------------------------------------------------
namespace {

REGFILTER2 BuildRegFilter2(REGFILTERPINS* pin, REGPINTYPES* types) {
    types->clsMajorType = &MEDIATYPE_Audio;
    types->clsMinorType = &MEDIASUBTYPE_PCM;

    pin->strName            = const_cast<LPWSTR>(L"Capture");
    pin->bRendered          = FALSE;
    pin->bOutput            = TRUE;
    pin->bZero              = FALSE;
    pin->bMany              = FALSE;
    pin->clsConnectsToFilter = &CLSID_NULL;
    pin->strConnectsToPin    = nullptr;
    pin->nMediaTypes         = 1;
    pin->lpMediaType         = types;

    REGFILTER2 rf{};
    rf.dwVersion = 1;
    rf.dwMerit   = MERIT_DO_NOT_USE;
    rf.cPins     = 1;
    rf.rgPins    = pin;
    return rf;
}

} // namespace

STDAPI DllRegisterServer() {
    HRESULT hr = AMovieDllRegisterServer2(TRUE);
    if (FAILED(hr)) return hr;

    IFilterMapper2* mapper = nullptr;
    hr = CoCreateInstance(CLSID_FilterMapper2, nullptr, CLSCTX_INPROC_SERVER,
                          IID_IFilterMapper2, reinterpret_cast<void**>(&mapper));
    if (FAILED(hr)) return hr;

    REGFILTERPINS pin{};
    REGPINTYPES   types{};
    REGFILTER2    rf = BuildRegFilter2(&pin, &types);
    hr = mapper->RegisterFilter(CLSID_AudioWentBackwardSource, AUDIO_WENTBACKWARD_NAME,
                                nullptr, &CLSID_AudioInputDeviceCategory, nullptr, &rf);
    mapper->Release();
    return hr;
}

STDAPI DllUnregisterServer() {
    IFilterMapper2* mapper = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FilterMapper2, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_IFilterMapper2, reinterpret_cast<void**>(&mapper)))) {
        mapper->UnregisterFilter(&CLSID_AudioInputDeviceCategory, nullptr, CLSID_AudioWentBackwardSource);
        mapper->Release();
    }
    return AMovieDllRegisterServer2(FALSE);
}

// ---- DllMain --------------------------------------------------------------
extern "C" BOOL WINAPI DllEntryPoint(HINSTANCE, ULONG, LPVOID);

extern "C" BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID reserved) {
    return DllEntryPoint(hInst, reason, reserved);
}
