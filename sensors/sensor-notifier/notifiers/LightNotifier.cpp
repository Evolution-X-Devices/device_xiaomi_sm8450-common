/*
 * Copyright (C) 2024 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "LightNotifier"

#include "LightNotifier.h"

#include <android-base/logging.h>
#include <android-base/properties.h>
#include <android-base/unique_fd.h>
#include <fcntl.h>
#include <poll.h>

#include <cerrno>

#include "SensorNotifierUtils.h"
#include "SscCalApi.h"

static const std::string kDisplayPrimary = "/sys/devices/platform/soc/soc:qcom,dsi-display-primary";
static const std::string kDisplaySecondary =
        "/sys/devices/platform/soc/soc:qcom,dsi-display-secondary";

static const std::vector<std::pair<std::string, notify_t>> kDisplayNodes = {
        {"panel_power_state", POWER_STATE},
        {"dynamic_fps", DISPLAY_FREQUENCY},
        {"dbv", BRIGHTNESS},
};

// SDE_MODE_DPMS_ON
static constexpr int kPanelPowerOn = 0;

namespace {

struct DisplayState {
    int power = kPanelPowerOn;
    int brightness = -1;
    int sentBrightness = -1;
};

struct Target {
    notify_t notifyType;
    const std::vector<int>* sensors;
    size_t display;
};

}  // namespace

LightNotifier::LightNotifier(sp<ISensorManager> manager) : SensorNotifier(manager) {
    std::stringstream lightSensorsPrimary(
            android::base::GetProperty("ro.vendor.sensors.notifier.light_sensors.primary", ""));
    std::stringstream lightSensorsSecondary(
            android::base::GetProperty("ro.vendor.sensors.notifier.light_sensors.secondary", ""));

    std::string sensor;
    while (std::getline(lightSensorsPrimary, sensor, ',')) {
        mLightSensorsPrimary.push_back(std::stoi(sensor));
    }
    while (std::getline(lightSensorsSecondary, sensor, ',')) {
        mLightSensorsSecondary.push_back(std::stoi(sensor));
    }
}

LightNotifier::~LightNotifier() {
    deactivate();
}

void LightNotifier::notify() {
    if (mLightSensorsPrimary.empty() && mLightSensorsSecondary.empty()) {
        LOG(DEBUG) << "no light sensors to notify defined, skip light notifications";
        mActive = false;
        return;
    }

    std::vector<std::pair<std::string, std::vector<int>*>> displays;
    if (!mLightSensorsPrimary.empty()) {
        displays.emplace_back(kDisplayPrimary, &mLightSensorsPrimary);
    }
    if (!mLightSensorsSecondary.empty()) {
        displays.emplace_back(kDisplaySecondary, &mLightSensorsSecondary);
    }

    std::vector<android::base::unique_fd> fds;
    std::vector<struct pollfd> pollfds;
    std::vector<Target> targets;
    std::vector<DisplayState> states(displays.size());
    for (size_t display = 0; display < displays.size(); display++) {
        const auto& [path, sensors] = displays[display];
        for (const auto& [node, notifyType] : kDisplayNodes) {
            std::string nodePath = path + "/" + node;
            android::base::unique_fd fd(open(nodePath.c_str(), O_RDONLY));
            if (fd.get() == -1) {
                PLOG(ERROR) << "failed to open " << nodePath;
                continue;
            }

            pollfds.push_back({.fd = fd.get(), .events = POLLERR | POLLPRI, .revents = 0});
            targets.push_back({notifyType, sensors, display});
            fds.push_back(std::move(fd));
        }
    }

    if (pollfds.empty()) {
        mActive = false;
        return;
    }

    const size_t numSysfs = pollfds.size();
    const int wakeFd = stopFd();
    if (wakeFd >= 0) {
        pollfds.push_back({.fd = wakeFd, .events = POLLIN, .revents = 0});
    }

    auto send = [](const std::vector<int>& sensors, notify_t notifyType, int value) {
        _oem_msg msg{};
        msg.notifyType = notifyType;
        msg.notifyTypeFloat = notifyType;
        msg.value = value;
        msg.unknown1 = 1;
        msg.unknown2 = 5;
        for (const auto sensorId : sensors) {
            msg.sensorType = sensorId;
            SscCalApiWrapper::getInstance().processMsg(&msg);
        }
    };

    // Read once so that the next poll only returns on changes
    for (size_t i = 0; i < numSysfs; i++) {
        pollfds[i].revents = POLLPRI;
    }

    while (mActive) {
        for (size_t i = 0; i < numSysfs; i++) {
            short revents = pollfds[i].revents;
            pollfds[i].revents = 0;
            if (!(revents & (POLLERR | POLLPRI))) {
                continue;
            }

            int value;
            if (!readInt(pollfds[i].fd, &value)) {
                continue;
            }

            DisplayState& state = states[targets[i].display];
            if (targets[i].notifyType == BRIGHTNESS) {
                state.brightness = value;
                continue;
            }
            if (targets[i].notifyType == POWER_STATE) {
                state.power = value;
            }
            send(*targets[i].sensors, targets[i].notifyType, value);
        }

        // The doze brightness is not zero, but no lux is reported while the panel isn't fully on.
        // Report it as zero, so that the sensor doesn't stay at the last reported lux.
        for (size_t display = 0; display < states.size(); display++) {
            DisplayState& state = states[display];
            const int brightness = state.power == kPanelPowerOn ? state.brightness : 0;
            if (brightness < 0 || brightness == state.sentBrightness) {
                continue;
            }
            send(*displays[display].second, BRIGHTNESS, brightness);
            state.sentBrightness = brightness;
        }

        int rc = poll(pollfds.data(), pollfds.size(), wakeFd >= 0 ? -1 : 500);
        if (rc <= 0) {
            if (rc < 0 && errno != EINTR) {
                PLOG(ERROR) << "failed to poll display nodes";
            }
            continue;
        }
        if (wakeFd >= 0 && (pollfds[numSysfs].revents & POLLIN)) {
            break;
        }
    }
}
