// Copyright (c) 2026 Softik Inquisitor (https://t.me/softik_inquisitor). SPDX-License-Identifier: CC-BY-NC-SA-4.0 (see LICENSE).
#pragma once

namespace mc::gfx {

// Main-thread GTA:SA 1.0 US CTimeCycle [8][23] priority override (VGD 2024 Classic Lighting).
// Captures the user's original timecyc.dat tables on first enable and restores them cleanly on disable.
void SyncClassicLightingTimeCycle(bool active);

} // namespace mc::gfx
