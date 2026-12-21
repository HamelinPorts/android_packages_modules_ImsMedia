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

#include <AudioPlayoutBuffer.h>
#include <gtest/gtest.h>

namespace
{
constexpr int32_t kSlotWb = 320;  // 20 ms at 16 kHz
constexpr int32_t kSlotNb = 160;  // 20 ms at 8 kHz
constexpr int32_t kCapacity = 3840;

// The sink drains one burst per cycle while the writer adds one slot per 20 ms, so the
// buffer must hold a burst plus writer slack, and priming must cover the first burst.
void ExpectPlaysWithoutUnderrun(int32_t slot, int32_t burst, const AudioPlayoutBufferPlan& plan)
{
    ASSERT_TRUE(plan.valid);
    EXPECT_GE(plan.bufferFrames, burst + slot);
    EXPECT_GE(plan.primeSlots * slot, burst);
    EXPECT_LE((plan.primeSlots + 1) * slot, plan.bufferFrames);
}
}  // namespace

TEST(AudioPlayoutBufferTest, BurstEqualsSlot)
{
    // 20 ms burst: two slots, one primed.
    const AudioPlayoutBufferPlan plan = PlanAudioPlayoutBuffer(kSlotWb, 320, kCapacity);
    EXPECT_EQ(plan.bufferFrames, 640);
    EXPECT_EQ(plan.minimumFrames, 640);
    EXPECT_EQ(plan.primeSlots, 1);
    ExpectPlaysWithoutUnderrun(kSlotWb, 320, plan);
}

TEST(AudioPlayoutBufferTest, BurstTwiceSlot)
{
    // 40 ms burst: two bursts, two slots primed. Two slots alone would equal one burst.
    const AudioPlayoutBufferPlan plan = PlanAudioPlayoutBuffer(kSlotWb, 640, kCapacity);
    EXPECT_EQ(plan.bufferFrames, 1280);
    EXPECT_EQ(plan.minimumFrames, 960);
    EXPECT_EQ(plan.primeSlots, 2);
    ExpectPlaysWithoutUnderrun(kSlotWb, 640, plan);
}

TEST(AudioPlayoutBufferTest, NarrowbandRates)
{
    ExpectPlaysWithoutUnderrun(kSlotNb, 160, PlanAudioPlayoutBuffer(kSlotNb, 160, kCapacity));
    ExpectPlaysWithoutUnderrun(kSlotNb, 320, PlanAudioPlayoutBuffer(kSlotNb, 320, kCapacity));
}

TEST(AudioPlayoutBufferTest, ClampedToCapacity)
{
    // A 40 ms burst with room for one burst plus one slot still plays.
    const AudioPlayoutBufferPlan plan = PlanAudioPlayoutBuffer(kSlotWb, 640, 960);
    EXPECT_EQ(plan.bufferFrames, 960);
    EXPECT_TRUE(plan.valid);
    EXPECT_EQ(plan.primeSlots, 2);
}

TEST(AudioPlayoutBufferTest, RejectsCapacityBelowOneBurstPlusSlot)
{
    EXPECT_FALSE(PlanAudioPlayoutBuffer(kSlotWb, 640, 640).valid);
    EXPECT_FALSE(PlanAudioPlayoutBuffer(kSlotWb, 320, 320).valid);
}

TEST(AudioPlayoutBufferTest, UnknownBurstCountsAsSlot)
{
    const AudioPlayoutBufferPlan plan = PlanAudioPlayoutBuffer(kSlotWb, 0, kCapacity);
    EXPECT_EQ(plan.bufferFrames, 640);
    EXPECT_EQ(plan.primeSlots, 1);
}

TEST(AudioPlayoutBufferTest, PrimeFollowsGrantedSize)
{
    // The stream may grant less than requested; never prime into the slot the first write needs.
    EXPECT_EQ(AudioPlayoutPrimeSlots(kSlotWb, 640, 1280), 2);
    EXPECT_EQ(AudioPlayoutPrimeSlots(kSlotWb, 640, 960), 2);
    EXPECT_EQ(AudioPlayoutPrimeSlots(kSlotWb, 640, 640), 1);
    EXPECT_EQ(AudioPlayoutPrimeSlots(kSlotWb, 320, 0), 0);
    EXPECT_EQ(AudioPlayoutPrimeSlots(0, 320, 640), 0);
}

TEST(AudioPlayoutBufferTest, InvalidSlot)
{
    EXPECT_FALSE(PlanAudioPlayoutBuffer(0, 320, kCapacity).valid);
}
