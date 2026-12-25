/*
 * SPDX-FileCopyrightText: 2026 ergdevops
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.settings.bypass;

import android.service.quicksettings.Tile;
import android.service.quicksettings.TileService;

import org.lineageos.settings.R;
import org.lineageos.settings.charge.ChargingUtils;

/** Bypass charging, until the charger is unplugged. */
public class BypassChargingTileService extends TileService {

    @Override
    public void onStartListening() {
        super.onStartListening();
        updateTile();
    }

    @Override
    public void onClick() {
        super.onClick();
        ChargingUtils.INSTANCE.setBypassEnabled(this,
                !ChargingUtils.INSTANCE.isBypassEnabled(this));
        updateTile();
    }

    private void updateTile() {
        Tile tile = getQsTile();
        if (tile == null) {
            return;
        }
        if (!ChargingUtils.INSTANCE.isBypassSupported(this)) {
            tile.setState(Tile.STATE_UNAVAILABLE);
            tile.setSubtitle(getString(R.string.charging_unsupported));
        } else if (ChargingUtils.INSTANCE.isBypassEnabled(this)) {
            tile.setState(Tile.STATE_ACTIVE);
            tile.setSubtitle(ChargingUtils.INSTANCE.getBypassStatus(this));
        } else {
            tile.setState(Tile.STATE_INACTIVE);
            tile.setSubtitle(getString(R.string.tile_off));
        }
        tile.updateTile();
    }
}
