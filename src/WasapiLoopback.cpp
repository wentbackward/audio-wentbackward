// SPDX-License-Identifier: CC-BY-NC-4.0
// Copyright (c) 2026 wentbackward

#include "WasapiLoopback.h"

#include <mmreg.h>
#include <avrt.h>            // AvSetMmThreadCharacteristics (MMCSS) for the pump thread
#include <math.h>
#include <algorithm>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "avrt.lib")

namespace {

// 1 s WASAPI capture buffer. A dedicated pump thread (see PumpLoop) drains it
// every ~10 ms under MMCSS priority, so this is enormous headroom — it only
// matters if the *pump thread itself* gets starved, which MMCSS makes unlikely.
constexpr REFERENCE_TIME kBufferDurationHns = 10000000;

constexpr int    kPumpIntervalMs = 10;       // how often the pump thread drains WASAPI
constexpr int    kPumpSliceMs    = 3;        // how long ReadFrames naps when ahead of the clock
constexpr UINT32 kRingCapSeconds = 5;        // drop oldest if the consumer falls this far behind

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
// changes, so the pump thread re-opens it on its next tick.
// --------------------------------------------------------------------------
struct WasapiLoopback::NotifyClient : public IMMNotificationClient {
    explicit NotifyClient(std::atomic<bool>* flag) : mFlag(flag) {}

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
    mDiscontinuity = false;
    mRunning       = true;

    mPumpRun.store(true);
    mPumpThread = std::thread(&WasapiLoopback::PumpLoop, this);
    return S_OK;
}

void WasapiLoopback::Stop() {
    // Stop and join the pump thread WITHOUT holding mLock — it needs mLock to run.
    mPumpRun.store(false);
    if (mPumpThread.joinable()) mPumpThread.join();

    std::lock_guard<std::mutex> guard(mLock);
    if (!mRunning && !mEnum) return;
    CloseDevice();
    if (mEnum) {
        if (mNotify) mEnum->UnregisterEndpointNotificationCallback(mNotify);
        mEnum->Release();
        mEnum = nullptr;
    }
    if (mNotify) { mNotify->Release(); mNotify = nullptr; }
    mRunning   = false;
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
    mMixIsFloat = IsFloatFormat(mMixFormat);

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

    return mClient->Start();
}

void WasapiLoopback::CloseDevice() {
    if (mClient) mClient->Stop();
    if (mCapture) { mCapture->Release(); mCapture = nullptr; }
    if (mClient)  { mClient->Release();  mClient  = nullptr; }
    if (mDevice)  { mDevice->Release();  mDevice  = nullptr; }
    if (mMixFormat) { CoTaskMemFree(mMixFormat); mMixFormat = nullptr; }
}

// Drain everything WASAPI has for us into mRing. Caller holds mLock.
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

        if (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY)
            mDiscontinuity = true;                       // we got starved -> lost some audio

        const bool   silent   = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
        const size_t outBytes = static_cast<size_t>(avail) * mBytesPerFrame;
        const size_t base     = mRing.size();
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
            // Unusual mix format (e.g. 24-bit packed) — emit silence rather than noise.
            memset(dst, 0, outBytes);
        }

        mCapture->ReleaseBuffer(avail);
    }
}

// Dedicated capture thread: keep WASAPI drained into mRing no matter how slowly
// (or quickly) the consumer is calling ReadFrames, and handle device switches.
void WasapiLoopback::PumpLoop() {
    HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool comInit = SUCCEEDED(hrCo) || hrCo == RPC_E_CHANGED_MODE;

    DWORD  mmTask = 0;
    HANDLE mmcss  = AvSetMmThreadCharacteristicsW(L"Capture", &mmTask);   // NULL on failure -> normal priority

    while (mPumpRun.load()) {
        {
            std::lock_guard<std::mutex> guard(mLock);

            if (mDeviceChanged.exchange(false)) {
                CloseDevice();
                mRing.clear();                                    // discard the old device's tail
                if (FAILED(OpenDefaultDevice())) CloseDevice();   // retry next tick, meanwhile silence
                mDiscontinuity = true;                            // switching the source is a discontinuity
            }

            PumpDeviceIntoRing();

            // Last resort: if the consumer is hopelessly behind, drop the oldest
            // audio so the ring (and our memory use) can't grow without bound.
            if (mBytesPerFrame) {
                const size_t cap = static_cast<size_t>(mSampleRate) * kRingCapSeconds * mBytesPerFrame;
                if (mRing.size() > cap) {
                    const size_t keep = (mSampleRate / 5) * mBytesPerFrame;      // keep ~200 ms
                    mRing.erase(mRing.begin(), mRing.end() - keep);
                    mDiscontinuity = true;
                }
            }
        }
        Sleep(kPumpIntervalMs);
    }

    if (mmcss)   AvRevertMmThreadCharacteristics(mmcss);
    if (comInit) CoUninitialize();
}

HRESULT WasapiLoopback::ReadFrames(BYTE* dst, UINT32 maxFrames, UINT32* outFrames) {
    if (outFrames) *outFrames = 0;
    if (!mRunning || maxFrames == 0) return E_FAIL;

    // How many output frames the timeline says we owe the caller by now. (mStartQpc /
    // mSampleRate / mFramesEmitted are only touched by this — the streaming — thread,
    // bar a benign rate update on a device switch, so no lock needed for the maths.)
    auto framesDue = [&]() -> LONGLONG {
        LARGE_INTEGER now; QueryPerformanceCounter(&now);
        const LONGLONG elapsed = ((now.QuadPart - mStartQpc) * static_cast<LONGLONG>(mSampleRate)) / mQpcFreq.QuadPart;
        return elapsed - mFramesEmitted;
    };

    LONGLONG want = framesDue();
    const LONGLONG minChunk = mSampleRate / 100;          // ~10 ms — don't return tiny chunks / spin
    while (want < minChunk && want < static_cast<LONGLONG>(maxFrames)) {
        Sleep(kPumpSliceMs);                              // not holding mLock here, so the pump keeps running
        want = framesDue();
    }
    if (want > static_cast<LONGLONG>(maxFrames)) want = maxFrames;
    if (want <= 0) want = 1;

    const UINT32 wantFrames = static_cast<UINT32>(want);
    const size_t wantBytes  = static_cast<size_t>(wantFrames) * mBytesPerFrame;

    {
        std::lock_guard<std::mutex> guard(mLock);
        const size_t haveBytes = std::min<size_t>(mRing.size(), wantBytes);
        if (haveBytes)            memcpy(dst, mRing.data(), haveBytes);
        if (haveBytes < wantBytes) memset(dst + haveBytes, 0, wantBytes - haveBytes);
        if (haveBytes)            mRing.erase(mRing.begin(), mRing.begin() + haveBytes);
    }

    mFramesEmitted += wantFrames;
    if (outFrames) *outFrames = wantFrames;
    return S_OK;
}

void WasapiLoopback::ResetClock() {
    std::lock_guard<std::mutex> guard(mLock);
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    mStartQpc      = now.QuadPart;
    mFramesEmitted = 0;
    mRing.clear();
    mDiscontinuity = false;
}

bool WasapiLoopback::TakeDiscontinuity() {
    std::lock_guard<std::mutex> guard(mLock);
    const bool d = mDiscontinuity;
    mDiscontinuity = false;
    return d;
}
