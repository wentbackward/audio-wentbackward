// SPDX-License-Identifier: CC-BY-NC-4.0
// Copyright (c) 2026 wentbackward

#include "LoopbackFilter.h"
#include "guids.h"

#include <mmreg.h>
#include <algorithm>

#pragma comment(lib, "ole32.lib")

namespace {

// NOTE: UNITS (== 10,000,000, the number of 100 ns ticks per second) comes from
// the DirectShow base classes' <reftime.h>; don't redefine it here.

// Used only if WASAPI can't be opened at connection time, so the graph can
// still be built; OnThreadCreate() retries the real device afterwards.
const WAVEFORMATEX& FallbackFormat() {
    static const WAVEFORMATEX wf = {
        WAVE_FORMAT_PCM, /*nChannels*/ 2, /*nSamplesPerSec*/ 48000,
        /*nAvgBytesPerSec*/ 48000 * 4, /*nBlockAlign*/ 4, /*wBitsPerSample*/ 16, /*cbSize*/ 0
    };
    return wf;
}

void FillPcmMediaType(CMediaType* pmt, const WAVEFORMATEX& wf) {
    auto* p = reinterpret_cast<WAVEFORMATEX*>(pmt->AllocFormatBuffer(sizeof(WAVEFORMATEX)));
    *p = wf;
    p->cbSize = 0;
    pmt->SetType(&MEDIATYPE_Audio);
    pmt->SetFormatType(&FORMAT_WaveFormatEx);
    pmt->SetSubtype(&MEDIASUBTYPE_PCM);
    pmt->SetTemporalCompression(FALSE);
    pmt->SetSampleSize(wf.nBlockAlign);
}

} // namespace

// ===========================================================================
// LoopbackFilter
// ===========================================================================
LoopbackFilter::LoopbackFilter(LPUNKNOWN pUnk, HRESULT* phr)
    : CSource(NAME("Audio Wentbackward Source"), pUnk, CLSID_AudioWentBackwardSource) {
    // The pin adds itself to the filter in its constructor; the filter owns it.
    new LoopbackStream(phr, this);
}

CUnknown* WINAPI LoopbackFilter::CreateInstance(LPUNKNOWN pUnk, HRESULT* phr) {
    auto* p = new LoopbackFilter(pUnk, phr);
    if (!p && phr) *phr = E_OUTOFMEMORY;
    return p;
}

// ===========================================================================
// LoopbackStream
// ===========================================================================
LoopbackStream::LoopbackStream(HRESULT* phr, LoopbackFilter* pFilter)
    : CSourceStream(NAME("Audio Wentbackward Stream"), phr, pFilter, L"Capture") {}

LoopbackStream::~LoopbackStream() = default;

HRESULT LoopbackStream::EnsureCaptureStarted() {
    if (mCap.OutputFormat()) return S_OK;
    return mCap.Start();
}

// What we tell downstream. Prefer the real device's layout; fall back to a sane
// default if WASAPI isn't available yet so the graph can still connect.
static WAVEFORMATEX CurrentFormatOf(WasapiLoopback& cap) {
    if (const WAVEFORMATEX* wf = cap.OutputFormat()) return *wf;
    return FallbackFormat();
}

HRESULT LoopbackStream::GetMediaType(CMediaType* pmt) {
    CheckPointer(pmt, E_POINTER);
    CAutoLock lock(&mLock);
    EnsureCaptureStarted();                       // best-effort
    FillPcmMediaType(pmt, CurrentFormatOf(mCap));
    return S_OK;
}

HRESULT LoopbackStream::CheckMediaType(const CMediaType* pmt) {
    CheckPointer(pmt, E_POINTER);
    CAutoLock lock(&mLock);

    if (*pmt->Type() != MEDIATYPE_Audio)           return E_INVALIDARG;
    if (*pmt->FormatType() != FORMAT_WaveFormatEx) return E_INVALIDARG;
    if (*pmt->Subtype() != MEDIASUBTYPE_PCM)       return E_INVALIDARG;

    const auto* req = reinterpret_cast<const WAVEFORMATEX*>(pmt->Format());
    if (!req || req->wFormatTag != WAVE_FORMAT_PCM || req->wBitsPerSample != 16)
        return E_INVALIDARG;

    EnsureCaptureStarted();
    const WAVEFORMATEX cur = CurrentFormatOf(mCap);
    if (req->nChannels != cur.nChannels || req->nSamplesPerSec != cur.nSamplesPerSec)
        return E_INVALIDARG;
    return S_OK;
}

HRESULT LoopbackStream::DecideBufferSize(IMemAllocator* pAlloc, ALLOCATOR_PROPERTIES* pProps) {
    CheckPointer(pAlloc, E_POINTER);
    CheckPointer(pProps, E_POINTER);
    CAutoLock lock(&mLock);

    const WAVEFORMATEX cur = CurrentFormatOf(mCap);
    const long oneHundredMs = static_cast<long>((cur.nAvgBytesPerSec / 10u) & ~3u);
    // Parenthesised to dodge the windows.h min/max macros pulled in by <streams.h>.
    pProps->cBuffers = (std::max)(pProps->cBuffers, 4L);
    pProps->cbBuffer = (std::max)(pProps->cbBuffer, oneHundredMs);

    ALLOCATOR_PROPERTIES actual{};
    HRESULT hr = pAlloc->SetProperties(pProps, &actual);
    if (FAILED(hr)) return hr;
    if (actual.cbBuffer < pProps->cbBuffer || actual.cBuffers < pProps->cBuffers)
        return E_FAIL;
    return S_OK;
}

HRESULT LoopbackStream::OnThreadCreate() {
    // All WASAPI calls happen on this streaming thread; give it an MTA.
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    mComInited = SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE;

    CAutoLock lock(&mLock);
    mSampleTime = 0;
    EnsureCaptureStarted();          // if this fails we still run, emitting silence
    return S_OK;
}

HRESULT LoopbackStream::OnThreadDestroy() {
    {
        CAutoLock lock(&mLock);
        mCap.Stop();
    }
    if (mComInited) { CoUninitialize(); mComInited = false; }
    return S_OK;
}

HRESULT LoopbackStream::FillBuffer(IMediaSample* pSample) {
    CheckPointer(pSample, E_POINTER);
    CAutoLock lock(&mLock);

    // Honour the format we negotiated with downstream (not the live device
    // format, which only matters if you hot-swap to a device with a different
    // mix rate mid-recording — restart capture if you do that).
    const auto* wf = reinterpret_cast<const WAVEFORMATEX*>(m_mt.Format());
    if (!wf || wf->nBlockAlign == 0) return E_FAIL;
    const UINT32 blockAlign = wf->nBlockAlign;
    const UINT32 rate       = wf->nSamplesPerSec ? wf->nSamplesPerSec : 48000;

    BYTE* data = nullptr;
    HRESULT hr = pSample->GetPointer(&data);
    if (FAILED(hr)) return hr;
    const UINT32 maxFrames = static_cast<UINT32>(pSample->GetSize()) / blockAlign;
    if (maxFrames == 0) return E_FAIL;

    UINT32 frames = 0;
    if (FAILED(mCap.ReadFrames(data, maxFrames, &frames)) || frames == 0) {
        // Transient hiccup (device closed, switching, ...) — emit a little silence
        // rather than tearing down the graph.
        frames = std::min<UINT32>(maxFrames, std::max<UINT32>(1, rate / 50));   // ~20 ms
        memset(data, 0, static_cast<size_t>(frames) * blockAlign);
    }

    pSample->SetActualDataLength(static_cast<long>(frames) * blockAlign);

    REFERENCE_TIME start = mSampleTime;
    REFERENCE_TIME stop  = start + (static_cast<REFERENCE_TIME>(frames) * UNITS) / rate;
    mSampleTime = stop;
    pSample->SetTime(&start, &stop);
    pSample->SetSyncPoint(TRUE);
    pSample->SetDiscontinuity(FALSE);
    return S_OK;
}
