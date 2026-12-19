#!/usr/bin/env -S PYTHONPATH=../../../tools/extract-utils python3
#
# SPDX-FileCopyrightText: 2024 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

import os
import subprocess
import tempfile
from pathlib import Path

from extract_utils.fixups_blob import (
    blob_fixup,
    blob_fixups_user_type,
)
from extract_utils.fixups_lib import (
    lib_fixup_remove,
    lib_fixups,
    lib_fixups_user_type,
)
from extract_utils.main import (
    ExtractUtils,
    ExtractUtilsModule,
)
from extract_utils.tools import (
    DEFAULT_PATCHELF_VERSION,
    patchelf_version_path_map,
)
from extract_utils.utils import run_cmd

namespace_imports = [
    'device/xiaomi/sm8450-common',
    'hardware/qcom-caf/sm8450-6.6',
    'hardware/qcom-caf/wlan',
    'hardware/xiaomi',
    'vendor/qcom/opensource/commonsys/display',
    'vendor/qcom/opensource/commonsys-intf/display',
    'vendor/qcom/opensource/dataservices',
]


def lib_fixup_vendor_suffix(lib: str, partition: str, *args, **kwargs):
    return f'{lib}_{partition}' if partition == 'vendor' else None


def lib_fixup_system_suffix(lib: str, partition: str, *args, **kwargs):
    return f'{lib}_system' if partition in ['system', 'system_ext', 'product'] else None


# SurfaceComposerClient::Transaction imports of libwfdmmsrc_system.so routed to
# libwfd_transaction_shim (device/xiaomi/sm8450-common/compat/wfd_transaction_shim.cpp)
wfd_transaction_symbols = [
    (
        '_ZN7android21SurfaceComposerClient11TransactionC1Ev',
        'wfd_txn_ctor',
    ),
    (
        '_ZN7android21SurfaceComposerClient11Transaction17setDisplaySurfaceERKNS_2spINS_7IBinderEEERKNS2_INS_7SurfaceEEE',
        'wfd_txn_setDisplaySurface',
    ),
    (
        '_ZN7android21SurfaceComposerClient11Transaction20setDisplayLayerStackERKNS_2spINS_7IBinderEEENS_2ui10LayerStackE',
        'wfd_txn_setDisplayLayerStack',
    ),
    (
        '_ZN7android21SurfaceComposerClient11Transaction20setDisplayProjectionERKNS_2spINS_7IBinderEEENS_2ui8RotationERKNS_4RectESB_',
        'wfd_txn_setDisplayProjection',
    ),
    (
        '_ZN7android21SurfaceComposerClient11Transaction5applyEbb',
        'wfd_txn_apply',
    ),
]


def rename_wfd_transaction_symbols(ctx, file, file_path, *args, **kwargs):
    if b'_ZN7android21SurfaceComposerClient11TransactionC1Ev\x00' not in Path(file_path).read_bytes():
        return
    with tempfile.NamedTemporaryFile('w', delete=False) as name_map:
        for old_sym, new_sym in wfd_transaction_symbols:
            name_map.write(f'{old_sym} {new_sym}\n')
    try:
        run_cmd(
            [
                patchelf_version_path_map[DEFAULT_PATCHELF_VERSION],
                '--rename-dynamic-symbols',
                name_map.name,
                file_path,
            ]
        )
    finally:
        os.unlink(name_map.name)


lib_fixups: lib_fixups_user_type = {
    **lib_fixups,
    # These dependencies are supplied by the per-device vendor namespace.
    ('libcamxcommonutils', 'libcamxsettingsmanager'): lib_fixup_remove,
    (
        'vendor.qti.hardware.dpmservice@1.0',
        'vendor.qti.hardware.dpmservice@1.1',
        'vendor.qti.hardware.qccsyshal@1.0',
        'vendor.qti.hardware.qccsyshal@1.1',
        'vendor.qti.hardware.qccvndhal@1.0',
        'vendor.qti.imsrtpservice@3.0',
        'vendor.qti.diaghal@1.0',
        'vendor.qti.hardware.wifidisplaysession_aidl-V1-ndk',
        'com.qualcomm.qti.dpm.api@1.0',
    ): lib_fixup_vendor_suffix,
    'libaudiofoundation': lib_fixup_system_suffix,
}

blob_fixups: blob_fixups_user_type = {
    'system/framework/WfdCommon.jar': blob_fixup()
        .apktool_patch('blob-patches/WfdCommon.patch'),
    'system_ext/etc/seccomp_policy/tcmd.policy': blob_fixup()
        .add_line_if_missing('lseek: 1'),
    # Grow the android::Surface allocation at 0x1c484 from 0x4a0 to 0x600: it is
    # 0x508 in Android 17 QPR2, and our frameworks/native adds more fields. Also
    # NOP the inlined 0x1f8 ~Transaction() call at 0x1c5d0, and route
    # Transaction methods through libwfd_transaction_shim.so.
    'system_ext/lib64/libwfdmmsrc_system.so': blob_fixup()
        .sig_replace(
            '34 0a 00 94 00 94 80 52 ea 06 00 94',
            '34 0a 00 94 00 c0 80 52 ea 06 00 94',
        )
        .sig_replace(
            'e0 43 00 91 79 00 00 94 f3 03 1f 2a',
            'e0 43 00 91 1f 20 03 d5 f3 03 1f 2a',
        )
        .call(rename_wfd_transaction_symbols, need_tmp_dir=False)
        .add_needed('libwfd_transaction_shim.so'),
    'system_ext/lib64/libwfdservice.so': blob_fixup()
        .replace_needed('android.media.audio.common.types-V4-cpp.so', 'android.media.audio.common.types-V6-cpp.so'),
    'system_ext/lib64/vendor.qti.hardware.qccsyshal@1.2-halimpl.so': blob_fixup()
        .replace_needed('libprotobuf-cpp-full.so', 'libprotobuf-cpp-full-21.7.so'),
    (
        'vendor/etc/msm_irqbalance.conf'
    ): blob_fixup()
        .regex_replace(
            r'(IGNORED_IRQ=27,23,38)$',
            r'\1,115,332'
        ),
    'vendor/etc/perf/perfboostsconfig.xml': blob_fixup()
        .regex_replace(
            r'(Id="0x00001081" Type="1" Enable="true" Timeout="2000" Target="taro,cape,ukee"\n\s+Resources="[^"]*?0x4281C000, 2000, 0x5FC00000, 0)"',
            r'\1, 0x4280C000, 364"',
        )
        .regex_replace(
            r'(Id="0x00001082" Type="1" Enable="true" Timeout="400" Target="taro,cape,ukee"\n\s+Resources="[^"]*?0x4281C000, 2000, 0x5FC00000, 0)"',
            r'\1, 0x4280C000, 364"',
        )
        .regex_replace(
            r'(Id="0x00001082" Type="2" Enable="true" Timeout="400" Target="taro,cape,ukee"\n\s+Resources="[^"]*?0x40C48000,0x1)"',
            r'\1, 0x4280C000, 364"',
        )
        .regex_replace(
            r'(Id="0x00001080" Type="2" Enable="true" )Target="cape"( Fps="(?:60|90|120|144)")',
            r'\1Target="taro,cape,ukee"\2',
        )
        .regex_replace(
            r'(Id="0x000010B0" Type="0" Enable="true" Timeout="0" )Target="taro,cape"',
            r'\1Target="taro,cape,ukee"',
        ),
    'vendor/etc/perf/targetsysnodesconfigs.xml': blob_fixup()
        .regex_replace(
            r'(\s*<SysNode Idx="0x8" Node="/sys/kernel/msm_performance/parameters/evnt_gplaf_pid" />)(?!\n\s*<SysNode Idx="0xB")',
            r'\1\n'
            r'        <SysNode Idx="0xB" Node="/sys/kernel/msm_performance/notify/aggr_big_nr" />\n'
            r'        <SysNode Idx="0xC" Node="/sys/kernel/msm_performance/notify/aggr_top_load" />\n'
            r'        <SysNode Idx="0xD" Node="/sys/kernel/msm_performance/parameters/core_ctl_register" />\n'
            r'        <SysNode Idx="0xE" Node="/sys/kernel/msm_performance/notify/top_load_cluster" />\n'
            r'        <SysNode Idx="0xF" Node="/sys/kernel/msm_performance/notify/curr_cap_cluster" />',
        ),
    (
        'vendor/bin/hw/android.hardware.security.keymint-service-qti',
        'vendor/lib64/libqtikeymint.so',
    ): blob_fixup()
        .replace_needed(
            'android.hardware.security.keymint-V1-ndk_platform.so',
            'android.hardware.security.keymint-V1-ndk.so',
        )
        .replace_needed(
            'android.hardware.security.secureclock-V1-ndk_platform.so',
            'android.hardware.security.secureclock-V1-ndk.so',
        )
        .replace_needed(
            'android.hardware.security.sharedsecret-V1-ndk_platform.so',
            'android.hardware.security.sharedsecret-V1-ndk.so',
        )
        .add_needed('android.hardware.security.rkp-V1-ndk.so'),
    (
        'vendor/bin/hw/vendor.qti.media.c2@1.0-service',
        'vendor/bin/hw/vendor.qti.media.c2audio@1.0-service',
    ): blob_fixup()
        .sig_replace(
            '00 2a 80 52',
            '00 2c 80 52',
        ),
    'vendor/bin/netmgrd': blob_fixup()
        .add_needed('libnetmgrportutils_shim.so'),
    'vendor/bin/init.qti.media.sh': blob_fixup()
        .regex_replace(
            r'(\s*)if \[ \$build_codename -le "13" \]; then\n\s*(setprop vendor\.netflix\.bsp_rev "Q(?:7450-35705-1|8450-34634-1)")\n\s*fi',
            r'\1\2',
        ),
    'vendor/bin/qcc-trd': blob_fixup()
        .replace_needed(
            'libgrpc++_unsecure.so', 'libgrpc++_unsecure_prebuilt.so'
        ),
    'vendor/etc/display/DPU8__.xml': blob_fixup()
        .regex_replace('.*<Param62>.*\n', '')
        .regex_replace('Param63', 'Param70')
        .regex_replace('Param64', 'Param71')
        .regex_replace('Param65', 'Param72')
        .regex_replace('Param66', 'Param73'),
    (
       'vendor/etc/media_codecs_cape.xml',
       'vendor/etc/media_codecs_diwali_v0.xml',
       'vendor/etc/media_codecs_diwali_v1.xml',
       'vendor/etc/media_codecs_diwali_v2.xml',
       'vendor/etc/media_codecs_taro.xml',
    ): blob_fixup()
        .regex_replace('.+media_codecs_(google_audio|google_c2|google_telephony|vendor_audio|dolby_audio|dolby_vision).+\n', '')
        .regex_replace(
            r'(\s*)<Include href="media_codecs_c2_audio.xml" />',
            r'\1<Include href="media_codecs_dolby_audio.xml" />\1<Include href="media_codecs_dolby_vision.xml" />\1<Include href="media_codecs_c2_audio.xml" />',
        ),
    'vendor/etc/media_codecs_ukee.xml': blob_fixup()
        .regex_replace('.+media_codecs_(google_audio|google_c2|google_telephony|vendor_audio|dolby_audio|dolby_vision).+\n', '')
        .regex_replace(
            r'(\s*)<Include href="media_codecs_c2_audio.xml" />',
            r'\1<Include href="media_codecs_dolby_audio.xml" />\1<Include href="media_codecs_dolby_vision.xml" />\1<Include href="media_codecs_c2_audio.xml" />',
        )
        .regex_replace(
            r'([ \t]*)<Feature name="adaptive-playback" />(?!\n[ \t]*<Feature name="dynamic-color-aspects" />)',
            r'\g<0>\n\1<Feature name="dynamic-color-aspects" />',
        ),
    (
        'vendor/etc/media_cape/video_system_specs.json',
        'vendor/etc/media_diwali_v0/video_system_specs.json',
        'vendor/etc/media_diwali_v1/video_system_specs.json',
        'vendor/etc/media_diwali_v2/video_system_specs.json',
        'vendor/etc/media_taro/video_system_specs.json',
        'vendor/etc/media_ukee/video_system_specs.json',
    ): blob_fixup().regex_replace('.*"libqc2vppfilter.so"\n', ''),
    'vendor/etc/seccomp_policy/c2audio.vendor.ext-arm64.policy': blob_fixup()
        .add_line_if_missing('getppid: 1')
        .add_line_if_missing('setsockopt: 1')
        .add_line_if_missing('uname: 1'),
    'vendor/etc/vintf/manifest/c2_manifest_vendor.xml': blob_fixup()
        .regex_replace('.+dolby.+\n', '')
        .regex_replace('format="hidl"', 'format="aidl"')
        .regex_replace('.+<(transport|version)>.+\n', '')
        .regex_replace('.+<instance>software</instance>\n', ''),
    (
        'vendor/lib64/libdpps.so',
        'vendor/lib64/libsnapdragoncolor-manager.so',
    ): blob_fixup()
        .replace_needed('libtinyxml2.so', 'libtinyxml2-v34.so'),
    'vendor/lib64/hw/vulkan.adreno.so': blob_fixup()
        # Disable Concurrent Binning on Adreno 730/725 (chipid 0x006002da) so
        # PDX268's V@0800.79 uses its native non-CB path instead of emitting BV
        # CP_WAIT_TIMESTAMP packets (which deadlock A730 SQE on preemption) or
        # dropping BV synchronization via CP_NOP (which causes Vulkan flicker).
        .sig_replace(
            '50 5b 80 52 10 0c a0 72 5f 01 10 6b a0 01 00 54 26 00 80 52 7f ca 20 b9',
            '50 5b 80 52 10 0c a0 72 5f 01 10 6b 1f 20 03 d5 26 00 80 52 7f ca 20 b9',
        ),
    'vendor/lib64/libcamximageformatutils.so': blob_fixup()
        .replace_needed('android.hardware.graphics.allocator-V1-ndk.so', 'android.hardware.graphics.allocator-V2-ndk.so'),
    'vendor/lib64/vendor.qti.hardware.camera.postproc@1.0-service-impl.so': blob_fixup()
        .replace_needed('android.hardware.camera.common-V2-ndk.so', 'android.hardware.camera.common-V1-ndk.so')
        .replace_needed('android.hardware.graphics.allocator-V1-ndk.so', 'android.hardware.graphics.allocator-V2-ndk.so'),
    'vendor/lib64/libdisplayqos.so': blob_fixup()
        .sig_replace('68 00 b0 52', 'a8 00 b0 52')
        .sig_replace(
            '44 50 55 38 33 30 2e 78 6d 6c',
            '44 50 55 38 5f 5f 2e 78 6d 6c',
        ),
    'vendor/lib64/libhdr_tm.so': blob_fixup()
        # HdrImp::GetHdrVer() formats major version as "3", while libsdmextension
        # checks strictly for "2.0"/"3.0"/"4.0" (len == 3). Return SSO "3.0".
        .sig_replace(
            'e0 27 40 b9 e8 23 00 91 bc 7b 00 94',
            '1f 20 03 d5 1f 20 03 d5 1f 20 03 d5',
        )
        .sig_replace(
            'e8 0f 40 f9 e0 83 c0 3c f3 03 1f 2a a8 0a 00 f9 a0 02 80 3d',
            'c8 60 86 52 c8 05 a6 72 f3 03 1f 2a a8 7e 00 a9 bf 0a 00 f9',
        ),
    'vendor/lib64/libqcodec2_core.so': blob_fixup()
        .replace_needed('android.hardware.graphics.common-V5-ndk.so', 'android.hardware.graphics.common-V7-ndk.so')
        # QC2Component::prepareInputPack() fallback color aspects for unspecified VTxr
        # inputs default to BT.601 and only check linear RGBA_8888 (1) for RANGE_LIMITED,
        # missing RGBA8888_UBWC (0xc2000000) which falls into RANGE_FULL (1) while MP4
        # colr declares BT.709 LIMITED. Default unspecified SDR VTxr inputs to BT.709 and
        # use signed <= 1 so both RGBA_8888 and RGBA8888_UBWC select RANGE_LIMITED (2).
        .sig_replace(
            'e8 26 40 b9 fb 03 14 2a 1f fd 03 71 40 00 00 54 68 00 00 35 68 00 80 52 e8 26 00 b9',
            'e8 26 40 b9 fb 03 14 2a 1f fd 03 71 40 00 00 54 68 00 00 35 28 00 80 52 e8 26 00 b9',
        )
        .sig_replace(
            'e8 2e 40 b9 1f fd 03 71 40 00 00 54 68 00 00 35 68 00 80 52 e8 2e 00 b9',
            'e8 2e 40 b9 1f fd 03 71 40 00 00 54 68 00 00 35 28 00 80 52 e8 2e 00 b9',
        )
        .sig_replace(
            'e0 43 40 f9 5c 52 00 94 28 00 80 52 1f 04 00 71 08 15 88 1a 08 03 00 b9',
            'e0 43 40 f9 5c 52 00 94 28 00 80 52 1f 04 00 71 08 c5 88 1a 08 03 00 b9',
        ),
    'vendor/lib64/libwfdmmsrc_proprietary.so': blob_fixup()
        .replace_needed('android.media.audio.common.types-V2-ndk.so', 'android.media.audio.common.types-V3-ndk.so'),
    'vendor/lib64/libssc.so': blob_fixup()
        .sig_replace('C2 09 00 94', '1F 20 03 D5')
        .sig_replace('F4 05 00 94', '1F 20 03 D5')
        .sig_replace('63 05 00 94', '1F 20 03 D5')
        .sig_replace('51 05 00 94', '1F 20 03 D5'),
    'vendor/lib64/vendor.libdpmframework.so': blob_fixup()
        .add_needed('libhidlbase_shim.so'),
}  # fmt: skip

module = ExtractUtilsModule(
    'sm8450-common',
    'xiaomi',
    blob_fixups=blob_fixups,
    lib_fixups=lib_fixups,
    namespace_imports=namespace_imports,
)

if __name__ == '__main__':
    utils = ExtractUtils.device(module)
    utils.run()
