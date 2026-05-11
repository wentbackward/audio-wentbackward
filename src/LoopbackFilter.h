// SPDX-License-Identifier: CC-BY-NC-4.0
// Copyright (c) 2026 wentbackward
//
// LoopbackFilter.h - a DirectShow push source filter with one audio output pin.
// The pin pulls "what you hear" from WasapiLoopback and pushes it downstream as
// 16-bit PCM. Registered under CLSID_AudioInputDeviceCategory so it shows up as
// an audio capture device to DirectShow consumers (ffmpeg -f dshow, OBS, ...).
//
// The output pin also implements IKsPropertySet (advertising PIN_CATEGORY_CAPTURE)
// and IAMStreamConfig (one fixed format) — modern ffmpeg's dshow demuxer requires
// a capture-category pin and pokes IAMStreamConfig, so without these it reports
// "Could not find output pin from audio only capture device".
#pragma once

#include <streams.h>          // DirectShow base classes (also pulls strmif.h: IAMStreamConfig, IKsPropertySet)
#include "WasapiLoopback.h"

class LoopbackFilter;

// ----- output pin -----------------------------------------------------------
class LoopbackStream : public CSourceStream, public IAMStreamConfig, public IKsPropertySet {
public:
    LoopbackStream(HRESULT* phr, LoopbackFilter* pFilter);
    ~LoopbackStream();

    DECLARE_IUNKNOWN
    STDMETHODIMP NonDelegatingQueryInterface(REFIID riid, void** ppv) override;

    // CSourceStream
    HRESULT GetMediaType(CMediaType* pmt) override;
    HRESULT CheckMediaType(const CMediaType* pmt) override;
    HRESULT DecideBufferSize(IMemAllocator* pAlloc, ALLOCATOR_PROPERTIES* pProps) override;
    HRESULT FillBuffer(IMediaSample* pSample) override;

    HRESULT OnThreadCreate()  override;
    HRESULT OnThreadDestroy() override;

    // IAMStreamConfig — we expose exactly one format (the render device's mix as
    // 16-bit PCM); enumerating/setting it is mostly a formality for consumers.
    STDMETHODIMP SetFormat(AM_MEDIA_TYPE* pmt) override;
    STDMETHODIMP GetFormat(AM_MEDIA_TYPE** ppmt) override;
    STDMETHODIMP GetNumberOfCapabilities(int* piCount, int* piSize) override;
    STDMETHODIMP GetStreamCaps(int iIndex, AM_MEDIA_TYPE** ppmt, BYTE* pSCC) override;

    // IKsPropertySet — just enough to answer "what pin category am I?" -> CAPTURE.
    STDMETHODIMP Set(REFGUID guidPropSet, DWORD dwPropID, LPVOID pInstanceData, DWORD cbInstanceData,
                     LPVOID pPropData, DWORD cbPropData) override;
    STDMETHODIMP Get(REFGUID guidPropSet, DWORD dwPropID, LPVOID pInstanceData, DWORD cbInstanceData,
                     LPVOID pPropData, DWORD cbPropData, DWORD* pcbReturned) override;
    STDMETHODIMP QuerySupported(REFGUID guidPropSet, DWORD dwPropID, DWORD* pTypeSupport) override;

private:
    HRESULT EnsureCaptureStarted();   // lazily opens the WASAPI loopback stream

    WasapiLoopback  mCap;
    bool            mComInited   = false;
    HANDLE          mMmcssHandle = nullptr;   // AvSetMmThreadCharacteristics handle (MMCSS)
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
