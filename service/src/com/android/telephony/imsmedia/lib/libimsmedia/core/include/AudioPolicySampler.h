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

#ifndef AUDIO_POLICY_SAMPLER_H
#define AUDIO_POLICY_SAMPLER_H

#include <array>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <pthread.h>
#include <thread>

/*
 * Runs audio policy queries for the telemetry on a worker thread, so a stalled audioserver
 * never delays the RTCP timer. post() only swaps a job into a slot under a mutex that the
 * worker never holds while a job runs. The worker owns its state, so destruction does not
 * wait for a binder call in flight.
 */
class AudioPolicySampler
{
public:
    enum Slot
    {
        kSlotUplink = 0,
        kSlotDownlink,
        kSlotCount
    };

    AudioPolicySampler() :
            mState(std::make_shared<State>())
    {
        std::thread(&State::run, mState).detach();
    }

    ~AudioPolicySampler()
    {
        {
            std::lock_guard<std::mutex> guard(mState->lock);
            mState->stop = true;
        }
        mState->wake.notify_one();
    }

    AudioPolicySampler(const AudioPolicySampler&) = delete;
    AudioPolicySampler& operator=(const AudioPolicySampler&) = delete;

    // The latest job per slot wins; one still queued for that slot is dropped.
    void post(Slot slot, std::function<void()> job)
    {
        {
            std::lock_guard<std::mutex> guard(mState->lock);
            mState->jobs[slot] = std::move(job);
        }
        mState->wake.notify_one();
    }

private:
    struct State
    {
        std::mutex lock;
        std::condition_variable wake;
        std::array<std::function<void()>, kSlotCount> jobs;
        bool stop = false;

        bool pending() const
        {
            for (const auto& job : jobs)
            {
                if (job)
                {
                    return true;
                }
            }
            return false;
        }

        void run()
        {
            pthread_setname_np(pthread_self(), "ImsAudioPolicy");
            std::unique_lock<std::mutex> guard(lock);

            for (;;)
            {
                wake.wait(guard, [this] { return stop || pending(); });

                for (auto& slot : jobs)
                {
                    if (stop)
                    {
                        return;
                    }

                    std::function<void()> job = std::move(slot);
                    slot = nullptr;

                    if (job)
                    {
                        guard.unlock();
                        job();
                        guard.lock();
                    }
                }
            }
        }
    };

    std::shared_ptr<State> mState;
};

#endif
