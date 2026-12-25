/*
 * SPDX-FileCopyrightText: Evolution X
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.settings.thermal.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.selection.selectableGroup
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Call
import androidx.compose.material.icons.rounded.Language
import androidx.compose.material.icons.rounded.LiveTv
import androidx.compose.material.icons.rounded.Navigation
import androidx.compose.material.icons.rounded.PhotoCamera
import androidx.compose.material.icons.rounded.PlayCircle
import androidx.compose.material.icons.rounded.Speed
import androidx.compose.material.icons.rounded.SportsEsports
import androidx.compose.material.icons.rounded.Thermostat
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.rememberModalBottomSheetState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.role
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.android.settingslib.spa.framework.theme.SettingsShape
import com.android.settingslib.spa.framework.theme.SettingsSpace
import kotlinx.coroutines.launch
import org.lineageos.settings.R
import org.lineageos.settings.thermal.ThermalUtils.ThermalState
import org.lineageos.settings.thermal.model.AppThermalState
import org.lineageos.settings.ui.ExpressiveAppIcon
import org.lineageos.settings.ui.ExpressiveCorners
import org.lineageos.settings.ui.rememberClickSound

private const val COLUMNS = 3

/** Bottom sheet with one tile per thermal profile. Picking one applies it and closes the sheet. */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun ThermalProfileSheet(
    app: AppThermalState,
    onStateSelected: (ThermalState) -> Unit,
    onDismiss: () -> Unit,
) {
    val sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true)
    val scope = rememberCoroutineScope()

    ModalBottomSheet(
        onDismissRequest = onDismiss,
        sheetState = sheetState,
        containerColor = MaterialTheme.colorScheme.surfaceContainer,
    ) {
        Column(
            modifier = Modifier
                .verticalScroll(rememberScrollState())
                .padding(horizontal = SettingsSpace.small1)
                .padding(bottom = SettingsSpace.medium1),
            verticalArrangement = Arrangement.spacedBy(SettingsSpace.small1),
        ) {
            Row(
                horizontalArrangement = Arrangement.spacedBy(SettingsSpace.small1),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                ExpressiveAppIcon(app.icon)
                Column {
                    Text(
                        text = app.label,
                        style = MaterialTheme.typography.titleLarge,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                    Text(
                        text = stringResource(R.string.thermal_choose),
                        style = MaterialTheme.typography.bodyMedium,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
            }
            Column(
                modifier = Modifier.selectableGroup(),
                verticalArrangement = Arrangement.spacedBy(SettingsSpace.extraSmall4),
            ) {
                ThermalState.values().toList().chunked(COLUMNS).forEach { row ->
                    Row(horizontalArrangement = Arrangement.spacedBy(SettingsSpace.extraSmall4)) {
                        row.forEach { state ->
                            ThermalProfileTile(
                                state = state,
                                selected = state == app.currentState,
                                onClick = {
                                    onStateSelected(state)
                                    scope.launch { sheetState.hide() }
                                        .invokeOnCompletion { onDismiss() }
                                },
                                modifier = Modifier.weight(1f),
                            )
                        }
                    }
                }
            }
        }
    }
}

/** Icon over label. The current profile is filled and more rounded than the others. */
@Composable
private fun ThermalProfileTile(
    state: ThermalState,
    selected: Boolean,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
) {
    val clickSound = rememberClickSound()
    val scheme = MaterialTheme.colorScheme
    Surface(
        selected = selected,
        onClick = { clickSound(); onClick() },
        modifier = modifier.semantics { role = Role.RadioButton },
        shape = if (selected) SettingsShape.CornerExtraLarge1 else ExpressiveCorners.single,
        color = if (selected) scheme.primary else scheme.surfaceBright,
        contentColor = if (selected) scheme.onPrimary else scheme.onSurface,
    ) {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = SettingsSpace.extraSmall4, vertical = SettingsSpace.small1),
            verticalArrangement = Arrangement.spacedBy(SettingsSpace.extraSmall4),
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            Icon(
                imageVector = state.icon,
                contentDescription = null,
                modifier = Modifier.size(28.dp),
            )
            Text(
                text = stringResource(state.label),
                style = MaterialTheme.typography.labelLarge,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
        }
    }
}

private val ThermalState.icon: ImageVector
    get() = when (this) {
        ThermalState.BENCHMARK -> Icons.Rounded.Speed
        ThermalState.BROWSER -> Icons.Rounded.Language
        ThermalState.CAMERA -> Icons.Rounded.PhotoCamera
        ThermalState.DIALER -> Icons.Rounded.Call
        ThermalState.GAMING -> Icons.Rounded.SportsEsports
        ThermalState.NAVIGATION -> Icons.Rounded.Navigation
        ThermalState.VIDEOCALL -> Icons.Rounded.LiveTv
        ThermalState.VIDEO -> Icons.Rounded.PlayCircle
        ThermalState.DEFAULT -> Icons.Rounded.Thermostat
    }
