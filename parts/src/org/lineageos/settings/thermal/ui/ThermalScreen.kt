/*
 * SPDX-FileCopyrightText: 2025 Paranoid Android
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.settings.thermal.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.IconButtonDefaults
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import com.android.settingslib.spa.framework.theme.SettingsSpace
import com.android.settingslib.spa.widget.ui.CategoryTitle
import org.lineageos.settings.R
import org.lineageos.settings.thermal.ThermalViewModel
import org.lineageos.settings.ui.ExpressiveConfirmDialog
import org.lineageos.settings.ui.ExpressiveFooter
import org.lineageos.settings.ui.ExpressiveGroup
import org.lineageos.settings.ui.ExpressiveLoadingBox
import org.lineageos.settings.ui.ExpressiveScaffold
import org.lineageos.settings.ui.ExpressiveSegment
import org.lineageos.settings.ui.ExpressiveSwitchRow
import org.lineageos.settings.ui.expressiveInset

/** Main thermal settings screen (Compose). */
@Composable
fun ThermalScreen(
    viewModel: ThermalViewModel,
    onBackPressed: () -> Unit,
) {
    val uiState by viewModel.uiState.collectAsState()
    var showResetDialog by remember { mutableStateOf(false) }

    ExpressiveScaffold(
        title = stringResource(R.string.thermal_title),
        onBack = onBackPressed,
        actions = {
            IconButton(
                onClick = { showResetDialog = true },
                shapes = IconButtonDefaults.shapes(),
                enabled = uiState.isEnabled && uiState.apps.isNotEmpty(),
            ) {
                Icon(
                    imageVector = Icons.Rounded.Refresh,
                    contentDescription = stringResource(R.string.thermal_reset),
                )
            }
        },
    ) { padding ->
        LazyColumn(
            modifier = Modifier
                .fillMaxSize()
                .padding(padding),
            contentPadding = PaddingValues(
                top = SettingsSpace.extraSmall4,
                bottom = SettingsSpace.medium1,
            ),
            verticalArrangement = Arrangement.spacedBy(SettingsSpace.extraSmall1),
        ) {
            item(key = "enable") {
                ExpressiveGroup(title = "") {
                    item {
                        ExpressiveSwitchRow(
                            titleText = stringResource(R.string.thermal_enable),
                            summaryText = stringResource(R.string.thermal_summary),
                            isChecked = uiState.isEnabled,
                            onChange = { viewModel.toggleThermalEnabled(it) },
                        )
                    }
                }
            }

            if (!uiState.isEnabled) return@LazyColumn

            val error = uiState.error
            when {
                uiState.isLoading && uiState.apps.isEmpty() -> item(key = "loading") {
                    ExpressiveLoadingBox()
                }
                error != null -> item(key = "error") { ExpressiveFooter(error) }
                uiState.apps.isEmpty() -> item(key = "empty") {
                    ExpressiveFooter(stringResource(R.string.apps_empty))
                }
                else -> {
                    item(key = "apps") {
                        CategoryTitle(stringResource(R.string.thermal_apps_title))
                    }
                    itemsIndexed(
                        uiState.apps,
                        key = { _, app -> app.packageName },
                    ) { index, app ->
                        ExpressiveSegment(index = index, count = uiState.apps.size) {
                            AppThermalItem(
                                app = app,
                                onStateChanged = {
                                    viewModel.updateAppThermalState(app.packageName, it)
                                },
                                modifier = Modifier
                                    .animateItem()
                                    .expressiveInset(),
                            )
                        }
                    }
                }
            }
        }
    }

    if (showResetDialog) {
        ExpressiveConfirmDialog(
            title = stringResource(R.string.thermal_reset),
            message = stringResource(R.string.thermal_reset_message),
            confirmText = stringResource(android.R.string.ok),
            onConfirm = { viewModel.resetProfiles() },
            onDismiss = { showResetDialog = false },
        )
    }
}
