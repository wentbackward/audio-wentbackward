# audio_wentbackward

A tiny Windows **virtual audio capture device** that records *whatever is playing
on the current default output device* — the "what you hear" / "stereo mix" idea,
but built specifically so command‑line tools like **ffmpeg** can grab it.

**Why it exists:** it *follows the default output device*. Switch your default
playback device mid‑capture — headphones to speakers, HDMI to USB DAC, whatever —
and the recording just keeps going: the filter watches for the change and
transparently re‑opens the new endpoint. That's the thing other approaches
(sound‑card "Stereo Mix" inputs, a hard‑wired loopback target) tend to break on.

It is **not** a kernel driver. It's a user‑mode DirectShow capture source filter
(a COM DLL, `audio_wentbackward.dll`). Under the hood it uses **WASAPI loopback
capture** on the default render endpoint — the same mechanism Audacity's "Windows
WASAPI" host and OBS's "Desktop Audio" source use — and re‑exposes that as a
DirectShow audio input device named **"Audio Wentbackward"**.

Because it's user‑mode:

* no Windows Driver Kit,
* no test‑signing / `bcdedit`,
* no reboot,
* install/uninstall is just `regsvr32` (or `cmake --install`).

The trade‑off: it shows up to **DirectShow‑aware apps** (ffmpeg `-f dshow`, OBS,
VLC, GraphEdit, …) — **not** in the Windows Sound control panel as a recording
device. For "record the desktop with ffmpeg", that's exactly what you want.

---

## Why this exists (ffmpeg has no WASAPI capture)

FFmpeg on Windows has **no native loopback / WASAPI audio input** — its only
built‑in audio capture device is DirectShow (`-f dshow -i audio="..."`), which
enumerates DirectShow audio *sources*, not the render‑side WASAPI endpoints that
"system audio" actually lives on. So out of the box `ffmpeg` simply cannot
record desktop audio on Windows; you need *something* that presents the system
mix as a DirectShow audio source. That's this filter.

(There are older / hardware‑dependent ways to get the same effect — a sound
card's "Stereo Mix" loopback input, or a full kernel‑mode virtual audio cable
driver. This project deliberately takes the modern, driver‑free WASAPI loopback
path instead.)

---

## Requirements

* **Windows 10 or Windows 11** (x64). It's only been built/tested on 64‑bit; you
  need a **64‑bit ffmpeg** (or other 64‑bit DirectShow app) to see the device,
  since DirectShow can't load a 64‑bit filter into a 32‑bit process.
* To build: Visual Studio 2019 or 2022 with the **Desktop development with C++**
  workload (MSVC + the Windows SDK), **CMake ≥ 3.20** (the one bundled with VS
  is fine), and **git** (used once, to fetch the DirectShow base classes).

---

## Build

```powershell
cd audio-wentbackward

# 1. one-time: grab the DirectShow base classes ("strmbase") source.
#    Microsoft removed the prebuilt lib from the SDK ages ago; this sparse-
#    clones just the baseclasses folder into third_party/baseclasses.
powershell -ExecutionPolicy Bypass -File bootstrap.ps1

# 2. configure + build (x64)
cmake -S . -B build -A x64
cmake --build build --config Release
```

Outputs in `build\Release\`:

* `audio_wentbackward.dll` — the filter.
* `loopback_probe.exe` — a smoke test (see below).

If you already have the DirectShow base classes somewhere (a WDK install, the
`Windows-classic-samples` repo, an old Platform SDK), skip `bootstrap.ps1` and
point CMake at it: `cmake -S . -B build -A x64 -DSTRMBASE_DIR=C:\path\to\baseclasses`.

### Smoke test (no install needed)

`loopback_probe.exe` `LoadLibrary`s the DLL, asks its class factory for the
filter, and enumerates the output pin's media types — which is what opens the
WASAPI loopback stream on the current default output device. A good run:

```powershell
cd build\Release
.\loopback_probe.exe
# OK: filter instance created.
#   pin "Capture" (output)
#   media type 0: PCM tag=1  48000 Hz  2 ch  16-bit  (block=4)
# OK: output pin offers 1 media type(s); WASAPI loopback opened the default render endpoint.
```

(It doesn't exercise the streaming path — for that, install it and use ffmpeg.)

---

## Install / uninstall

The DLL should live somewhere **stable** — COM stores the absolute path you
register, so don't register it straight out of `build\` (a clean/rebuild or
moving the repo would break it). Everything below puts it in
`C:\Program Files\audio_wentbackward\` (alongside a copy of `uninstall.ps1`) and
registers *that* copy.

**If you grabbed a pre-built release zip** (no Visual Studio / CMake needed) —
the zip contains `audio_wentbackward.dll`, `install.ps1`, `uninstall.ps1`.
Extract it, then **open an elevated PowerShell session** (right-click PowerShell →
"Run as Administrator") and run:

```powershell
# from an elevated PowerShell session:
powershell -ExecutionPolicy Bypass -File install.ps1
```

`install.ps1` copies the DLL + `uninstall.ps1` into `%ProgramFiles%\audio_wentbackward\`
and `regsvr32`s it. (It also works from the source tree after a build — it'll find
`build\Release\audio_wentbackward.dll`.)
Override the location with `-Dest <dir>`; point at a specific DLL with `-Dll <path>`.

**If you built from source**, the CMake install does the same thing:

```powershell
# from an ELEVATED prompt (writes to Program Files + HKLM):
cmake --install build --config Release
```

Override the location with `-DCMAKE_INSTALL_PREFIX=...` at configure time.

Either way, **uninstall** with the copy that now lives in the install folder —
again from an **elevated PowerShell session**:

```powershell
# from an elevated PowerShell session:
powershell -ExecutionPolicy Bypass -File "C:\Program Files\audio_wentbackward\uninstall.ps1"
# or by hand:  regsvr32 /u "C:\Program Files\audio_wentbackward\audio_wentbackward.dll"  ; then delete that folder
```

(If you'd previously registered the DLL from some *other* path, unregister
*that* path: `regsvr32 /u "<old-path>\audio_wentbackward.dll"`.)

---

## Use it with ffmpeg

Confirm it registered:

```powershell
ffmpeg -hide_banner -f dshow -list_devices true -i dummy
```

You should see, under *DirectShow audio devices*:

```
"Audio Wentbackward"
```

### Record desktop audio only

```powershell
ffmpeg -f dshow -i audio="Audio Wentbackward" -c:a aac out.m4a
```

### Record screen + desktop audio together

```powershell
ffmpeg -f gdigrab -framerate 30 -i desktop ^
       -f dshow -i audio="Audio Wentbackward" ^
       -c:v libx264 -preset veryfast -pix_fmt yuv420p ^
       -c:a aac -b:a 192k ^
       out.mp4
```

(Swap `gdigrab` for `ddagrab` if you want GPU‑accelerated capture, or add a
webcam/mic as extra inputs and mix as usual.)

### A/V sync (the `-itsoffset` you'll probably need)

The loopback path has some inherent latency — the WASAPI shared‑mode mix buffer,
this filter's own buffering, and ffmpeg's input queues — so when you mux it with
screen capture the audio lands a fraction of a second late and you'll want a
small negative `-itsoffset` on the dshow input, e.g.:

```powershell
ffmpeg ... -itsoffset -0.4 -f dshow -i "audio=Audio Wentbackward" ... ddagrab=0 ...
```

The exact value is system‑ and pipeline‑dependent (buffer sizes, screen‑capture
method, encoder) — measure it once on your setup and reuse it. For reference, on
one machine going from the Realtek "Stereo Mix" loopback input to this WASAPI
loopback dropped the needed offset from about **‑0.75 s to ‑0.4 s** (the WASAPI
engine mix is a shorter path than the codec's analog‑mixer loopback — and it's
lighter on CPU too). To *measure* the offset precisely, this clapper‑board /
flash technique works well: <https://www.youtube.com/watch?v=ucZl6vQ_8Uo>.

### Full recipe: Intel GPU (QSV) screen + system‑audio capture

GPU screen grab via `ddagrab`, scaled to 1920 wide with `vpp_qsv`, encoded with
`h264_qsv`; generous input buffers so the odd hiccup doesn't drop frames/samples;
`aresample=async` to soak up clock drift; and the measured `-itsoffset` to line
up the audio. Set `$ITSOFFSET` to whatever you measured (e.g. `-0.4`):

```powershell
$ITSOFFSET = "-0.4"
ffmpeg -hide_banner -y -loglevel info -init_hw_device d3d11va=d3d -init_hw_device qsv=q@d3d -filter_hw_device d3d -use_wallclock_as_timestamps 1 -thread_queue_size 2048 -rtbufsize 256M -itsoffset $ITSOFFSET -f dshow -i "audio=Audio Wentbackward" -thread_queue_size 2048 -filter_complex ddagrab=0:framerate=30,hwmap=derive_device=qsv,format=qsv,vpp_qsv=w=1920:h=-1[v] -map [v] -map 0:a -c:v h264_qsv -global_quality 20 -preset 7 -c:a aac -b:a 128k -af aresample=async=1000:min_hard_comp=0.100:first_pts=0 -fps_mode cfr -copyts -start_at_zero recording.mkv
```

What the less‑obvious bits do:

* `-init_hw_device d3d11va=d3d` + `qsv=q@d3d` + `-filter_hw_device d3d` — set up a
  D3D11 device and a QSV device derived from it, so `ddagrab`'s frames stay on the
  GPU all the way into `vpp_qsv`/`h264_qsv` (no GPU↔CPU round trips).
* `ddagrab=0:framerate=30,hwmap=derive_device=qsv,format=qsv,vpp_qsv=w=1920:h=-1` —
  grab monitor 0 at 30 fps on the GPU, hand the surface to QSV, scale to 1920 wide
  (height auto, keeping aspect, `-1` rounds to even).
* `-thread_queue_size 2048` (on **each** input) + `-rtbufsize 256M` — bigger
  capture queues so a momentary stall doesn't cause dropped frames or audio gaps.
* `-itsoffset $ITSOFFSET` before the dshow input — shifts the audio earlier to
  compensate for loopback latency (see the section above).
* `-af aresample=async=1000:min_hard_comp=0.100:first_pts=0` — lets the resampler
  stretch/squeeze audio (up to ~1000 samples/sec correction) to track the video
  clock if they drift, instead of letting sync slowly slide.
* `-use_wallclock_as_timestamps 1` ... `-fps_mode cfr -copyts -start_at_zero` —
  stamp inputs off the wall clock, then emit constant‑frame‑rate video with a
  clean zero‑based timeline in the output.
* `.mkv` container — tolerant of the slightly irregular timing of live capture;
  remux to `.mp4` afterward if you need that (`ffmpeg -i recording.mkv -c copy out.mp4`).

### Stuttering / "pulsing" audio under heavy load (games, alt-tab, etc.)

Two different things can cause this:

**1. The capture thread gets starved of CPU** (heavy game/GPU/encoder load). The
filter handles this itself: a dedicated **pump thread** running under **MMCSS**
(the audio-class scheduler) keeps the WASAPI capture buffer drained into a large
in-memory ring, so even long scheduling gaps don't lose audio — when the consumer
catches up, the backlog is delivered with continuous timestamps.

**2. The *consumer* stalls** (the usual one when you alt-tab) — most often
`ddagrab` losing its Desktop-Duplication surface during a fullscreen↔windowed
transition and having to re-acquire it, or the video encoder falling behind on
busy-desktop content; either way the muxer back-pressures and stops draining
audio. The pump thread keeps capturing into the ring regardless, so nothing is
*lost*, but ffmpeg still has to reconcile the backlog when it un-stalls. Fixes,
roughly in order of effectiveness:

* **Run the game in borderless-windowed, not exclusive fullscreen.** This is the
  big one for the alt-tab case: no display mode switch when you tab away → DWM
  stays composited → `ddagrab` never loses its surface → no stall.
* **`-max_interleave_delta 0`** — tell the muxer to write audio as it arrives
  instead of buffering it waiting for video, so a video stall can't back audio up.
* **Split audio and video into separate ffmpeg processes** — record the audio
  with one (`-f dshow -i "audio=Audio Wentbackward" audio.m4a`) and the screen
  with another; a video stall then physically can't touch the audio file. *Caveat
  (untested):* this only buys you cross-process alignment if both land on the same
  clock — `-use_wallclock_as_timestamps` gives the audio `av_gettime()` PTS, but
  `ddagrab` is a `-filter_complex` source (not an `-i` input), so you'd need to
  confirm its frame timestamps are on that same clock. See the Design notes.
* **Drop `-use_wallclock_as_timestamps 1`** *if you can* — this filter produces
  clean monotonic timestamps already, and overriding them with "wall clock when
  ffmpeg got the packet" turns any delivery jitter into timestamp jitter that
  `aresample=async` then audibly fights. (But if you need wall-clock PTS to sync
  with external event logs, keystroke capture, etc., keep it and use the options
  above instead.)
* Reduce the video load so the encoder can't fall behind: `framerate=30`→`24`/`20`,
  `vpp_qsv=w=1920`→`w=1280`, or add `-async_depth 4` to `h264_qsv`.
* The filter flags media samples as discontinuous after a WASAPI overrun, a
  device switch, or a ring overflow, so `aresample=async` can resync cleanly.

It also just works in OBS ("Audio Input Capture" → *Audio Wentbackward*), VLC
(`dshow://`), GraphEdit, etc.

---

## How it works (short version)

* `WasapiLoopback` opens the default render endpoint with
  `AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_SHAREMODE_SHARED`. A dedicated **pump
  thread** (MMCSS, audio-class priority) drains the WASAPI capture buffer every
  ~10 ms into an in-memory ring, converting to 16‑bit PCM (device's native rate /
  channel count) on the way — so a slow or stalled consumer never overruns the
  WASAPI buffer; the ring just grows (up to a 5 s cap) and is drained when the
  consumer comes back.
* WASAPI loopback delivers **nothing** while the system is silent, so `ReadFrames`
  keeps a QPC‑based clock and manufactures silence to keep the stream continuous
  (otherwise ffmpeg's audio would freeze the moment nothing's playing).
* It registers an `IMMNotificationClient`; if you change the default playback
  device, the pump thread transparently re‑opens the new one.
* `LoopbackFilter` / `LoopbackStream` is a textbook `CSource` / `CSourceStream`
  push source: one output pin, `MEDIATYPE_Audio` / `MEDIASUBTYPE_PCM`, samples
  time‑stamped off a running frame counter.
* `dll.cpp` registers the filter under `CLSID_AudioInputDeviceCategory` via
  `IFilterMapper2::RegisterFilter`, which is what makes it show up in
  `ffmpeg -f dshow -list_devices`.

## Design notes — what this is (and isn't) for

This exists to **capture AI training data** — desktop audio + screen + input /
event streams that all need to sit on one timeline so they can be replayed and
learned from. It is *not* a studio recorder. The bar is:

> every stream anchored to the same clock (the system clock), and no captured
> data lost — *not* "zero artifacts under any load".

That ordering is deliberate, and it's why this is `ffmpeg -f dshow` + this filter
rather than OBS. OBS records on its own internal monotonic clock and hides
hiccups by running the whole pipeline a fixed amount behind real time — great for
streaming, but then correlating its output back to wall‑clock‑stamped external
logs means reverse‑engineering (drifting) clock offsets. Here, everything gets
`-use_wallclock_as_timestamps` PTS — audio (this filter), `ddagrab` video, your
event log — so it's all on `av_gettime()` with nothing to reconcile afterward.

The cost: because timestamps are stamped at *receive* time, a downstream stall
can't be silently absorbed by "being a bit behind" the way OBS does — it surfaces
as a small timestamp jump, and `aresample=async` reconciling that jump can click.
The filter's pump thread + ring buffer guarantee no audio is ever *lost* during
such a stall (it's all still there, with monotonic timing), so for training data
the occasional reconciliation artifact is acceptable. If you want fewer of them
in a given environment, the levers (in rough order of effect):

* **Run ffmpeg at high process priority** so it competes with a heavy game for
  CPU — the analog of OBS's Advanced → Process Priority setting. PowerShell:
  `Start-Process ffmpeg -ArgumentList ... -Priority High`; cmd: `start "" /high
  ffmpeg ...`. (The *capture* side is already covered — the pump thread is
  MMCSS‑scheduled — so this is about ffmpeg's own threads.)
* **Run the game borderless‑windowed**, so `ddagrab` never loses its
  Desktop‑Duplication surface on alt‑tab (no mode switch → no re‑acquire stall).
* **Loosen `aresample`** — `min_hard_comp=0.1` clicks on any 100 ms wobble; bump
  it (`0.5`, `1.0`) so small drift is corrected smoothly instead.
* **Possibly:** split audio and video into separate ffmpeg processes — that makes
  the audio immune to anything the video pipeline does. *Open question / TODO:*
  it only helps if both ends land on the same clock reference. `-use_wallclock_as_timestamps`
  covers the audio (it's an `-i` input), but `ddagrab` is a `-filter_complex`
  source, not an `-i`, so the video's frame timestamps come from `ddagrab` itself
  — needs verifying that those are on the same `av_gettime()` clock before relying
  on cross‑process alignment. Untested.

## Known limitations / TODO

* The output pin exposes exactly **one** format (the render device's current mix
  layout, as 16-bit PCM) via `IAMStreamConfig`. You can't ask it for a different
  sample rate / channel count — it follows whatever the default endpoint's mix
  format is. (It does report `PIN_CATEGORY_CAPTURE` via `IKsPropertySet`, which
  modern ffmpeg's `dshow` demuxer requires of an audio capture device.)
* If you hot‑swap the default output device to one with a **different mix sample
  rate** mid‑recording, the stream keeps emitting at the originally negotiated
  rate (it will sound sped up / slowed down). Restart the capture after such a
  switch. Same‑rate switches (the common case — almost everything is 48 kHz)
  are seamless.
* If there is **no** playback device at all when the graph starts, you get
  permanent silence even if a device appears later — restart the capture.
* It captures the *default* endpoint only (no per‑process or per‑device
  selection).
* Single output pin, no exclusive‑mode handling — it follows the shared mix.

## Files

```
audio-wentbackward/
  bootstrap.ps1            fetch DirectShow base classes -> third_party/baseclasses
  install.ps1              copy the DLL to Program Files + regsvr32 it (requires elevated session; for release zips or post-build)
  uninstall.ps1            unregister + remove the installed DLL (requires elevated session; also shipped inside the install folder)
  CMakeLists.txt           builds strmbase (static) + audio_wentbackward.dll + loopback_probe.exe; install() copies+registers it
  src/
    guids.h                the filter's CLSID + friendly name  (regenerate the GUID if you fork it!)
    WasapiLoopback.h/.cpp   WASAPI loopback capture of the default render endpoint
    LoopbackFilter.h/.cpp   the DirectShow CSource filter + output pin
    dll.cpp                 COM factory tables, DllMain, (un)registration + category
    loopback.def            DLL exports
  tools/
    loopback_probe.cpp      registration-free smoke test (loads the DLL, opens the loopback stream)
```

(`build/` and `third_party/baseclasses/` are generated — they're in `.gitignore`.)

## License

Copyright © 2026 wentbackward.

Licensed under the **Creative Commons Attribution-NonCommercial 4.0 International**
license (`CC BY-NC-4.0`). You may share and adapt it, with attribution, for
**non‑commercial** purposes. Full text: [`LICENSE`](LICENSE) ·
<https://creativecommons.org/licenses/by-nc/4.0/>

(Heads up: CC discourages using its licenses *for software* — they're written for
creative works, not code, and don't address things like patent grants or linking.
Noted here so future‑you / contributors know it's a deliberate choice.)

The DirectShow base classes that `bootstrap.ps1` downloads into
`third_party/baseclasses/` are Microsoft sample code from
[`microsoft/Windows-classic-samples`](https://github.com/microsoft/Windows-classic-samples)
(MIT license) — they're fetched at build time, not part of this repository, and
keep their own license.
