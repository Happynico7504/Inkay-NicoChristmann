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

#include <atomic>

#include "tvii_rootca_der.h"          // generated at buildtime from data/tvii_rootca.der (our own CA)
#include "godaddy_class2_root_der.h"  // generated at buildtime from data/godaddy_class2_root.der (stock)
#include "godaddy_g2_root_der.h"      // generated at buildtime from data/godaddy_g2_root.der (stock)

// Native Cafe OS paths, not through a Mocha_MountFS devoptab: content partitions are
// mounted read-only even to their own owning title, so writing here needs a FSClient
// that Mocha_UnlockFSClient() has granted full permissions to.
//
// TVii's low title ID is region-specific (confirmed against RosePatcher's own
// VINO_TITLE_ID_JP/US/EU constants): 1001300a (JP), 1001310a (US), 1001320a (EU).
//
// Full history of what's been tried here, because every prior shape failed
// differently on real hardware:
//   v3.0.0-71: wrote all three region paths unconditionally, every boot -
//     bootlooped non-EU consoles.
//   v3.0.0-75: added an FSGetStat check before each open - still bootlooped,
//     confirmed the repeated attempts across several region paths against the
//     unlocked native FSClient were themselves the problem, not specifically
//     the writes.
//   v3.0.0-76..-202: detected the real region via MCP_GetSysProdSettings
//     instead, to touch only one path - but MCP_GetSysProdSettings itself
//     fails with IOS_ERROR_MAX ("too many outstanding IOS requests") when
//     called inline from the ON_APPLICATION_START/INITIALIZE_PLUGIN hook's own
//     thread, *consistently*, not just transiently at boot: even 20 retries
//     over ~2s on that thread never once succeeded on real hardware. The same
//     MCP_GetSysProdSettings call (via sysconfig.cpp's get_console_os_version/
//     get_console_serial) works fine elsewhere in this same plugin binary, e.g.
//     from config.cpp's WUPS config-menu callback - so this isn't MCP being
//     broken in this process, it's specifically unsafe to call from the hook's
///    own thread.
//   v3.0.0-203: gave up on MCP and went back to probing region paths via
//     FSGetStat in a loop - this is exactly the v3.0.0-75 shape again (several
//     FS calls against the unlocked native FSClient, on the hook's own thread,
//     during boot) and bootloops non-US consoles for the same reason.
//
// The actual fix: stop doing region detection on the hook thread at all - it's
// not the specific syscall (MCP vs FS) that's unsafe, it's calling into
// IOS/doing multi-path FS probing synchronously from ON_APPLICATION_START/
// INITIALIZE_PLUGIN while boot is still settling. Resolve the region exactly
// once, on a dedicated background thread (same pattern as
// wii_karaoke_catalogfix.cpp's patch thread) that can retry patiently over real
// wall-clock time without blocking any title launch, and have
// tviiApplyRootCAOverlay() just consume the cached result - a single write
// attempt against a single already-known-correct path, never a loop over
// several possibly-nonexistent ones.
namespace {

constexpr const char *kRegionDirs[] = {"1001300a", "1001310a", "1001320a"}; // JP, US, EU

enum class RegionState : int {
    Pending, // detection thread hasn't resolved it yet (or hasn't been started)
    Found,   // g_regionIndex is valid
    GaveUp,  // tried and failed; don't retry this boot
};

std::atomic<RegionState> g_regionState{RegionState::Pending};
std::atomic<int> g_regionIndex{-1};

// tviiApplyRootCAOverlay() skips silently while the region is unresolved, but it's
// called on every single title launch - without dedup, a permanent GaveUp (or even
// just Pending lasting several launches) would log the same line every launch for
// the rest of the session. -1 means "never logged yet", so the first skip of each
// kind still gets one line.
std::atomic<int> g_lastLoggedSkipState{-1};

// DEINITIALIZE_PLUGIN must not return while this thread could still be
// running - the plugin's own code/memory can be unloaded right after, which
// it would then be executing out from under. Same shutdown shape as
// wii_karaoke_catalogfix.cpp.
std::atomic<bool> g_shouldExit{false};
std::atomic<bool> g_threadCreated{false};
std::atomic<bool> g_threadRunning{false};

struct ThreadRunningGuard {
    ThreadRunningGuard() { g_threadRunning.store(true, std::memory_order_release); }
    ~ThreadRunningGuard() { g_threadRunning.store(false, std::memory_order_release); }
};

// Sleeps up to ms in short slices, returning early (false) the moment
// g_shouldExit is set, so shutdown doesn't have to wait out a long sleep.
bool sleepOrExit(uint32_t ms) {
    constexpr uint32_t SLICE_MS = 250;
    for (uint32_t slept = 0; slept < ms; slept += SLICE_MS) {
        if (g_shouldExit.load(std::memory_order_acquire)) return false;
        OSSleepTicks(OSMillisecondsToTicks(SLICE_MS));
    }
    return !g_shouldExit.load(std::memory_order_acquire);
}

bool waitForThreadToExit(uint32_t timeoutMs) {
    constexpr uint32_t SLICE_MS = 100;
    for (uint32_t waited = 0; waited < timeoutMs; waited += SLICE_MS) {
        if (!g_threadRunning.load(std::memory_order_acquire)) return true;
        OSSleepTicks(OSMillisecondsToTicks(SLICE_MS));
    }
    return !g_threadRunning.load(std::memory_order_acquire);
}

// Patient retries over real wall-clock time, entirely off the boot-critical
// hook thread: up to ~40s total, 1s apart. Unlike v3.0.0-201's 20x/100ms-apart
// retry (which ran on the hook thread itself and still never once succeeded on
// real hardware), this can't stall any title launch no matter how long IOS
// takes to settle, because nothing is waiting on it synchronously.
int regionDetectThreadMain(int, const char **) {
    ThreadRunningGuard runningGuard;

    constexpr int kMaxAttempts = 40;
    for (int attempt = 0; attempt < kMaxAttempts && !g_shouldExit.load(std::memory_order_acquire); attempt++) {
        // Logged before each blocking call, not just after: MCP_Open/
        // MCP_GetSysProdSettings are plain synchronous Cafe OS calls with no
        // cancel/timeout of their own, so if either one ever genuinely hangs
        // (as opposed to returning IOS_ERROR_MAX quickly) this is the only way
        // a log capture can tell which specific call it got stuck in, instead
        // of just "no more lines after attempt N's failure".
        DEBUG_FUNCTION_LINE("Inkay/TVii: attempt %d/%d: calling MCP_Open", attempt + 1, kMaxAttempts);
        MCPError mcp = MCP_Open();
        if (mcp >= 0) {
            DEBUG_FUNCTION_LINE("Inkay/TVii: attempt %d/%d: MCP_Open succeeded (handle %d), calling MCP_GetSysProdSettings", attempt + 1, kMaxAttempts, (int) mcp);
            MCPSysProdSettings settings;
            auto res = MCP_GetSysProdSettings(mcp, &settings);
            MCP_Close(mcp);

            if (res == 0) {
                int index = -1;
                if (settings.product_area & MCP_REGION_JAPAN) index = 0;
                else if (settings.product_area & MCP_REGION_USA) index = 1;
                else if (settings.product_area & MCP_REGION_EUROPE) index = 2;

                if (index >= 0) {
                    g_regionIndex.store(index, std::memory_order_release);
                    g_regionState.store(RegionState::Found, std::memory_order_release);
                    // Always-on, not VERBOSE: this is the one line that tells a real
                    // user's log whether the fix engaged at all this boot, and it only
                    // ever fires once.
                    DEBUG_FUNCTION_LINE("Inkay/TVii: resolved console region to %s after %d attempt(s)", kRegionDirs[index], attempt + 1);
                    return 0;
                }

                DEBUG_FUNCTION_LINE("Inkay/TVii: unrecognized product_area %d, giving up", (int) settings.product_area);
                g_regionState.store(RegionState::GaveUp, std::memory_order_release);
                return 0;
            }

            DEBUG_FUNCTION_LINE("Inkay/TVii: MCP_GetSysProdSettings failed (%d), attempt %d/%d", res, attempt + 1, kMaxAttempts);
        } else {
            DEBUG_FUNCTION_LINE("Inkay/TVii: MCP_Open failed (%d), attempt %d/%d", mcp, attempt + 1, kMaxAttempts);
        }

        if (!sleepOrExit(1000)) return 0;
    }

    DEBUG_FUNCTION_LINE("Inkay/TVii: region lookup never succeeded after %d attempts, giving up for this boot", kMaxAttempts);
    g_regionState.store(RegionState::GaveUp, std::memory_order_release);
    return 0;
}

OSThread sRegionThread;
uint8_t sRegionStack[0x4000] __attribute__((aligned(16)));

struct tvii_rootca_file {
    const char *filename;
    const uint8_t *stock_der;
    size_t stock_der_size;
};

constexpr tvii_rootca_file tvii_rootca_files[] = {
        {"Go_Daddy_Class_2_Certification_Authority.der", godaddy_class2_root_der, godaddy_class2_root_der_size},
        {"Go_Daddy_Root_Certificate_Authority_-_G2.der", godaddy_g2_root_der, godaddy_g2_root_der_size},
};

} // namespace

void tviiStartRegionDetection() {
    if (!Config::connect_to_network) {
        DEBUG_FUNCTION_LINE_VERBOSE("Inkay/TVii: not connecting to a network, not starting region detection");
        return;
    }
    if (g_threadCreated.load(std::memory_order_acquire)) {
        return; // already started this boot
    }

    // Priority 16, not 0: 0 is the highest priority on Cafe OS, and this thread
    // spends its whole life making blocking MCP/IOS calls - running that at the
    // top priority on its pinned core risks starving whatever lower-priority
    // system thread actually services the IOS reply, which would make the call
    // hang forever instead of returning quickly (observed on hardware: a few
    // fast IOS_ERROR_MAX failures, then no further log line at all - consistent
    // with exactly this kind of priority-inversion deadlock on a later attempt).
    // 16 matches the default/foreground-thread priority used elsewhere in this
    // codebase, so it can't starve anything running at or above that.
    if (!OSCreateThread(&sRegionThread, regionDetectThreadMain, 0, nullptr, sRegionStack + sizeof(sRegionStack),
                         sizeof(sRegionStack), 16, OS_THREAD_ATTRIB_AFFINITY_CPU2)) {
        DEBUG_FUNCTION_LINE("Inkay/TVii: OSCreateThread failed");
        return;
    }
    OSSetThreadName(&sRegionThread, "InkayTViiRegionDetect");
    g_threadCreated.store(true, std::memory_order_release);
    OSResumeThread(&sRegionThread);
    DEBUG_FUNCTION_LINE("Inkay/TVii: region-detection thread started");
}

void tviiStopRegionDetection() {
    g_shouldExit.store(true, std::memory_order_release);
    if (g_threadCreated.load(std::memory_order_acquire)) {
        if (!waitForThreadToExit(3000)) {
            DEBUG_FUNCTION_LINE("Inkay/TVii: shutdown timed out waiting for the region-detection thread");
        }
    }
}

void tviiApplyRootCAOverlay() {
    if (!Config::connect_to_network) {
        return;
    }

    RegionState state = g_regionState.load(std::memory_order_acquire);
    if (state != RegionState::Found) {
        // Not resolved yet (background thread still retrying, or it gave up this
        // boot). This runs again on every later title launch anyway, so the next
        // one picks it up as soon as the thread succeeds; no need to do (or retry)
        // any detection work here - just log the first occurrence of each state so
        // a log capture can still tell "still waiting" apart from "gave up" without
        // repeating the same line every single launch for the rest of the session.
        int stateInt = static_cast<int>(state);
        if (g_lastLoggedSkipState.exchange(stateInt, std::memory_order_acq_rel) != stateInt) {
            // DEBUG_FUNCTION_LINE's FMT is string-literal-concatenated at compile
            // time (logger.h's "" FMT ""), so it has to be an actual literal here,
            // not a ternary - hence two separate calls instead of one.
            if (state == RegionState::Pending) {
                DEBUG_FUNCTION_LINE("Inkay/TVii: region not resolved yet, skipping root CA overlay this launch");
            } else {
                DEBUG_FUNCTION_LINE("Inkay/TVii: region lookup gave up this boot, not touching root CAs");
            }
        }
        return;
    }
    const char *region_dir = kRegionDirs[g_regionIndex.load(std::memory_order_acquire)];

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
