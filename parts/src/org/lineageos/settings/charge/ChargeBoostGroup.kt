/*
 * SPDX-FileCopyrightText: The Evolution X Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.settings.charge

import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import org.lineageos.settings.R
import org.lineageos.settings.ui.ExpressiveGroup
import org.lineageos.settings.ui.ExpressiveSwitchRow

/** Wired fast charge boost, see [ChargeBoostUtils]. */
@Composable
fun ChargeBoostGroup() {
    val context = LocalContext.current
    val supported = remember { ChargeBoostUtils.isSupported() }
    var boost by remember { mutableStateOf(ChargeBoostUtils.isEnabled(context)) }
    var forceAuth by remember { mutableStateOf(ChargeBoostUtils.isForceAuthEnabled(context)) }

    ExpressiveGroup(title = stringResource(R.string.charge_boost_title)) {
        item {
            ExpressiveSwitchRow(
                titleText = stringResource(R.string.charge_boost_title),
                summaryText = stringResource(
                    if (supported) R.string.charge_boost_switch_summary
                    else R.string.charging_unsupported
                ),
                isChecked = boost && supported,
                isEnabled = supported,
                onChange = {
                    ChargeBoostUtils.setEnabled(context, it)
                    boost = it
                },
            )
        }
        item {
            ExpressiveSwitchRow(
                titleText = stringResource(R.string.charge_boost_force_auth_title),
                summaryText = stringResource(R.string.charge_boost_force_auth_summary),
                isChecked = forceAuth && supported,
                isEnabled = supported && boost,
                onChange = {
                    ChargeBoostUtils.setForceAuthEnabled(context, it)
                    forceAuth = it
                },
            )
        }
    }
}
