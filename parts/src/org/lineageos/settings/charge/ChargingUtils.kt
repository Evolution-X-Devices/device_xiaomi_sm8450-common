/*
 * SPDX-FileCopyrightText: The Evolution X Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.settings.charge

import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.os.BatteryManager
import android.os.UserHandle
import android.provider.Settings
import kotlin.math.abs
import lineageos.health.HealthInterface
import org.lineageos.settings.R

/**
 * Charging settings on top of the Lineage health service, which writes the charging node through
 * its HAL. The limit is the limit mode of Charging control (Settings > Battery), so both screens
 * always show the same state.
 */
object ChargingUtils {
    /* Range accepted by LineageSettings.System.CHARGING_CONTROL_LIMIT */
    const val MIN_LIMIT = 70
    const val MAX_LIMIT = 100

    /* Shared with GameSpace, handled by GameStateDispatcher */
    private const val KEY_GAME_BYPASS = "bypass_charge_enabled"

    private fun health(context: Context) = HealthInterface.getInstance(context)

    fun isBypassSupported(context: Context): Boolean = health(context).isBypassChargingSupported

    fun isBypassEnabled(context: Context): Boolean = health(context).isBypassChargingEnabled

    fun setBypassEnabled(context: Context, enabled: Boolean) {
        health(context).setBypassChargingEnabled(enabled)
    }

    /** The level the battery is kept at, or -1 until a charger is connected. */
    fun getBypassLevel(context: Context): Int = health(context).bypassChargingLevel

    /** Says what bypass charging is doing, for the page and the tile. */
    fun getBypassStatus(context: Context): String {
        val level = getBypassLevel(context)
        return if (level >= 0) {
            context.getString(R.string.charging_bypass_holding, level)
        } else {
            context.getString(R.string.charging_bypass_waiting)
        }
    }

    fun isGameBypassEnabled(context: Context): Boolean = Settings.System.getIntForUser(
        context.contentResolver, KEY_GAME_BYPASS, 0, UserHandle.USER_CURRENT
    ) == 1

    fun setGameBypassEnabled(context: Context, enabled: Boolean) {
        Settings.System.putIntForUser(
            context.contentResolver, KEY_GAME_BYPASS, if (enabled) 1 else 0,
            UserHandle.USER_CURRENT
        )
    }

    fun isLimitEnabled(context: Context): Boolean =
        health(context).enabled && health(context).mode == HealthInterface.MODE_LIMIT

    fun setLimitEnabled(context: Context, enabled: Boolean) {
        if (enabled) {
            health(context).setMode(HealthInterface.MODE_LIMIT)
        }
        health(context).setEnabled(enabled)
    }

    fun getLimit(context: Context): Int = health(context).limit.coerceIn(MIN_LIMIT, MAX_LIMIT)

    fun setLimit(context: Context, limit: Int) {
        health(context).setLimit(limit)
    }

    fun isHeatPauseEnabled(context: Context): Boolean = health(context).isHeatPauseEnabled

    fun setHeatPauseEnabled(context: Context, enabled: Boolean) {
        health(context).setHeatPauseEnabled(enabled)
    }

    /** Subtitle of the Charging entry in Settings. */
    fun getSummary(context: Context): String = when {
        isBypassEnabled(context) -> getBypassStatus(context)
        isLimitEnabled(context) ->
            context.getString(R.string.charging_limit_value, getLimit(context))
        else -> context.getString(R.string.charging_summary)
    }

    fun readBattery(context: Context): BatteryReading {
        val status = context.registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
        val microamps = context.getSystemService(BatteryManager::class.java)
            ?.getIntProperty(BatteryManager.BATTERY_PROPERTY_CURRENT_NOW) ?: Int.MIN_VALUE
        return BatteryReading(
            plugged = (status?.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0) ?: 0) != 0,
            status = status?.getIntExtra(BatteryManager.EXTRA_STATUS, 0) ?: 0,
            // The sign depends on the kernel, the status already tells the direction
            amps = if (microamps == Int.MIN_VALUE) 0f else abs(microamps / 1_000_000f),
            volts = (status?.getIntExtra(BatteryManager.EXTRA_VOLTAGE, 0) ?: 0) / 1000f,
            celsius = (status?.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, 0) ?: 0) / 10f,
        )
    }
}

/** What the battery itself is doing. Its current is close to zero in bypass charging. */
data class BatteryReading(
    val plugged: Boolean = false,
    val status: Int = 0,
    val amps: Float = 0f,
    val volts: Float = 0f,
    val celsius: Float = 0f,
) {
    val watts: Float get() = amps * volts
}
