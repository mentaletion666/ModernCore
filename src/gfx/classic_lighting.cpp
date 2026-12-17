// Copyright (c) 2026 Softik Inquisitor (https://t.me/softik_inquisitor). SPDX-License-Identifier: CC-BY-NC-SA-4.0 (see LICENSE).
#include "classic_lighting.h"
#include "trilogy_curves_data.h"
#include "../core/log.h"
#include "../core/patch.h"

#include <stdint.h>
#include <string.h>
#include <windows.h>

namespace mc::gfx {

namespace {

static constexpr size_t kTcTableSize = 8u * 23u;

struct TimeCycleBackup {
	bool    captured = false;
	bool    applied  = false;
	uint8_t origAmbR[kTcTableSize]{};
	uint8_t origAmbG[kTcTableSize]{};
	uint8_t origAmbB[kTcTableSize]{};
	uint8_t origObjR[kTcTableSize]{};
	uint8_t origObjG[kTcTableSize]{};
	uint8_t origObjB[kTcTableSize]{};
	uint8_t origPfx1A[kTcTableSize]{};
	uint8_t origPfx2A[kTcTableSize]{};
	uint8_t origDirM[kTcTableSize]{};
	uint8_t trilAmbR[kTcTableSize]{};
	uint8_t trilAmbG[kTcTableSize]{};
	uint8_t trilAmbB[kTcTableSize]{};
	uint8_t trilObjR[kTcTableSize]{};
	uint8_t trilObjG[kTcTableSize]{};
	uint8_t trilObjB[kTcTableSize]{};
	uint8_t trilPfx1A[kTcTableSize]{};
	uint8_t trilPfx2A[kTcTableSize]{};
	uint8_t trilDirM[kTcTableSize]{};
};

TimeCycleBackup g_tcOverride{};

inline float ClampF(float v, float lo, float hi)
{
	return (v < lo) ? lo : ((v > hi) ? hi : v);
}

inline float LerpF(float a, float b, float t)
{
	return a + (b - a) * t;
}

inline uint8_t ClampU8(float v)
{
	if (v < 0.0f) return 0u;
	if (v > 255.0f) return 255u;
	return static_cast<uint8_t>(v + 0.5f);
}

void BuildTrilogyTimeCycleTables(TimeCycleBackup &tc)
{
	// Exact GTA:SA aTimeSamples[8] = { 0, 5, 6, 7, 12, 19, 20, 22 }
	static constexpr int kSampleHour[8] = { 0, 5, 6, 7, 12, 19, 20, 22 };
	for (int t = 0; t < 8; ++t) {
		const int h = kSampleHour[t];
		const bool isNight = (h == 0 || h == 22);
		const bool isDusk  = (h == 5 || h == 6 || h == 19 || h == 20);
		for (int w = 0; w < 23; ++w) {
			const size_t idx = static_cast<size_t>(t) * 23u + static_cast<size_t>(w);
			const TrilogyHourSample &s = kTrilogyWeatherData[w][h];
			const bool isRain = (w == 8 || w == 16);
			const bool isFog  = (w == 9 || w == 19);

			float sr = ClampF(s.skylight[0], 0.02f, 1.0f);
			float sg = ClampF(s.skylight[1], 0.02f, 1.0f);
			float sb = ClampF(s.skylight[2], 0.02f, 1.0f);
			const float sAvg = (sr + sg + sb) * (1.0f / 3.0f);
			if (sAvg > 1e-3f) { sr /= sAvg; sg /= sAvg; sb /= sAvg; }
			else              { sr = sg = sb = 1.0f; }
			sr = LerpF(1.0f, ClampF(sr, 0.78f, 1.22f), 0.35f);
			sg = LerpF(1.0f, ClampF(sg, 0.78f, 1.22f), 0.35f);
			sb = LerpF(1.0f, ClampF(sb, 0.78f, 1.22f), 0.35f);
			if (isRain) { sr = 0.90f; sg = 0.98f; sb = 1.10f; }

			float baseAmb = isNight ? 18.0f : (isDusk ? 44.0f : 62.0f);
			if (isRain && !isNight) baseAmb = 50.0f;
			else if (isFog && !isNight) baseAmb = 56.0f;

			float baseObj = isNight ? 32.0f : (isDusk ? 84.0f : 104.0f);
			if (isRain && !isNight) baseObj = 94.0f;
			else if (isFog && !isNight) baseObj = 98.0f;

			tc.trilAmbR[idx]  = ClampU8(baseAmb * sr);
			tc.trilAmbG[idx]  = ClampU8(baseAmb * sg);
			tc.trilAmbB[idx]  = ClampU8(baseAmb * sb);
			tc.trilObjR[idx]  = ClampU8(baseObj * LerpF(1.0f, sr, 0.45f));
			tc.trilObjG[idx]  = ClampU8(baseObj * LerpF(1.0f, sg, 0.45f));
			tc.trilObjB[idx]  = ClampU8(baseObj * LerpF(1.0f, sb, 0.45f));
			tc.trilPfx1A[idx] = 0u;
			tc.trilPfx2A[idx] = 0u;
			tc.trilDirM[idx]  = isNight ? 34u : (isRain ? 68u : (isDusk ? 88u : 100u));
		}
	}
}

} // namespace

void SyncClassicLightingTimeCycle(bool active)
{
	if (!IsGta10US()) return;

	// Exact GTA:SA 1.0 US CTimeCycle static [8][23] table addresses (verified from 0x5BBAC0)
	uint8_t *pAmbR  = reinterpret_cast<uint8_t *>(0x00B7C3C8u);
	uint8_t *pAmbG  = reinterpret_cast<uint8_t *>(0x00B7C310u);
	uint8_t *pAmbB  = reinterpret_cast<uint8_t *>(0x00B7C258u);
	uint8_t *pObjR  = reinterpret_cast<uint8_t *>(0x00B7C1A0u);
	uint8_t *pObjG  = reinterpret_cast<uint8_t *>(0x00B7C0E8u);
	uint8_t *pObjB  = reinterpret_cast<uint8_t *>(0x00B7C030u);
	uint8_t *pPfx1A = reinterpret_cast<uint8_t *>(0x00B7A598u);
	uint8_t *pPfx2A = reinterpret_cast<uint8_t *>(0x00B7A2B8u);
	uint8_t *pDirM  = reinterpret_cast<uint8_t *>(0x00B79FD8u);

	__try {
		if (!g_tcOverride.captured) {
			if (!active) return;
			int nonZeroObj = 0, nonZeroDir = 0, nonZeroAmb = 0;
			for (size_t i = 0; i < kTcTableSize; ++i) {
				if ((pObjR[i] | pObjG[i] | pObjB[i]) != 0u) ++nonZeroObj;
				if ((pAmbR[i] | pAmbG[i] | pAmbB[i]) != 0u) ++nonZeroAmb;
				if (pDirM[i] != 0u) ++nonZeroDir;
			}
			if (nonZeroObj < 16 || nonZeroAmb < 16 || nonZeroDir < 16)
				return;
			memcpy(g_tcOverride.origAmbR,  pAmbR,  kTcTableSize);
			memcpy(g_tcOverride.origAmbG,  pAmbG,  kTcTableSize);
			memcpy(g_tcOverride.origAmbB,  pAmbB,  kTcTableSize);
			memcpy(g_tcOverride.origObjR,  pObjR,  kTcTableSize);
			memcpy(g_tcOverride.origObjG,  pObjG,  kTcTableSize);
			memcpy(g_tcOverride.origObjB,  pObjB,  kTcTableSize);
			memcpy(g_tcOverride.origPfx1A, pPfx1A, kTcTableSize);
			memcpy(g_tcOverride.origPfx2A, pPfx2A, kTcTableSize);
			memcpy(g_tcOverride.origDirM,  pDirM,  kTcTableSize);
			BuildTrilogyTimeCycleTables(g_tcOverride);
			g_tcOverride.captured = true;
		}

		if (active) {
			if (!g_tcOverride.applied ||
			    memcmp(pAmbR, g_tcOverride.trilAmbR, kTcTableSize) != 0 ||
			    memcmp(pObjR, g_tcOverride.trilObjR, kTcTableSize) != 0 ||
			    memcmp(pDirM, g_tcOverride.trilDirM, kTcTableSize) != 0) {
				memcpy(pAmbR,  g_tcOverride.trilAmbR,  kTcTableSize);
				memcpy(pAmbG,  g_tcOverride.trilAmbG,  kTcTableSize);
				memcpy(pAmbB,  g_tcOverride.trilAmbB,  kTcTableSize);
				memcpy(pObjR,  g_tcOverride.trilObjR,  kTcTableSize);
				memcpy(pObjG,  g_tcOverride.trilObjG,  kTcTableSize);
				memcpy(pObjB,  g_tcOverride.trilObjB,  kTcTableSize);
				memcpy(pPfx1A, g_tcOverride.trilPfx1A, kTcTableSize);
				memcpy(pPfx2A, g_tcOverride.trilPfx2A, kTcTableSize);
				memcpy(pDirM,  g_tcOverride.trilDirM,  kTcTableSize);
				if (!g_tcOverride.applied) {
					g_tcOverride.applied = true;
					LogInfo("ClassicLighting: CTimeCycle priority override active (23x8 calibrated lighting)");
				}
			}
		} else if (g_tcOverride.applied) {
			memcpy(pAmbR,  g_tcOverride.origAmbR,  kTcTableSize);
			memcpy(pAmbG,  g_tcOverride.origAmbG,  kTcTableSize);
			memcpy(pAmbB,  g_tcOverride.origAmbB,  kTcTableSize);
			memcpy(pObjR,  g_tcOverride.origObjR,  kTcTableSize);
			memcpy(pObjG,  g_tcOverride.origObjG,  kTcTableSize);
			memcpy(pObjB,  g_tcOverride.origObjB,  kTcTableSize);
			memcpy(pPfx1A, g_tcOverride.origPfx1A, kTcTableSize);
			memcpy(pPfx2A, g_tcOverride.origPfx2A, kTcTableSize);
			memcpy(pDirM,  g_tcOverride.origDirM,  kTcTableSize);
			g_tcOverride.applied = false;
			LogInfo("ClassicLighting: CTimeCycle restored to user/modloader timecyc.dat");
		}
	} __except (EXCEPTION_EXECUTE_HANDLER) {
	}
}

} // namespace mc::gfx
