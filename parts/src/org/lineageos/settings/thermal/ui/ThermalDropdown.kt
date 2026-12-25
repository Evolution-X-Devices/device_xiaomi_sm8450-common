/*
 * SPDX-FileCopyrightText: 2025 Paranoid Android
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.settings.thermal.ui

import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Check
import androidx.compose.material3.DropdownMenuGroup
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.DropdownMenuPopup
import androidx.compose.material3.Icon
import androidx.compose.material3.MenuDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import org.lineageos.settings.thermal.ThermalUtils.ThermalState
import org.lineageos.settings.ui.expressiveMenuGroupShapes

/** Dropdown menu for selecting thermal profiles. */
@Composable
fun ThermalDropdownMenu(
    expanded: Boolean,
    currentState: ThermalState,
    onDismiss: () -> Unit,
    onStateSelected: (ThermalState) -> Unit,
) {
    val states = ThermalState.values()
    DropdownMenuPopup(expanded = expanded, onDismissRequest = onDismiss) {
        DropdownMenuGroup(
            shapes = expressiveMenuGroupShapes(),
            modifier = Modifier
                .heightIn(max = 320.dp)
                .verticalScroll(rememberScrollState()),
        ) {
            states.forEachIndexed { index, state ->
                val selected = state == currentState
                DropdownMenuItem(
                    selected = selected,
                    text = { Text(stringResource(state.label)) },
                    shapes = MenuDefaults.itemShape(index = index, count = states.size),
                    trailingContent = if (selected) {
                        {
                            Icon(
                                imageVector = Icons.Rounded.Check,
                                contentDescription = null,
                                modifier = Modifier.size(MenuDefaults.TrailingIconSize),
                            )
                        }
                    } else {
                        null
                    },
                    onClick = { onStateSelected(state) },
                )
            }
        }
    }
}
