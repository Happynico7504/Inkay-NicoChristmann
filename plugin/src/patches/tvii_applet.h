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

// Call from ON_APPLICATION_START (fires on every title launch, unconditionally -
// not gated to TVii's own title ID), not from TVii's own launch specifically: by
// the time TVii's own process starts, it has already read/cached these files, so
// writing them there is too late to affect that launch. Calling this on every
// ON_APPLICATION_START instead means the first real opportunity is Home Menu's own
// launch at boot, still long before the user can ever open TVii, while landing at a
// point in boot where IOS has had more time to settle than INITIALIZE_PLUGIN (see
// tviiRegionDir's own comment: MCP_GetSysProdSettings can fail there for seconds on
// end on real hardware, not just transiently). Confirmed (by hand, over FTP) that
// overwriting the two real rootca DER files on the MLC filesystem is what actually
// makes TVii trust our CA; the system just reverts those files after a few reboots,
// so we reapply this every launch instead of trying to make it stick permanently.
//
// Does the write with an Mocha_UnlockFSClient()-unlocked FSClient talking to the
// native "/vol/storage_mlc01/..." path directly, not Mocha_MountFS + stdio: content
// partitions are mounted read-only even to their own owning title, and the devoptab
// mount's internal FSClient is never unlocked, so fopen()/fwrite() through it never
// actually had permission to write - it was probably failing silently.
void tviiApplyRootCAOverlay();
