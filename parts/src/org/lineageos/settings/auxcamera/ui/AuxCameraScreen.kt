/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-FileCopyrightText: Paranoid Android
 * SPDX-FileCopyrightText: Project Infinity X
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.settings.auxcamera.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.consumeWindowInsets
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.lazy.rememberLazyListState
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
import org.lineageos.settings.auxcamera.AuxCameraViewModel
import org.lineageos.settings.ui.CheckCloseSwitch
import org.lineageos.settings.ui.ExpressiveAppIcon
import org.lineageos.settings.ui.ExpressiveFooter
import org.lineageos.settings.ui.ExpressiveGroup
import org.lineageos.settings.ui.ExpressiveLoadingBox
import org.lineageos.settings.ui.ExpressiveRow
import org.lineageos.settings.ui.ExpressiveScaffold
import org.lineageos.settings.ui.ExpressiveSearchField
import org.lineageos.settings.ui.ExpressiveSegment
import org.lineageos.settings.ui.ExpressiveSwitchRow
import org.lineageos.settings.ui.expressiveInset

@Composable
fun AuxCameraScreen(
    viewModel: AuxCameraViewModel,
    onBackPressed: () -> Unit
) {
    val uiState by viewModel.uiState.collectAsState()
    var query by rememberSaveable { mutableStateOf("") }
    val apps = remember(uiState.apps, query) {
        uiState.apps.filter {
            it.label.contains(query.trim(), ignoreCase = true) ||
                it.packageName.contains(query.trim(), ignoreCase = true)
        }
    }

    val listState = rememberLazyListState()
    LaunchedEffect(query) { listState.scrollToItem(0) }

    ExpressiveScaffold(
        title = stringResource(R.string.aux_camera_title),
        onBack = onBackPressed,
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
            if (query.isBlank()) {
                item(key = "enable") {
                    ExpressiveGroup(title = "") {
                        item {
                            ExpressiveSwitchRow(
                                titleText = stringResource(
                                    if (uiState.isAllowlist) {
                                        R.string.aux_camera_allow_enable
                                    } else {
                                        R.string.aux_camera_restrict_enable
                                    }
                                ),
                                summaryText = stringResource(
                                    if (uiState.isAllowlist) {
                                        R.string.aux_camera_allow_summary
                                    } else {
                                        R.string.aux_camera_restrict_summary
                                    }
                                ),
                                isChecked = uiState.isEnabled,
                                onChange = { viewModel.toggleEnabled(it) },
                            )
                        }
                    }
                }
            }

            if (uiState.isLoading) {
                item { ExpressiveLoadingBox() }
            } else if (uiState.apps.isNotEmpty()) {
                item(key = "search") {
                    ExpressiveSearchField(
                        query = query,
                        onQueryChange = { query = it },
                        modifier = Modifier
                            .expressiveInset()
                            .padding(bottom = SettingsSpace.extraSmall4),
                    )
                }
            }
            if (!uiState.isLoading && apps.isEmpty()) {
                item { ExpressiveFooter(stringResource(R.string.apps_empty)) }
            }

            itemsIndexed(apps, key = { _, app -> app.packageName }) { index, app ->
                ExpressiveSegment(index = index, count = apps.size) {
                    ExpressiveRow(
                        title = app.label,
                        modifier = Modifier
                            .animateItem()
                            .expressiveInset(),
                        enabled = uiState.isEnabled,
                        onClick = { viewModel.toggleApp(app.packageName, !app.enabled) },
                        leading = { ExpressiveAppIcon(app.icon) },
                        trailing = {
                            CheckCloseSwitch(
                                checked = app.enabled,
                                onCheckedChange = null,
                                enabled = uiState.isEnabled,
                            )
                        },
                    )
                }
            }
        }
    }
}
