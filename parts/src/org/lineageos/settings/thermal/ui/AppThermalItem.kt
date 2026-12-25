/*
 * SPDX-FileCopyrightText: 2025 Paranoid Android
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.settings.thermal.ui

import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import org.lineageos.settings.thermal.ThermalUtils.ThermalState
import org.lineageos.settings.thermal.model.AppThermalState
import org.lineageos.settings.ui.ExpressiveAppIcon
import org.lineageos.settings.ui.ExpressiveRow
import org.lineageos.settings.ui.ExpressiveStatusChip
import org.lineageos.settings.ui.ExpressiveTone

/** App row with its thermal profile in a chip. */
@Composable
fun AppThermalItem(
    app: AppThermalState,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
) {
    ExpressiveRow(
        title = app.label,
        modifier = modifier,
        onClick = onClick,
        leading = { ExpressiveAppIcon(app.icon) },
        trailing = {
            ExpressiveStatusChip(
                text = stringResource(app.currentState.label),
                tone = if (app.currentState == ThermalState.DEFAULT) {
                    ExpressiveTone.Neutral
                } else {
                    ExpressiveTone.Positive
                },
            )
        },
    )
}
