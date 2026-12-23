/*
 * Copyright (C) 2024 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "SensorNotifier"

#include <android-base/logging.h>
#include <android-base/properties.h>
#include <hidl/HidlSupport.h>
#include <hidl/HidlTransportSupport.h>
#include <unistd.h>

#include <cstdlib>

#include "SensorNotifierExt.h"
#include "SscCalApi.h"
#include "notifiers/LightNotifier.h"
#include "notifiers/NonUiNotifier.h"

namespace {

struct SensorManagerDeathRecipient : public android::hardware::hidl_death_recipient {
    void serviceDied(uint64_t /*cookie*/,
                     const android::wp<android::hidl::base::V1_0::IBase>& /*who*/) override {
        LOG(ERROR) << "ISensorManager died, exiting for restart";
        _exit(EXIT_FAILURE);
    }
};

}  // namespace

int main() {
    android::hardware::configureRpcThreadpool(4, true /* callerWillJoin */);

    sp<ISensorManager> manager = ISensorManager::getService();
    if (manager == nullptr) {
        LOG(ERROR) << "failed to get ISensorManager";
        return EXIT_FAILURE;
    }

    sp<SensorManagerDeathRecipient> deathRecipient = new SensorManagerDeathRecipient();
    auto linkRes = manager->linkToDeath(deathRecipient, 0 /* cookie */);
    if (linkRes.isDeadObject()) {
        LOG(ERROR) << "ISensorManager died during startup, exiting for restart";
        return EXIT_FAILURE;
    }
    if (!linkRes.isOk() || !static_cast<bool>(linkRes)) {
        LOG(WARNING) << "failed to linkToDeath on ISensorManager";
    }

    SscCalApiWrapper::getInstance().initCurrentSensors(
            android::base::GetBoolProperty("persist.vendor.debug.ssccalapi", false));

    std::vector<std::unique_ptr<SensorNotifier>> notifiers;
    notifiers.push_back(std::make_unique<LightNotifier>(manager));
    notifiers.push_back(std::make_unique<NonUiNotifier>(manager));
    for (const auto& notifier : notifiers) {
        notifier->activate();
    }

    std::unique_ptr<SensorNotifierExt> sensorNotifierExt =
            std::make_unique<SensorNotifierExt>(manager);
    for (const auto& notifier : sensorNotifierExt->mNotifiers) {
        notifier->activate();
    }

    android::hardware::joinRpcThreadpool();

    // Should never reach this
    return EXIT_SUCCESS;
}
