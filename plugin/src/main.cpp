/*  Copyright 2022 Pretendo Network contributors <pretendo.network>
    Copyright 2022 Ash Logan <ash@heyquark.com>
    Copyright 2019 Maschell

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#include <wups.h>

#include <notifications/notifications.h>
#include <utils/logger.h>
#include "config.h"
#include "module.h"
#include "inkay_config.h"
#include "patches/tvii_applet.h"
#include "patches/wii_karaoke_catalogfix.h"

/**
    Mandatory plugin information.
    If not set correctly, the loader will refuse to use the plugin.
**/
WUPS_PLUGIN_NAME("Inkay (Revivetendo)");
WUPS_PLUGIN_DESCRIPTION("Pretendo Network Patcher");
WUPS_PLUGIN_VERSION(INKAY_VERSION);
WUPS_PLUGIN_AUTHOR("Pretendo contributors");
WUPS_PLUGIN_LICENSE("GPLv3");

WUPS_USE_STORAGE("inkay");

WUPS_USE_WUT_DEVOPTAB();

INITIALIZE_PLUGIN() {
    WHBLogCafeInit();
    WHBLogUdpInit();

    Config::Init();

    if (NotificationModule_InitLibrary() != NOTIFICATION_MODULE_RESULT_SUCCESS) {
        DEBUG_FUNCTION_LINE("NotificationModule_InitLibrary failed");
    }

    // if using pretendo then (try to) apply the ssl patches
    Inkay_Initialize(Config::connect_to_network, Config::show_startup_toast);
}

DEINITIALIZE_PLUGIN() {
    // Must actually wait for this thread to finish, not just signal it to
    // stop: the plugin's own code/memory can be unloaded right after this
    // returns, which a still-running thread would then be executing out
    // from under.
    karaokeCatalogFixShutdown();

    Inkay_Finalize();
    NotificationModule_DeInitLibrary();

    WHBLogCafeDeinit();
    WHBLogUdpDeinit();
}

ON_APPLICATION_START() {
    karaokeApplyCatalogFix();

    // v3.0.0-40 moved this here -> INITIALIZE_PLUGIN (boot) because writing it on
    // TVii's *own* ON_APPLICATION_START was confirmed too late for that launch
    // (TVii had already read the files by then). But confirmed on real hardware
    // (v3.0.0-201) that MCP_GetSysProdSettings can fail with IOS_ERROR_MAX for the
    // *entire* ~2s retry window at INITIALIZE_PLUGIN time - not transient at that
    // point in boot. Unlike that per-title case, this call is unconditional, so it
    // also fires on every ON_APPLICATION_START, starting with Home Menu's own
    // launch at boot - still long before the user can ever open TVii - at a point
    // where IOS has had more time to settle than at INITIALIZE_PLUGIN. Re-running
    // on every later title launch too is redundant but harmless (same reapply
    // pattern the system already forces since it reverts these files on its own
    // after a few reboots).
    tviiApplyRootCAOverlay();

    // Tell the module the plugin is running!
    Inkay_SetPluginRunning();
}

ON_APPLICATION_ENDS() {

}
