/**
 * Copyright (C) 2022 The Android Open Source Project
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

#include <stdio.h>
#include <sys/time.h>
// #include <sys/timeb.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <thread>

#include <ImsMediaDefine.h>
#include <ImsMediaTrace.h>
#include <ImsMediaTimer.h>
#include <ImsMediaAudioUtil.h>
#include <ImsMediaAudioPlayer.h>
#include <AmrWbPlayout.h>
#include <AudioPlayoutBuffer.h>
#include <utils/Errors.h>

#define AAUDIO_STATE_TIMEOUT_NANO (100 * 1000000L)
#define DEFAULT_SAMPLING_RATE     (8000)
#define CODEC_TIMEOUT_US          (0)

using namespace android;

ImsMediaAudioPlayer::ImsMediaAudioPlayer()
{
    mWbDecoder = std::make_unique<AmrWbPlayout>();
    mAudioStream = nullptr;
    mCodec = nullptr;
    mFormat = nullptr;
    mCodecType = 0;
    mCodecMode = 0;
    mSamplingRate = DEFAULT_SAMPLING_RATE;
    mEvsChAwOffset = 0;
    mEvsBandwidth = kEvsBandwidthNone;
    memset(mBuffer, 0, sizeof(mBuffer));
    mEvsBitRate = 0;
    mEvsCodecHeaderMode = kRtpPayloadHeaderModeEvsHeaderFull;
    mIsFirstFrame = false;
    mIsEvsInitialized = false;
    mIsOctetAligned = false;
    mIsDtxEnabled = false;
}

ImsMediaAudioPlayer::~ImsMediaAudioPlayer() {}

void ImsMediaAudioPlayer::SetCodec(int32_t type)
{
    IMLOGD_PACKET1(IM_PACKET_LOG_AUDIO, "[SetCodec] type[%d]", type);
    mCodecType = type;
}

void ImsMediaAudioPlayer::SetEvsBitRate(int32_t bitRate)
{
    mEvsBitRate = bitRate;
    IMLOGD_PACKET1(IM_PACKET_LOG_AUDIO, "[SetEvsBitRate] mEvsBitRate[%d]", mEvsBitRate);
}

void ImsMediaAudioPlayer::SetEvsChAwOffset(int32_t offset)
{
    mEvsChAwOffset = offset;
}

void ImsMediaAudioPlayer::SetSamplingRate(int32_t samplingRate)
{
    mSamplingRate = samplingRate;
}

void ImsMediaAudioPlayer::SetEvsBandwidth(int32_t evsBandwidth)
{
    mEvsBandwidth = (kEvsBandwidth)evsBandwidth;
}

void ImsMediaAudioPlayer::SetEvsPayloadHeaderMode(int32_t EvsPayloadHeaderMode)
{
    mEvsCodecHeaderMode = (kRtpPayloadHeaderMode)EvsPayloadHeaderMode;
}

void ImsMediaAudioPlayer::SetCodecMode(uint32_t mode)
{
    IMLOGD1("[SetCodecMode] mode[%d]", mode);
    mCodecMode = mode;
}

void ImsMediaAudioPlayer::SetDtxEnabled(bool isDtxEnabled)
{
    mIsDtxEnabled = isDtxEnabled;
}

void ImsMediaAudioPlayer::SetOctetAligned(bool isOctetAligned)
{
    mIsOctetAligned = isOctetAligned;
}

void ImsMediaAudioPlayer::ProcessCmr(const uint32_t cmr)
{
    IMLOGD1("[ProcessCmr] cmr[%d]", cmr);

    mCodecMode = cmr;
    Stop();
    Start();
}

bool ImsMediaAudioPlayer::Start()
{
    char kMimeType[128] = {'\0'};

    if (mCodecType == kAudioCodecAmr)
    {
        sprintf(kMimeType, "audio/3gpp");
    }
    else if (mCodecType == kAudioCodecAmrWb)
    {
        sprintf(kMimeType, "audio/amr-wb");
    }
    else if (mCodecType == kAudioCodecEvs)
    {
        // TODO: Integration with libEVS is required.
        sprintf(kMimeType, "audio/evs");
    }
    else
    {
        return false;
    }

    openAudioStream();

    if (mAudioStream == nullptr)
    {
        IMLOGE0("[Start] create audio stream failed");
        return false;
    }

    IMLOGD1("[Start] Creating codec[%s]", kMimeType);

    if (mCodecType == kAudioCodecAmr)
    {
        mFormat = AMediaFormat_new();
        AMediaFormat_setString(mFormat, AMEDIAFORMAT_KEY_MIME, kMimeType);
        AMediaFormat_setInt32(mFormat, AMEDIAFORMAT_KEY_SAMPLE_RATE, mSamplingRate);
        AMediaFormat_setInt32(mFormat, AMEDIAFORMAT_KEY_CHANNEL_COUNT, 1);

        mCodec = AMediaCodec_createDecoderByType(kMimeType);

        if (mCodec == nullptr)
        {
            IMLOGE1("[Start] unable to create %s codec instance", kMimeType);
            AMediaFormat_delete(mFormat);
            mFormat = nullptr;
            return false;
        }

        IMLOGD0("[Start] configure codec");
        media_status_t codecResult = AMediaCodec_configure(mCodec, mFormat, nullptr, nullptr, 0);

        if (codecResult != AMEDIA_OK)
        {
            IMLOGE2("[Start] unable to configure[%s] codec - err[%d]", kMimeType, codecResult);
            AMediaCodec_delete(mCodec);
            mCodec = nullptr;
            AMediaFormat_delete(mFormat);
            mFormat = nullptr;
            return false;
        }
    }

    if (mCodecType == kAudioCodecAmr)
    {
        media_status_t codecResult = AMediaCodec_start(mCodec);
        if (codecResult != AMEDIA_OK)
        {
            IMLOGE1("[Start] unable to start codec - err[%d]", codecResult);
            AMediaCodec_delete(mCodec);
            mCodec = nullptr;
            AMediaFormat_delete(mFormat);
            mFormat = nullptr;
            return false;
        }
    }

    if (mCodecType == kAudioCodecAmrWb && !mWbDecoder->prepare()) return false;
    resetPlayoutLocked();
    mOutputStarted = false;
    IMLOGD0("[Start] exit");
    return true;
}

void ImsMediaAudioPlayer::Stop()
{
    IMLOGD0("[Stop] enter");
    std::lock_guard<std::mutex> guard(mMutex);
    if (mDownlinkMeter) mDownlinkMeter->finish();
    if ((mCodecType == kAudioCodecAmr || mCodecType == kAudioCodecAmrWb) && (mCodec != nullptr))
    {
        AMediaCodec_stop(mCodec);
        AMediaCodec_delete(mCodec);
        mCodec = nullptr;
    }

    if ((mCodecType == kAudioCodecAmr || mCodecType == kAudioCodecAmrWb) && (mFormat != nullptr))
    {
        AMediaFormat_delete(mFormat);
        mFormat = nullptr;
    }

    if (mAudioStream != nullptr)
    {
        aaudio_stream_state_t inputState = AAUDIO_STREAM_STATE_STOPPING;
        aaudio_stream_state_t nextState = AAUDIO_STREAM_STATE_UNINITIALIZED;
        aaudio_result_t result = AAudioStream_requestStop(mAudioStream);

        if (result != AAUDIO_OK)
        {
            IMLOGE1("[Stop] Error stop stream[%s]", AAudio_convertResultToText(result));
        }

        // TODO: if it causes extra delay in stop, optimize later
        result = AAudioStream_waitForStateChange(
                mAudioStream, inputState, &nextState, AAUDIO_STATE_TIMEOUT_NANO);

        if (result != AAUDIO_OK)
        {
            IMLOGE1("[Stop] Error stop stream[%s]", AAudio_convertResultToText(result));
        }

        IMLOGI1("[Stop] stream state[%s]", AAudio_convertStreamStateToText(nextState));

        AAudioStream_close(mAudioStream);
        mAudioStream = nullptr;
    }

    IMLOGD0("[Stop] exit ");
}

void ImsMediaAudioPlayer::resetPlayoutLocked()
{
    mWbDecoder->reset(); mPlayout.reset(); mReadyHead=0; mReadyCount=0;
    mInputSerial=0; mMissedSlots=0; mLate=0; mInDtx=true;
    for (auto& p : mReady) p.data.fill(0);
    mCodecKinds.fill(AudioPlayout::Cng);
    if (mCodec) AMediaCodec_flush(mCodec);
    if (mDownlinkMeter) mDownlinkMeter->restart();
}

void ImsMediaAudioPlayer::ResetPlayout()
{
    std::lock_guard<std::mutex> guard(mMutex);
    resetPlayoutLocked();
}

void ImsMediaAudioPlayer::NoteMissedSlots(uint32_t count) { mMissedSlots += count; }
void ImsMediaAudioPlayer::NoteLate(uint32_t count) { mLate += count; }

bool ImsMediaAudioPlayer::onDataFrame(uint8_t* buffer, uint32_t size, FrameType frameType,
        bool /*hasNextFrame*/, uint8_t /*nextFrameByte*/)
{
    std::lock_guard<std::mutex> guard(mMutex);
    if (!mAudioStream || (mSamplingRate != 8000 && mSamplingRate != 16000)) return false;
    const size_t quantum = mSamplingRate / 50;
    const bool qualityLost = frameType == SPEECH && buffer && size && !(buffer[0] & 4);
    if (frameType == SID) mInDtx = true;
    else if (frameType == SPEECH && buffer && size && !qualityLost) mInDtx = false;
    AudioPlayout::Kind kind = frameType == SPEECH ? AudioPlayout::Decoded
            : frameType == LOST || (frameType == NO_DATA && !mInDtx)
                    ? AudioPlayout::Plc : AudioPlayout::Cng;
    if ((qualityLost || frameType==LOST) && mInDtx) kind = AudioPlayout::Cng;
    else if (qualityLost) kind = AudioPlayout::Plc;
    const int16_t* decoded = nullptr;
    if (mCodecType == kAudioCodecAmrWb) {
        decoded = mWbDecoder->decode(buffer, size, frameType);
        if (mWbDecoder->comfortNoise()) { kind = AudioPlayout::Cng; mInDtx = true; }
    } else if (mCodecType == kAudioCodecAmr && mCodec) {
        if (frameType == SPEECH || frameType == SID || (buffer && size)) decodeAmr(buffer,size,kind);
        else {
            uint8_t noData = 0x7c;
            decodeAmr(&noData,1,kind);
        }
        while (frameType==SPEECH && mReadyCount && mReady[mReadyHead].kind==AudioPlayout::Cng) {
            mReadyHead=(mReadyHead+1)%mReady.size();--mReadyCount;
        }
        while (mReadyCount && mReady[mReadyHead].serial+2 < mInputSerial) {
            mReadyHead=(mReadyHead+1)%mReady.size(); --mReadyCount; ++mLate;
        }
        if (mReadyCount) {
            decoded = mReady[mReadyHead].data.data(); kind = mReady[mReadyHead].kind;
        }
    }
    if (!decoded && kind == AudioPlayout::Decoded) kind = AudioPlayout::Plc;
    if (!mOutputStarted) {
        const int16_t* prime = mPlayout.render(nullptr,0,AudioPlayout::Cng,quantum);
        // Queue a bounded target refill before enabling consumption. This is not burst replay.
        int primed=0;
        for (unsigned i=0; i<mPrimeSlots; ++i) {
            int n=AAudioStream_write(mAudioStream,prime,quantum,0);
            if (n<0) break;
            primed += n;
        }
        if (mDownlinkMeter) mDownlinkMeter->primed(primed);
        const aaudio_result_t started = AAudioStream_requestStart(mAudioStream);
        if (started != AAUDIO_OK) {
            // Retried on the next slot; log the first failure and then about every 5 s.
            if (mStartFailures++ % 250 == 0) {
                IMLOGW2("[onDataFrame] output start failed[%s], attempts[%u]",
                        AAudio_convertResultToText(started), mStartFailures);
            }
            return false;
        }
        mOutputStarted=true;
    }
    const int16_t* pcm = mPlayout.render(decoded, decoded ? quantum : 0, kind, quantum);
    if (mCodecType == kAudioCodecAmr && mReadyCount) {
        mReadyHead=(mReadyHead+1)%mReady.size();--mReadyCount;
    }
    if (!pcm) return false;
    if (mDownlinkMeter) {
        mDownlinkMeter->pcm(pcm,quantum,mSamplingRate,1,AAudioStream_getSampleRate(mAudioStream),
                            AAudioStream_getChannelCount(mAudioStream),AAudioStream_getDeviceId(mAudioStream));
        mDownlinkMeter->slot(kind, mLate.exchange(0), qualityLost || frameType==LOST || (frameType==NO_DATA && !mInDtx), mMissedSlots.exchange(0));
    }
    // AAudio's timeout is nanoseconds. Total sink wait is bounded to 5 ms.
    int written=AAudioStream_write(mAudioStream,pcm,quantum,5000000);
    if (mDownlinkMeter) {
        mDownlinkMeter->written(quantum,written,AAudioStream_getXRunCount(mAudioStream));
        mDownlinkMeter->depth(mJitterTarget,mJitterDepth,
                AAudioStream_getFramesWritten(mAudioStream)-AAudioStream_getFramesRead(mAudioStream));
    }
    return buffer && size && decoded && written==int(quantum);
}

bool ImsMediaAudioPlayer::decodeAmr(uint8_t* buffer, uint32_t size, AudioPlayout::Kind kind)
{
    if (!buffer || !size) return false;
    const uint64_t submitted = mInputSerial++; // slot clock advances even if the codec is full
    auto index=AMediaCodec_dequeueInputBuffer(mCodec,CODEC_TIMEOUT_US);
    if (index>=0) {
        size_t capacity=0;auto input=AMediaCodec_getInputBuffer(mCodec,index,&capacity);
        if (input && size<=capacity) {
            std::memcpy(input, buffer, size);
            mCodecKinds[submitted%mCodecKinds.size()] = kind;
            AMediaCodec_queueInputBuffer(mCodec,index,0,size,submitted*20000,0);
        } else { AMediaCodec_queueInputBuffer(mCodec,index,0,0,mInputSerial*20000,0); }
    }
    for (unsigned drain=0;drain<4;++drain) {
        AMediaCodecBufferInfo info{};
        index=AMediaCodec_dequeueOutputBuffer(mCodec,&info,CODEC_TIMEOUT_US);
        if (index==AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            if (mFormat) AMediaFormat_delete(mFormat);
            mFormat=AMediaCodec_getOutputFormat(mCodec); continue;
        }
        if (index<0) break;
        size_t capacity=0;auto output=AMediaCodec_getOutputBuffer(mCodec,index,&capacity);
        const size_t bytes=size_t(mSamplingRate/50)*sizeof(int16_t);
        uint64_t serial=info.presentationTimeUs>=0 ? uint64_t(info.presentationTimeUs)/20000 : 0;
        if (output && info.offset==0 && info.size==int(bytes) && bytes<=capacity &&
                mReadyCount<mReady.size() && serial+2>=mInputSerial) {
            auto& slot=mReady[(mReadyHead+mReadyCount)%mReady.size()];
            std::memcpy(slot.data.data(),output,bytes);
            slot.serial=serial; slot.kind=mCodecKinds[serial%mCodecKinds.size()];++mReadyCount;
        } else { ++mLate; }
        AMediaCodec_releaseOutputBuffer(mCodec,index,false);
    }
    return true;
}

// TODO: Integration with libEVS is required.
bool ImsMediaAudioPlayer::decodeEvs(uint8_t* buffer, uint32_t size)
{
    uint16_t output[PCM_BUFFER_SIZE];
    int decodeSize = 0;

    // TODO: Integration with libEVS is required to decode buffer data.
    (void)buffer;
    (void)size;

    if (!mIsEvsInitialized)
    {
        IMLOGD0("[decodeEvs] Decoder has been initialised");
        mIsEvsInitialized = true;
    }

    if (!mIsFirstFrame)
    {
        IMLOGD0("[decodeEvs] First frame has been decoded");
        mIsFirstFrame = true;
    }

    AAudioStream_write(mAudioStream, output, (decodeSize / 2), 0);
    memset(output, 0, PCM_BUFFER_SIZE);

    return true;
}

void ImsMediaAudioPlayer::openAudioStream()
{
    AAudioStreamBuilder* builder = nullptr;
    aaudio_result_t result = AAudio_createStreamBuilder(&builder);

    if (result != AAUDIO_OK)
    {
        IMLOGE1("[openAudioStream] Error creating stream builder[%s]",
                AAudio_convertResultToText(result));
        return;
    }

    // setup builder
    AAudioStreamBuilder_setInputPreset(builder, AAUDIO_INPUT_PRESET_VOICE_COMMUNICATION);
    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setChannelCount(builder, 1);
    AAudioStreamBuilder_setSampleRate(builder, mSamplingRate);
    // Keep voice calls on AudioFlinger's normal path (SHARED, no
    // performance mode) so the audio policy keeps routing the stream and
    // a mid-call setCommunicationDevice() change, e.g. to a Bluetooth HFP
    // headset, is followed. MMAP streams stay bound to the endpoint they
    // were opened on. Devices without MMAP (gta8) end up on the normal
    // path anyway; this is defensive for devices that enable MMAP. The
    // latency cost is negligible for VoLTE: packetisation and the jitter
    // buffer dominate.
    AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_NONE);
    AAudioStreamBuilder_setUsage(builder, AAUDIO_USAGE_VOICE_COMMUNICATION);
    AAudioStreamBuilder_setErrorCallback(builder, audioErrorCallback, this);

    // open stream
    result = AAudioStreamBuilder_openStream(builder, &mAudioStream);
    AAudioStreamBuilder_delete(builder);
    if (result == AAUDIO_OK && !configurePlayoutBuffer())
    {
        AAudioStream_close(mAudioStream);
        mAudioStream = nullptr;
        return;
    }

    if (result == AAUDIO_OK && mDownlinkMeter)
    {
        mDownlinkMeter->restart();
    }

    if (result != AAUDIO_OK)
    {
        IMLOGE1("[openAudioStream] Failed to openStream. Error[%s]",
                AAudio_convertResultToText(result));
        if (mAudioStream != nullptr)
        {
            AAudioStream_close(mAudioStream);
        }
        mAudioStream = nullptr;
    }
}

bool ImsMediaAudioPlayer::configurePlayoutBuffer()
{
    const int32_t slot = mSamplingRate / 50;
    const int32_t burst = AAudioStream_getFramesPerBurst(mAudioStream);
    const int32_t capacity = AAudioStream_getBufferCapacityInFrames(mAudioStream);
    const AudioPlayoutBufferPlan plan = PlanAudioPlayoutBuffer(slot, burst, capacity);
    const int32_t granted =
            plan.valid ? AAudioStream_setBufferSizeInFrames(mAudioStream, plan.bufferFrames) : 0;

    mPrimeSlots = AudioPlayoutPrimeSlots(slot, burst, granted);
    mStartFailures = 0;
    IMLOGI7("[openAudioStream] playout perf[%d] rate[%d] slot[%d] burst[%d] capacity[%d] "
            "buffer[%d] prime[%d]",
            AAudioStream_getPerformanceMode(mAudioStream), AAudioStream_getSampleRate(mAudioStream),
            slot, burst, capacity, granted, mPrimeSlots);

    if (!plan.valid || granted < plan.minimumFrames)
    {
        IMLOGE2("[openAudioStream] insufficient playout capacity[%d], need[%d]", capacity,
                plan.minimumFrames);
        return false;
    }

    return true;
}

void ImsMediaAudioPlayer::restartAudioStream()
{
    std::lock_guard<std::mutex> guard(mMutex);

    if (mAudioStream == nullptr)
    {
        return;
    }

    AAudioStream_requestStop(mAudioStream);
    AAudioStream_close(mAudioStream);

    mAudioStream = nullptr;
    openAudioStream();

    if (mAudioStream == nullptr)
    {
        return;
    }

    resetPlayoutLocked();
    mOutputStarted=false;
}

void ImsMediaAudioPlayer::audioErrorCallback(
        AAudioStream* stream, void* userData, aaudio_result_t error)
{
    if (stream == nullptr || userData == nullptr)
    {
        return;
    }

    aaudio_stream_state_t streamState = AAudioStream_getState(stream);
    IMLOGW2("[errorCallback] error[%s], state[%d]", AAudio_convertResultToText(error), streamState);

    if (error == AAUDIO_ERROR_DISCONNECTED)
    {
        // Handle stream restart on a separate thread
        std::thread streamRestartThread(&ImsMediaAudioPlayer::restartAudioStream,
                reinterpret_cast<ImsMediaAudioPlayer*>(userData));
        streamRestartThread.detach();
    }
}
