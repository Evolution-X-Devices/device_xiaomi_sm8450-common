/*
 * Copyright (C) 2026 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "UDalsBleedCompensator"

#include "UDalsBleedCompensator.h"

#include <android-base/file.h>
#include <android-base/logging.h>
#include <time.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <utility>

namespace {

// Cap wake/transition output suppression at 250 ms (~5 raw samples at 20 Hz) before fallback.
constexpr auto kWakeGateTimeout = std::chrono::milliseconds(250);
constexpr auto kTransitionHoldTimeout = std::chrono::milliseconds(250);
// Match Xiaomi's 20 ms brightness-to-sensor settle offset using CLOCK_BOOTTIME.
constexpr int64_t kBacklightSettleNs = 20000000;
constexpr size_t kMaxBacklightHistoryEntries = 128;
// Allow 1.5x modeled bleed + 5 lux margin to tolerate model error during screen transitions.
constexpr float kTransitionBleedCeilingFactor = 1.5f;
constexpr float kTransitionBleedCeilingMarginLux = 5.0f;

constexpr const char* kModelPaths[] = {
        "/odm/etc/sensors/udals-model.json",
        "/vendor/etc/sensors/udals-model.json",
};

constexpr const char* kConfigPaths[] = {
        "/odm/etc/sensors/config/lightSensorConfig.json",
        "/vendor/etc/sensors/config/lightSensorConfig.json",
};

constexpr const char kPersistCalibrationPath[] = "/mnt/vendor/persist/sensors/lightSensorCali.json";

int64_t bootTimeNs() {
    timespec ts{};
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
}

float bleedCeilingLux(float bleed) {
    return bleed * kTransitionBleedCeilingFactor + kTransitionBleedCeilingMarginLux;
}

bool readFirstAvailable(const char* const* paths, size_t count, std::string* outContent,
                        std::string* outPath) {
    for (size_t i = 0; i < count; ++i) {
        if (android::base::ReadFileToString(paths[i], outContent)) {
            if (outPath != nullptr) {
                *outPath = paths[i];
            }
            return true;
        }
    }
    return false;
}

}  // namespace

bool UDalsBleedCompensator::loadConfig(UdalsGeometry* outGeo) {
    std::string modelJson;
    std::string modelPath;
    if (!readFirstAvailable(kModelPaths, std::size(kModelPaths), &modelJson, &modelPath)) {
        return false;
    }

    std::string configJson;
    std::string configPath;
    if (!readFirstAvailable(kConfigPaths, std::size(kConfigPaths), &configJson, &configPath)) {
        LOG(WARNING) << "Found UDALS model at " << modelPath
                     << " but no lightSensorConfig.json; disabling compensation";
        return false;
    }

    std::optional<std::string> calJson;
    std::string calContent;
    if (android::base::ReadFileToString(kPersistCalibrationPath, &calContent)) {
        calJson = std::move(calContent);
    } else if (errno != ENOENT) {
        PLOG(WARNING) << "Cannot read per-unit calibration " << kPersistCalibrationPath
                      << "; using unity calibration";
    }

    UDalsStockModel parsed;
    std::string error;
    std::string warning;
    if (!parsed.loadFromStrings(modelJson, configJson, calJson, &error, &warning)) {
        LOG(ERROR) << "Rejected UDALS stock configuration (" << modelPath << ", " << configPath
                   << "): " << error;
        return false;
    }
    if (!warning.empty()) {
        LOG(WARNING) << warning;
    }

    const UdalsGeometry geo = parsed.geometry();
    {
        std::lock_guard<std::mutex> lock(mLock);
        if (mModel.isLoaded()) {
            LOG(WARNING) << "UDALS model already loaded; ignoring reload";
            return false;
        }
        mModel = std::move(parsed);
        mFilter.configure(mModel.filterConfig());
    }
    if (outGeo != nullptr) {
        *outGeo = geo;
    }

    LOG(INFO) << "Loaded UDALS stock model (owner=" << mModel.sensorOwner() << ") ROI=["
              << geo.roiLeft << "," << geo.roiTop << "," << geo.roiRight << "," << geo.roiBottom
              << "] grid=[" << geo.gridLeft << "," << geo.gridTop << " " << geo.gridWidth << "x"
              << geo.gridHeight << "]";
    return true;
}

void UDalsBleedCompensator::reset() {
    std::lock_guard<std::mutex> lock(mLock);
    mBacklight.store(0, std::memory_order_relaxed);
    mSampledRgb.reset();
    mLastLux.reset();
    mCachedSampleBleed = {};
    mCachedWhiteBleed = {};
    mHold = {HoldMode::kWake, 0, false, 0.0f, SteadyClock::now()};
    ++mSampleSeq;
    ++mResetSeq;
    mBacklightHistory.clear();
    mFilter.reset();
}

void UDalsBleedCompensator::clearSample() {
    std::lock_guard<std::mutex> lock(mLock);
    mSampledRgb.reset();
    // Keep mLastLux so boundedLuxLocked() clamps smoothly across sunlight/lockout fallbacks.
    mCachedSampleBleed = {};
    if (mHold.mode != HoldMode::kWake) {
        mHold = {};
    }
    ++mSampleSeq;
    ++mResetSeq;
    mFilter.reset();
}

uint32_t UDalsBleedCompensator::effectiveBacklightLocked(int64_t sampleTimeNs) const {
    const uint32_t current = mBacklight.load(std::memory_order_relaxed);
    if (mBacklightHistory.empty() || sampleTimeNs <= 0) {
        return current;
    }
    const int64_t targetNs = sampleTimeNs - kBacklightSettleNs;
    for (auto it = mBacklightHistory.rbegin(); it != mBacklightHistory.rend(); ++it) {
        if (it->startTimeNs <= targetNs) {
            return it->brightness;
        }
    }
    return mBacklightHistory.front().brightness;
}

void UDalsBleedCompensator::setBacklight(uint32_t brightness) {
    brightness = std::min(brightness, static_cast<uint32_t>(std::numeric_limits<int>::max()));
    std::lock_guard<std::mutex> lock(mLock);
    const uint32_t prev = mBacklight.load(std::memory_order_relaxed);
    if (brightness == prev) {
        return;
    }
    mBacklight.store(brightness, std::memory_order_relaxed);
    // Keep brightness=0 in history so events integrated within the 20 ms settle window before
    // panel-off still subtract the prior DBV instead of jumping to zero bleed prematurely.
    mBacklightHistory.push_back({bootTimeNs(), brightness});
    if (mBacklightHistory.size() > kMaxBacklightHistoryEntries) {
        mBacklightHistory.pop_front();
    }
}

uint32_t UDalsBleedCompensator::getBacklight() const {
    return mBacklight.load(std::memory_order_relaxed);
}

void UDalsBleedCompensator::setSampledRgb(const UdalsRgb& rgb) {
    std::lock_guard<std::mutex> lock(mLock);
    mSampledRgb = rgb;
    mCachedSampleBleed = {};
    mHold = {};
    ++mSampleSeq;
}

std::optional<UdalsChannels> UDalsBleedCompensator::predictBleedCachedLocked(
        uint32_t effBkl, const UdalsRgb& rgb, uint64_t seq, CachedBleed& cache) const {
    if (effBkl == 0) {
        return std::nullopt;
    }
    const int dbv = static_cast<int>(effBkl);
    if (cache.valid && cache.dbv == dbv && cache.seq == seq) {
        return cache.bleed;
    }
    const auto bleed = mModel.predictBleed(dbv, rgb);
    if (!bleed) {
        return std::nullopt;
    }
    cache = {dbv, seq, true, *bleed};
    return *bleed;
}

std::optional<UdalsChannels> UDalsBleedCompensator::predictSampleBleedLocked(
        uint32_t effBkl) const {
    if (!mSampledRgb) {
        return std::nullopt;
    }
    return predictBleedCachedLocked(effBkl, *mSampledRgb, mSampleSeq, mCachedSampleBleed);
}

std::optional<UdalsChannels> UDalsBleedCompensator::predictWhiteBleedLocked(uint32_t effBkl) const {
    return predictBleedCachedLocked(effBkl, mModel.maxWhiteRgb(), 0, mCachedWhiteBleed);
}

float UDalsBleedCompensator::currentBleedLuxLocked(uint32_t effBkl) const {
    const auto bleed = predictSampleBleedLocked(effBkl);
    return bleed ? mModel.computeLux(*bleed, {}, /*dbv=*/0) : 0.0f;
}

float UDalsBleedCompensator::maxWhiteBleedLuxLocked(uint32_t effBkl) const {
    const auto whiteBleed = predictWhiteBleedLocked(effBkl);
    return whiteBleed ? mModel.computeLux(*whiteBleed, {}, /*dbv=*/0) : 0.0f;
}

float UDalsBleedCompensator::boundedLuxLocked(const UdalsChannels& raw, uint32_t effBkl) const {
    // Screen content is unknown, so true ambient lux lies between full-white and black screen
    // bleed at effBkl. Clamp the last filtered lux into that range, or start at minLux.
    const auto whiteBleed = predictWhiteBleedLocked(effBkl);
    const float blackLux = mModel.computeLux(raw, {}, static_cast<int>(effBkl));
    if (!whiteBleed) {
        return blackLux;
    }
    const float whiteLux = mModel.computeLux(raw, *whiteBleed, static_cast<int>(effBkl));
    // Negative channel coefficients can invert the white/black lux order on saturated spectra.
    const auto [minLux, maxLux] = std::minmax(whiteLux, blackLux);
    return mLastLux ? std::clamp(*mLastLux, minLux, maxLux) : minLux;
}

bool UDalsBleedCompensator::isTransitionBleedPlausibleLocked(int8_t dir, uint32_t effBkl,
                                                             float uncompLux,
                                                             float anchorUncompLux) const {
    if (dir > 0) {
        return (uncompLux >= anchorUncompLux) &&
               ((uncompLux - anchorUncompLux) <= bleedCeilingLux(maxWhiteBleedLuxLocked(effBkl)));
    }
    if (dir < 0) {
        const float currentBleed = currentBleedLuxLocked(effBkl);
        if (currentBleed <= 0.0f) {
            return false;
        }
        return (uncompLux <= anchorUncompLux) &&
               (uncompLux < currentBleed ||
                (anchorUncompLux - uncompLux) <= bleedCeilingLux(currentBleed));
    }
    return false;
}

void UDalsBleedCompensator::updateTransitionHold(int8_t pendingDir, float uncompLux,
                                                 float anchorUncompLux, uint64_t expectedSeq,
                                                 int64_t sampleTimeNs) {
    std::lock_guard<std::mutex> lock(mLock);
    if (mHold.mode == HoldMode::kWake) {
        return;
    }
    if (pendingDir == 0) {
        mHold = {};
        return;
    }

    if (mSampleSeq != expectedSeq || !mSampledRgb ||
        mBacklight.load(std::memory_order_relaxed) == 0 || !mFilter.hasReported()) {
        return;
    }

    const int8_t normalizedDir = (pendingDir > 0) ? 1 : -1;
    auto now = SteadyClock::now();
    const uint32_t effBkl = effectiveBacklightLocked(sampleTimeNs);
    const bool flipDir = (mHold.mode == HoldMode::kTransition && mHold.dir != normalizedDir);
    const float effAnchor = (mHold.mode == HoldMode::kTransition && !flipDir)
                                    ? mHold.anchorUncompLux
                                    : anchorUncompLux;
    if (!isTransitionBleedPlausibleLocked(normalizedDir, effBkl, uncompLux, effAnchor)) {
        if (mHold.mode == HoldMode::kTransition) {
            mHold = {};
        }
        return;
    }

    if (flipDir) {
        // Preserve startTime across direction reversals so alternating changes cannot bypass
        // kTransitionHoldTimeout.
        mHold.dir = normalizedDir;
        mHold.anchorUncompLux = anchorUncompLux;
    } else if (mHold.mode == HoldMode::kNone && !mHold.timedOut) {
        mHold = {HoldMode::kTransition, normalizedDir, false, anchorUncompLux, now};
    }
}

void UDalsBleedCompensator::clearTransitionHold() {
    std::lock_guard<std::mutex> lock(mLock);
    if (mHold.mode != HoldMode::kWake) {
        mHold = {};
    }
}

UDalsBleedCompensator::SampleEvalContext UDalsBleedCompensator::getSampleEvalContext(
        int64_t sampleTimeNs) const {
    SampleEvalContext ctx{};
    std::lock_guard<std::mutex> lock(mLock);
    ctx.sampleSeq = mSampleSeq;
    const uint32_t effBkl = effectiveBacklightLocked(sampleTimeNs);
    if (effBkl > 0) {
        ctx.currentBleed = predictSampleBleedLocked(effBkl);
    } else if (mSampledRgb) {
        ctx.currentBleed = UdalsChannels{};
    }
    return ctx;
}

float UDalsBleedCompensator::computeUncompensatedLux(const UdalsChannels& raw) const {
    for (double ch : raw) {
        if (!std::isfinite(ch) || ch < 0.0) {
            return -1.0f;
        }
    }
    // Use dbv = 0 so any high-DBV lux offset step does not inject a synthetic trigger jump.
    return mModel.computeLux(raw, {}, /*dbv=*/0);
}

std::optional<float> UDalsBleedCompensator::compensate(const UdalsChannels& raw,
                                                       int64_t sampleTimeNs,
                                                       uint64_t* outResetSeq) {
    for (double ch : raw) {
        if (!std::isfinite(ch) || ch < 0.0) {
            return std::nullopt;
        }
    }

    std::lock_guard<std::mutex> lock(mLock);
    auto now = SteadyClock::now();

    // Drop ALS events on wake until the first CWB capture completes or times out.
    if (mHold.mode == HoldMode::kWake) {
        if ((now - mHold.startTime) < kWakeGateTimeout) {
            return std::nullopt;
        }
        mHold = {};
    }

    const uint32_t effBkl = effectiveBacklightLocked(sampleTimeNs);

    // Suppress emission while a bleed-plausible CWB capture is in flight so SSC holds steady
    // without polluting the stock filter window.
    if (mHold.mode == HoldMode::kTransition) {
        const auto elapsed = now - mHold.startTime;
        const float uncompLux = mModel.computeLux(raw, {}, /*dbv=*/0);
        if (mSampledRgb && effBkl > 0 && mFilter.hasReported() &&
            isTransitionBleedPlausibleLocked(mHold.dir, effBkl, uncompLux, mHold.anchorUncompLux) &&
            elapsed < kTransitionHoldTimeout) {
            return std::nullopt;
        }
        const bool timedOut = (elapsed >= kTransitionHoldTimeout);
        mHold = {HoldMode::kNone, 0, timedOut, 0.0f, {}};
    }

    float lux = 0.0f;
    if (effBkl == 0) {
        lux = mModel.computeLux(raw, {}, /*dbv=*/0);
    } else if (!mSampledRgb || mHold.timedOut) {
        // No valid capture, or the last capture predates a change that could not be captured
        // in time.
        lux = boundedLuxLocked(raw, effBkl);
    } else {
        const auto bleed = predictSampleBleedLocked(effBkl);
        lux = bleed ? mModel.computeLux(raw, *bleed, static_cast<int>(effBkl))
                    : boundedLuxLocked(raw, effBkl);
    }
    const auto filtered = mFilter.apply(lux);
    if (filtered && outResetSeq != nullptr) {
        *outResetSeq = mResetSeq;
    }
    return filtered;
}

void UDalsBleedCompensator::markReported(float lux, uint64_t expectedResetSeq) {
    std::lock_guard<std::mutex> lock(mLock);
    if (mResetSeq != expectedResetSeq) {
        return;
    }
    mFilter.markReported(lux);
    mLastLux = lux;
}
