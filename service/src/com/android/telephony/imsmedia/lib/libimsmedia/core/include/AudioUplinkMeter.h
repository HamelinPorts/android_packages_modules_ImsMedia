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

/* Numeric-only, per-audio-session diagnostics. No PCM or packet is retained. */
#pragma once
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>

class AudioUplinkMeter {
public:
    static uint64_t nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    static_assert(std::atomic<uint64_t>::is_always_lock_free, "capture counters must be lock-free");
    static_assert(std::atomic<uint32_t>::is_always_lock_free, "capture activity must be lock-free");
    explicit AudioUplinkMeter(uint64_t now = nowMs()) : last(now), generation(++next),
            nextInputSample(now + 5000) {}
    enum Codec { AMR_NB = 0, AMR_WB = 1, UNSUPPORTED = 2 };
    // Called at stream start/restart with local AAudio getters, never a binder query.
    void inputStream(int preset, int devicePort) {
        streamIdentity.store((uint64_t(uint32_t(preset)) << 32) | uint32_t(devicePort));
    }
    uint64_t inputIdentity() const { return streamIdentity.load(); }
    bool claimInputSample(uint64_t now) {
        uint64_t expected = nextInputSample.load();
        return now >= expected && nextInputSample.compare_exchange_strong(expected, now + 5000);
    }
    // Device enum: 0 unknown, 1 built-in, 2 SCO, 3 wired, 4 USB, 5 other.
    // Mute/silenced: 0 false, 1 true, 2 unavailable. No public AAudio silenced API.
    // Only the RTCP sampler calls this. A stale route result is fenced at poll time.
    void inputState(uint64_t identity, int device, int mute) {
        std::lock_guard<std::mutex> guard(lock);
        sampledIdentity = identity; route = device; muted = mute;
    }
    void pcm(const int16_t* data, size_t frames) {
        uint64_t z = 0, energy = 0;
        for (size_t i = 0; i < frames; ++i) {
            int64_t sample = data[i]; z += sample == 0; energy += sample * sample;
        }
        CaptureActivity activity(*this);
        capture.frames.fetch_add(frames);
        capture.zeros.fetch_add(z);
        capture.energy.fetch_add(energy);
    }
    void encoded(const uint8_t* data, size_t size, Codec codec, bool config) {
        CaptureActivity activity(*this);
        if (config) { capture.config.fetch_add(1); return; }
        capture.buffers.fetch_add(1); capture.bytes.fetch_add(size);
        updateMin(capture.minSize, size); updateMax(capture.maxSize, size);
        if (codec == UNSUPPORTED) { capture.unsupported.fetch_add(1); return; }
        // AMR storage-format frames from MediaCodec, including SID and NO_DATA.
        static const uint8_t nb[] = {13,14,16,18,20,21,27,32,6,0,0,0,0,0,0,1};
        static const uint8_t wb[] = {18,24,33,37,41,47,51,59,61,6,0,0,0,0,1,1};
        for (size_t pos = 0; pos < size;) {
            unsigned ft = (data[pos] >> 3) & 15;
            unsigned length = codec == AMR_WB ? wb[ft] : nb[ft];
            if (!length || length > size - pos) { capture.badFrames.fetch_add(1); break; }
            capture.types[ft].fetch_add(1); capture.codecFrames.fetch_add(1); pos += length;
        }
    }
    // Error enum: 1 would-block, 2 route, 3 permission, 4 other, 5 short write.
    void write(const uint8_t* data, size_t size, int result, int error) {
        std::lock_guard<std::mutex> guard(lock);
        if (result < 0 || size != static_cast<size_t>(result)) {
            ++w.errors[result < 0 ? (error >= 1 && error <= 4 ? error - 1 : 3) : 4]; return;
        }
        if (size < 12 || (data[0] >> 6) != 2) { ++w.badPackets; return; }
        size_t offset = 12 + 4 * (data[0] & 15);
        if (offset > size) { ++w.badPackets; return; }
        if (data[0] & 0x10) {
            if (size - offset < 4) { ++w.badPackets; return; }
            size_t extension = 4 + 4 * (uint32_t(data[offset+2]) * 256 + data[offset+3]);
            if (extension > size - offset) { ++w.badPackets; return; }
            offset += extension;
        }
        size_t padding = (data[0] & 0x20) ? data[size-1] : 0;
        if (((data[0] & 0x20) && padding == 0) || padding > size - offset) {
            ++w.badPackets; return;
        }
        uint32_t actual = u32(data + 8);
        if (!hasSource || actual != localSource) {
            localSource = actual; hasSource = true;
            srBaseline = rrBaseline = false;
        }
        ++w.packets; w.octets += size; w.payloadOctets += size - offset - padding;
    }
    // Only fixed SR/RR numeric fields are inspected; SSRCs stay in memory.
    void rtcp(const uint8_t* data, size_t size, bool outgoing) {
        // Validate the complete compound packet before accepting any evidence.
        for (size_t pos = 0; pos < size;) {
            if (size - pos < 4 || (data[pos] >> 6) != 2) return;
            size_t n = (uint32_t(data[pos+2]) * 256 + data[pos+3] + 1) * 4;
            if (n < 4 || n > size - pos) return;
            unsigned pt = data[pos+1], rc = data[pos] & 31;
            size_t base = pt == 200 ? 28 : pt == 201 ? 8 : 0;
            if (base && (n < base || rc > (n - base) / 24)) return;
            pos += n;
        }
        std::lock_guard<std::mutex> guard(lock);
        for (size_t pos = 0; pos < size;) {
            const uint8_t* p = data + pos;
            size_t n = (uint32_t(p[2]) * 256 + p[3] + 1) * 4;
            unsigned pt = p[1], rc = p[0] & 31;
            if (outgoing && pt == 200) {
                ++w.sr;
                bool match = hasSource && u32(p+4) == localSource;
                w.srMatch += match; w.srMiss += !match;
                if (match) {
                    uint32_t packets = u32(p+20), octets = u32(p+24);
                    if (srBaseline) {
                        ++w.srDeltas;
                        w.srPackets += uint32_t(packets - srPackets);
                        w.srOctets += uint32_t(octets - srOctets);
                    }
                    srBaseline = true; srPackets = packets; srOctets = octets;
                }
            }
            if (!outgoing && (pt == 200 || pt == 201)) {
                for (unsigned i = 0; i < rc; ++i) {
                    const uint8_t* b = p + (pt == 200 ? 28 : 8) + i * 24;
                    bool match = hasSource && u32(b) == localSource;
                    w.rrMatch += match; w.rrMiss += !match;
                    if (!match) continue;
                    w.lossFraction = b[4];
                    int32_t loss = (uint32_t(b[5]) << 16) | (uint32_t(b[6]) << 8) | b[7];
                    if (loss & 0x800000) loss |= ~0xffffff;
                    uint32_t seq = u32(b+8);
                    // Reordered old reports must not generate a huge sequence delta.
                    if (rrBaseline && int32_t(seq - rrSeq) >= 0) {
                        ++w.rrDeltas;
                        w.rrSequence += uint32_t(seq - rrSeq);
                        w.lossDelta += int64_t(loss) - rrLoss;
                    } else if (rrBaseline) continue;
                    rrBaseline = true; rrSeq = seq; rrLoss = loss;
                }
            }
            pos += n;
        }
    }
    std::string poll(uint64_t now = nowMs()) {
        std::lock_guard<std::mutex> guard(lock);
        if (now < last || now - last < 5000) return {};
        CaptureTotals totals;
        if (!captureSnapshot(totals)) return {}; // Bounded retry on the non-real-time reader.
        w.frames = totals.frames - previousCapture.frames;
        w.zeros = totals.zeros - previousCapture.zeros;
        w.energy = totals.energy - previousCapture.energy;
        w.buffers = totals.buffers - previousCapture.buffers;
        w.codecFrames = totals.codecFrames - previousCapture.codecFrames;
        w.bytes = totals.bytes - previousCapture.bytes;
        w.config = totals.config - previousCapture.config;
        w.badFrames = totals.badFrames - previousCapture.badFrames;
        w.unsupported = totals.unsupported - previousCapture.unsupported;
        for (size_t i = 0; i < w.types.size(); ++i) w.types[i] = totals.types[i] - previousCapture.types[i];
        // Min/max are call-lifetime bounds, valid only when this interval has encoder output.
        w.minSize = w.buffers ? totals.minSize : 0;
        w.maxSize = w.buffers ? totals.maxSize : 0;
        previousCapture = totals;
        uint64_t identity = inputIdentity();
        int source = int32_t(identity >> 32);
        int device = identity == sampledIdentity ? route : 0;
        int mute = identity == sampledIdentity ? muted : 2;
        uint64_t elapsed = now - last; last = now;
        uint64_t zero = w.frames ? w.zeros * 1000000 / w.frames : 0;
        uint64_t rms = w.frames ? std::sqrt(double(w.energy) / w.frames) * 1000000 / 32768 : 0;
        char out[1000];
        // Fields are interval deltas, except source/device/mute, histogram and latest RR fraction.
        // *_valid avoids interpreting absent samples/reports as zero-energy/zero-loss proof.
        snprintf(out, sizeof(out),
            "UL_PATH v=2 gen=%u ms=%llu pcm_valid=%u frames=%llu zero_ppm=%llu nonzero_ppm=%llu rms_ppm=%llu source=%d device=%d mute=%d silenced=2 enc_buf=%llu enc_frames=%llu enc_bytes=%llu enc_min=%llu enc_max=%llu config=%llu enc_bad=%llu enc_unsupported=%llu ft=%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu rtp_pkts=%llu rtp_bytes=%llu rtp_payload_bytes=%llu bad=%llu err_block=%llu err_route=%llu err_permission=%llu err_other=%llu err_short=%llu sr=%llu sr_match=%llu sr_miss=%llu sr_valid=%u sr_pkts=%llu sr_bytes=%llu rr_match=%llu rr_miss=%llu rr_source_match=%u rr_delta_valid=%u rr_fraction=%u rr_loss_delta=%lld rr_seq_delta=%llu",
            generation, U(elapsed), unsigned(w.frames != 0), U(w.frames), U(zero),
            U(w.frames ? 1000000-zero : 0), U(rms), source, device, mute,
            U(w.buffers), U(w.codecFrames), U(w.bytes), U(w.minSize), U(w.maxSize), U(w.config), U(w.badFrames), U(w.unsupported),
            U(w.types[0]),U(w.types[1]),U(w.types[2]),U(w.types[3]),U(w.types[4]),U(w.types[5]),U(w.types[6]),U(w.types[7]),
            U(w.types[8]),U(w.types[9]),U(w.types[10]),U(w.types[11]),U(w.types[12]),U(w.types[13]),U(w.types[14]),U(w.types[15]),
            U(w.packets), U(w.octets), U(w.payloadOctets), U(w.badPackets), U(w.errors[0]),U(w.errors[1]),U(w.errors[2]),U(w.errors[3]),U(w.errors[4]),
            U(w.sr), U(w.srMatch), U(w.srMiss), unsigned(w.srDeltas != 0), U(w.srPackets), U(w.srOctets),
            U(w.rrMatch), U(w.rrMiss), unsigned(w.rrMatch != 0), unsigned(w.rrDeltas != 0), w.lossFraction, (long long)w.lossDelta, U(w.rrSequence));
        w = Window{};
        return out;
    }
private:
    static unsigned long long U(uint64_t x) { return static_cast<unsigned long long>(x); }
    static uint32_t u32(const uint8_t* p) {
        return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
    }
    struct Window {
        uint64_t frames=0, zeros=0, energy=0, buffers=0, codecFrames=0, bytes=0, minSize=0, maxSize=0, config=0, badFrames=0, unsupported=0;
        std::array<uint64_t,16> types{};
        uint64_t packets=0, octets=0, payloadOctets=0, badPackets=0;
        std::array<uint64_t,5> errors{};
        uint64_t sr=0, srMatch=0, srMiss=0, srDeltas=0, srPackets=0, srOctets=0, rrMatch=0, rrMiss=0, rrDeltas=0, rrSequence=0;
        unsigned lossFraction=0; int64_t lossDelta=0;
    } w;
    struct CaptureCounters {
        std::atomic<uint64_t> frames{0}, zeros{0}, energy{0}, buffers{0}, codecFrames{0}, bytes{0};
        std::atomic<uint64_t> minSize{0}, maxSize{0}, config{0}, badFrames{0}, unsupported{0};
        std::array<std::atomic<uint64_t>,16> types{};
    } capture;
    struct CaptureTotals {
        uint64_t frames=0, zeros=0, energy=0, buffers=0, codecFrames=0, bytes=0;
        uint64_t minSize=0, maxSize=0, config=0, badFrames=0, unsupported=0;
        std::array<uint64_t,16> types{};
    } previousCapture;
    std::atomic<uint32_t> captureWriters{0};
    std::atomic<uint64_t> captureEpoch{0};
    // Writers never wait for the poll thread, even when binder or logging stalls it.
    // Sequentially consistent atomics make the bounded multi-writer snapshot coherent.
    struct CaptureActivity {
        AudioUplinkMeter& meter;
        explicit CaptureActivity(AudioUplinkMeter& m) : meter(m) { meter.captureWriters.fetch_add(1); }
        ~CaptureActivity() { meter.captureEpoch.fetch_add(1); meter.captureWriters.fetch_sub(1); }
    };
    static void updateMin(std::atomic<uint64_t>& counter, uint64_t value) {
        uint64_t old = counter.load();
        while ((old == 0 || value < old) && !counter.compare_exchange_weak(old, value)) {}
    }
    static void updateMax(std::atomic<uint64_t>& counter, uint64_t value) {
        uint64_t old = counter.load();
        while (value > old && !counter.compare_exchange_weak(old, value)) {}
    }
    bool captureSnapshot(CaptureTotals& totals) {
        for (unsigned attempt = 0; attempt < 8; ++attempt) {
            uint64_t epoch = captureEpoch.load();
            if (captureWriters.load() != 0) continue;
            totals.frames = capture.frames.load(); totals.zeros = capture.zeros.load();
            totals.energy = capture.energy.load(); totals.buffers = capture.buffers.load();
            totals.codecFrames = capture.codecFrames.load(); totals.bytes = capture.bytes.load();
            totals.config = capture.config.load(); totals.badFrames = capture.badFrames.load();
            totals.unsupported = capture.unsupported.load();
            totals.minSize = capture.minSize.load(); totals.maxSize = capture.maxSize.load();
            for (size_t i = 0; i < totals.types.size(); ++i) totals.types[i] = capture.types[i].load();
            if (captureWriters.load() == 0 && captureEpoch.load() == epoch) return true;
        }
        return false;
    }
    std::mutex lock;
    uint64_t last;
    uint32_t generation;
    inline static std::atomic<uint32_t> next{0};
    int route=0, muted=2;
    uint64_t sampledIdentity=0;
    std::atomic<uint64_t> streamIdentity{0};
    std::atomic<uint64_t> nextInputSample;
    bool hasSource=false, srBaseline=false, rrBaseline=false;
    uint32_t localSource=0, srPackets=0, srOctets=0, rrSeq=0;
    int32_t rrLoss=0;
};
