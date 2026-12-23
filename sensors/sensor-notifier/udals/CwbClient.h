/*
 * Copyright (C) 2026 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

#include "UDalsBleedCompensator.h"

struct AHardwareBuffer;
struct native_handle;

namespace aidl::vendor::qti::hardware::display::config {
class IDisplayConfig;
}
class CwbCallbackHandler;

class CwbClient {
  public:
    CwbClient(UdalsGeometry geo, std::shared_ptr<UDalsBleedCompensator> compensator);
    ~CwbClient();
    CwbClient(const CwbClient&) = delete;
    CwbClient& operator=(const CwbClient&) = delete;
    CwbClient(CwbClient&&) = delete;
    CwbClient& operator=(CwbClient&&) = delete;

    bool start();
    void stop();
    void notifyBacklightChanged();
    void onRawSensorSample(const UdalsChannels& raw, float uncompLux, int64_t sampleTimeNs);

  private:
    using SteadyClock = std::chrono::steady_clock;
    using TimePoint = SteadyClock::time_point;

    enum class CaptureResult : uint8_t {
        kSuccess,
        kFailed,
        kAborted,
    };

    enum class SessionMode : uint8_t {
        kStopped,
        kActive,
        kLockout,
        kPaused,
    };

    struct AnchorSample {
        UdalsChannels channels{};
        std::optional<UdalsChannels> bleed;
        float uncompLux = 0.0f;
        int64_t sampleTimeNs = 0;
    };

    struct SensorReading {
        UdalsChannels channels{};
        float uncompLux = 0.0f;
        int64_t sampleTimeNs = 0;
        TimePoint time{};
    };

    struct HardwareBufferDeleter {
        void operator()(AHardwareBuffer* buffer) const;
    };

    struct SessionState {
        SessionMode mode = SessionMode::kStopped;
        bool captureRequested = false;
        bool aboveBleedRelevantLux = false;
        bool seedAnchorOnNextSample = false;
        uint32_t sustainedDeltaCount = 0;
        int8_t sustainedDeltaSign = 0;
        int8_t pendingTransitionDir = 0;
        uint32_t lockoutProbeShift = 0;
        std::optional<SensorReading> latestSample;
        std::optional<AnchorSample> anchor;
        TimePoint sustainedStartTime{};

        void clearSustainedDelta() {
            sustainedDeltaCount = 0;
            sustainedDeltaSign = 0;
            sustainedStartTime = {};
        }

        void clearTriggerTracking() {
            clearSustainedDelta();
            pendingTransitionDir = 0;
        }
    };

    struct CaptureTimingState {
        uint32_t initFailures = 0;
        uint32_t consecutiveErrors = 0;
        uint32_t pendingStuckCount = 0;
        uint32_t pendingStuckResets = 0;
        std::optional<TimePoint> lastDispatchTime;
        std::optional<TimePoint> retryAfter;
        std::optional<TimePoint> lastLockoutProbeTime;
    };

    void captureWorkerThread();
    bool hasActiveBacklight() const;
    bool isActiveGen(uint64_t gen) const;
    bool canRunWorkerLocked() const;
    bool evaluateTriggerLocked(const UdalsChannels& raw, float uncompLux, TimePoint now,
                               const std::optional<UdalsChannels>& currentBleed,
                               float* outAnchorUncompLux = nullptr);
    static AnchorSample makeAnchor(const SensorReading& reading,
                                   const std::optional<UdalsChannels>& bleed);
    bool ensureCwbInitializedWorker();
    void releaseCwbWorker();
    bool triggerRefreshWorker();
    CaptureResult requestCwbSample(uint64_t currentGen, bool* outNextCaptureQueued);

    UdalsGeometry mGeo;
    int32_t mRoiWidth;
    int32_t mRoiHeight;

    std::shared_ptr<UDalsBleedCompensator> mCompensator;
    std::atomic<bool> mInvalidRoi{false};

    mutable std::mutex mControlMutex;
    std::condition_variable mCv;
    bool mRunning = false;
    uint64_t mCaptureGen = 0;
    SessionState mSession{};

    // Worker-thread-exclusive buffer, timing, and client state.
    // Declared before mCallbackHandler, mCwbClient, and mWorker so reverse-order
    // destruction releases callbacks and client before AHardwareBuffer_release().
    std::unique_ptr<AHardwareBuffer, HardwareBufferDeleter> mCwbBuffer;
    const struct native_handle* mCwbBufferHandle = nullptr;
    uint32_t mBufferWidth = 0;
    uint32_t mBufferHeight = 0;
    uint32_t mBufferStride = 0;
    uint64_t mLastSeenGen = 0;
    bool mDisplayBoundsChecked = false;
    bool mNeedTeardownRefresh = false;
    std::optional<SensorReading> mPendingDispatchAnchor;
    CaptureTimingState mTiming{};

    std::shared_ptr<aidl::vendor::qti::hardware::display::config::IDisplayConfig> mCwbClient;
    std::shared_ptr<CwbCallbackHandler> mCallbackHandler;
    std::thread mWorker;
};
