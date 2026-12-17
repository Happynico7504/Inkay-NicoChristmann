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

#include "rlps.h"
#include "utils/logger.h"
#include "inkay_config.h"

#include <function_patcher/function_patching.h>
#include <coreinit/dynload.h>
#include <netdb.h>
#include <arpa/inet.h>

#include <cstring>
#include <vector>

namespace {

// Rayman Legends' own client id for AcquireIndependentServiceToken. Nintendo's
// and Pretendo's account servers both reject it with 102-2472
// INVALID_CLIENT_ID, so the game never reaches OnlineConfig - this patch
// answers that one call locally instead.
constexpr char RL_CLIENT_ID[] = "eb158139563c54df15d3ad895dd80355";

constexpr char ONLINECONFIG_HOST[] = "onlineconfigservice.ubi.com";

// Resolved via OSDynLoad at runtime rather than linked directly, same pattern
// used for padscore/nn_olv elsewhere in this module - avoids any question of
// whether a WUMS module auto-resolves an arbitrary extern RPL export the way
// a static WUPS loader entry would.
typedef uint32_t (*GetAccountId_t)(char *);
GetAccountId_t pGetAccountId = nullptr;
bool act_resolve_attempted = false;

bool resolveGetAccountId() {
    if (pGetAccountId) {
        return true;
    }
    if (act_resolve_attempted) {
        return false;
    }
    act_resolve_attempted = true;

    OSDynLoad_Module nnAct = nullptr;
    if (OSDynLoad_Acquire("nn_act", &nnAct) != OS_DYNLOAD_OK) {
        DEBUG_FUNCTION_LINE("Inkay/RLPS: OSDynLoad_Acquire(nn_act) failed");
        return false;
    }
    if (OSDynLoad_FindExport(nnAct, OS_DYNLOAD_EXPORT_FUNC, "GetAccountId__Q2_2nn3actFPc",
                              reinterpret_cast<void **>(&pGetAccountId)) != OS_DYNLOAD_OK) {
        DEBUG_FUNCTION_LINE("Inkay/RLPS: FindExport(GetAccountId) failed");
        pGetAccountId = nullptr;
        return false;
    }
    return true;
}

void b64url(const uint8_t *in, size_t n, char *out) {
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (in[i] << 16) | (i + 1 < n ? in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        *out++ = T[(v >> 18) & 63];
        *out++ = T[(v >> 12) & 63];
        *out++ = i + 1 < n ? T[(v >> 6) & 63] : '=';
        *out++ = i + 2 < n ? T[v & 63] : '=';
    }
    *out = 0;
}

} // namespace

// Defined below RLPS_gethostbyname's DECL_FUNCTION block, which is where
// real_RLPS_gethostbyname actually becomes available - forward-declared
// here so RLPS_gethostbyname itself can call it.
static bool resolveRLPSHostIP(struct in_addr *out);

DECL_FUNCTION(uint32_t, RLPS_AcquireIndependentServiceToken, char *token, const char *clientId) {
    if (token && clientId && strcmp(clientId, RL_CLIENT_ID) == 0 && resolveGetAccountId()) {
        char id[17] = {}; // ACT account id: up to 16 chars + NUL
        if ((pGetAccountId(id) & 0x80000000) == 0 && id[0]) {
            memcpy(token, "rlwu.", 5);
            b64url(reinterpret_cast<const uint8_t *>(id), strnlen(id, 16), token + 5); // <= 24 chars; game's buffer is 0x204
            return 0;
        }
    }
    return real_RLPS_AcquireIndependentServiceToken(token, clientId);
}

DECL_FUNCTION(struct hostent *, RLPS_gethostbyname, const char *name) {
    static struct in_addr ip;
    static char *addrs[2];
    static struct hostent he;

    if (name && strcmp(name, ONLINECONFIG_HOST) == 0) {
        // RLPS_HOST may be a literal IP (inet_aton succeeds directly) or a
        // real hostname like "rlsci.moonwar.eu" - inet_aton only ever
        // parses dotted-decimal notation, it does no DNS resolution, so a
        // hostname-valued RLPS_HOST silently failed this check and fell
        // through to the UNREDIRECTED real lookup below, meaning
        // onlineconfigservice.ubi.com was never actually redirected
        // whenever RLPS_HOST wasn't a bare IP (confirmed report: v3.0.0-100
        // "doesn't change onlineconfigservice.ubi.com" with RLPS_HOST set
        // to a hostname). RLPS_getaddrinfo below never had this problem -
        // it just forwards the substituted node string to the real
        // getaddrinfo, which natively resolves both IPs and hostnames - so
        // only this gethostbyname path needed its own fallback resolve.
        if (inet_aton(RLPS_HOST, &ip) || resolveRLPSHostIP(&ip)) {
            addrs[0] = reinterpret_cast<char *>(&ip);
            he.h_name = const_cast<char *>(RLPS_HOST);
            he.h_aliases = addrs + 1;
            he.h_addrtype = AF_INET;
            he.h_length = 4;
            he.h_addr_list = addrs;
            return &he;
        }
    }
    return real_RLPS_gethostbyname(name);
}

// Resolves RLPS_HOST as a real hostname via the REAL (unpatched)
// gethostbyname - never through RLPS_gethostbyname itself, which would
// just recurse into this same lookup for any name other than
// ONLINECONFIG_HOST (RLPS_HOST is never expected to equal that).
static bool resolveRLPSHostIP(struct in_addr *out) {
    struct hostent *he = real_RLPS_gethostbyname(RLPS_HOST);
    if (!he || he->h_addrtype != AF_INET || he->h_length != 4 || !he->h_addr_list || !he->h_addr_list[0]) {
        DEBUG_FUNCTION_LINE("Inkay/RLPS: couldn't resolve RLPS_HOST \"%s\" as a hostname either", RLPS_HOST);
        return false;
    }
    memcpy(out, he->h_addr_list[0], 4);
    return true;
}

DECL_FUNCTION(int, RLPS_getaddrinfo, const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **res) {
    const char *target = (node && strcmp(node, ONLINECONFIG_HOST) == 0) ? RLPS_HOST : node;
    return real_RLPS_getaddrinfo(target, service, hints, res);
}

namespace {
std::vector<PatchedFunctionHandle> rlps_patches;
}

void patchRLPS() {
    auto add_patch = [](function_replacement_data_t repl, const char *name) {
        PatchedFunctionHandle handle = 0;
        if (FunctionPatcher_AddFunctionPatch(&repl, &handle, nullptr) != FUNCTION_PATCHER_RESULT_SUCCESS) {
            DEBUG_FUNCTION_LINE("Inkay/RLPS: Failed to patch %s!", name);
        }
        rlps_patches.push_back(handle);
    };

    add_patch(REPLACE_FUNCTION_FOR_PROCESS(RLPS_AcquireIndependentServiceToken, LIBRARY_NN_ACT,
                                            AcquireIndependentServiceToken__Q2_2nn3actFPcPCc, FP_TARGET_PROCESS_GAME),
              "RLPS_AcquireIndependentServiceToken");

    if (RLPS_HOST[0] != '\0') {
        add_patch(REPLACE_FUNCTION_FOR_PROCESS(RLPS_gethostbyname, LIBRARY_NSYSNET, gethostbyname, FP_TARGET_PROCESS_GAME),
                  "RLPS_gethostbyname");
        add_patch(REPLACE_FUNCTION_FOR_PROCESS(RLPS_getaddrinfo, LIBRARY_NSYSNET, getaddrinfo, FP_TARGET_PROCESS_GAME),
                  "RLPS_getaddrinfo");
    } else {
        DEBUG_FUNCTION_LINE_VERBOSE("Inkay/RLPS: no RLPS_HOST configured, DNS redirect skipped (service-token patch still applies)");
    }
}

void unpatchRLPS() {
    for (auto handle : rlps_patches) {
        FunctionPatcher_RemoveFunctionPatch(handle);
    }
    rlps_patches.clear();
}
