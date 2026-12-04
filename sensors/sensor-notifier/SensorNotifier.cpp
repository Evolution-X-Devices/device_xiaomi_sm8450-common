/*
 * Copyright (C) 2024 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "SensorNotifier"

#include "SensorNotifier.h"

#include <android-base/logging.h>
#include <sys/eventfd.h>
#include <unistd.h>

using android::hardware::sensors::V1_0::SensorFlagBits;
using android::hardware::sensors::V1_0::SensorInfo;

SensorNotifier::SensorNotifier(sp<ISensorManager> manager)
    : mManager(manager), mStopFd(eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)) {}

SensorNotifier::~SensorNotifier() {
    if (mQueue != nullptr) {
        /*
         * Free the event queue.
         * kernel calls decStrong() on server side implementation of IEventQueue,
         * hence resources (including the callback) are freed as well.
         */
        mQueue = nullptr;
    }
}

Result SensorNotifier::initializeSensorQueue(std::string typeAsString, bool wakeup,
                                             sp<IEventQueueCallback> callback) {
    Result res = Result::UNKNOWN_ERROR;
    std::vector<SensorInfo> sensorList;

    auto status = mManager->getSensorList([&sensorList, &res](const auto& l, auto r) {
        sensorList = l;
        res = r;
    });
    if (!status.isOk()) {
        LOG(ERROR) << "failed to get sensors list: " << status.description();
        return Result::UNKNOWN_ERROR;
    }
    if (res != Result::OK) {
        LOG(ERROR) << "failed to get sensors list";
        return res;
    }
    auto it = std::find_if(sensorList.begin(), sensorList.end(),
                           [this, &typeAsString, &wakeup](const SensorInfo& sensor) {
                               return (sensor.typeAsString == typeAsString) &&
                                      ((sensor.flags & SensorFlagBits::WAKE_UP) == wakeup);
                           });

    if (it != sensorList.end()) {
        mSensorHandle = it->sensorHandle;
    } else {
        LOG(ERROR) << "failed to get " << typeAsString << " sensor with wake-up: " << wakeup;
        return Result::NOT_EXIST;
    }

    res = Result::UNKNOWN_ERROR;
    status = mManager->createEventQueue(callback, [this, &res](const auto& q, auto r) {
        this->mQueue = q;
        res = r;
    });
    if (!status.isOk()) {
        LOG(ERROR) << "failed to create event queue: " << status.description();
        return Result::UNKNOWN_ERROR;
    }
    if (res != Result::OK) {
        LOG(ERROR) << "failed to create event queue";
        return res;
    }
    if (mQueue == nullptr) return Result::NO_INIT;

    return Result::OK;
}

void SensorNotifier::activate() {
    if (mActive.exchange(true)) {
        return;
    }
    if (mStopFd.get() >= 0) {
        uint64_t val = 0;
        (void)read(mStopFd.get(), &val, sizeof(val));
    }
    if (mThread.joinable()) {
        mThread.join();
    }
    mThread = std::thread(&SensorNotifier::notify, this);
}

void SensorNotifier::deactivate() {
    mActive = false;
    if (mStopFd.get() >= 0) {
        uint64_t one = 1;
        (void)write(mStopFd.get(), &one, sizeof(one));
    }
    if (mThread.joinable()) {
        mThread.join();
    }
    if (mQueue != nullptr) {
        mQueue->disableSensor(mSensorHandle);
    }
}
