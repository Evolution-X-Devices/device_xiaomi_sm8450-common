/*
 * SPDX-FileCopyrightText: 2025 Paranoid Android
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.settings.thermal.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.consumeWindowInsets
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.IconButtonDefaults
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import com.android.settingslib.spa.framework.theme.SettingsSpace
import org.lineageos.settings.R
import org.lineageos.settings.thermal.ThermalViewModel
import org.lineageos.settings.ui.ExpressiveConfirmDialog
import org.lineageos.settings.ui.ExpressiveFooter
import org.lineageos.settings.ui.ExpressiveGroup
import org.lineageos.settings.ui.ExpressiveLoadingBox
import org.lineageos.settings.ui.ExpressiveScaffold
import org.lineageos.settings.ui.ExpressiveSearchField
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
    var selectedPackage by rememberSaveable { mutableStateOf<String?>(null) }
    var query by rememberSaveable { mutableStateOf("") }
    val searching = uiState.isEnabled && query.isNotBlank()
    val apps = remember(uiState.apps, query) {
        uiState.apps.filter {
            it.label.contains(query.trim(), ignoreCase = true) ||
                it.packageName.contains(query.trim(), ignoreCase = true)
        }
    }

    val listState = rememberLazyListState()
    LaunchedEffect(query) { listState.scrollToItem(0) }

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
            state = listState,
            modifier = Modifier
                .fillMaxSize()
                .padding(padding)
                .consumeWindowInsets(padding)
                .imePadding(),
            contentPadding = PaddingValues(
                top = SettingsSpace.extraSmall4,
                bottom = SettingsSpace.medium1,
            ),
            verticalArrangement = Arrangement.spacedBy(SettingsSpace.extraSmall1),
        ) {
            // Leave the room above the keyboard to the results.
            if (!searching) {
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
                    item(key = "search") {
                        ExpressiveSearchField(
                            query = query,
                            onQueryChange = { query = it },
                            modifier = Modifier
                                .expressiveInset()
                                .padding(bottom = SettingsSpace.extraSmall4),
                        )
                    }
                    if (apps.isEmpty()) {
                        item(key = "no_results") {
                            ExpressiveFooter(stringResource(R.string.apps_empty))
                        }
                    }
                    itemsIndexed(
                        apps,
                        key = { _, app -> app.packageName },
                    ) { index, app ->
                        ExpressiveSegment(index = index, count = apps.size) {
                            AppThermalItem(
                                app = app,
                                onClick = { selectedPackage = app.packageName },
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

    uiState.apps.firstOrNull { it.packageName == selectedPackage }?.let { app ->
        ThermalProfileSheet(
            app = app,
            onStateSelected = { viewModel.updateAppThermalState(app.packageName, it) },
            onDismiss = { selectedPackage = null },
        )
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
