/*
 * SPDX-FileCopyrightText: 2025 Paranoid Android
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.settings.thermal.ui

import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.ArrowDropDown
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import org.lineageos.settings.thermal.ThermalUtils.ThermalState
import org.lineageos.settings.thermal.model.AppThermalState
import org.lineageos.settings.ui.ExpressiveAppIcon
import org.lineageos.settings.ui.ExpressiveRow
import org.lineageos.settings.ui.ExpressiveStatusChip
import org.lineageos.settings.ui.ExpressiveTone

/** App row with its thermal profile in a chip; tapping the row opens the profile menu. */
@Composable
fun AppThermalItem(
    app: AppThermalState,
    onStateChanged: (ThermalState) -> Unit,
    modifier: Modifier = Modifier,
) {
    var expanded by remember { mutableStateOf(false) }

    ExpressiveRow(
        title = app.label,
        modifier = modifier,
        onClick = { expanded = true },
        leading = { ExpressiveAppIcon(app.icon) },
        trailing = {
            Box {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    ExpressiveStatusChip(
                        text = stringResource(app.currentState.label),
                        tone = if (app.currentState == ThermalState.DEFAULT) {
                            ExpressiveTone.Neutral
                        } else {
                            ExpressiveTone.Positive
                        },
                        modifier = Modifier.weight(1f, fill = false),
                    )
                    Icon(
                        imageVector = Icons.Rounded.ArrowDropDown,
                        contentDescription = null,
                        tint = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
                ThermalDropdownMenu(
                    expanded = expanded,
                    currentState = app.currentState,
                    onDismiss = { expanded = false },
                    onStateSelected = {
                        onStateChanged(it)
                        expanded = false
                    },
                )
            }
        },
    )
}
