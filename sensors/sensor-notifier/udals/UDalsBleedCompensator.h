/*
 * Copyright (C) 2026 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>

#include "UDalsStockModel.h"

class UDalsBleedCompensator {
  public:
    struct SampleEvalContext {
        uint64_t sampleSeq = 0;
        std::optional<UdalsChannels> currentBleed;
    };

    UDalsBleedCompensator() = default;
    ~UDalsBleedCompensator() = default;
    UDalsBleedCompensator(const UDalsBleedCompensator&) = delete;
    UDalsBleedCompensator& operator=(const UDalsBleedCompensator&) = delete;
    UDalsBleedCompensator(UDalsBleedCompensator&&) = delete;
    UDalsBleedCompensator& operator=(UDalsBleedCompensator&&) = delete;

    bool loadConfig(UdalsGeometry* outGeo);

    // Immutable after loadConfig() succeeds; safe to read from CwbClient without mLock.
    const UDalsStockModel& model() const { return mModel; }

    void reset();
    void clearSample();
    void setBacklight(uint32_t brightness);
    void setSampledRgb(const UdalsRgb& rgb);
    // sampleTimeNs is the CLOCK_BOOTTIME timestamp of the sensor event (<= 0 uses current DBV).
    void updateTransitionHold(int8_t pendingDir, float uncompLux, float anchorUncompLux,
                              uint64_t expectedSeq, int64_t sampleTimeNs);
    void clearTransitionHold();
    SampleEvalContext getSampleEvalContext(int64_t sampleTimeNs) const;
    float computeUncompensatedLux(const UdalsChannels& raw) const;
    std::optional<float> compensate(const UdalsChannels& raw, int64_t sampleTimeNs,
                                    uint64_t* outResetSeq = nullptr);
    void markReported(float lux, uint64_t expectedResetSeq);
    uint32_t getBacklight() const;

  private:
    using SteadyClock = std::chrono::steady_clock;
    using TimePoint = SteadyClock::time_point;

    struct BacklightEntry {
        int64_t startTimeNs;
        uint32_t brightness;
    };

    enum class HoldMode : uint8_t {
        kNone,
        kWake,
        kTransition,
    };

    struct HoldState {
        HoldMode mode = HoldMode::kNone;
        int8_t dir = 0;
        bool timedOut = false;
        float anchorUncompLux = 0.0f;
        TimePoint startTime{};
    };

    struct CachedBleed {
        int dbv = -1;
        uint64_t seq = 0;
        bool valid = false;
        UdalsChannels bleed{};
    };

    uint32_t effectiveBacklightLocked(int64_t sampleTimeNs) const;
    std::optional<UdalsChannels> predictBleedCachedLocked(uint32_t effBkl, const UdalsRgb& rgb,
                                                          uint64_t seq, CachedBleed& cache) const;
    std::optional<UdalsChannels> predictSampleBleedLocked(uint32_t effBkl) const;
    std::optional<UdalsChannels> predictWhiteBleedLocked(uint32_t effBkl) const;
    float currentBleedLuxLocked(uint32_t effBkl) const;
    float maxWhiteBleedLuxLocked(uint32_t effBkl) const;
    float boundedLuxLocked(const UdalsChannels& raw, uint32_t effBkl) const;
    bool isTransitionBleedPlausibleLocked(int8_t dir, uint32_t effBkl, float uncompLux,
                                          float anchorUncompLux) const;

    mutable std::mutex mLock;
    UDalsStockModel mModel;
    StockLuxFilter mFilter;
    std::atomic<uint32_t> mBacklight{0};
    uint64_t mSampleSeq = 0;
    uint64_t mResetSeq = 0;
    HoldState mHold{};
    std::optional<UdalsRgb> mSampledRgb;
    std::optional<float> mLastLux;
    mutable CachedBleed mCachedSampleBleed{};
    mutable CachedBleed mCachedWhiteBleed{};
    std::deque<BacklightEntry> mBacklightHistory;
};
