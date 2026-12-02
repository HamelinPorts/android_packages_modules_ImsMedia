/* Timer-thread policy lookup. Raw port IDs and addresses never leave memory. */
#pragma once
#include <media/AudioSystem.h>
#include <array>

inline int ClassifyAudioDownlinkDevice(int port) {
    if (port <= 0) return 0;
    std::array<audio_port_v7, 16> ports{};
    unsigned count = ports.size(), generation = 0;
    if (android::AudioSystem::listAudioPorts(AUDIO_PORT_ROLE_SINK, AUDIO_PORT_TYPE_DEVICE,
            &count, ports.data(), &generation) != 0 || count > ports.size()) return 0;
    for (unsigned i = 0; i < count; ++i) {
        if (ports[i].id != port) continue;
        audio_devices_t type = ports[i].ext.device.type;
        return (type & AUDIO_DEVICE_OUT_ALL_SCO) ? 2
                : type == AUDIO_DEVICE_OUT_EARPIECE || type == AUDIO_DEVICE_OUT_SPEAKER ? 1
                : type == AUDIO_DEVICE_OUT_WIRED_HEADSET || type == AUDIO_DEVICE_OUT_WIRED_HEADPHONE ? 3
                : type == AUDIO_DEVICE_OUT_USB_DEVICE || type == AUDIO_DEVICE_OUT_USB_HEADSET ? 4 : 5;
    }
    return 0;
}
