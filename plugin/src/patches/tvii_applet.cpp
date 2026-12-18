/*  Copyright 2026 Pretendo Network contributors <pretendo.network>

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

#include "config.h"
#include "utils/logger.h"

#include <cstdio>
#include <coreinit/filesystem.h>
#include <coreinit/mcp.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <mocha/mocha.h>

#include "tvii_rootca_der.h"          // generated at buildtime from data/tvii_rootca.der (our own CA)
#include "godaddy_class2_root_der.h"  // generated at buildtime from data/godaddy_class2_root.der (stock)
#include "godaddy_g2_root_der.h"      // generated at buildtime from data/godaddy_g2_root.der (stock)

// Native Cafe OS paths, not through a Mocha_MountFS devoptab: content partitions are
// mounted read-only even to their own owning title, so writing here needs a FSClient
// that Mocha_UnlockFSClient() has granted full permissions to.
//
// TVii's low title ID is region-specific (confirmed against RosePatcher's own
// VINO_TITLE_ID_JP/US/EU constants): 1001300a (JP), 1001310a (US), 1001320a (EU).
// v3.0.0-71 tried all three region paths every boot regardless of console region;
// that bootlooped non-EU consoles even after v3.0.0-75 added an FSGetStat check
// before each open (confirmed on hardware, both still broke boot - the repeated
// attempts themselves were the problem, not just missing-path opens). So detect the
// console's actual region via MCP_GetSysProdSettings and touch only that one path,
// the same single-attempt shape v3.0.0-70 (EU-only, never reported to break boot)
// had, instead of looping.
//
// MCP_GetSysProdSettings can itself fail with IOS_ERROR_MAX (-5, "too many
// outstanding IOS requests") - seen on real hardware as "MCP_GetSysProdSettings
// failed (-262149)" (-262149 == 0xFFFBFFFB, wut's convention of packing the same
// raw IOSError into both halves of a 32-bit result). At INITIALIZE_PLUGIN time this
// was confirmed NOT transient - failed identically across all 20 retries over ~2s -
// which is why the call site moved to ON_APPLICATION_START (see tvii_applet.h):
// Home Menu's own launch at boot lands at a point in boot where IOS has had more
// time to settle. This retry loop is kept anyway as a cheap defensive measure for
// whatever window of contention remains - unlike the raw NAND FSOpenFile/
// FSWriteFile sequence below (a real write, correctly done as exactly one attempt
// per the v3.0.0-76 lesson), this is a read-only query, so a short bounded retry
// here is safe and doesn't reintroduce the "repeated low-level calls break boot"
// risk that lesson was actually about.
static const char *tviiRegionDir() {
    constexpr int kMaxAttempts = 20;
    constexpr int kRetryDelayMs = 100;

    for (int attempt = 1; attempt <= kMaxAttempts; attempt++) {
        MCPError mcp = MCP_Open();
        if (mcp < 0) {
            DEBUG_FUNCTION_LINE("Inkay/TVii: MCP_Open failed (%d), attempt %d/%d", mcp, attempt, kMaxAttempts);
            OSSleepTicks(OSMillisecondsToTicks(kRetryDelayMs));
            continue;
        }

        MCPSysProdSettings settings;
        auto res = MCP_GetSysProdSettings(mcp, &settings);
        MCP_Close(mcp);

        if (res != 0) {
            DEBUG_FUNCTION_LINE("Inkay/TVii: MCP_GetSysProdSettings failed (%d), attempt %d/%d", res, attempt, kMaxAttempts);
            OSSleepTicks(OSMillisecondsToTicks(kRetryDelayMs));
            continue;
        }

        if (settings.product_area & MCP_REGION_JAPAN) return "1001300a";
        if (settings.product_area & MCP_REGION_USA) return "1001310a";
        if (settings.product_area & MCP_REGION_EUROPE) return "1001320a";

        DEBUG_FUNCTION_LINE("Inkay/TVii: unrecognized product_area %d", (int) settings.product_area);
        return nullptr;
    }

    DEBUG_FUNCTION_LINE("Inkay/TVii: MCP region lookup never succeeded after %d attempts", kMaxAttempts);
    return nullptr;
}

struct tvii_rootca_file {
    const char *filename;
    const uint8_t *stock_der;
    size_t stock_der_size;
};

constexpr tvii_rootca_file tvii_rootca_files[] = {
        {"Go_Daddy_Class_2_Certification_Authority.der", godaddy_class2_root_der, godaddy_class2_root_der_size},
        {"Go_Daddy_Root_Certificate_Authority_-_G2.der", godaddy_g2_root_der, godaddy_g2_root_der_size},
};

void tviiApplyRootCAOverlay() {
    if (!Config::connect_to_network) {
        return;
    }

    const char *region_dir = tviiRegionDir();
    if (!region_dir) {
        DEBUG_FUNCTION_LINE("Inkay/TVii: couldn't determine console region, not touching root CAs");
        return;
    }

    if (auto res = Mocha_InitLibrary(); res != MOCHA_RESULT_SUCCESS) {
        DEBUG_FUNCTION_LINE("Inkay/TVii: Mocha init failed (%d), not overwriting root CAs", res);
        return;
    }

    FSInit();

    FSClient client;
    FSCmdBlock block;
    FSInitCmdBlock(&block);

    if (auto res = FSAddClient(&client, FS_ERROR_FLAG_ALL); res != FS_STATUS_OK) {
        DEBUG_FUNCTION_LINE("Inkay/TVii: FSAddClient failed (%d)", res);
        Mocha_DeInitLibrary();
        return;
    }

    if (auto res = Mocha_UnlockFSClient(&client); res != MOCHA_RESULT_SUCCESS) {
        DEBUG_FUNCTION_LINE("Inkay/TVii: failed to unlock FSClient (%d), not overwriting root CAs", res);
        FSDelClient(&client, FS_ERROR_FLAG_ALL);
        Mocha_DeInitLibrary();
        return;
    }

    for (const auto &file: tvii_rootca_files) {
        char path[256];
        snprintf(path, sizeof(path), "/vol/storage_mlc01/sys/title/00050030/%s/content/rootca/%s", region_dir, file.filename);

        const uint8_t *data = Config::tvii_use_custom_ca ? tvii_rootca_der : file.stock_der;
        size_t size = Config::tvii_use_custom_ca ? tvii_rootca_der_size : file.stock_der_size;

        FSFileHandle handle;
        auto open_res = FSOpenFile(&client, &block, path, "w", &handle, FS_ERROR_FLAG_ALL);
        if (open_res != FS_STATUS_OK) {
            DEBUG_FUNCTION_LINE("Inkay/TVii: failed to open %s (%d)", path, open_res);
            continue;
        }

        auto write_res = FSWriteFile(&client, &block, (uint8_t *) data, 1, size, handle, 0, FS_ERROR_FLAG_ALL);
        if (write_res != (FSStatus) size) {
            DEBUG_FUNCTION_LINE("Inkay/TVii: failed to write %s (%d)", path, write_res);
        } else {
            DEBUG_FUNCTION_LINE_VERBOSE("Inkay/TVii: overwrote %s with %s CA", path, Config::tvii_use_custom_ca ? "custom" : "stock");
        }

        FSCloseFile(&client, &block, handle, FS_ERROR_FLAG_ALL);
    }

    FSDelClient(&client, FS_ERROR_FLAG_ALL);
    Mocha_DeInitLibrary();
}
