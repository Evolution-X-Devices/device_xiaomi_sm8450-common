/*
 * Copyright (C) 2026 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "RawLightNotifier"

#include "RawLightNotifier.h"

#include <android-base/logging.h>
#include <android-base/parseint.h>
#include <android-base/properties.h>
#include <android-base/strings.h>
#include <android-base/unique_fd.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "SensorNotifierUtils.h"
#include "SscCalApi.h"

using android::hardware::Return;
using android::hardware::Void;
using android::hardware::sensors::V1_0::Event;

namespace {

constexpr const char kPanelPowerStateNode[] =
        "/sys/devices/platform/soc/soc:qcom,dsi-display-primary/panel_power_state";
constexpr const char kDynamicFpsNode[] =
        "/sys/devices/platform/soc/soc:qcom,dsi-display-primary/dynamic_fps";
constexpr const char kDbvNode[] = "/sys/devices/platform/soc/soc:qcom,dsi-display-primary/dbv";
constexpr int kPanelPowerOn = 0;
constexpr int kPanelPowerOff = 5;

// Xiaomi SSC vendor sensor type for raw ambient light
constexpr uint32_t kSensorTypeAmbientlightRaw = 33171111;
// libssccalapi@2.0.so returns 1029 when a sensor does not support a notify type.
constexpr int kSscMsgUnsupported = 1029;

constexpr int32_t kStockSensorSamplingPeriodUs = 50000;
constexpr int32_t kPassthroughSensorSamplingPeriodUs = 20000;

constexpr auto kInitialEnableRetryInterval = std::chrono::milliseconds(500);
constexpr auto kMaxEnableRetryInterval = std::chrono::milliseconds(10000);
constexpr uint32_t kMaxConsecutivePollErrors = 10;
constexpr auto kPollErrorBackoff = std::chrono::milliseconds(100);

class RawLightSensorCallback : public IEventQueueCallback {
  public:
    RawLightSensorCallback(std::shared_ptr<UDalsBleedCompensator> compensator,
                           std::weak_ptr<CwbClient> cwbClient, float msgUnknown1)
        : mCompensator(std::move(compensator)),
          mCwbClient(std::move(cwbClient)),
          mMsgUnknown1(msgUnknown1) {}

    Return<void> onEvent(const Event& e) override {
        float reportedLux = 0.0f;
        uint64_t resetSeq = 0;

        if (mCompensator != nullptr) {
            const UdalsChannels raw = {
                    static_cast<double>(e.u.vec4.x),
                    static_cast<double>(e.u.vec4.y),
                    static_cast<double>(e.u.vec4.z),
                    static_cast<double>(e.u.vec4.w),
            };
            if (auto cwb = mCwbClient.lock()) {
                const float uncompLux = mCompensator->computeUncompensatedLux(raw);
                cwb->onRawSensorSample(raw, uncompLux, e.timestamp);
            }
            auto compensated = mCompensator->compensate(raw, e.timestamp, &resetSeq);
            if (!compensated) {
                return Void();
            }
            reportedLux = *compensated;
        } else {
            reportedLux = e.u.vec4.y;
        }

        _oem_msg msg{};
        msg.notifyType = REPORT_VALUE;
        msg.value = reportedLux;
        msg.notifyTypeFloat = static_cast<float>(msg.notifyType);
        msg.unknown1 = mMsgUnknown1;
        msg.unknown2 = 5.0f;
        msg.sensorType = kSensorTypeAmbientlightRaw;

        const int rc = SscCalApiWrapper::getInstance().processMsg(&msg);
        if (rc == 0) {
            if (mCompensator != nullptr) {
                mCompensator->markReported(reportedLux, resetSeq);
            }
            mConsecutiveReportErrors.store(0, std::memory_order_relaxed);
            LOG(VERBOSE) << "UDALS report: lux=" << reportedLux;
        } else {
            const uint32_t errCount =
                    mConsecutiveReportErrors.fetch_add(1, std::memory_order_relaxed);
            if (errCount == 0 || (errCount % 100) == 0) {
                LOG(WARNING) << "UDALS report failed: rc=" << rc << " lux=" << reportedLux
                             << " (failures=" << (errCount + 1) << ")";
            }
        }
        return Void();
    }

  private:
    std::shared_ptr<UDalsBleedCompensator> mCompensator;
    std::weak_ptr<CwbClient> mCwbClient;
    float mMsgUnknown1;
    std::atomic<uint32_t> mConsecutiveReportErrors{0};
};

bool isHandledByLightNotifier(uint32_t sensorType) {
    const std::string prop =
            android::base::GetProperty("ro.vendor.sensors.notifier.light_sensors.primary", "");
    if (prop.empty()) {
        return false;
    }
    for (const auto& token : android::base::Split(prop, ",")) {
        uint32_t id = 0;
        if (android::base::ParseUint(android::base::Trim(token), &id) && id == sensorType) {
            return true;
        }
    }
    return false;
}

int sendDisplayStateMsg(notify_t notifyType, int value) {
    _oem_msg msg{};
    msg.sensorType = kSensorTypeAmbientlightRaw;
    msg.notifyType = notifyType;
    msg.notifyTypeFloat = static_cast<float>(notifyType);
    msg.value = static_cast<float>(value);
    msg.unknown1 = 1.0f;
    msg.unknown2 = 5.0f;
    return SscCalApiWrapper::getInstance().processMsg(&msg);
}

}  // namespace

void RawLightNotifier::updateBacklight(uint32_t rawBacklight) {
    if (mCompensator == nullptr) {
        return;
    }
    uint32_t prev = mCompensator->getBacklight();
    mCompensator->setBacklight(rawBacklight);
    if (prev == 0 && rawBacklight > 0 && mCwbClient != nullptr) {
        mCwbClient->notifyBacklightChanged();
    }
}

bool RawLightNotifier::setSensorEnabled(bool enable) {
    if (enable == mEnabled) {
        return true;
    }
    auto res = enable ? mQueue->enableSensor(mSensorHandle, mSamplingPeriodUs, 0 /* latency */)
                      : mQueue->disableSensor(mSensorHandle);
    if (res.isDeadObject()) {
        LOG(ERROR) << "sensor service died, exiting for restart";
        _exit(EXIT_FAILURE);
    }
    if (!res.isOk() || static_cast<Result>(res) != Result::OK) {
        LOG(ERROR) << "failed to " << (enable ? "enable" : "disable") << " sensor";
        return false;
    }
    mEnabled = enable;
    return true;
}

RawLightNotifier::RawLightNotifier(sp<ISensorManager> manager) : SensorNotifier(manager) {
    int wakeFds[2] = {-1, -1};
    if (pipe2(wakeFds, O_CLOEXEC | O_NONBLOCK) == 0) {
        mWakeReadFd.reset(wakeFds[0]);
        mWakeWriteFd.reset(wakeFds[1]);
    } else {
        PLOG(WARNING) << "Failed to create RawLightNotifier wake pipe";
    }

    if (isHandledByLightNotifier(kSensorTypeAmbientlightRaw)) {
        mForwardDisplayState = false;
        LOG(INFO) << "Sensor " << kSensorTypeAmbientlightRaw
                  << " is listed in ro.vendor.sensors.notifier.light_sensors.primary; "
                     "deferring display-state notifications to LightNotifier";
    }

    auto compensator = std::make_shared<UDalsBleedCompensator>();
    UdalsGeometry geo{};
    if (compensator->loadConfig(&geo)) {
        mCompensator = compensator;
        mCwbClient = std::make_shared<CwbClient>(geo, mCompensator);
        mSamplingPeriodUs = kStockSensorSamplingPeriodUs;
    } else {
        mSamplingPeriodUs = kPassthroughSensorSamplingPeriodUs;
        LOG(INFO) << "No UDALS stock model available; running uncompensated passthrough";
    }

    const uint32_t defaultUnknown1 =
            (mCompensator != nullptr) ? mCompensator->model().defaultMsgUnknown1() : 2u;
    float msgUnknown1 = static_cast<float>(android::base::GetUintProperty<uint32_t>(
            "ro.vendor.sensors.notifier.raw_light.unknown1", defaultUnknown1));
    const char* sensorType = (mCompensator != nullptr) ? "xiaomi.sensor.ambientlight.raw"
                                                       : "xiaomi.sensor.ambientlight.factory";
    initializeSensorQueue(sensorType, false,
                          new RawLightSensorCallback(mCompensator, mCwbClient, msgUnknown1));
}

RawLightNotifier::~RawLightNotifier() {
    mActive = false;
    if (mWakeWriteFd.get() != -1) {
        const uint8_t wakeByte = 1;
        ssize_t ignored =
                TEMP_FAILURE_RETRY(write(mWakeWriteFd.get(), &wakeByte, sizeof(wakeByte)));
        (void)ignored;
    }
    deactivate();
    if (mCwbClient != nullptr) {
        mCwbClient->stop();
    }
}

void RawLightNotifier::notify() {
    if (mQueue == nullptr) {
        LOG(DEBUG) << "Raw light sensor queue unavailable, skipping RawLightNotifier";
        mActive = false;
        return;
    }

    android::base::unique_fd powerFd(open(kPanelPowerStateNode, O_RDONLY));
    if (powerFd.get() == -1) {
        PLOG(ERROR) << "failed to open " << kPanelPowerStateNode;
        mActive = false;
        return;
    }

    android::base::unique_fd dbvFd(open(kDbvNode, O_RDONLY));
    if (dbvFd.get() == -1) {
        PLOG(WARNING) << "failed to open " << kDbvNode;
    }

    android::base::unique_fd fpsFd;
    if (mForwardDisplayState) {
        fpsFd.reset(open(kDynamicFpsNode, O_RDONLY));
        if (fpsFd.get() == -1) {
            PLOG(WARNING) << "failed to open " << kDynamicFpsNode;
        }
    }

    std::vector<struct pollfd> pollfds;
    pollfds.push_back({.fd = powerFd.get(), .events = POLLERR | POLLPRI, .revents = POLLPRI});
    int dbvIdx = -1;
    if (dbvFd.get() != -1) {
        dbvIdx = static_cast<int>(pollfds.size());
        pollfds.push_back({.fd = dbvFd.get(), .events = POLLERR | POLLPRI, .revents = POLLPRI});
    }
    int fpsIdx = -1;
    if (fpsFd.get() != -1) {
        fpsIdx = static_cast<int>(pollfds.size());
        pollfds.push_back({.fd = fpsFd.get(), .events = POLLERR | POLLPRI, .revents = POLLPRI});
    }
    int wakeIdx = -1;
    if (mWakeReadFd.get() != -1) {
        wakeIdx = static_cast<int>(pollfds.size());
        pollfds.push_back({.fd = mWakeReadFd.get(), .events = POLLIN, .revents = 0});
    }
    int pollTimeoutMs = (wakeIdx >= 0) ? -1 : 500;

    bool displayOn = false;
    bool wantDisplayOn = false;
    bool pendingDisable = false;
    bool powerEventSeen = false;
    bool isInitialRead = true;
    bool powerStateSupported = true;
    bool fpsSupported = true;
    int lastPowerVal = -1;
    int lastFps = -1;
    int lastSentPower = -1;
    int lastSentFps = -1;
    int lastSentBrightness = -1;
    std::optional<std::chrono::steady_clock::time_point> nextEnableRetry;
    auto enableRetryDelay = kInitialEnableRetryInterval;
    std::optional<std::chrono::steady_clock::time_point> nextDisableRetry;
    auto disableRetryDelay = kInitialEnableRetryInterval;
    uint32_t consecutiveReadErrors = 0;
    uint32_t consecutivePollErrors = 0;

    auto syncDisplayState = [&]() {
        if (!mForwardDisplayState) {
            return;
        }
        // Keep POWER_STATE consistent with the panel_power_state = 5 continuous-splash boot
        // fallback, and send BRIGHTNESS = 1 (ON) / 0 (doze/off) on power transitions only
        // (matching stock displayInfoCallback so SSC falls back to hardware ALS in doze without
        // firing synchronous QMI calls on every DBV animation step).
        const int effPower = displayOn ? kPanelPowerOn : lastPowerVal;
        const int effBrightness = displayOn ? 1 : 0;

        auto forwardState = [&](notify_t type, const char* name, int value, int& lastSent,
                                bool* supported) {
            if ((supported != nullptr && !*supported) || value < 0 || value == lastSent) {
                return;
            }
            const int rc = sendDisplayStateMsg(type, value);
            if (rc == 0) {
                lastSent = value;
            } else if (supported != nullptr && rc == kSscMsgUnsupported) {
                *supported = false;
                LOG(INFO) << "Sensor " << kSensorTypeAmbientlightRaw << " does not support " << name
                          << "; disabling forwarding";
            } else {
                LOG(WARNING) << "Failed to forward " << name << "=" << value << ": rc=" << rc;
            }
        };
        auto sendBrightness = [&]() {
            forwardState(BRIGHTNESS, "BRIGHTNESS", effBrightness, lastSentBrightness, nullptr);
        };

        if (!displayOn) {
            sendBrightness();
        }
        forwardState(POWER_STATE, "POWER_STATE", effPower, lastSentPower, &powerStateSupported);
        forwardState(DISPLAY_FREQUENCY, "DISPLAY_FREQUENCY", lastFps, lastSentFps, &fpsSupported);
        if (!fpsSupported && fpsIdx >= 0) {
            pollfds[static_cast<size_t>(fpsIdx)].fd = -1;
            fpsFd.reset();
        }
        if (displayOn) {
            sendBrightness();
        }
    };

    auto tryDisableSensor = [&]() {
        if (setSensorEnabled(false)) {
            pendingDisable = false;
            nextDisableRetry.reset();
            disableRetryDelay = kInitialEnableRetryInterval;
        } else {
            pendingDisable = true;
            nextDisableRetry = std::chrono::steady_clock::now() + disableRetryDelay;
            disableRetryDelay = std::min(disableRetryDelay * 2, kMaxEnableRetryInterval);
        }
    };

    auto enterDisplayOn = [&](std::optional<uint32_t> initialRawDbv = std::nullopt) {
        wantDisplayOn = true;
        pendingDisable = false;
        nextDisableRetry.reset();
        disableRetryDelay = kInitialEnableRetryInterval;
        if (displayOn) {
            return;
        }
        if (mCompensator != nullptr) {
            mCompensator->reset();
        }
        if (initialRawDbv) {
            updateBacklight(*initialRawDbv);
        } else if (dbvFd.get() >= 0) {
            int dbvVal = 0;
            if (readInt(dbvFd.get(), &dbvVal) && dbvVal >= 0) {
                updateBacklight(static_cast<uint32_t>(dbvVal));
            }
        }
        if (!setSensorEnabled(true)) {
            nextEnableRetry = std::chrono::steady_clock::now() + enableRetryDelay;
            enableRetryDelay = std::min(enableRetryDelay * 2, kMaxEnableRetryInterval);
            return;
        }
        nextEnableRetry.reset();
        enableRetryDelay = kInitialEnableRetryInterval;
        displayOn = true;
        if (mActive && mCwbClient != nullptr) {
            mCwbClient->start();
        }
    };

    auto enterDisplayOff = [&](bool disableSensor) {
        wantDisplayOn = false;
        nextEnableRetry.reset();
        enableRetryDelay = kInitialEnableRetryInterval;
        if (!displayOn) {
            return;
        }
        displayOn = false;
        if (disableSensor) {
            tryDisableSensor();
        }
        if (mCwbClient != nullptr) {
            mCwbClient->stop();
        }
        if (mCompensator != nullptr) {
            mCompensator->reset();
        }
    };

    auto computePollTimeoutMs = [&]() -> int {
        std::optional<std::chrono::steady_clock::time_point> retryAt;
        if (wantDisplayOn && !displayOn && nextEnableRetry) {
            retryAt = nextEnableRetry;
        } else if (!displayOn && pendingDisable && nextDisableRetry) {
            retryAt = nextDisableRetry;
        }
        if (!retryAt) {
            return pollTimeoutMs;
        }
        auto now = std::chrono::steady_clock::now();
        if (now >= *retryAt) {
            return 0;
        }
        auto remainingMs = static_cast<int64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(*retryAt - now).count());
        int clamped = static_cast<int>(
                std::clamp<int64_t>(remainingMs, 1, std::numeric_limits<int>::max()));
        return (pollTimeoutMs < 0) ? clamped : std::min(pollTimeoutMs, clamped);
    };

    while (mActive) {
        if (wakeIdx >= 0 && (pollfds[static_cast<size_t>(wakeIdx)].revents & POLLIN)) {
            uint8_t buf[16];
            while (read(mWakeReadFd.get(), buf, sizeof(buf)) > 0) {
            }
            if (!mActive) {
                break;
            }
        }

        if (!displayOn && pendingDisable && nextDisableRetry &&
            std::chrono::steady_clock::now() >= *nextDisableRetry) {
            tryDisableSensor();
        }

        bool sysfsReadError = false;
        if (pollfds[0].revents & (POLLERR | POLLPRI)) {
            int powerVal = 0;
            if (readInt(pollfds[0].fd, &powerVal)) {
                if (!isInitialRead) {
                    powerEventSeen = true;
                }
                lastPowerVal = powerVal;
                if (powerVal == kPanelPowerOn) {
                    enableRetryDelay = kInitialEnableRetryInterval;
                    enterDisplayOn();
                } else {
                    enterDisplayOff(/*disableSensor=*/true);
                }
            } else {
                sysfsReadError = true;
            }
        }

        if (dbvIdx >= 0 && (pollfds[static_cast<size_t>(dbvIdx)].revents & (POLLERR | POLLPRI))) {
            int dbvVal = 0;
            if (readInt(pollfds[static_cast<size_t>(dbvIdx)].fd, &dbvVal) && dbvVal >= 0) {
                // Fallback for unpatched 6.6 kernels that leave panel_power_state at OFF (5)
                // after continuous splash until first lock/unlock; AOD uses LP1/LP2.
                const bool bootFallback = !powerEventSeen && lastPowerVal == kPanelPowerOff;
                if (bootFallback && dbvVal == 0) {
                    if (displayOn || wantDisplayOn) {
                        enterDisplayOff(/*disableSensor=*/true);
                    }
                } else if (!displayOn) {
                    if (bootFallback && !wantDisplayOn && dbvVal > 0) {
                        enterDisplayOn(static_cast<uint32_t>(dbvVal));
                    }
                } else {
                    updateBacklight(static_cast<uint32_t>(dbvVal));
                }
            } else {
                sysfsReadError = true;
            }
        }

        if (fpsIdx >= 0 && pollfds[static_cast<size_t>(fpsIdx)].fd >= 0 &&
            (pollfds[static_cast<size_t>(fpsIdx)].revents & (POLLERR | POLLPRI))) {
            int fpsVal = 0;
            if (readInt(pollfds[static_cast<size_t>(fpsIdx)].fd, &fpsVal)) {
                // dynamic_fps initializes to 0 until the first modeset.
                if (fpsVal > 0) {
                    lastFps = fpsVal;
                }
            } else {
                sysfsReadError = true;
            }
        }

        if (sysfsReadError) {
            if (++consecutiveReadErrors >= kMaxConsecutivePollErrors) {
                LOG(ERROR) << "Repeated display sysfs read errors; exiting for restart";
                _exit(EXIT_FAILURE);
            }
            std::this_thread::sleep_for(kPollErrorBackoff);
        } else {
            consecutiveReadErrors = 0;
        }

        isInitialRead = false;

        if (wantDisplayOn && !displayOn && nextEnableRetry &&
            std::chrono::steady_clock::now() >= *nextEnableRetry) {
            enterDisplayOn();
        }

        syncDisplayState();

        for (auto& pfd : pollfds) {
            pfd.revents = 0;
        }

        int rc = poll(pollfds.data(), pollfds.size(), computePollTimeoutMs());
        if (rc < 0) {
            if (errno != EINTR) {
                PLOG(ERROR) << "failed to poll display nodes";
                if (++consecutivePollErrors >= kMaxConsecutivePollErrors) {
                    LOG(ERROR) << "Repeated poll errors; exiting for restart";
                    _exit(EXIT_FAILURE);
                }
                std::this_thread::sleep_for(kPollErrorBackoff);
            }
        } else {
            consecutivePollErrors = 0;
            if (std::any_of(pollfds.begin(), pollfds.end(), [](const auto& pfd) {
                    return (pfd.revents & (POLLHUP | POLLNVAL)) != 0;
                })) {
                LOG(ERROR) << "Display node poll returned POLLHUP/POLLNVAL; exiting for restart";
                _exit(EXIT_FAILURE);
            }
        }
    }

    enterDisplayOff(/*disableSensor=*/false);
    syncDisplayState();
    mEnabled = false;
}
