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

/* Called under the jitter mutex. Copied payload stays valid through a concurrent
 * receive-side flush. The sole playout consumer acknowledges only its own epoch. */
#pragma once
#include <array>
#include <cstdint>
#include <cstring>
class AudioEpochPayload {
public:
    void resetEpoch() { ++epoch; }
    uint8_t* borrow(const uint8_t* data, size_t bytes, uint32_t seq, uint32_t ts) {
        if (!data || !bytes || bytes > copy.size()) { valid=false; return nullptr; }
        std::memcpy(copy.data(),data,bytes); borrowedEpoch=epoch; sequence=seq; timestamp=ts;
        valid=true; return copy.data();
    }
    bool acknowledge(uint32_t seq, uint32_t ts) {
        bool match=valid && epoch==borrowedEpoch && sequence==seq && timestamp==ts;
        valid=false; return match;
    }
    ~AudioEpochPayload() { copy.fill(0); }
private:
    std::array<uint8_t,1500> copy{};
    uint64_t epoch=0,borrowedEpoch=0;
    uint32_t sequence=0,timestamp=0;
    bool valid=false;
};
