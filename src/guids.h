// SPDX-License-Identifier: CC-BY-NC-4.0
// Copyright (c) 2026 wentbackward
//
// guids.h - CLSID and friendly name for the audio_wentbackward DirectShow
// capture source.
//
// If you fork/rebrand this, generate your OWN GUID (e.g. with uuidgen) so it
// never collides with anything else on the machine.
//
// NOTE: exactly one .cpp (dll.cpp) includes <initguid.h> before this header so
// the GUID gets allocated there; every other TU sees it as an extern.
#pragma once

#include <guiddef.h>

// {51E28485-8C52-4A3D-878C-4A5A4198B9F1}
DEFINE_GUID(CLSID_AudioWentBackwardSource,
    0x51e28485, 0x8c52, 0x4a3d, 0x87, 0x8c, 0x4a, 0x5a, 0x41, 0x98, 0xb9, 0xf1);

#define AUDIO_WENTBACKWARD_NAME      L"Audio Wentbackward"
#define AUDIO_WENTBACKWARD_NAME_A     "Audio Wentbackward"
