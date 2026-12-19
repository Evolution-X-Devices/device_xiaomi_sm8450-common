/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Prebuilt system_ext/lib64/libwfdmmsrc_system.so stack-allocates 0x1f8 (504)
 * bytes for android::SurfaceComposerClient::Transaction inside
 * WFDMMSourceOverlayCapture::configureVirtualDisplay(), whereas Android 17 QPR2
 * sizeof(Transaction) is 792 (0x318) bytes.
 *
 * The extract-files fixup renames its five Transaction dynamic imports to
 * wfd_txn_* and NOPs the inlined old-layout destructor call at 0x1c5d0.
 * This shim backs each caller stack slot with a heap-allocated QPR2 Transaction
 * while placing the real Transaction vtable pointer at offset 0 so all caller
 * __cfi_slowpath() checks pass natively.
 */

#define LOG_TAG "wfd_txn_shim"

#include <gui/SurfaceComposerClient.h>
#include <log/log.h>
#include <ui/LayerStack.h>
#include <ui/Rect.h>
#include <ui/Rotation.h>
#include <utils/Errors.h>
#include <utils/StrongPointer.h>

#include <cstdint>
#include <cstring>
#include <new>

namespace {

using android::IBinder;
using android::Rect;
using android::Surface;
using android::SurfaceComposerClient;
using android::sp;
using android::status_t;
namespace ui = android::ui;

constexpr uint64_t kProxyMagic = 0x57464454584e5058ULL;  // "WFDTXNPX"

struct WfdTxnProxy {
    void* vptr;
    uint64_t magic;
    SurfaceComposerClient::Transaction* real;
};

static_assert(sizeof(WfdTxnProxy) <= 0x1f8, "WfdTxnProxy must fit inside caller 0x1f8 slot");

SurfaceComposerClient::Transaction* unwrap(void* raw, const char* fn) {
    if (!raw) {
        ALOGE("%s: null proxy", fn);
        return nullptr;
    }
    auto* proxy = static_cast<WfdTxnProxy*>(raw);
    if (proxy->magic != kProxyMagic || !proxy->real) {
        ALOGE("%s: invalid proxy (magic=0x%llx, real=%p)", fn,
              static_cast<unsigned long long>(proxy->magic), proxy->real);
        return nullptr;
    }
    return proxy->real;
}

}  // namespace

extern "C" {

__attribute__((visibility("default"))) void wfd_txn_ctor(void* raw) {
    if (!raw) {
        return;
    }
    auto* proxy = static_cast<WfdTxnProxy*>(raw);
    proxy->vptr = nullptr;
    proxy->magic = 0;
    proxy->real = nullptr;

    auto* real = new (std::nothrow) SurfaceComposerClient::Transaction();
    if (!real) {
        ALOGE("wfd_txn_ctor: failed to allocate Transaction");
        return;
    }

    // Copy the real QPR2 Transaction vtable pointer to offset 0 so caller
    // __cfi_slowpath() checks against the Transaction type hash pass natively.
    std::memcpy(&proxy->vptr, static_cast<const void*>(real), sizeof(proxy->vptr));
    proxy->magic = kProxyMagic;
    proxy->real = real;
}

__attribute__((visibility("default"))) status_t wfd_txn_setDisplaySurface(
        void* raw, const sp<IBinder>& token, const sp<Surface>& surface) {
    auto* real = unwrap(raw, "wfd_txn_setDisplaySurface");
    if (!real) {
        return android::NO_INIT;
    }
    return real->setDisplaySurface(token, surface);
}

__attribute__((visibility("default"))) void wfd_txn_setDisplayLayerStack(
        void* raw, const sp<IBinder>& token, ui::LayerStack layerStack) {
    auto* real = unwrap(raw, "wfd_txn_setDisplayLayerStack");
    if (!real) {
        return;
    }
    real->setDisplayLayerStack(token, layerStack);
}

__attribute__((visibility("default"))) void wfd_txn_setDisplayProjection(
        void* raw, const sp<IBinder>& token, ui::Rotation orientation,
        const Rect& layerStackRect, const Rect& displayRect) {
    auto* real = unwrap(raw, "wfd_txn_setDisplayProjection");
    if (!real) {
        return;
    }
    real->setDisplayProjection(token, orientation, layerStackRect, displayRect);
}

__attribute__((visibility("default"))) status_t wfd_txn_apply(
        void* raw, bool synchronous, bool oneWay) {
    auto* real = unwrap(raw, "wfd_txn_apply");
    if (!real) {
        return android::NO_INIT;
    }
    const status_t rc = real->apply(synchronous, oneWay);
    delete real;
    auto* proxy = static_cast<WfdTxnProxy*>(raw);
    proxy->vptr = nullptr;
    proxy->magic = 0;
    proxy->real = nullptr;
    return rc;
}

}  // extern "C"
