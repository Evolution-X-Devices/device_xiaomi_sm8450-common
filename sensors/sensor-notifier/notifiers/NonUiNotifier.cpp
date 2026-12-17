/*
 * Copyright (C) 2024 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "NonUiNotifier"

#include "NonUiNotifier.h"

#include <android-base/logging.h>
#include <android-base/unique_fd.h>
#include <errno.h>
#include <linux/xiaomi_touch.h>
#include <poll.h>
#include <sys/ioctl.h>

#include "SensorNotifierUtils.h"

static const std::string kTouchDevice = "/dev/xiaomi-touch";
static constexpr std::chrono::milliseconds kMinWakeInterval{50};

using android::hardware::Return;
using android::hardware::Void;
using android::hardware::sensors::V1_0::Event;

namespace {

class NonUiSensorCallback : public IEventQueueCallback {
  public:
    NonUiSensorCallback() {
        touch_fd_ = android::base::unique_fd(open(kTouchDevice.c_str(), O_RDWR));
        if (touch_fd_.get() == -1) {
            LOG(ERROR) << "failed to open " << kTouchDevice;
        }
    }

    Return<void> onEvent(const Event& e) {
        struct touch_mode_request request = {
                .mode = TOUCH_MODE_NONUI_MODE,
                .value = static_cast<int>(e.u.scalar),
        };
        ioctl(touch_fd_.get(), TOUCH_IOC_SET_CUR_VALUE, &request);

        return Void();
    }

  private:
    android::base::unique_fd touch_fd_;
};

}  // namespace

NonUiNotifier::NonUiNotifier(sp<ISensorManager> manager) : SensorNotifier(manager) {
    initializeSensorQueue("xiaomi.sensor.nonui", true, new NonUiSensorCallback());
}

NonUiNotifier::~NonUiNotifier() {
    deactivate();
}

void NonUiNotifier::notify() {
    Result res;

    if (mQueue == nullptr) {
        LOG(ERROR) << "failed to initialize sensor queue";
        mActive = false;
        return;
    }

    // Enable states of touchscreen sensors
    const std::vector<const char*> paths = {
            "/sys/class/touch/touch_dev/fod_longpress_gesture_enabled",
            "/sys/class/touch/touch_dev/gesture_single_tap_enabled",
            "/sys/class/touch/touch_dev/gesture_double_tap_enabled"};

    std::vector<android::base::unique_fd> fds;
    std::vector<pollfd> pollfds;
    fds.reserve(paths.size());
    pollfds.reserve(paths.size() + 1);
    for (size_t i = 0; i < paths.size(); ++i) {
        android::base::unique_fd fd(open(paths[i], O_RDONLY));
        if (fd.get() < 0) {
            LOG(ERROR) << "failed to open " << paths[i] << " , err: " << errno;
            mActive = false;
            return;
        }

        pollfds.push_back({.fd = fd.get(), .events = POLLPRI, .revents = POLLPRI});
        fds.push_back(std::move(fd));
    }
    const size_t numSysfs = pollfds.size();
    const int wakeFd = stopFd();
    if (wakeFd >= 0) {
        pollfds.push_back({.fd = wakeFd, .events = POLLIN, .revents = 0});
    }

    bool firstRead = true;
    int lastEnabled = -1;
    std::chrono::steady_clock::time_point lastWake{};
    while (mActive) {
        if (!firstRead) {
            int rc = poll(pollfds.data(), pollfds.size(), wakeFd >= 0 ? -1 : 500);
            if (rc < 0) {
                if (errno == EINTR) continue;
                LOG(ERROR) << "failed to poll, err: " << errno;
                continue;
            }
            if (rc == 0) {
                continue;
            }
            if (wakeFd >= 0 && (pollfds[numSysfs].revents & POLLIN)) {
                break;
            }
            throttleWakeup(&lastWake, kMinWakeInterval);
        }
        firstRead = false;

        // Read every node initially and on each wake-up: an unread sysfs node
        // keeps its event pending and poll() returns at once forever.
        bool enabled = false;
        for (size_t i = 0; i < numSysfs; ++i) {
            if (readBool(pollfds[i].fd)) {
                enabled = true;
            }
        }
        if (static_cast<int>(enabled) == lastEnabled) {
            continue;
        }
        lastEnabled = enabled;
        if (enabled) {
            res = mQueue->enableSensor(mSensorHandle, 20000 /* sample period */, 0 /* latency */);
            if (res != Result::OK) {
                LOG(ERROR) << "failed to enable sensor";
            }
        } else {
            res = mQueue->disableSensor(mSensorHandle);
            if (res != Result::OK) {
                LOG(DEBUG) << "failed to disable sensor";
            }
        }
    }
}
