// SPDX-License-Identifier: CC-BY-NC-4.0
// Copyright (c) 2026 wentbackward
//
// WasapiLoopback.h - thin wrapper around WASAPI loopback capture of the
// current default render endpoint ("what you hear").
//
// Usage from the streaming thread:
//   WasapiLoopback cap;
//   cap.Start();                          // picks current default render device
//   const WAVEFORMATEX* wf = cap.OutputFormat();   // 16-bit PCM, device's native rate/channels
//   ...
//   cap.ReadFrames(dst, maxFrames, &framesWritten);  // never blocks long; pads silence
//   cap.Stop();
//
// Internals:
//   * opens the default render endpoint in loopback + shared mode;
//   * a dedicated "pump" thread (MMCSS, audio-class priority) continuously drains
//     the WASAPI capture buffer into an in-memory ring, so even if the consumer
//     stalls for a long time we don't overrun the WASAPI buffer and lose audio —
//     the ring just grows (up to a generous cap) and is drained when the consumer
//     comes back;
//   * ReadFrames keeps a QPC clock so the consumer always gets a continuous
//     stream (it synthesises silence while nothing is playing — WASAPI loopback
//     delivers nothing when the engine is idle);
//   * an IMMNotificationClient notices default-render-device changes and the pump
//     thread transparently re-opens the new endpoint.
#pragma once

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

class WasapiLoopback {
public:
    WasapiLoopback() = default;
    ~WasapiLoopback();

    WasapiLoopback(const WasapiLoopback&) = delete;
    WasapiLoopback& operator=(const WasapiLoopback&) = delete;

    // Opens the current default render endpoint, starts capture, and launches the
    // pump thread. Idempotent. Call from a thread that has CoInitializeEx'd.
    HRESULT Start();
    void    Stop();

    // Restart the output clock at "now" and drop any audio captured before this
    // point. Call when streaming actually begins (Start() may have run earlier,
    // e.g. during media-type negotiation), so the timeline starts at zero cleanly.
    void    ResetClock();

    // The format we hand back to callers: always 16-bit signed PCM, with the
    // channel count / sample rate of the render device's mix format. Valid only
    // between Start() and Stop(). Caller must NOT free it.
    const WAVEFORMATEX* OutputFormat() const { return mOutFormat; }

    // Fills up to maxFrames frames of interleaved 16-bit PCM into dst. Always
    // writes exactly the number of frames that "should" have elapsed since the
    // previous call (capped at maxFrames), padding with silence as needed, so the
    // produced timeline is continuous. Returns the frame count via outFrames.
    HRESULT ReadFrames(BYTE* dst, UINT32 maxFrames, UINT32* outFrames);

    // Returns (and clears) whether the audio source was disrupted since the last
    // call — a WASAPI capture-buffer overrun, a default-device switch, or the ring
    // backlog being capped. Callers can flag the next media sample as a
    // discontinuity so the consumer resyncs cleanly instead of fighting it.
    bool    TakeDiscontinuity();

private:
    HRESULT OpenDefaultDevice();           // (re)opens mDevice/mClient/mCapture; clears mRing
    void    CloseDevice();
    void    PumpDeviceIntoRing();          // drain WASAPI -> mRing (called under mLock)
    void    PumpLoop();                    // the dedicated capture thread

    // --- COM objects (recreated on device switch) ---
    IMMDeviceEnumerator* mEnum       = nullptr;
    IMMDevice*           mDevice     = nullptr;
    IAudioClient*        mClient     = nullptr;
    IAudioCaptureClient* mCapture    = nullptr;
    WAVEFORMATEX*        mMixFormat  = nullptr;   // device mix format (CoTaskMem)
    bool                 mMixIsFloat = false;

    // --- format we expose (owned by us) ---
    WAVEFORMATEX         mOutFormatStorage{};
    WAVEFORMATEX*        mOutFormat = nullptr;
    UINT32               mBytesPerFrame = 0;       // of the exposed format
    UINT32               mSampleRate = 0;
    UINT32               mChannels = 0;

    // --- conversion / buffering (guarded by mLock) ---
    std::vector<BYTE>    mRing;                    // already-converted 16-bit PCM, FIFO
    bool                 mDiscontinuity = false;

    // --- output clock (touched only by ReadFrames, i.e. the streaming thread) ---
    LONGLONG             mFramesEmitted = 0;
    LARGE_INTEGER        mQpcFreq{};
    LONGLONG             mStartQpc = 0;

    // --- default-device-change detection ---
    struct NotifyClient;                            // defined in .cpp
    NotifyClient*        mNotify = nullptr;
    std::atomic<bool>    mDeviceChanged{false};

    // --- pump thread ---
    std::thread          mPumpThread;
    std::atomic<bool>    mPumpRun{false};

    std::mutex           mLock;
    bool                 mRunning = false;
};
