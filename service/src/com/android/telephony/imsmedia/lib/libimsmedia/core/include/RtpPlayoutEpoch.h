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

/* Called by one serialized RTP receive owner. No identifiers are logged. */
#pragma once
#include <array>
#include <cstdint>
#include <cstdlib>

class RtpPlayoutEpoch {
public:
    enum Action { Drop, Continue, Reset };
    void clear() { *this = RtpPlayoutEpoch{}; }
    Action packet(uint32_t source, uint16_t seq, uint32_t ts, uint32_t arrival, unsigned khz) {
        if (!khz) return Drop;
        if (!valid || source != currentSource) {
            for (unsigned i=0; i<retiredCount; ++i) if (retired[i] == source && uint32_t(arrival-retiredAt[i])<2000) return Drop;
            if (valid) { const unsigned index=nextRetired++ % retired.size(); retired[index] = currentSource; retiredAt[index]=arrival;
                if (retiredCount < retired.size()) ++retiredCount; }
            currentSource=source; valid=true; candidate=false; suppressBounce=false; update(seq,ts,arrival); return Reset;
        }
        int16_t gap = int16_t(seq-lastSeq);
        int64_t media = int32_t(ts-lastTs) / int64_t(khz);
        int64_t elapsed = uint32_t(arrival-lastArrival);
        // During refill, packets from the abandoned timestamp epoch must not bounce us back.
        if (suppressBounce && uint32_t(arrival-resetArrival)<1000 && std::llabs(media-elapsed)>200)
            return Drop;
        if (gap <= 0 && gap >= -100 && std::llabs(media) <= 2000 && elapsed < 500) return Continue;
        bool discontinuity = std::llabs(media-elapsed)>1000 || gap>3000 || gap<-3000;
        if (discontinuity) {
            bool confirmed = candidate && uint16_t(seq-candidateSeq)==1 &&
                    int32_t(ts-candidateTs)>0 && int32_t(ts-candidateTs)/khz<=200;
            candidate=true;candidateSeq=seq;candidateTs=ts;
            if (!confirmed) return Drop;
            candidate=false;suppressBounce=true;resetArrival=arrival;update(seq,ts,arrival);return Reset;
        }
        if (gap<=0) return Continue; // bounded reordering is the jitter buffer's responsibility
        candidate=false;update(seq,ts,arrival);return Continue;
    }
private:
    void update(uint16_t seq,uint32_t ts,uint32_t arrival) {lastSeq=seq;lastTs=ts;lastArrival=arrival;}
    bool valid=false,candidate=false,suppressBounce=false;
    uint32_t resetArrival=0;
    uint32_t currentSource=0,lastTs=0,lastArrival=0,candidateTs=0;
    uint16_t lastSeq=0,candidateSeq=0;
    std::array<uint32_t,4> retired{},retiredAt{};
    unsigned retiredCount=0,nextRetired=0;
};
