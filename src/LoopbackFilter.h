// SPDX-License-Identifier: CC-BY-NC-4.0
// Copyright (c) 2026 wentbackward
//
// LoopbackFilter.h - a DirectShow push source filter with one audio output pin.
// The pin pulls "what you hear" from WasapiLoopback and pushes it downstream as
// 16-bit PCM. Registered under CLSID_AudioInputDeviceCategory so it shows up as
// an audio capture device to DirectShow consumers (ffmpeg -f dshow, OBS, ...).
#pragma once

#include <streams.h>          // DirectShow base classes
#include "WasapiLoopback.h"

class LoopbackFilter;

// ----- output pin -----------------------------------------------------------
class LoopbackStream : public CSourceStream {
public:
    LoopbackStream(HRESULT* phr, LoopbackFilter* pFilter);
    ~LoopbackStream();

    // CSourceStream
    HRESULT GetMediaType(CMediaType* pmt) override;
    HRESULT CheckMediaType(const CMediaType* pmt) override;
    HRESULT DecideBufferSize(IMemAllocator* pAlloc, ALLOCATOR_PROPERTIES* pProps) override;
    HRESULT FillBuffer(IMediaSample* pSample) override;

    HRESULT OnThreadCreate()  override;
    HRESULT OnThreadDestroy() override;

private:
    HRESULT EnsureCaptureStarted();   // lazily opens the WASAPI loopback stream

    WasapiLoopback  mCap;
    bool            mComInited   = false;
    REFERENCE_TIME  mSampleTime  = 0;     // running media timeline (100 ns units)
    CCritSec        mLock;
};

// ----- filter ---------------------------------------------------------------
class LoopbackFilter : public CSource {
public:
    static CUnknown* WINAPI CreateInstance(LPUNKNOWN pUnk, HRESULT* phr);

private:
    LoopbackFilter(LPUNKNOWN pUnk, HRESULT* phr);
};
