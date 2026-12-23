/*
 * Copyright (C) 2026 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "UDalsCwbClient"

#include "CwbClient.h"

#include <aidl/vendor/qti/hardware/display/config/BnDisplayConfigCallback.h>
#include <aidl/vendor/qti/hardware/display/config/IDisplayConfig.h>
#include <aidlcommonsupport/NativeHandle.h>
#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/hardware_buffer.h>
#include <pthread.h>
#include <vndk/hardware_buffer.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

using aidl::android::hardware::common::NativeHandle;
using aidl::vendor::qti::hardware::display::config::Attributes;
using aidl::vendor::qti::hardware::display::config::BnDisplayConfigCallback;
using aidl::vendor::qti::hardware::display::config::CameraSmoothOp;
using aidl::vendor::qti::hardware::display::config::Concurrency;
using aidl::vendor::qti::hardware::display::config::DisplayType;
using aidl::vendor::qti::hardware::display::config::IDisplayConfig;
using aidl::vendor::qti::hardware::display::config::Rect;
using aidl::vendor::qti::hardware::display::config::TUIEventType;

namespace {

constexpr int32_t kPrimaryDisplayId = static_cast<int32_t>(DisplayType::PRIMARY);
// Above 15,000 lux direct sunlight, screen bleed is negligible; 13,500 lux exit hysteresis
// prevents boundary chatter near the cutoff.
constexpr float kMaxBleedRelevantLuxEnter = 15000.0f;
constexpr float kMaxBleedRelevantLuxExit = 13500.0f;
// Trigger thresholds stay tighter than AOSP HysteresisLevels so bleed refreshes before
// auto-brightness reacts; 25/12 count floors reject sensor noise at low DBV.
constexpr float kMinTriggerDeltaLux = 1.5f;
constexpr float kSustainedMinTriggerDeltaLux = 0.40f;
constexpr uint32_t kSustainedLowLuxSamples = 2u;
constexpr auto kSustainedMinDuration = std::chrono::milliseconds(80);
constexpr float kMaxTriggerDeltaLux = 250.0f;
constexpr float kTriggerRelativeDelta = 0.08f;
constexpr double kChannelImmediateRelativeDelta = 0.12;
constexpr double kChannelImmediateMinDelta = 25.0;
constexpr double kChannelSustainedRelativeDelta = 0.08;
constexpr double kChannelSustainedMinDelta = 12.0;
constexpr auto kMinDispatchInterval = std::chrono::milliseconds(100);
constexpr auto kRetryBackoffInterval = std::chrono::milliseconds(250);
// 40 ms covers ~2-4 vsync frames before poking refreshScreen(); 100 ms waits for poked frame.
constexpr auto kInitialWaitTimeout = std::chrono::milliseconds(40);
constexpr auto kPokeWaitTimeout = std::chrono::milliseconds(100);
constexpr auto kDrainTimeout = std::chrono::milliseconds(150);
// Exponential DRM/lockout probe backoff: 2 s -> 4 s -> 8 s after 3 consecutive failures.
constexpr auto kLockoutProbeBaseInterval = std::chrono::seconds(2);
constexpr uint32_t kMaxLockoutProbeShift = 2u;
constexpr uint32_t kLockoutThreshold = 3u;
constexpr uint32_t kMaxPendingStuckResets = 2u;

struct ScopedHardwareBufferLock {
    ScopedHardwareBufferLock(AHardwareBuffer* buffer, uint64_t usage) : mBuffer(buffer) {
        if (mBuffer != nullptr) {
            void* addr = nullptr;
            if (AHardwareBuffer_lock(mBuffer, usage, -1, nullptr, &addr) == 0) {
                if (addr != nullptr) {
                    mAddr = addr;
                } else {
                    LOG(ERROR) << "AHardwareBuffer_lock succeeded with null address";
                    AHardwareBuffer_unlock(mBuffer, nullptr);
                }
            }
        }
    }

    ~ScopedHardwareBufferLock() {
        if (mAddr != nullptr && mBuffer != nullptr) {
            AHardwareBuffer_unlock(mBuffer, nullptr);
        }
    }

    ScopedHardwareBufferLock(const ScopedHardwareBufferLock&) = delete;
    ScopedHardwareBufferLock& operator=(const ScopedHardwareBufferLock&) = delete;

    void* address() const { return mAddr; }

  private:
    AHardwareBuffer* mBuffer = nullptr;
    void* mAddr = nullptr;
};

}  // namespace

class CwbCallbackHandler : public BnDisplayConfigCallback {
  public:
    ndk::ScopedAStatus notifyCWBBufferDone(int32_t error,
                                           const NativeHandle& /* buffer */) override {
        std::lock_guard<std::mutex> lock(mMutex);
        if (!mPending) {
            return ndk::ScopedAStatus::ok();
        }
        mError = error;
        mDone = true;
        mPending = false;
        mCv.notify_all();
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus notifyQsyncChange(bool, int32_t, int32_t) override {
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus notifyIdleStatus(bool) override { return ndk::ScopedAStatus::ok(); }

    ndk::ScopedAStatus notifyCameraSmoothInfo(CameraSmoothOp, int32_t) override {
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus notifyResolutionChange(int32_t, const Attributes&) override {
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus notifyFpsMitigation(int32_t, const Attributes&, Concurrency) override {
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus notifyTUIEventDone(int32_t, DisplayType, TUIEventType) override {
        return ndk::ScopedAStatus::ok();
    }

    bool prepareForCapture(uint64_t gen) {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mAbortedGen >= gen) {
            return false;
        }
        mPostedGen = gen;
        mDone = false;
        mError = 0;
        mPending = true;
        return true;
    }

    void cancelPending() {
        std::lock_guard<std::mutex> lock(mMutex);
        mPending = false;
        mDone = false;
    }

    enum class Status : uint8_t {
        kIdle,
        kReady,
        kPendingCurrent,
        kPendingStale,
    };

    bool isPending() const {
        std::lock_guard<std::mutex> lock(mMutex);
        return mPending;
    }

    Status pollStatus(uint64_t currentGen, int32_t* outError) {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mDone) {
            mDone = false;
            if (mPostedGen == currentGen) {
                *outError = mError;
                return Status::kReady;
            }
        }
        if (mPending) {
            return (mPostedGen == currentGen) ? Status::kPendingCurrent : Status::kPendingStale;
        }
        return Status::kIdle;
    }

    bool waitForDone(std::chrono::milliseconds timeout, uint64_t currentGen, int32_t* outError) {
        std::unique_lock<std::mutex> lock(mMutex);
        if (!mCv.wait_for(lock, timeout, [this, currentGen] {
                return (mDone && mPostedGen == currentGen) || mAbortedGen >= currentGen;
            })) {
            return false;
        }
        if (mAbortedGen >= currentGen || !mDone || mPostedGen != currentGen) {
            return false;
        }
        *outError = mError;
        mDone = false;
        return true;
    }

    void abort(uint64_t gen) {
        std::lock_guard<std::mutex> lock(mMutex);
        if (gen > mAbortedGen) {
            mAbortedGen = gen;
            mCv.notify_all();
        }
    }

    bool waitForDrain(std::chrono::milliseconds timeout, uint64_t currentGen) {
        std::unique_lock<std::mutex> lock(mMutex);
        mCv.wait_for(lock, timeout,
                     [this, currentGen] { return !mPending || mAbortedGen >= currentGen; });
        return !mPending;
    }

  private:
    mutable std::mutex mMutex;
    std::condition_variable mCv;
    uint64_t mPostedGen = 0;
    uint64_t mAbortedGen = 0;
    bool mDone = false;
    bool mPending = false;
    int32_t mError = 0;
};

void CwbClient::HardwareBufferDeleter::operator()(AHardwareBuffer* buffer) const {
    if (buffer != nullptr) {
        AHardwareBuffer_release(buffer);
    }
}

CwbClient::CwbClient(UdalsGeometry geo, std::shared_ptr<UDalsBleedCompensator> compensator)
    : mGeo(geo),
      mRoiWidth(geo.roiRight - geo.roiLeft),
      mRoiHeight(geo.roiBottom - geo.roiTop),
      mCompensator(std::move(compensator)) {
    CHECK(mCompensator != nullptr) << "CwbClient requires a non-null compensator";
}

CwbClient::~CwbClient() {
    std::shared_ptr<CwbCallbackHandler> cb;
    uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lock(mControlMutex);
        mRunning = false;
        mSession = {};
        gen = ++mCaptureGen;
        cb = mCallbackHandler;
    }

    if (cb != nullptr) {
        cb->abort(gen);
    }

    mCv.notify_all();

    if (mWorker.joinable()) {
        mWorker.join();
    }

    releaseCwbWorker();
}

bool CwbClient::hasActiveBacklight() const {
    return mCompensator->getBacklight() > 0;
}

bool CwbClient::isActiveGen(uint64_t gen) const {
    std::lock_guard<std::mutex> lock(mControlMutex);
    return mRunning && mSession.mode != SessionMode::kStopped &&
           mSession.mode != SessionMode::kPaused && mCaptureGen == gen;
}

bool CwbClient::canRunWorkerLocked() const {
    return (mSession.mode == SessionMode::kActive || mSession.mode == SessionMode::kLockout) &&
           !mInvalidRoi.load(std::memory_order_relaxed) && hasActiveBacklight() &&
           !mSession.aboveBleedRelevantLux &&
           (mSession.captureRequested || mSession.mode == SessionMode::kLockout);
}

void CwbClient::notifyBacklightChanged() {
    std::lock_guard<std::mutex> lock(mControlMutex);
    if (mRunning && canRunWorkerLocked()) {
        mCv.notify_all();
    }
}

bool CwbClient::evaluateTriggerLocked(const UdalsChannels& raw, float uncompLux, TimePoint now,
                                      const std::optional<UdalsChannels>& currentBleed,
                                      float* outAnchorUncompLux) {
    if (!mSession.anchor) {
        if (outAnchorUncompLux != nullptr) {
            *outAnchorUncompLux = uncompLux;
        }
        mSession.clearTriggerTracking();
        return true;
    }

    // Re-project the anchored ambient estimate through the current DBV's modeled bleed so smooth
    // brightness ramps on a static screen do not trigger spurious CWB storms.
    UdalsChannels refRaw = mSession.anchor->channels;
    float refLux = mSession.anchor->uncompLux;
    if (mSession.anchor->bleed && currentBleed) {
        // Additive ambient projection when raw >= bleed, proportional scaling when the model
        // over-predicts bleed (raw < bleed) so static-screen DBV ramps stay anchored without
        // clamping refRaw to zero.
        for (size_t i = 0; i < 4; ++i) {
            const double anchorRaw = mSession.anchor->channels[i];
            const double anchorBleed = (*mSession.anchor->bleed)[i];
            if (anchorRaw >= anchorBleed) {
                refRaw[i] = (anchorRaw - anchorBleed) + (*currentBleed)[i];
            } else {
                refRaw[i] = (*currentBleed)[i] * (anchorRaw / anchorBleed);
            }
        }
        const float projectedLux = mCompensator->computeUncompensatedLux(refRaw);
        if (std::isfinite(projectedLux) && projectedLux >= 0.0f) {
            refLux = projectedLux;
        } else {
            refRaw = mSession.anchor->channels;
        }
    }
    if (outAnchorUncompLux != nullptr) {
        *outAnchorUncompLux = refLux;
    }

    const float luxDelta = uncompLux - refLux;
    const float absLuxDelta = std::fabs(luxDelta);
    const float immediateLuxThreshold =
            std::clamp(kTriggerRelativeDelta * refLux, kMinTriggerDeltaLux, kMaxTriggerDeltaLux);
    const float sustainedLuxThreshold = std::clamp(
            kTriggerRelativeDelta * refLux, kSustainedMinTriggerDeltaLux, kMaxTriggerDeltaLux);

    // Also watch raw (C, R, G, B) count deltas because negative R/B lux weights can let
    // large screen color flips keep uncompensated scalar lux nearly constant.
    bool immediateChannelShift = false;
    bool sustainedChannelShift = false;
    double maxRelChanDelta = 0.0;
    double dominantChanDelta = 0.0;
    for (size_t i = 0; i < 4; ++i) {
        const double chAnchor = refRaw[i];
        const double chDelta = raw[i] - chAnchor;
        const double absChDelta = std::fabs(chDelta);
        const double immChThresh =
                std::max(kChannelImmediateRelativeDelta * chAnchor, kChannelImmediateMinDelta);
        const double sustChThresh =
                std::max(kChannelSustainedRelativeDelta * chAnchor, kChannelSustainedMinDelta);
        if (absChDelta >= immChThresh) {
            immediateChannelShift = true;
        }
        if (absChDelta >= sustChThresh) {
            sustainedChannelShift = true;
            const double rel = absChDelta / std::max(chAnchor, 1.0);
            if (rel > maxRelChanDelta) {
                maxRelChanDelta = rel;
                dominantChanDelta = chDelta;
            }
        }
    }

    if (absLuxDelta >= immediateLuxThreshold || immediateChannelShift) {
        mSession.clearSustainedDelta();
        mSession.pendingTransitionDir = (absLuxDelta >= immediateLuxThreshold)
                                                ? ((luxDelta > 0.0f) ? 1 : -1)
                                                : ((dominantChanDelta >= 0.0) ? 1 : -1);
        return true;
    }
    if (absLuxDelta >= sustainedLuxThreshold || sustainedChannelShift) {
        const int8_t sign = (absLuxDelta >= sustainedLuxThreshold)
                                    ? ((luxDelta > 0.0f) ? 1 : -1)
                                    : ((dominantChanDelta >= 0.0) ? 1 : -1);
        if (sign == mSession.sustainedDeltaSign && mSession.sustainedDeltaCount > 0) {
            ++mSession.sustainedDeltaCount;
        } else {
            mSession.sustainedDeltaSign = sign;
            mSession.sustainedDeltaCount = 1;
            mSession.sustainedStartTime = now;
        }
        if (mSession.pendingTransitionDir != 0 && mSession.pendingTransitionDir != sign) {
            mSession.pendingTransitionDir = 0;
        }
        if (mSession.sustainedDeltaCount >= kSustainedLowLuxSamples &&
            (now - mSession.sustainedStartTime) >= kSustainedMinDuration) {
            mSession.clearSustainedDelta();
            mSession.pendingTransitionDir = sign;
            return true;
        }
        return false;
    }

    mSession.clearTriggerTracking();
    return false;
}

CwbClient::AnchorSample CwbClient::makeAnchor(const SensorReading& reading,
                                              const std::optional<UdalsChannels>& bleed) {
    return {reading.channels, bleed, reading.uncompLux, reading.sampleTimeNs};
}

void CwbClient::onRawSensorSample(const UdalsChannels& raw, float uncompLux, int64_t sampleTimeNs) {
    if (!std::isfinite(uncompLux) || uncompLux < 0.0f ||
        mInvalidRoi.load(std::memory_order_relaxed)) {
        return;
    }
    for (double ch : raw) {
        if (!std::isfinite(ch) || ch < 0.0) {
            return;
        }
    }

    const auto ctx = mCompensator->getSampleEvalContext(sampleTimeNs);
    bool shouldNotify = false;
    int8_t pendingDir = 0;
    float anchorUncompLux = uncompLux;
    {
        std::lock_guard<std::mutex> lock(mControlMutex);
        if (!mRunning || mSession.mode == SessionMode::kStopped ||
            mSession.mode == SessionMode::kPaused) {
            return;
        }
        auto now = SteadyClock::now();
        const bool highAmbient = mSession.aboveBleedRelevantLux
                                         ? (uncompLux >= kMaxBleedRelevantLuxExit)
                                         : (uncompLux >= kMaxBleedRelevantLuxEnter);
        if (highAmbient) {
            const bool enteredHighAmbient = !mSession.aboveBleedRelevantLux;
            mSession.aboveBleedRelevantLux = true;
            mSession.latestSample.reset();
            mSession.anchor.reset();
            mSession.seedAnchorOnNextSample = false;
            mSession.captureRequested = false;
            mSession.clearTriggerTracking();
            if (enteredHighAmbient) {
                // Drop stale indoor screen RGB under mControlMutex so an in-flight capture
                // cannot commit before the bypass flag is observed.
                mCompensator->clearSample();
            }
            shouldNotify = enteredHighAmbient;
        } else {
            const bool resumedFromHighLux = mSession.aboveBleedRelevantLux;
            mSession.aboveBleedRelevantLux = false;
            mSession.latestSample = SensorReading{raw, uncompLux, sampleTimeNs, now};
            if (mSession.mode == SessionMode::kLockout) {
                mSession.clearTriggerTracking();
                if (resumedFromHighLux) {
                    mSession.lockoutProbeShift = 0;
                    shouldNotify = true;
                }
            } else if (mSession.seedAnchorOnNextSample) {
                mSession.anchor = makeAnchor(*mSession.latestSample, ctx.currentBleed);
                mSession.seedAnchorOnNextSample = false;
                mSession.clearTriggerTracking();
            } else {
                if (evaluateTriggerLocked(raw, uncompLux, now, ctx.currentBleed,
                                          &anchorUncompLux) &&
                    !mSession.captureRequested) {
                    mSession.captureRequested = true;
                    shouldNotify = true;
                }

                if (hasActiveBacklight()) {
                    if (mSession.pendingTransitionDir != 0) {
                        pendingDir = mSession.pendingTransitionDir;
                    } else if (mSession.sustainedDeltaCount > 0) {
                        pendingDir = mSession.sustainedDeltaSign;
                    }
                }
            }
        }
    }
    mCompensator->updateTransitionHold(pendingDir, uncompLux, anchorUncompLux, ctx.sampleSeq,
                                       sampleTimeNs);
    if (shouldNotify) {
        mCv.notify_one();
    }
}

bool CwbClient::triggerRefreshWorker() {
    if (mCwbClient != nullptr) {
        ndk::ScopedAStatus status = mCwbClient->refreshScreen();
        if (!status.isOk() && status.getStatus() == STATUS_DEAD_OBJECT) {
            releaseCwbWorker();
            return false;
        }
    }
    return true;
}

bool CwbClient::ensureCwbInitializedWorker() {
    if (mInvalidRoi.load(std::memory_order_relaxed) || mGeo.roiLeft < 0 || mGeo.roiTop < 0 ||
        mRoiWidth <= 0 || mRoiHeight <= 0) {
        return false;
    }

    if (mCwbClient != nullptr && mCwbBufferHandle != nullptr) {
        return true;
    }

    if (mCwbClient == nullptr) {
        static std::once_flag sBinderThreadPoolOnce;
        std::call_once(sBinderThreadPoolOnce, []() {
            ABinderProcess_setThreadPoolMaxThreadCount(1);
            ABinderProcess_startThreadPool();
        });

        const std::string instance = std::string(IDisplayConfig::descriptor) + "/default";
        ndk::SpAIBinder binder(AServiceManager_checkService(instance.c_str()));
        std::shared_ptr<IDisplayConfig> client = IDisplayConfig::fromBinder(binder);
        if (client == nullptr) {
            uint32_t attempt = ++mTiming.initFailures;
            LOG(WARNING) << "Failed to connect to " << instance << " (attempt " << attempt << ")";
            releaseCwbWorker();
            return false;
        }
        auto callbackHandler = ndk::SharedRefBase::make<CwbCallbackHandler>();
        {
            std::lock_guard<std::mutex> lock(mControlMutex);
            mCallbackHandler = callbackHandler;
        }
        mCwbClient = std::move(client);
    }

    if (!mDisplayBoundsChecked) {
        Attributes attrs{};
        if (!mCwbClient->getActiveBuiltinDisplayAttributes(&attrs).isOk() || attrs.xRes <= 0 ||
            attrs.yRes <= 0) {
            uint32_t attempt = ++mTiming.initFailures;
            LOG(WARNING) << "Failed to query active builtin display attributes (attempt " << attempt
                         << ")";
            releaseCwbWorker();
            return false;
        }
        mDisplayBoundsChecked = true;
        if (mGeo.roiRight > attrs.xRes || mGeo.roiBottom > attrs.yRes) {
            LOG(ERROR) << "UDALS CWB ROI (" << mGeo.roiLeft << "," << mGeo.roiTop << ","
                       << mGeo.roiRight << "," << mGeo.roiBottom
                       << ") exceeds active display resolution " << attrs.xRes << "x" << attrs.yRes
                       << "; disabling CWB";
            mInvalidRoi.store(true, std::memory_order_relaxed);
            releaseCwbWorker();
            return false;
        }
    }

    if (mCwbBuffer == nullptr || mCwbBufferHandle == nullptr) {
        AHardwareBuffer_Desc desc = {
                .width = static_cast<uint32_t>(mRoiWidth),
                .height = static_cast<uint32_t>(mRoiHeight),
                .layers = 1,
                .format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
                .usage = AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN |
                         AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT |
                         AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY,
                .stride = 0,
                .rfu0 = 0,
                .rfu1 = 0,
        };

        AHardwareBuffer* rawBuffer = nullptr;
        if (AHardwareBuffer_allocate(&desc, &rawBuffer) != 0 || rawBuffer == nullptr) {
            uint32_t attempt = ++mTiming.initFailures;
            LOG(WARNING) << "Failed to allocate CWB buffer (attempt " << attempt << ")";
            releaseCwbWorker();
            return false;
        }
        mCwbBuffer.reset(rawBuffer);

        AHardwareBuffer_describe(mCwbBuffer.get(), &desc);
        mBufferWidth = desc.width;
        mBufferHeight = desc.height;
        mBufferStride = desc.stride;
        if (mBufferWidth < static_cast<uint32_t>(mRoiWidth) || mBufferStride < mBufferWidth ||
            mBufferHeight < static_cast<uint32_t>(mRoiHeight)) {
            ++mTiming.initFailures;
            LOG(ERROR) << "Allocated CWB buffer smaller than ROI";
            releaseCwbWorker();
            return false;
        }

        mCwbBufferHandle = AHardwareBuffer_getNativeHandle(mCwbBuffer.get());
        if (mCwbBufferHandle == nullptr) {
            ++mTiming.initFailures;
            LOG(WARNING) << "Failed to get native handle for CWB buffer";
            releaseCwbWorker();
            return false;
        }

        LOG(INFO) << "CWB client initialized successfully: " << mRoiWidth << "x" << mRoiHeight
                  << " stride=" << mBufferStride;
    }

    return true;
}

void CwbClient::releaseCwbWorker() {
    uint64_t abortGen = 0;
    std::shared_ptr<CwbCallbackHandler> retired;
    {
        std::lock_guard<std::mutex> lock(mControlMutex);
        abortGen = mCaptureGen;
        retired = std::move(mCallbackHandler);
    }

    if (retired != nullptr) {
        retired->abort(abortGen);
        retired->cancelPending();
    }

    mPendingDispatchAnchor.reset();
    mNeedTeardownRefresh = false;
    mDisplayBoundsChecked = false;
    mCwbClient.reset();

    mCwbBufferHandle = nullptr;
    mBufferWidth = 0;
    mBufferHeight = 0;
    mBufferStride = 0;
    mCwbBuffer.reset();
}

bool CwbClient::start() {
    if (mInvalidRoi.load(std::memory_order_relaxed)) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mControlMutex);
        ++mCaptureGen;
        mSession = {};
        mSession.mode = SessionMode::kActive;
        mSession.captureRequested = true;
        if (!mRunning) {
            mRunning = true;
            mWorker = std::thread(&CwbClient::captureWorkerThread, this);
        }
    }
    mCv.notify_all();
    return true;
}

void CwbClient::stop() {
    std::shared_ptr<CwbCallbackHandler> cb;
    uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lock(mControlMutex);
        if (!mRunning || mSession.mode == SessionMode::kStopped) {
            return;
        }
        mSession = {};
        gen = ++mCaptureGen;
        cb = mCallbackHandler;
    }

    if (cb != nullptr) {
        cb->abort(gen);
    }
    mCompensator->clearTransitionHold();
    mCv.notify_all();
}

CwbClient::CaptureResult CwbClient::requestCwbSample(uint64_t currentGen,
                                                     bool* outNextCaptureQueued) {
    *outNextCaptureQueued = false;
    std::optional<SensorReading> latestAtEntry;
    {
        std::lock_guard<std::mutex> lock(mControlMutex);
        if (!mRunning || mSession.mode == SessionMode::kStopped ||
            mSession.mode == SessionMode::kPaused || mCaptureGen != currentGen ||
            mSession.aboveBleedRelevantLux || !hasActiveBacklight()) {
            return CaptureResult::kAborted;
        }
        latestAtEntry = mSession.latestSample;
        mSession.clearSustainedDelta();
        mSession.captureRequested = false;
    }

    int32_t cwbError = 0;
    bool bufferReady = false;
    bool wasPending = false;

    if (mCallbackHandler != nullptr) {
        switch (mCallbackHandler->pollStatus(currentGen, &cwbError)) {
            case CwbCallbackHandler::Status::kReady:
                bufferReady = true;
                break;
            case CwbCallbackHandler::Status::kPendingCurrent:
                wasPending = true;
                break;
            case CwbCallbackHandler::Status::kPendingStale: {
                mPendingDispatchAnchor.reset();
                // Drain in-flight pre-sleep capture across off->on wake before dispatching anew.
                if (!triggerRefreshWorker()) {
                    return isActiveGen(currentGen) ? CaptureResult::kFailed
                                                   : CaptureResult::kAborted;
                }
                bool drained = mCallbackHandler->waitForDrain(kDrainTimeout, currentGen);
                if (!isActiveGen(currentGen)) {
                    return CaptureResult::kAborted;
                }
                if (!drained) {
                    // Allocate a fresh buffer (new BUFFER_ID) on the next attempt after drain fail.
                    releaseCwbWorker();
                    return CaptureResult::kFailed;
                }
                break;
            }
            case CwbCallbackHandler::Status::kIdle:
                break;
        }
    }

    if (!bufferReady && !wasPending) {
        if (!ensureCwbInitializedWorker()) {
            return isActiveGen(currentGen) ? CaptureResult::kFailed : CaptureResult::kAborted;
        }

        Rect roiRect = {
                .left = mGeo.roiLeft,
                .top = mGeo.roiTop,
                .right = mGeo.roiRight,
                .bottom = mGeo.roiBottom,
        };

        if (!isActiveGen(currentGen) || !mCallbackHandler->prepareForCapture(currentGen)) {
            return CaptureResult::kAborted;
        }
        mPendingDispatchAnchor = latestAtEntry;
        mTiming.lastDispatchTime = SteadyClock::now();

        ndk::ScopedAStatus status =
                mCwbClient->setCWBOutputBuffer(mCallbackHandler, kPrimaryDisplayId, roiRect, true,
                                               ::android::dupToAidl(mCwbBufferHandle));
        if (!status.isOk()) {
            mCallbackHandler->cancelPending();
            mPendingDispatchAnchor.reset();
            if (status.getStatus() == STATUS_DEAD_OBJECT) {
                releaseCwbWorker();
            }
            return isActiveGen(currentGen) ? CaptureResult::kFailed : CaptureResult::kAborted;
        }
    }

    if (!bufferReady) {
        if (!mCallbackHandler->waitForDone(kInitialWaitTimeout, currentGen, &cwbError)) {
            if (!isActiveGen(currentGen)) {
                return CaptureResult::kAborted;
            }
            if (wasPending) {
                return CaptureResult::kFailed;
            }
            // Idle SurfaceFlinger may defer CWB completion until a commit occurs:
            // poke refreshScreen once and wait immediately without dispatch cooldown.
            if (!triggerRefreshWorker() ||
                !mCallbackHandler->waitForDone(kPokeWaitTimeout, currentGen, &cwbError)) {
                return isActiveGen(currentGen) ? CaptureResult::kFailed : CaptureResult::kAborted;
            }
        }
    }

    if (!isActiveGen(currentGen) || mCwbBuffer == nullptr) {
        return CaptureResult::kAborted;
    }

    const std::optional<SensorReading> dispatchAnchor =
            std::exchange(mPendingDispatchAnchor, std::nullopt);
    if (cwbError != 0) {
        return CaptureResult::kFailed;
    }

    std::optional<UdalsRgb> sampledRgb;
    {
        ScopedHardwareBufferLock scopedLock(mCwbBuffer.get(), AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN);
        if (scopedLock.address() == nullptr) {
            return CaptureResult::kFailed;
        }
        sampledRgb = mCompensator->model().samplePixels(
                static_cast<const uint8_t*>(scopedLock.address()), mBufferWidth, mBufferHeight,
                mBufferStride, mGeo.roiLeft, mGeo.roiTop);
    }
    if (!sampledRgb) {
        return CaptureResult::kFailed;
    }

    {
        std::lock_guard<std::mutex> lock(mControlMutex);
        if (!mRunning || mSession.mode == SessionMode::kStopped ||
            mSession.mode == SessionMode::kPaused || mCaptureGen != currentGen ||
            mSession.aboveBleedRelevantLux) {
            if (mSession.aboveBleedRelevantLux) {
                mNeedTeardownRefresh = true;
            }
            return CaptureResult::kAborted;
        }
        mCompensator->setSampledRgb(*sampledRgb);
        mSession.mode = SessionMode::kActive;
        mSession.lockoutProbeShift = 0;
        mSession.seedAnchorOnNextSample = false;
        mSession.captureRequested = false;
        mSession.clearTriggerTracking();

        if (dispatchAnchor) {
            mSession.anchor = makeAnchor(
                    *dispatchAnchor,
                    mCompensator->getSampleEvalContext(dispatchAnchor->sampleTimeNs).currentBleed);
            if (mSession.latestSample) {
                const auto latestBleed =
                        mCompensator->getSampleEvalContext(mSession.latestSample->sampleTimeNs)
                                .currentBleed;
                mSession.captureRequested = evaluateTriggerLocked(
                        mSession.latestSample->channels, mSession.latestSample->uncompLux,
                        mSession.latestSample->time, latestBleed);
            }
        } else if (mSession.latestSample) {
            mSession.anchor = makeAnchor(
                    *mSession.latestSample,
                    mCompensator->getSampleEvalContext(mSession.latestSample->sampleTimeNs)
                            .currentBleed);
        } else {
            mSession.anchor.reset();
            mSession.seedAnchorOnNextSample = true;
        }
        *outNextCaptureQueued = mSession.captureRequested;
    }

    mTiming.consecutiveErrors = 0;
    mTiming.pendingStuckCount = 0;
    mTiming.pendingStuckResets = 0;
    mTiming.initFailures = 0;
    mTiming.retryAfter.reset();
    mTiming.lastLockoutProbeTime.reset();

    return CaptureResult::kSuccess;
}

void CwbClient::captureWorkerThread() {
    pthread_setname_np(pthread_self(), "UDalsCwbWorker");

    while (true) {
        uint64_t currentGen = 0;
        SessionMode mode = SessionMode::kStopped;
        uint32_t lockoutShift = 0;
        {
            std::unique_lock<std::mutex> lock(mControlMutex);
            if (mRunning && !canRunWorkerLocked() && mNeedTeardownRefresh) {
                lock.unlock();
                (void)triggerRefreshWorker();
                mNeedTeardownRefresh = false;
                continue;
            }
            mCv.wait(lock, [this] { return !mRunning || canRunWorkerLocked(); });
            if (!mRunning) {
                break;
            }
            currentGen = mCaptureGen;
            mode = mSession.mode;
            lockoutShift = mSession.lockoutProbeShift;
        }

        if (currentGen != mLastSeenGen) {
            if (mNeedTeardownRefresh) {
                (void)triggerRefreshWorker();
            }
            mTiming = {};
            mPendingDispatchAnchor.reset();
            mNeedTeardownRefresh = false;
            mLastSeenGen = currentGen;
        }

        auto now = SteadyClock::now();
        TimePoint nextAttempt = now;
        if (mode == SessionMode::kLockout) {
            if (mTiming.lastLockoutProbeTime) {
                auto probeInterval = kLockoutProbeBaseInterval *
                                     (1u << std::min(lockoutShift, kMaxLockoutProbeShift));
                nextAttempt = std::max(nextAttempt, *mTiming.lastLockoutProbeTime + probeInterval);
            }
        } else {
            bool isPending = (mCallbackHandler != nullptr && mCallbackHandler->isPending());
            if (!isPending && mTiming.lastDispatchTime) {
                nextAttempt =
                        std::max(nextAttempt, *mTiming.lastDispatchTime + kMinDispatchInterval);
            }
            if (mTiming.retryAfter) {
                nextAttempt = std::max(nextAttempt, *mTiming.retryAfter);
            }
        }

        if (nextAttempt > now) {
            std::unique_lock<std::mutex> lock(mControlMutex);
            auto shouldStillWait = [&] {
                return mRunning && canRunWorkerLocked() && mCaptureGen == currentGen &&
                       mSession.mode == mode &&
                       (mode != SessionMode::kLockout ||
                        mSession.lockoutProbeShift == lockoutShift);
            };
            if (shouldStillWait()) {
                mCv.wait_until(lock, nextAttempt, [&] { return !shouldStillWait(); });
            }
            if (!mRunning) {
                break;
            }
            continue;
        }

        auto attemptStart = SteadyClock::now();
        bool nextCaptureQueued = false;
        CaptureResult result = requestCwbSample(currentGen, &nextCaptureQueued);

        if (result == CaptureResult::kSuccess) {
            // Defer SDM CWB-boost teardown refresh until the end of back-to-back capture bursts.
            if (nextCaptureQueued) {
                mNeedTeardownRefresh = true;
            } else {
                (void)triggerRefreshWorker();
                mNeedTeardownRefresh = false;
            }
            continue;
        }

        if (mInvalidRoi.load(std::memory_order_relaxed) || result == CaptureResult::kAborted) {
            continue;
        }
        if (mNeedTeardownRefresh &&
            (mCallbackHandler == nullptr || !mCallbackHandler->isPending())) {
            (void)triggerRefreshWorker();
            mNeedTeardownRefresh = false;
        }

        ++mTiming.consecutiveErrors;
        bool enterLockout = (mTiming.consecutiveErrors >= kLockoutThreshold);
        if (mCallbackHandler != nullptr && mCallbackHandler->isPending()) {
            ++mTiming.pendingStuckCount;
        } else {
            mTiming.pendingStuckCount = 0;
        }
        {
            std::lock_guard<std::mutex> lock(mControlMutex);
            if (!mRunning) {
                break;
            }
            if (mSession.mode != SessionMode::kStopped && mSession.mode != SessionMode::kPaused &&
                mCaptureGen == currentGen) {
                if (enterLockout) {
                    if (mSession.mode != SessionMode::kLockout) {
                        mCompensator->clearSample();
                        mSession.mode = SessionMode::kLockout;
                    } else if (mode == SessionMode::kLockout &&
                               mSession.lockoutProbeShift < kMaxLockoutProbeShift) {
                        ++mSession.lockoutProbeShift;
                    }
                    mSession.clearTriggerTracking();
                    mSession.captureRequested = false;
                } else if (mSession.mode != SessionMode::kLockout) {
                    mSession.captureRequested = true;
                }
            }
        }

        if (enterLockout && mTiming.pendingStuckCount >= kLockoutThreshold) {
            // A pending callback never arrived (lost HWC request or composer crash mid-flight):
            // tear down the stuck session and allocate a fresh buffer (new BUFFER_ID) on probe,
            // but cap repeated resets so a wedged callback path cannot hammer composer forever.
            releaseCwbWorker();
            mTiming.pendingStuckCount = 0;
            if (++mTiming.pendingStuckResets >= kMaxPendingStuckResets) {
                bool paused = false;
                {
                    std::lock_guard<std::mutex> lock(mControlMutex);
                    if (mRunning && mSession.mode != SessionMode::kStopped &&
                        mSession.mode != SessionMode::kPaused && mCaptureGen == currentGen) {
                        mSession.mode = SessionMode::kPaused;
                        mSession.captureRequested = false;
                        mSession.clearTriggerTracking();
                        mCompensator->clearSample();
                        paused = true;
                    }
                }
                if (paused) {
                    LOG(WARNING) << "CWB callbacks unresponsive after "
                                 << mTiming.pendingStuckResets
                                 << " resets; pausing CWB until next display cycle";
                    mTiming.lastLockoutProbeTime.reset();
                    mTiming.retryAfter.reset();
                    continue;
                }
            }
        }

        if (enterLockout) {
            mTiming.lastLockoutProbeTime = SteadyClock::now();
            mTiming.retryAfter.reset();
        } else {
            mTiming.retryAfter = attemptStart + kRetryBackoffInterval;
        }
    }
}
