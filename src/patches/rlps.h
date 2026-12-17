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

#pragma once

// Rayman Legends private server support, adapted from the community
// rlps_wiiu_token Aroma plugin. Two independent pieces, both scoped to the
// GAME process:
//   - Always on: answers the game's nn::act::AcquireIndependentServiceToken
//     call for Rayman Legends' own client id locally (Nintendo's and
//     Pretendo's account servers both reject that client id with
//     102-2472), so the game gets a usable "rlwu.<account id>" token
//     without needing any server involved.
//   - Only on if RLPS_HOST is configured (see inkay_config.local.h.example):
//     redirects onlineconfigservice.ubi.com DNS lookups to that host, same
//     idea as Inkay's existing Nintendo URL redirects. RLPS_HOST is never
//     hardcoded here - it comes from the gitignored inkay_config.local.h.
void patchRLPS();
void unpatchRLPS();
