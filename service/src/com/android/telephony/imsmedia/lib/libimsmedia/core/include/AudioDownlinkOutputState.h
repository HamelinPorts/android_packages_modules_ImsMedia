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

/* Policy lookup on the policy worker. Raw port IDs and addresses never leave memory. */
#pragma once
#include <AudioPolicySampler.h>
#include <media/AudioSystem.h>
#include <array>
#include <atomic>
#include <memory>

inline int ClassifyAudioDownlinkDevice(int port) {
    if (port <= 0) return 0;
    std::array<audio_port_v7, 16> ports{};
    unsigned count = ports.size(), generation = 0;
    if (android::AudioSystem::listAudioPorts(AUDIO_PORT_ROLE_SINK, AUDIO_PORT_TYPE_DEVICE,
            &count, ports.data(), &generation) != 0 || count > ports.size()) return 0;
    for (unsigned i = 0; i < count; ++i) {
        if (ports[i].id != port) continue;
        audio_devices_t type = ports[i].ext.device.type;
        return audio_is_bluetooth_out_sco_device(type) ? 2
                : type == AUDIO_DEVICE_OUT_EARPIECE || type == AUDIO_DEVICE_OUT_SPEAKER ? 1
                : type == AUDIO_DEVICE_OUT_WIRED_HEADSET || type == AUDIO_DEVICE_OUT_WIRED_HEADPHONE ? 3
                : type == AUDIO_DEVICE_OUT_USB_DEVICE || type == AUDIO_DEVICE_OUT_USB_HEADSET ? 4 : 5;
    }
    return 0;
}

/*
 * Device class of the current output port, for the RTCP timer. A port ID names one device
 * port, so its class never changes and one lookup per port is enough. Port and class are
 * packed into one word so a reader never pairs a port with another port's class.
 */
class AudioDownlinkDeviceCache {
public:
    // Never blocks: returns 0 (unknown) until the worker has classified this port.
    int lookup(int port, AudioPolicySampler& sampler) {
        if (port <= 0) return 0;
        uint64_t cached = mCached->load();
        if (int32_t(cached >> 32) == port) return int32_t(uint32_t(cached));
        if (mRequested != port) {
            mRequested = port;
            std::shared_ptr<std::atomic<uint64_t>> result = mCached;
            sampler.post(AudioPolicySampler::kSlotDownlink, [result, port] {
                result->store((uint64_t(uint32_t(port)) << 32) |
                        uint32_t(ClassifyAudioDownlinkDevice(port)));
            });
        }
        return 0;
    }

private:
    // Shared with a queued lookup, which may finish after the owner is gone.
    std::shared_ptr<std::atomic<uint64_t>> mCached = std::make_shared<std::atomic<uint64_t>>(0);
    int mRequested = 0;
};
