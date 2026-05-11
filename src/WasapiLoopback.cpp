// SPDX-License-Identifier: CC-BY-NC-4.0
// Copyright (c) 2026 wentbackward

#include "WasapiLoopback.h"

#include <mmreg.h>
#include <math.h>
#include <algorithm>

#pragma comment(lib, "ole32.lib")

namespace {

constexpr REFERENCE_TIME kBufferDurationHns = 2000000;   // 200 ms WASAPI buffer
constexpr int            kPumpSliceMs       = 3;         // how long we nap when ahead of the clock

// KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, declared locally to avoid pulling in <ksmedia.h>.
const GUID kSubtypeIeeeFloat =
    { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };

inline bool IsFloatFormat(const WAVEFORMATEX* wf) {
    if (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return true;
    if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wf);
        return ext->SubFormat == kSubtypeIeeeFloat;
    }
    return false;
}

inline int16_t FloatToS16(float s) {
    if (s >  1.0f) s =  1.0f;
    if (s < -1.0f) s = -1.0f;
    long v = lrintf(s * 32767.0f);
    if (v >  32767) v =  32767;
    if (v < -32768) v = -32768;
    return static_cast<int16_t>(v);
}

} // namespace

// --------------------------------------------------------------------------
// Minimal IMMNotificationClient: flips a flag when the default render device
// changes, so the capture side can re-open it on the next ReadFrames().
// --------------------------------------------------------------------------
struct WasapiLoopback::NotifyClient : public IMMNotificationClient {
    explicit NotifyClient(std::atomic<bool>* flag) : mFlag(flag) {}

    // IUnknown
    ULONG STDMETHODCALLTYPE AddRef()  override { return InterlockedIncrement(&mRef); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = InterlockedDecrement(&mRef);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** ppv) override {
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IMMNotificationClient)) {
            *ppv = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    // IMMNotificationClient
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
        if (flow == eRender && (role == eConsole || role == eMultimedia))
            mFlag->store(true);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR)              override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR)           override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

    LONG               mRef  = 1;
    std::atomic<bool>* mFlag = nullptr;
};

// --------------------------------------------------------------------------

WasapiLoopback::~WasapiLoopback() {
    Stop();
}

HRESULT WasapiLoopback::Start() {
    std::lock_guard<std::mutex> guard(mLock);
    if (mRunning) return S_OK;

    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&mEnum));
    if (FAILED(hr)) return hr;

    mNotify = new NotifyClient(&mDeviceChanged);
    mEnum->RegisterEndpointNotificationCallback(mNotify);   // ok to ignore failure

    hr = OpenDefaultDevice();
    if (FAILED(hr)) { CloseDevice(); return hr; }

    QueryPerformanceFrequency(&mQpcFreq);
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    mStartQpc      = now.QuadPart;
    mFramesEmitted = 0;
    mDeviceChanged.store(false);
    mRunning       = true;
    return S_OK;
}

void WasapiLoopback::Stop() {
    std::lock_guard<std::mutex> guard(mLock);
    if (!mRunning && !mEnum) return;
    CloseDevice();
    if (mEnum) {
        if (mNotify) mEnum->UnregisterEndpointNotificationCallback(mNotify);
        mEnum->Release();
        mEnum = nullptr;
    }
    if (mNotify) { mNotify->Release(); mNotify = nullptr; }
    mRunning = false;
    mOutFormat = nullptr;
}

HRESULT WasapiLoopback::OpenDefaultDevice() {
    if (!mEnum) return E_UNEXPECTED;

    HRESULT hr = mEnum->GetDefaultAudioEndpoint(eRender, eConsole, &mDevice);
    if (FAILED(hr)) return hr;

    hr = mDevice->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                           reinterpret_cast<void**>(&mClient));
    if (FAILED(hr)) return hr;

    hr = mClient->GetMixFormat(&mMixFormat);
    if (FAILED(hr)) return hr;

    mMixIsFloat       = IsFloatFormat(mMixFormat);
    mMixBytesPerFrame = mMixFormat->nBlockAlign;

    hr = mClient->Initialize(AUDCLNT_SHAREMODE_SHARED,
                             AUDCLNT_STREAMFLAGS_LOOPBACK,
                             kBufferDurationHns, 0, mMixFormat, nullptr);
    if (FAILED(hr)) return hr;

    hr = mClient->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&mCapture));
    if (FAILED(hr)) return hr;

    // The format we expose downstream: 16-bit PCM, same rate & channel layout.
    mChannels   = mMixFormat->nChannels;
    mSampleRate = mMixFormat->nSamplesPerSec;
    WAVEFORMATEX& o = mOutFormatStorage;
    o.wFormatTag      = WAVE_FORMAT_PCM;
    o.nChannels       = static_cast<WORD>(mChannels);
    o.nSamplesPerSec  = mSampleRate;
    o.wBitsPerSample  = 16;
    o.nBlockAlign     = static_cast<WORD>(mChannels * 2);
    o.nAvgBytesPerSec = mSampleRate * o.nBlockAlign;
    o.cbSize          = 0;
    mOutFormat     = &mOutFormatStorage;
    mBytesPerFrame = o.nBlockAlign;

    mRing.clear();
    mScratch.clear();

    hr = mClient->Start();
    return hr;
}

void WasapiLoopback::CloseDevice() {
    if (mClient) mClient->Stop();
    if (mCapture) { mCapture->Release(); mCapture = nullptr; }
    if (mClient)  { mClient->Release();  mClient  = nullptr; }
    if (mDevice)  { mDevice->Release();  mDevice  = nullptr; }
    if (mMixFormat) { CoTaskMemFree(mMixFormat); mMixFormat = nullptr; }
}

void WasapiLoopback::PumpDeviceIntoRing() {
    if (!mCapture) return;

    UINT32 packetFrames = 0;
    while (SUCCEEDED(mCapture->GetNextPacketSize(&packetFrames)) && packetFrames > 0) {
        BYTE*  data  = nullptr;
        UINT32 avail = 0;
        DWORD  flags = 0;
        HRESULT hr = mCapture->GetBuffer(&data, &avail, &flags, nullptr, nullptr);
        if (hr == AUDCLNT_S_BUFFER_EMPTY || FAILED(hr) || avail == 0) {
            if (SUCCEEDED(hr)) mCapture->ReleaseBuffer(avail);
            break;
        }

        const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
        const size_t outBytes = static_cast<size_t>(avail) * mBytesPerFrame;
        const size_t base = mRing.size();
        mRing.resize(base + outBytes);
        int16_t* dst = reinterpret_cast<int16_t*>(mRing.data() + base);
        const size_t samples = static_cast<size_t>(avail) * mChannels;

        if (silent || data == nullptr) {
            memset(dst, 0, outBytes);
        } else if (mMixIsFloat && mMixFormat->wBitsPerSample == 32) {
            const float* src = reinterpret_cast<const float*>(data);
            for (size_t i = 0; i < samples; ++i) dst[i] = FloatToS16(src[i]);
        } else if (!mMixIsFloat && mMixFormat->wBitsPerSample == 16) {
            memcpy(dst, data, outBytes);
        } else if (!mMixIsFloat && mMixFormat->wBitsPerSample == 32) {
            const int32_t* src = reinterpret_cast<const int32_t*>(data);
            for (size_t i = 0; i < samples; ++i) dst[i] = static_cast<int16_t>(src[i] >> 16);
        } else {
            // Unusual mix format (e.g. 24-bit) — emit silence rather than noise.
            memset(dst, 0, outBytes);
        }

        mCapture->ReleaseBuffer(avail);
    }
}

HRESULT WasapiLoopback::ReadFrames(BYTE* dst, UINT32 maxFrames, UINT32* outFrames) {
    std::lock_guard<std::mutex> guard(mLock);
    if (outFrames) *outFrames = 0;
    if (!mRunning || maxFrames == 0) return E_FAIL;

    if (mDeviceChanged.exchange(false)) {
        CloseDevice();
        if (FAILED(OpenDefaultDevice())) {
            CloseDevice();   // keep mEnum/mNotify; we'll retry next call, meanwhile emit silence
        }
    }

    // How many output frames the timeline says we owe the caller by now.
    auto framesDue = [&]() -> LONGLONG {
        LARGE_INTEGER now; QueryPerformanceCounter(&now);
        LONGLONG elapsed = ((now.QuadPart - mStartQpc) * (LONGLONG)mSampleRate) / mQpcFreq.QuadPart;
        return elapsed - mFramesEmitted;
    };

    LONGLONG want = framesDue();
    const LONGLONG minChunk = mSampleRate / 100;          // ~10 ms
    while (want < minChunk && want < (LONGLONG)maxFrames) {
        Sleep(kPumpSliceMs);
        want = framesDue();
    }
    if (want > (LONGLONG)maxFrames) want = maxFrames;
    if (want <= 0) want = 1;

    PumpDeviceIntoRing();

    const UINT32 wantFrames = static_cast<UINT32>(want);
    const size_t wantBytes  = static_cast<size_t>(wantFrames) * mBytesPerFrame;
    const size_t haveBytes  = mClient ? std::min<size_t>(mRing.size(), wantBytes) : 0;

    if (haveBytes) memcpy(dst, mRing.data(), haveBytes);
    if (haveBytes < wantBytes) memset(dst + haveBytes, 0, wantBytes - haveBytes);

    if (haveBytes) mRing.erase(mRing.begin(), mRing.begin() + haveBytes);

    // If we are hopelessly behind (>1 s of unconsumed audio), drop the oldest
    // so we don't lag forever; keep ~200 ms of headroom.
    const size_t cap = static_cast<size_t>(mSampleRate) * mBytesPerFrame;       // 1 s
    if (mRing.size() > cap) {
        const size_t keep = (mSampleRate / 5) * mBytesPerFrame;                 // 200 ms
        mRing.erase(mRing.begin(), mRing.end() - keep);
    }

    mFramesEmitted += wantFrames;
    if (outFrames) *outFrames = wantFrames;
    return S_OK;
}
