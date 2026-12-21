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

/* Session-owned Android/OpenCORE WB decoder: preserve SID/PLC receive state. */
#pragma once
#include <pvamrwbdecoder.h>
#include <pvamrwbdecoder_cnst.h>
#include <dtx.h>
#include <e_pv_amrwbdec.h>
#include <array>
#include <memory>
#include <cstdint>
#include <cstring>

class AmrWbPlayout {
public:
    bool prepare() {
        if (!storage) storage.reset(new uint8_t[pvDecoder_AmrWbMemRequirements()]);
        pvDecoder_AmrWb_Init(&handle, storage.get(), &scratch); reset(); return handle != nullptr;
    }
    void reset() {
        if (handle) pvDecoder_AmrWb_Reset(handle, 1);
        receive = RX_State_wb{}; serial.fill(0); output.fill(0);
    }
    // kind: 0 speech, 1 SID, 2 lost, 3 no-data. Input is MIME storage format.
    const int16_t* decode(const uint8_t* data, size_t size, unsigned kind) {
        if (!handle) return nullptr;
        static constexpr unsigned lengths[16] = {18,24,33,37,41,47,51,59,61,6,0,0,0,0,1,1};
        unsigned ft = data && size ? (data[0] >> 3) & 15 : (kind == 2 ? 14 : 15);
        if (!lengths[ft] || (data && size && size != lengths[ft])) return nullptr;
        std::array<uint8_t, 64> payload{};
        if (data && size) std::memcpy(payload.data(), data, size);
        else payload[0] = uint8_t((ft << 3) | 4);
        int16 mode = ft, type = 0, samples = 0;
        serial.fill(0);
        mime_unsorting(payload.data()+1, serial.data(), &type, &mode,
                       (payload[0] >> 2) & 1, &receive);
        // The bundled mime helper loses its partial last byte. SID has identity
        // sorting: 28 ISF bits, 6 log-energy bits, dither, then STI and mode.
        if (ft == 9) {
            for (unsigned i=0;i<35;++i)
                serial[i]=(payload[1+i/8] & (0x80 >> (i%8))) ? BIT_1 : BIT_0;
            type=!(payload[0]&4) ? RX_SID_BAD :
                    (payload[5]&0x10) ? RX_SID_UPDATE : RX_SID_FIRST;
        }
        lastType=type;
        if(ft==9){lastEnergy=0;for(unsigned i=28;i<34;++i)lastEnergy=(lastEnergy<<1)+(serial[i]==BIT_1);}
        pvDecoder_AmrWb(mode, serial.data(), output.data(), &samples, storage.get(), type, scratch);
        for (auto& sample : output) sample = int16_t(uint16_t(sample) & 0xfffc);
        return samples == 320 ? output.data() : nullptr;
    }
    // Read the synthesis state, not just the received packet type: LOST/BAD can synthesize CN.
    bool comfortNoise() const {
        return handle && static_cast<const Decoder_State*>(handle)->dtx_decSt.dtxGlobalState != 0;
    }
    int receiveType() const { return lastType; }
    int sidEnergy() const { return lastEnergy; }
    ~AmrWbPlayout() { reset(); }
private:
    std::unique_ptr<uint8_t[]> storage;
    int lastType=0,lastEnergy=0;
    void* handle = nullptr;
    int16* scratch = nullptr;
    RX_State_wb receive{};
    std::array<int16,477> serial{};
    std::array<int16,320> output{};
};
