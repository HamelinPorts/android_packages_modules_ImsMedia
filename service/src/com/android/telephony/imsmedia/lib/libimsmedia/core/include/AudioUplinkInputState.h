/**
 * Copyright (C) 2026 HamelinPorts
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/* Non-real-time input-state sampling. Never called from the capture/encoder path. */
#pragma once
#include <AudioUplinkMeter.h>
#include <media/AudioSystem.h>
#include <array>

inline void SampleAudioUplinkInputState(AudioUplinkMeter& meter,
        uint64_t now = AudioUplinkMeter::nowMs()) {
    if (!meter.claimInputSample(now)) return;
    uint64_t identity = meter.inputIdentity();
    int port = int32_t(identity);
    if (port <= 0) {
        meter.inputState(identity, 0, 2);
        return;
    }
    bool mute = false;
    int muteEnum = android::AudioSystem::isMicrophoneMuted(&mute) == 0 ? int(mute) : 2;
    // Fixed capacity: excess ports or policy failures report UNKNOWN; never allocate/retry.
    std::array<audio_port_v7, 16> ports{};
    static_assert(sizeof(ports) <= 256 * 1024, "bounded RTCP timer stack usage");
    unsigned count = ports.size(), generation = 0;
    int deviceEnum = 0;
    if (android::AudioSystem::listAudioPorts(AUDIO_PORT_ROLE_SOURCE, AUDIO_PORT_TYPE_DEVICE,
            &count, ports.data(), &generation) == 0 && count <= ports.size()) {
        for (unsigned i = 0; i < count; ++i) {
            if (ports[i].id != port) continue;
            audio_devices_t type = ports[i].ext.device.type;
            deviceEnum = type == AUDIO_DEVICE_IN_BLUETOOTH_SCO_HEADSET ? 2
                    : type == AUDIO_DEVICE_IN_BUILTIN_MIC || type == AUDIO_DEVICE_IN_BACK_MIC ? 1
                    : type == AUDIO_DEVICE_IN_WIRED_HEADSET ? 3
                    : type == AUDIO_DEVICE_IN_USB_DEVICE || type == AUDIO_DEVICE_IN_USB_HEADSET ? 4 : 5;
        }
    }
    // poll() fences this result against the current stream identity after a route restart.
    meter.inputState(identity, deviceEnum, muteEnum);
}
