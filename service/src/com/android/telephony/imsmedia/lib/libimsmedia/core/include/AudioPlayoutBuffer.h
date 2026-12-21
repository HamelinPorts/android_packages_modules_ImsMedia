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

#ifndef AUDIO_PLAYOUT_BUFFER_H
#define AUDIO_PLAYOUT_BUFFER_H

#include <algorithm>
#include <cstdint>

/*
 * Output buffer sizing for 20 ms slot playout. The sink drains whole bursts, and a HAL burst
 * can be longer than a slot (e.g. 40 ms against a 20 ms ptime), so the buffer is sized from
 * the stream's burst, not from the slot alone. All values are frames at the stream rate.
 */
struct AudioPlayoutBufferPlan
{
    int32_t bufferFrames = 0;   // size to request from the stream
    int32_t minimumFrames = 0;  // smallest size that plays without chronic underruns
    int32_t primeSlots = 0;     // comfort-noise slots written before the stream starts
    bool valid = false;
};

/*
 * Prime enough whole slots for the sink's first burst, but leave room for the first regular
 * slot write so it does not block. Recomputed from the size the stream actually granted.
 */
inline int32_t AudioPlayoutPrimeSlots(int32_t slot, int32_t burst, int32_t bufferFrames)
{
    if (slot <= 0)
    {
        return 0;
    }

    if (burst <= 0)
    {
        burst = slot;
    }

    const int32_t wanted = (std::max(slot, burst) + slot - 1) / slot;
    const int32_t room = (bufferFrames - slot) / slot;
    return std::max(0, std::min(wanted, room));
}

/*
 * Request max(2 slots, 2 bursts), clamped to the stream capacity. One burst for the sink plus
 * one slot of writer jitter is the floor. A burst the stream does not report counts as a slot.
 */
inline AudioPlayoutBufferPlan PlanAudioPlayoutBuffer(int32_t slot, int32_t burst, int32_t capacity)
{
    AudioPlayoutBufferPlan plan;

    if (slot <= 0)
    {
        return plan;
    }

    if (burst <= 0)
    {
        burst = slot;
    }

    const int32_t target = std::max(2 * slot, 2 * burst);
    plan.minimumFrames = burst + slot;
    plan.bufferFrames = capacity > 0 ? std::min(target, capacity) : target;
    plan.primeSlots = AudioPlayoutPrimeSlots(slot, burst, plan.bufferFrames);
    plan.valid = plan.bufferFrames >= plan.minimumFrames;
    return plan;
}

#endif
