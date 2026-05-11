// SPDX-License-Identifier: CC-BY-NC-4.0
// Copyright (c) 2026 wentbackward
//
// WasapiLoopback.h - thin wrapper around WASAPI loopback capture of the
// current default render endpoint ("what you hear").
//
// Usage from the streaming thread:
//   WasapiLoopback cap;
//   cap.Start();                          // picks current default render device
//   WAVEFORMATEX* wf = cap.MixFormat();   // float/int PCM, device's native rate
//   ...
//   cap.ReadFrames(dst, maxFrames, &framesWritten);  // never blocks long; pads silence
//   cap.Stop();
//
// The wrapper:
//   * opens the default render endpoint in loopback+shared mode,
//   * keeps a "clock" so callers always get a continuous stream (it manufactures
//     silence when nothing is playing, which WASAPI signals as silent packets or
//     simply by giving you nothing),
//   * notices when the default render device changes and transparently re-opens it.
#pragma once

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <atomic>
#include <mutex>
#include <vector>

class WasapiLoopback {
public:
    WasapiLoopback() = default;
    ~WasapiLoopback();

    WasapiLoopback(const WasapiLoopback&) = delete;
    WasapiLoopback& operator=(const WasapiLoopback&) = delete;

    // Opens the current default render endpoint and starts capture.
    // Must be called from a thread that has CoInitializeEx'd (MTA is fine).
    HRESULT Start();
    void    Stop();

    // The format we are handing back to callers: always 16-bit signed PCM,
    // with the channel count / sample rate of the render device's mix format.
    // Valid only between Start() and Stop(). Caller must NOT free it.
    const WAVEFORMATEX* OutputFormat() const { return mOutFormat; }

    // Fills up to maxFrames frames of interleaved 16-bit PCM into dst.
    // Always writes exactly the number of frames that "should" have elapsed since
    // the previous call (capped at maxFrames), padding with silence as needed, so
    // the produced timeline is continuous. Returns the frame count via outFrames.
    HRESULT ReadFrames(BYTE* dst, UINT32 maxFrames, UINT32* outFrames);

private:
    HRESULT OpenDefaultDevice();
    void    CloseDevice();
    void    PumpDeviceIntoRing();          // drain WASAPI -> mRing
    UINT32  RingCount() const { return (UINT32)(mRing.size() / mBytesPerFrame); }

    // --- COM objects (recreated on device switch) ---
    IMMDeviceEnumerator* mEnum       = nullptr;
    IMMDevice*           mDevice     = nullptr;
    IAudioClient*        mClient     = nullptr;
    IAudioCaptureClient* mCapture    = nullptr;
    WAVEFORMATEX*        mMixFormat  = nullptr;   // device mix format (CoTaskMem)
    bool                 mMixIsFloat = false;
    UINT32               mMixBytesPerFrame = 0;

    // --- format we expose (owned by us) ---
    WAVEFORMATEX         mOutFormatStorage{};
    WAVEFORMATEX*        mOutFormat = nullptr;
    UINT32               mBytesPerFrame = 0;       // of the exposed format
    UINT32               mSampleRate = 0;
    UINT32               mChannels = 0;

    // --- conversion / buffering ---
    std::vector<BYTE>    mRing;                    // already-converted 16-bit PCM
    std::vector<BYTE>    mScratch;                 // raw bytes from WASAPI

    // --- clock: how many output frames we have ever handed out ---
    LONGLONG             mFramesEmitted = 0;
    LARGE_INTEGER        mQpcFreq{};
    LONGLONG             mStartQpc = 0;

    // --- default-device-change detection ---
    struct NotifyClient;                            // defined in .cpp
    NotifyClient*        mNotify = nullptr;
    std::atomic<bool>    mDeviceChanged{false};

    std::mutex           mLock;
    bool                 mRunning = false;
};
