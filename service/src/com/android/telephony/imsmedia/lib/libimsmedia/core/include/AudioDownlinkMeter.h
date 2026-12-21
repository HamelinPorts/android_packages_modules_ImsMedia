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

/* Opt-in numeric telemetry (AudioTelemetry.h). One serialized player producer, one timer consumer.
 * No allocation, locks, logging, policy queries or retained PCM on the producer. */
#pragma once
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

class AudioDownlinkMeter {
public:
    static uint64_t nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    static_assert(std::atomic<uint64_t>::is_always_lock_free, "lock-free telemetry");
    // Producer only, under the player's existing serialization. Queued old bins retain gen.
    void restart() { finish(); ++generation; previous = 0; position = 0; lastCross = -1; lastXruns = -1; }
    void pcm(const int16_t* data, size_t frames, int rate, int channels,
            int streamRate, int streamChannels, int port, uint64_t now = nowMs()) {
        if (!open || now >= bin.end || rate != bin.rate || channels != bin.channels ||
                port != bin.port || streamRate != bin.streamRate || streamChannels != bin.streamChannels) {
            finish(now); bin = Bin{}; bin.begin = now; bin.end = now + 1000;
            bin.gen = generation; bin.rate = rate; bin.channels = channels; bin.port = port;
            bin.streamRate = streamRate; bin.streamChannels = streamChannels; open = true;
            previous = 0; position = 0; lastCross = -1;
        }
        if (!data || rate < 8000 || rate > 48000 || channels != 1 || frames > 48000) {
            ++bin.bad; return;
        }
        blockPeak=0;
        bin.frames += frames;
        for (size_t i = 0; i < frames; ++i, ++position) {
            int64_t value = data[i]; blockPeak=std::max(blockPeak,uint64_t(std::abs(value))); bin.peak=std::max(bin.peak,blockPeak); bin.zeros += value == 0; bin.energy += value * value;
            if (previous <= 0 && value > 0) {
                double cross = double(position) - double(value) / double(value - previous);
                if (lastCross >= 0) {
                    double period = cross - lastCross;
                    bin.periods += 1; bin.periodSum += period; bin.periodSquares += period * period;
                }
                lastCross = cross;
            }
            previous = value;
        }
    }
    void written(int requested, int result, int xruns) {
        if (!open) return;
        bin.requested += requested > 0 ? requested : 0;
        if (result < 0) ++bin.errors;
        else { bin.written += result; bin.shortWrites += result != requested; }
        if (xruns >= 0) {
            if (lastXruns >= 0 && xruns >= lastXruns) bin.underruns += xruns - lastXruns;
            lastXruns = xruns; bin.xrunValid = 1;
        }
    }
    // The player is the sole producer, including reset/error-recovery under its mutex.
    void primed(uint64_t frames) { pendingPrime += frames; }
    void depth(unsigned target,unsigned queued,int64_t sink) { if(open){bin.target=std::max(bin.target,uint64_t(target));bin.depth=std::max(bin.depth,uint64_t(queued));if(sink>=0)bin.sink=std::max(bin.sink,uint64_t(sink));} }
    void slot(unsigned kind, uint32_t late, bool lost, uint32_t missed) {
        if (!open) return;
        ++bin.slots;
        if (kind == 0) ++bin.decoded;
        else if (kind == 1) ++bin.plc;
        else { ++bin.cng; bin.cngPeak=std::max(bin.cngPeak,blockPeak); }
        bin.late += late; bin.lost += lost; bin.missed += missed;
        bin.prime += pendingPrime; pendingPrime = 0, blockPeak = 0;
    }
    void invalid() { if (open) ++bin.bad; }
    void finish(uint64_t now = nowMs()) {
        if (!open) return;
        // Only complete time bins support per-second interpretation.
        bin.complete = now >= bin.end;
        if (!bin.complete) bin.end = now;
        bin.endEpoch = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count() - (now - bin.end);
        uint64_t h = head.load(std::memory_order_relaxed);
        if (h - tail.load(std::memory_order_acquire) < queue.size()) {
            queue[h % queue.size()] = bin;
            head.store(h + 1, std::memory_order_release);
        } else dropped.fetch_add(1, std::memory_order_relaxed);
        open = false;
    }
    // Called by the RTCP timer; classifier may query policy, but never logs the port ID.
    template<class Classify> std::string poll(Classify classify) {
        uint64_t t = tail.load(std::memory_order_relaxed);
        if (t == head.load(std::memory_order_acquire)) return {};
        Bin b = queue[t % queue.size()];
        tail.store(t + 1, std::memory_order_release);
        double rms = b.frames ? std::sqrt(double(b.energy) / b.frames) / 32768. : 0;
        double mean = b.periods ? b.periodSum / b.periods : 0;
        double variance = b.periods ? std::fmax(0., b.periodSquares / b.periods - mean * mean) : 0;
        bool tone = !b.bad && b.frames && b.periods >= 20 && mean > 2 && rms >= .001 &&
                variance < .0225 * mean * mean;
        uint64_t freq = tone ? uint64_t(std::llround(1000. * b.rate / mean)) : 0;
        char line[1024];
        std::snprintf(line, sizeof(line),
                "DL_PATH v=3 gen=%llu begin_ms=%llu end_ms=%llu end_epoch_ms=%llu complete=%u pcm_valid=%u rate_hz=%d channels=%d stream_rate_hz=%d stream_channels=%d frames=%llu zero_ppm=%llu rms_ppm=%llu tone_present=%u tone_millihz=%llu requested=%llu written=%llu short=%llu errors=%llu underruns=%llu xrun_valid=%u device=%d bad=%llu dropped=%llu slots=%llu decoded=%llu plc=%llu cng=%llu late=%llu lost=%llu slots_missed=%llu prime_frames=%llu peak_ppm=%llu cng_peak_ppm=%llu jitter_target_ms_max=%llu jitter_depth_frames_max=%llu sink_pending_frames_max=%llu",
                (unsigned long long)b.gen, (unsigned long long)b.begin, (unsigned long long)b.end,
                (unsigned long long)b.endEpoch,
                b.complete, unsigned(!b.bad && b.frames != 0), b.rate, b.channels, b.streamRate, b.streamChannels,
                (unsigned long long)b.frames, (unsigned long long)(b.frames ? b.zeros * 1000000 / b.frames : 0),
                (unsigned long long)std::llround(rms * 1000000), unsigned(tone), (unsigned long long)freq,
                (unsigned long long)b.requested, (unsigned long long)b.written,
                (unsigned long long)b.shortWrites, (unsigned long long)b.errors,
                (unsigned long long)b.underruns, b.xrunValid, classify(b.port),
                (unsigned long long)b.bad, (unsigned long long)dropped.load(),
                (unsigned long long)b.slots, (unsigned long long)b.decoded,
                (unsigned long long)b.plc, (unsigned long long)b.cng, (unsigned long long)b.late,
                (unsigned long long)b.lost, (unsigned long long)b.missed, (unsigned long long)b.prime, (unsigned long long)(b.peak*1000000/32768),
                (unsigned long long)(b.cngPeak*1000000/32768), (unsigned long long)b.target,
                (unsigned long long)b.depth, (unsigned long long)b.sink);
        return line;
    }
private:
    struct Bin {
        uint64_t gen = 0, begin = 0, end = 0, endEpoch = 0, frames = 0, zeros = 0, energy = 0;
        uint64_t requested = 0, written = 0, shortWrites = 0, errors = 0, underruns = 0, bad = 0;
        uint64_t slots = 0, decoded = 0, plc = 0, cng = 0, late = 0, lost = 0, missed = 0, prime = 0;
        uint64_t peak=0,cngPeak=0,target=0,depth=0,sink=0;
        unsigned complete = 0, xrunValid = 0;
        int rate = 0, channels = 0, streamRate = 0, streamChannels = 0, port = 0;
        double periods = 0, periodSum = 0, periodSquares = 0;
    };
    std::array<Bin, 8> queue{};
    std::atomic<uint64_t> head{0}, tail{0}, dropped{0};
    Bin bin{};
    uint64_t generation = 1, position = 0, pendingPrime = 0, blockPeak = 0;
    int64_t previous = 0;
    int lastXruns = -1;
    double lastCross = -1;
    bool open = false;
};

static_assert(sizeof(AudioDownlinkMeter) < 8192, "bounded per-session telemetry");
