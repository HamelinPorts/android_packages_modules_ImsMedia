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

/* Bounded per-player PCM history. No allocation, I/O or identifiers in a slot. */
#pragma once
#include <array>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <cmath>

class AudioPlayout {
public:
    enum Kind { Decoded = 0, Plc = 1, Cng = 2 };
    static constexpr size_t Capacity = 320;
    void reset() {
        history.fill(0); output.fill(0); gain = 32768; haveSpeech = false; noiseMemory = 0; speechRms=58; speechPeak=184; dcX=dcY=0; cngGain=1; lastCng=0; previousKind=Decoded; previousOutput=0; hpX1=hpX2=hpY1=hpY2=0;
    }
    const int16_t* render(const int16_t* decoded, size_t frames, Kind kind, size_t quantum) {
        if (quantum != 160 && quantum != 320) return nullptr;
        if (decoded && frames == quantum) {
            std::copy_n(decoded, quantum, output.begin());
            if (kind == Decoded) {
                std::copy_n(decoded, quantum, history.begin()); haveSpeech = true; gain = 32768;
                double energy=0;speechPeak=0;
                for(size_t i=0;i<quantum;++i){energy+=double(decoded[i])*decoded[i];speechPeak=std::max(speechPeak,std::abs(int(decoded[i])));}
                speechRms=std::sqrt(energy/quantum);
            }
            // A decoder without a SID model must not suppress CNG to an empty/silent slot.
            if (kind == Cng && std::all_of(output.begin(), output.begin()+quantum,
                                         [](int16_t x){ return x == 0; })) noise(quantum);
        } else if (kind == Plc && haveSpeech) {
            gain = gain * 27853 / 32768; // repeat-and-attenuate fallback, 0.85 per slot
            for (size_t i=0; i<quantum; ++i) output[i] = int32_t(history[i]) * gain / 32768;
        } else noise(quantum);
        // Cap decoder CN before it can populate any persistent HPF memory.
        if (kind==Cng) boundCng(quantum);
        const bool switched = kind != previousKind;
        if (switched) resetHighPass();
        highPass(quantum);
        double ownPeak=0;
        for(size_t i=0;i<quantum;++i)ownPeak=std::max(ownPeak,std::abs(double(output[i])));
        // Fade in the delivered (post-filter) domain, from the preceding output.
        if (kind != previousKind) {
            const size_t ramp = quantum / 4;
            for (size_t i=0;i<ramp;++i) {
                const double mix=.5-.5*std::cos(M_PI*(i+1)/ramp);
                output[i]=int16_t(previousOutput*(1-mix)+output[i]*mix);
            }
        }
        // An old loud speech/PLC endpoint must not inflate a quiet new frame.
        // Genuine new speech may exceed the CN cap, but its own content is the ceiling.
        if (switched) {
            const double transitionPeak=std::max(184.,ownPeak);
            for(size_t i=0;i<quantum;++i)
                output[i]=int16_t(std::clamp(double(output[i]),-transitionPeak,transitionPeak));
        }
        if (kind==Cng) capCng(quantum);
        if (kind==Cng) { haveSpeech=false; history.fill(0); }
        previousKind=kind;
        previousOutput=output[quantum-1];
        return output.data();
    }
    ~AudioPlayout() { reset(); }
private:
    friend struct AudioPlayoutTestAccess;
    double cngPeakLimit() const { return std::min(184.,double(speechPeak)); }
    void resetHighPass() { hpX1=hpX2=hpY1=hpY2=0; }
    void capCng(size_t frames) {
        const double peak=cngPeakLimit(),rms=std::min(58.,speechRms);
        double energy=0;
        for(size_t i=0;i<frames;++i){
            output[i]=int16_t(std::clamp(double(output[i]),-peak,peak));
            energy+=double(output[i])*output[i];
        }
        const double actual=std::sqrt(energy/frames);
        if(actual>rms)for(size_t i=0;i<frames;++i)output[i]=int16_t(output[i]*rms/actual);
    }
    void highPass(size_t frames) {
        const double k=std::tan(M_PI*250./(frames*50));
        const double norm=1./(1+M_SQRT2*k+k*k);
        const double a1=2*(k*k-1)*norm,a2=(1-M_SQRT2*k+k*k)*norm;
        for(size_t i=0;i<frames;++i) {
            const double x=output[i];
            const double y=norm*(x-2*hpX1+hpX2)-a1*hpY1-a2*hpY2;
            hpX2=hpX1;hpX1=x;hpY2=hpY1;hpY1=y;
            output[i]=int16_t(std::clamp(y,-32768.,32767.));
        }
    }
    void boundCng(size_t frames) {
        // DC block and bound synthesis BEFORE the persistent HPF, including SID_FIRST.
        double energy=0,peak=0;
        for(size_t i=0;i<frames;++i){
            double x=output[i], y=x-dcX+.96*dcY;dcX=x;dcY=y;
            output[i]=int16_t(std::clamp(y,-32768.,32767.));
            energy+=double(output[i])*output[i];peak=std::max(peak,std::abs(double(output[i])));
        }
        const double rms=std::sqrt(energy/frames);
        double limitRms=std::min(58.,speechRms),limitPeak=cngPeakLimit();
        double target=std::min({1.,rms>0?limitRms/rms:1.,peak>0?limitPeak/peak:1.});
        cngGain=std::min(target,cngGain*1.02); // immediate attack, slow release
        for(size_t i=0;i<frames;++i){
            double x=output[i]*cngGain;
            output[i]=int16_t(std::clamp(x,-limitPeak,limitPeak));
        }
        energy=0;for(size_t i=0;i<frames;++i)energy+=double(output[i])*output[i];
        double finalRms=std::sqrt(energy/frames);
        if(finalRms>limitRms)for(size_t i=0;i<frames;++i)output[i]=int16_t(output[i]*limitRms/finalRms);
        lastCng=output[frames-1];
    }
    void noise(size_t frames) {
        for (size_t i=0; i<frames; ++i) {
            random ^= random << 13; random ^= random >> 17; random ^= random << 5;
            noiseMemory = (3 * noiseMemory + int32_t(random & 127) - 64) / 4;
            output[i] = int16_t(noiseMemory);
        }
    }
    std::array<int16_t, Capacity> history{}, output{};
    int32_t gain = 32768, noiseMemory = 0;
    uint32_t random = 0x9e3779b9;
    double speechRms=58,dcX=0,dcY=0,cngGain=1;
    int speechPeak=184,lastCng=0,previousOutput=0;
    double hpX1=0,hpX2=0,hpY1=0,hpY2=0;
    Kind previousKind=Decoded;
    bool haveSpeech = false;
};
