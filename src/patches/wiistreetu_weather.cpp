/*  Copyright 2026 NicoChristmann

    Permission to use, copy, modify, and/or distribute this software for any purpose with or without fee is hereby
    granted, provided that the above copyright notice and this permission notice appear in all copies.

    THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING ALL
    IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT,
    INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER
    IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR
    PERFORMANCE OF THIS SOFTWARE.

    Wii Street U's in-map pause menu (views/pause-menu-gp.html) has a 3-way
    weather button (天気情報: celsius/fahrenheit/off) whose client-side JS
    logic was separately fixed (triggerWeatherTypeId/setWeatherLayerVisibility
    always forcing OFF - see account-proxy/wiistreetu.go's weather layer
    work), but the user reported the button itself doesn't even appear in
    the pause menu on their live console. The genuine stock markup (pulled
    from a real disc dump, see data/pause_menu_gp.html) DOES have this
    button, so whatever their installed copy currently has differs from
    that stock markup - same situation wiistreetu_ca.cpp's CA bundle swap
    already solves for a different file on this exact title, so this
    reuses that same proven technique (FunctionPatcher hooks on
    FSOpenFile/FSReadFile/FSReadFileWithPos/FSCloseFile for
    FP_TARGET_PROCESS_GAME) rather than wiistreetu_weather's original,
    wrong first draft (a Mocha_UnlockFSClient raw NAND overwrite, the
    technique tvii_applet.cpp uses - that one doesn't work here because
    wiistreetu_ca.cpp already proved FunctionPatcher hooks DO fire for this
    title's own content reads, unlike TVii's).

    Unlike wiistreetu_ca.cpp's ca-bundle.pem swap, this replacement's exact
    byte length may not match whatever is currently live on a given
    console (we only know the STOCK file's length, not whatever modified
    state triggered the user's report) - there's no FSGetStatFile hook
    here to report our own length, so if the live file is somehow LONGER
    than our 6627-byte replacement, trailing bytes of the real file would
    show through past that point (not a crash - worst case some stray
    real markup after the restored button). If the live file is the stock
    length minus a removed row, as the bug report suggests, this isn't an
    issue: our replacement is the full stock length, comfortably longer. */

#include "utils/logger.h"

#include <function_patcher/function_patching.h>

#include <coreinit/filesystem.h>
#include <coreinit/title.h>

#include <cstring>
#include <optional>
#include <vector>

#include "pause_menu_gp_html.h" // generated at buildtime from data/pause_menu_gp.html (real stock markup)

#define WII_STREET_U_TID_J 0x000500001012D300
#define WII_STREET_U_TID_E 0x0005000010132000
#define WII_STREET_U_TID_P 0x0005000010132100

static bool isWiiStreetUTitle() {
    return (OSGetTitleID() != 0 && (
        OSGetTitleID() == WII_STREET_U_TID_J ||
        OSGetTitleID() == WII_STREET_U_TID_E ||
        OSGetTitleID() == WII_STREET_U_TID_P
        ));
}

// Confirmed only against the EUR dump (WII_STREET_U_TID_P) - the JP/US
// titles may package their own HTML under a differently-named subfolder
// (the EUR dump's own folder is "HexagonRe_for_1.0j", which despite the
// "j" is the confirmed EUR one, so that letter evidently isn't a region
// code - but with no JP/US dump to check, scope the path match to EUR
// only rather than guess the other two titles use the identical path).
static const char *PAUSE_MENU_GP_PATH = "/vol/content/app/HexagonRe_for_1.0j/views/pause-menu-gp.html";

static std::optional<FSFileHandle> pause_menu_gp_handle{};
static std::vector<PatchedFunctionHandle> wiistreetu_weather_patches;

DECL_FUNCTION(int, FSOpenFile_wiiStreetUWeather, FSClient *client, FSCmdBlock *block, char *path, const char *mode, uint32_t *handle,
              int error) {
    if (!isWiiStreetUTitle() || OSGetTitleID() != WII_STREET_U_TID_P) {
        return real_FSOpenFile_wiiStreetUWeather(client, block, path, mode, handle, error);
    }

    // Always-on, same reasoning as wiistreetu_ca.cpp's own path log: narrow
    // match (pause-menu) instead of every FSOpenFile call, which would
    // flood the log with every image/HTML asset this title opens.
    if (strstr(path, "pause-menu") != nullptr) {
        DEBUG_FUNCTION_LINE("Inkay/WiiStreetUWeather: FSOpenFile path=\"%s\"", path);
    }

    if (strcmp(PAUSE_MENU_GP_PATH, path) == 0) {
        int ret = real_FSOpenFile_wiiStreetUWeather(client, block, path, mode, handle, error);
        pause_menu_gp_handle = *handle;
        DEBUG_FUNCTION_LINE("Inkay/WiiStreetUWeather: Found pause-menu-gp.html (handle=%u), restoring weather button...", *handle);
        return ret;
    }
    return real_FSOpenFile_wiiStreetUWeather(client, block, path, mode, handle, error);
}

// Shared by both FSReadFile_wiiStreetUWeather and
// FSReadFileWithPos_wiiStreetUWeather - same chunked-read handling as
// wiistreetu_ca.cpp's substituteCaBundleBytes, substituting at whatever
// position the real read reports/consumes rather than assuming a single
// whole-file call.
static size_t substitutePauseMenuBytes(uint32_t posBefore, FSStatus ret, uint32_t size, uint8_t *buffer) {
    if (ret <= 0) return 0;
    size_t bytesRead = (size_t) ret * size;
    size_t avail = (posBefore < pause_menu_gp_html_size) ? (pause_menu_gp_html_size - posBefore) : 0;
    size_t toCopy = bytesRead < avail ? bytesRead : avail;
    if (toCopy > 0) {
        memcpy(buffer, pause_menu_gp_html + posBefore, toCopy);
    }
    return toCopy;
}

DECL_FUNCTION(FSStatus, FSReadFile_wiiStreetUWeather, FSClient *client, FSCmdBlock *block, uint8_t *buffer, uint32_t size, uint32_t count,
              FSFileHandle handle, uint32_t unk1, uint32_t flags) {
    if (!isWiiStreetUTitle()) {
        return real_FSReadFile_wiiStreetUWeather(client, block, buffer, size, count, handle, unk1, flags);
    }

    if (pause_menu_gp_handle && *pause_menu_gp_handle == handle) {
        uint32_t posBefore = 0;
        FSGetPosFile(client, block, handle, &posBefore, FS_ERROR_FLAG_ALL);

        FSStatus ret = real_FSReadFile_wiiStreetUWeather(client, block, buffer, size, count, handle, unk1, flags);
        size_t toCopy = substitutePauseMenuBytes(posBefore, ret, size, buffer);
        DEBUG_FUNCTION_LINE("Inkay/WiiStreetUWeather: FSReadFile pause-menu-gp size=%u count=%u posBefore=%u ret=%d copied=%u",
            size, count, posBefore, ret, (uint32_t) toCopy);
        return ret;
    }
    return real_FSReadFile_wiiStreetUWeather(client, block, buffer, size, count, handle, unk1, flags);
}

DECL_FUNCTION(FSStatus, FSReadFileWithPos_wiiStreetUWeather, FSClient *client, FSCmdBlock *block, uint8_t *buffer, uint32_t size, uint32_t count,
              uint32_t pos, FSFileHandle handle, uint32_t unk1, FSErrorFlag errorMask) {
    if (!isWiiStreetUTitle()) {
        return real_FSReadFileWithPos_wiiStreetUWeather(client, block, buffer, size, count, pos, handle, unk1, errorMask);
    }

    if (pause_menu_gp_handle && *pause_menu_gp_handle == handle) {
        FSStatus ret = real_FSReadFileWithPos_wiiStreetUWeather(client, block, buffer, size, count, pos, handle, unk1, errorMask);
        size_t toCopy = substitutePauseMenuBytes(pos, ret, size, buffer);
        DEBUG_FUNCTION_LINE("Inkay/WiiStreetUWeather: FSReadFileWithPos pause-menu-gp size=%u count=%u pos=%u ret=%d copied=%u",
            size, count, pos, ret, (uint32_t) toCopy);
        return ret;
    }
    return real_FSReadFileWithPos_wiiStreetUWeather(client, block, buffer, size, count, pos, handle, unk1, errorMask);
}

DECL_FUNCTION(FSStatus, FSCloseFile_wiiStreetUWeather, FSClient *client, FSCmdBlock *block, FSFileHandle handle, FSErrorFlag errorMask) {
    if (!isWiiStreetUTitle()) {
        return real_FSCloseFile_wiiStreetUWeather(client, block, handle, errorMask);
    }
    if (handle == pause_menu_gp_handle) {
        pause_menu_gp_handle.reset();
    }
    return real_FSCloseFile_wiiStreetUWeather(client, block, handle, errorMask);
}

bool patchWiiStreetUWeather() {
    wiistreetu_weather_patches.reserve(4);

    auto add_patch = [](function_replacement_data_t repl, const char *name) {
        PatchedFunctionHandle handle = 0;
        if (FunctionPatcher_AddFunctionPatch(&repl, &handle, nullptr) != FUNCTION_PATCHER_RESULT_SUCCESS) {
            DEBUG_FUNCTION_LINE("Inkay/WiiStreetUWeather: Failed to patch %s!", name);
        }
        wiistreetu_weather_patches.push_back(handle);
    };

    add_patch(REPLACE_FUNCTION_FOR_PROCESS(FSOpenFile_wiiStreetUWeather, LIBRARY_COREINIT, FSOpenFile, FP_TARGET_PROCESS_GAME), "FSOpenFile_wiiStreetUWeather");
    add_patch(REPLACE_FUNCTION_FOR_PROCESS(FSReadFile_wiiStreetUWeather, LIBRARY_COREINIT, FSReadFile, FP_TARGET_PROCESS_GAME), "FSReadFile_wiiStreetUWeather");
    add_patch(REPLACE_FUNCTION_FOR_PROCESS(FSReadFileWithPos_wiiStreetUWeather, LIBRARY_COREINIT, FSReadFileWithPos, FP_TARGET_PROCESS_GAME), "FSReadFileWithPos_wiiStreetUWeather");
    add_patch(REPLACE_FUNCTION_FOR_PROCESS(FSCloseFile_wiiStreetUWeather, LIBRARY_COREINIT, FSCloseFile, FP_TARGET_PROCESS_GAME), "FSCloseFile_wiiStreetUWeather");

    return true;
}

void unpatchWiiStreetUWeather() {
    for (const auto handle: wiistreetu_weather_patches) {
        FunctionPatcher_RemoveFunctionPatch(handle);
    }
    wiistreetu_weather_patches.clear();
}
