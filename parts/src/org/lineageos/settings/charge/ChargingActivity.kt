/*
 * SPDX-FileCopyrightText: The Evolution X Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.settings.charge

import android.os.BatteryManager
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import org.lineageos.settings.R
import org.lineageos.settings.ui.ExpressiveFooter
import org.lineageos.settings.ui.ExpressiveGroup
import org.lineageos.settings.ui.ExpressiveRow
import org.lineageos.settings.ui.ExpressiveScaffold
import org.lineageos.settings.ui.ExpressiveScreen
import org.lineageos.settings.ui.ExpressiveSliderRow
import org.lineageos.settings.ui.ExpressiveSwitchRow
import org.lineageos.settings.ui.ExpressiveTheme

class ChargingActivity : ComponentActivity() {
    private val handler = Handler(Looper.getMainLooper())
    private val tick = object : Runnable {
        override fun run() {
            refreshLive()
            handler.postDelayed(this, REFRESH_MS)
        }
    }

    private var bypass by mutableStateOf(false)
    private var bypassStatus by mutableStateOf("")
    private var gameBypass by mutableStateOf(false)
    private var limitEnabled by mutableStateOf(false)
    private var limit by mutableIntStateOf(ChargingUtils.MAX_LIMIT)
    private var heatPause by mutableStateOf(false)
    private var battery by mutableStateOf(BatteryReading())

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        val bypassSupported = ChargingUtils.isBypassSupported(this)

        setContent {
            ExpressiveTheme {
                ExpressiveScaffold(
                    title = stringResource(R.string.charging_title),
                    onBack = { finish() },
                ) { padding ->
                    ExpressiveScreen(modifier = Modifier.padding(padding)) {
                        BypassGroup(bypassSupported)
                        LimitGroup(bypassSupported)
                        ChargeBoostGroup()
                        BatteryGroup()
                        ExpressiveFooter(stringResource(R.string.charging_footer))
                    }
                }
            }
        }
    }

    override fun onStart() {
        super.onStart()
        // The tile, GameSpace and Charging control can change these while we're away
        val context = this
        gameBypass = ChargingUtils.isGameBypassEnabled(context)
        limitEnabled = ChargingUtils.isLimitEnabled(context)
        limit = ChargingUtils.getLimit(context)
        heatPause = ChargingUtils.isHeatPauseEnabled(context)
        tick.run()
    }

    override fun onStop() {
        handler.removeCallbacks(tick)
        super.onStop()
    }

    private fun refreshLive() {
        bypass = ChargingUtils.isBypassEnabled(this)
        bypassStatus = ChargingUtils.getBypassStatus(this)
        battery = ChargingUtils.readBattery(this)
    }

    @Composable
    private fun BypassGroup(supported: Boolean) {
        ExpressiveGroup(title = stringResource(R.string.charging_bypass_title)) {
            item {
                ExpressiveSwitchRow(
                    titleText = stringResource(R.string.charging_bypass_now_title),
                    summaryText = when {
                        !supported -> stringResource(R.string.charging_unsupported)
                        bypass -> bypassStatus
                        else -> stringResource(R.string.charging_bypass_now_summary)
                    },
                    isChecked = bypass,
                    isEnabled = supported,
                    onChange = {
                        ChargingUtils.setBypassEnabled(this@ChargingActivity, it)
                        refreshLive()
                    },
                )
            }
            item {
                ExpressiveSwitchRow(
                    titleText = stringResource(R.string.charging_bypass_games_title),
                    summaryText = stringResource(R.string.charging_bypass_games_summary),
                    isChecked = gameBypass && supported,
                    isEnabled = supported,
                    onChange = {
                        ChargingUtils.setGameBypassEnabled(this@ChargingActivity, it)
                        gameBypass = it
                    },
                )
            }
        }
    }

    @Composable
    private fun LimitGroup(bypassSupported: Boolean) {
        ExpressiveGroup(title = stringResource(R.string.charging_limit_category)) {
            item {
                ExpressiveSwitchRow(
                    titleText = stringResource(R.string.charging_limit_title),
                    summaryText = stringResource(R.string.charging_limit_summary),
                    isChecked = limitEnabled,
                    onChange = {
                        ChargingUtils.setLimitEnabled(this@ChargingActivity, it)
                        limitEnabled = it
                    },
                )
            }
            item {
                ExpressiveSliderRow(
                    title = stringResource(R.string.charging_limit_level_title),
                    value = limit,
                    valueRange = ChargingUtils.MIN_LIMIT..ChargingUtils.MAX_LIMIT,
                    valueLabel = { "$it%" },
                    enabled = limitEnabled,
                    onValueChange = { limit = it },
                    onValueChangeFinished = {
                        ChargingUtils.setLimit(this@ChargingActivity, it)
                    },
                )
            }
            item {
                ExpressiveSwitchRow(
                    titleText = stringResource(R.string.charging_heat_title),
                    summaryText = stringResource(R.string.charging_heat_summary),
                    isChecked = heatPause && bypassSupported,
                    isEnabled = bypassSupported,
                    onChange = {
                        ChargingUtils.setHeatPauseEnabled(this@ChargingActivity, it)
                        heatPause = it
                    },
                )
            }
        }
    }

    @Composable
    private fun BatteryGroup() {
        val status = when {
            !battery.plugged -> R.string.charging_status_unplugged
            bypass -> R.string.charging_status_bypass
            battery.status == BatteryManager.BATTERY_STATUS_FULL -> R.string.charging_status_full
            battery.status == BatteryManager.BATTERY_STATUS_CHARGING ->
                R.string.charging_status_charging
            else -> R.string.charging_status_paused
        }
        ExpressiveGroup(title = stringResource(R.string.charging_battery_category)) {
            item { ValueRow(R.string.charging_status_title, stringResource(status)) }
            item {
                ValueRow(
                    R.string.charging_power_title,
                    stringResource(R.string.charging_power_value, battery.watts),
                )
            }
            item {
                ValueRow(
                    R.string.charging_current_title,
                    stringResource(R.string.charging_current_value, battery.amps),
                )
            }
            item {
                ValueRow(
                    R.string.charging_voltage_title,
                    stringResource(R.string.charging_voltage_value, battery.volts),
                )
            }
            item {
                ValueRow(
                    R.string.charging_temperature_title,
                    stringResource(R.string.charging_temperature_value, battery.celsius),
                )
            }
        }
    }

    @Composable
    private fun ValueRow(titleRes: Int, value: String) {
        ExpressiveRow(title = stringResource(titleRes), trailing = { Text(value) })
    }

    companion object {
        private const val REFRESH_MS = 1000L
    }
}
