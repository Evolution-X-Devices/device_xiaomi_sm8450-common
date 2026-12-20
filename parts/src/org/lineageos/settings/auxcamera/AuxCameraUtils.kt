/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-FileCopyrightText: Paranoid Android
 * SPDX-FileCopyrightText: Project Infinity X
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.settings.auxcamera

import android.content.Context
import android.os.SystemProperties
import android.provider.Settings
import org.lineageos.settings.utils.Logging

object AuxCameraUtils {

    private const val TAG = "AuxCameraUtils"

    private const val ALLOWLIST_PROP = "vendor.camera.aux.packagelist"

    // SystemProperties.set() rejects longer values for non read-only properties
    private const val MAX_PROP_VALUE_BYTES = 91

    // Keep in sync with vendor.camera.aux.packageexcludelist in properties/vendor.prop
    private const val DEFAULT_EXCLUDED_APPS =
        "com.adobe.scan.android,com.tencent.mm,us.zoom.videomeetings,in.org.npci.upiapp"

    // Keep in sync with vendor.camera.aux.packagelist in the device tree
    private const val DEFAULT_ALLOWED_APPS =
        "com.android.camera,org.codeaurora.snapcam,com.android.MGC,com.google.android.GoogleCamera"

    private val alwaysAllowedApps = DEFAULT_ALLOWED_APPS.split(',')

    /**
     * Devices that ship vendor.camera.aux.packagelist hide the auxiliary cameras from every other
     * app, so the selected apps are added to that list. Without it every app sees them and the
     * selected apps are excluded instead.
     */
    val isAllowlist: Boolean = SystemProperties.get(ALLOWLIST_PROP).isNotEmpty()

    // The two lists mean the opposite, never reuse the state of one for the other
    private val propName =
        if (isAllowlist) "persist.sys.aux_camera_allowlist" else "persist.sys.aux_camera_control"
    private val settingsKey =
        if (isAllowlist) "aux_camera_allowed_apps" else "aux_camera_excluded_apps"
    private val enabledKey =
        if (isAllowlist) "aux_camera_allow_enabled" else "aux_camera_enabled"
    private val defaultApps = if (isAllowlist) "" else DEFAULT_EXCLUDED_APPS
    private val disabledValue = if (isAllowlist) DEFAULT_ALLOWED_APPS else DEFAULT_EXCLUDED_APPS

    @Volatile
    private var cachedApps: Set<String>? = null

    fun isEnabled(context: Context): Boolean =
        Settings.System.getInt(
            context.contentResolver,
            enabledKey,
            0,
        ) == 1

    fun setEnabled(context: Context, enabled: Boolean) {
        Settings.System.putInt(
            context.contentResolver,
            enabledKey,
            if (enabled) 1 else 0,
        )

        if (enabled) {
            restore(context)
        } else {
            applyProp(disabledValue)
        }
    }

    fun getApps(context: Context): Set<String> {
        cachedApps?.let { return it }

        val value = Settings.System.getString(
            context.contentResolver,
            settingsKey,
        ) ?: defaultApps

        val validApps = buildSet {
            value.split(',')
                .asSequence()
                .map(String::trim)
                .filter(String::isNotEmpty)
                .forEach { pkg ->
                    if (isInstalled(context, pkg)) {
                        add(pkg)
                    }
                }
        }

        val cleaned = validApps.joinToString(",")

        if (cleaned != value) {
            Settings.System.putString(
                context.contentResolver,
                settingsKey,
                cleaned,
            )
            Logging.i(TAG, "Cleaned aux camera app list")
        }

        cachedApps = validApps
        return validApps
    }

    fun isAlwaysAllowed(packageName: String): Boolean =
        isAllowlist && packageName in alwaysAllowedApps

    private fun isInstalled(context: Context, packageName: String): Boolean =
        runCatching {
            context.packageManager.getApplicationInfo(packageName, 0)
        }.isSuccess

    /** The apps to write to the property, installed camera apps always come first. */
    private fun getPropApps(context: Context, apps: Set<String>): List<String> =
        if (isAllowlist) {
            (alwaysAllowedApps.filter { isInstalled(context, it) } + apps).distinct()
        } else {
            apps.toList()
        }

    fun isAppEnabled(
        context: Context,
        packageName: String,
    ): Boolean = packageName in getApps(context)

    fun setAppEnabled(
        context: Context,
        packageName: String,
        enabled: Boolean,
    ): Boolean {
        val apps = getApps(context).toMutableSet()

        if (enabled) {
            apps += packageName
        } else {
            apps -= packageName
        }

        val propValue = getPropApps(context, apps).joinToString(",")

        if (enabled && propValue.toByteArray().size > MAX_PROP_VALUE_BYTES) {
            Logging.w(TAG, "App list exceeds property limit, not adding $packageName")
            return false
        }

        cachedApps = apps

        Settings.System.putString(
            context.contentResolver,
            settingsKey,
            apps.joinToString(","),
        )

        restore(context)

        return true
    }

    fun restore(context: Context) {
        if (!isEnabled(context)) return

        // A camera app installed later can push the list past the limit, drop the last apps then
        val apps = getPropApps(context, getApps(context)).toMutableList()
        while (apps.joinToString(",").toByteArray().size > MAX_PROP_VALUE_BYTES) {
            apps.removeAt(apps.lastIndex)
        }

        applyProp(apps.joinToString(","))
    }

    private fun applyProp(value: String) {
        try {
            SystemProperties.set(propName, value.ifBlank { "none" })
        } catch (e: Exception) {
            Logging.e(TAG, "Failed to set $propName", e)
        }
    }
}
