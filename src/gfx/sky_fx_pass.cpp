// Copyright (c) 2026 Softik Inquisitor (https://t.me/softik_inquisitor). SPDX-License-Identifier: CC-BY-NC-SA-4.0 (see LICENSE).
#include "sky_fx_pass.h"
#include "d3d11_shaders.h"
#include "shader_cache.h"
#include "trilogy_curves_data.h"
#include "../core/config.h"
#include "../core/gta_addrs.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../input/camera_1000hz.h"

#include <algorithm>
#include <math.h>
#include <string.h>
#include <vector>

namespace mc::gfx {

namespace {

inline float ClampF(float v, float lo, float hi)
{
	return (v < lo) ? lo : ((v > hi) ? hi : v);
}

inline float LerpF(float a, float b, float t)
{
	return a + (b - a) * t;
}

inline float SmoothStepF(float e0, float e1, float x)
{
	const float t = ClampF((x - e0) / (e1 - e0), 0.0f, 1.0f);
	return t * t * (3.0f - 2.0f * t);
}

void Lerp4(float out[4], const float a[4], const float b[4], float t)
{
	for (int i = 0; i < 4; ++i)
		out[i] = a[i] + (b[i] - a[i]) * t;
}

void SampleWeatherHour(int weatherId, float clockHours, TrilogyHourSample &out)
{
	const int w = (weatherId >= 0 && weatherId < kTrilogyWeatherCount) ? weatherId : 0;
	float h = fmodf(clockHours, 24.0f);
	if (h < 0.0f) h += 24.0f;
	const int h0 = static_cast<int>(floorf(h)) % 24;
	const int h1 = (h0 + 1) % 24;
	const float f = h - floorf(h);

	const TrilogyHourSample &a = kTrilogyWeatherData[w][h0];
	const TrilogyHourSample &b = kTrilogyWeatherData[w][h1];
	Lerp4(out.sunColor,    a.sunColor,    b.sunColor,    f);
	Lerp4(out.skyUpper,    a.skyUpper,    b.skyUpper,    f);
	Lerp4(out.skyLower,    a.skyLower,    b.skyLower,    f);
	Lerp4(out.skylight,    a.skylight,    b.skylight,    f);
	Lerp4(out.skyRefl,     a.skyRefl,     b.skyRefl,     f);
	Lerp4(out.uplight,     a.uplight,     b.uplight,     f);
	Lerp4(out.fogColor,    a.fogColor,    b.fogColor,    f);
	Lerp4(out.fogParams,   a.fogParams,   b.fogParams,   f);
	Lerp4(out.cloudUpper,  a.cloudUpper,  b.cloudUpper,  f);
	Lerp4(out.cloudLower,  a.cloudLower,  b.cloudLower,  f);
	Lerp4(out.cloudParams, a.cloudParams, b.cloudParams, f);
	Lerp4(out.extras,      a.extras,      b.extras,      f);
}

void SampleBlendedWeather(int oldW, int newW, float interp, float clockHours, TrilogyHourSample &out)
{
	TrilogyHourSample a{}, b{};
	SampleWeatherHour(oldW, clockHours, a);
	if (oldW == newW || interp <= 0.001f) {
		out = a;
		return;
	}
	SampleWeatherHour(newW, clockHours, b);
	const float t = ClampF(interp, 0.0f, 1.0f);
	Lerp4(out.sunColor,    a.sunColor,    b.sunColor,    t);
	Lerp4(out.skyUpper,    a.skyUpper,    b.skyUpper,    t);
	Lerp4(out.skyLower,    a.skyLower,    b.skyLower,    t);
	Lerp4(out.skylight,    a.skylight,    b.skylight,    t);
	Lerp4(out.skyRefl,     a.skyRefl,     b.skyRefl,     t);
	Lerp4(out.uplight,     a.uplight,     b.uplight,     t);
	Lerp4(out.fogColor,    a.fogColor,    b.fogColor,    t);
	Lerp4(out.fogParams,   a.fogParams,   b.fogParams,   t);
	Lerp4(out.cloudUpper,  a.cloudUpper,  b.cloudUpper,  t);
	Lerp4(out.cloudLower,  a.cloudLower,  b.cloudLower,  t);
	Lerp4(out.cloudParams, a.cloudParams, b.cloudParams, t);
	Lerp4(out.extras,      a.extras,      b.extras,      t);
}

void SanitizeSkyColor(float c[3], float maxPeak)
{
	if (c[1] > c[2] * 0.85f && c[0] < c[1] * 0.50f) {
		const float lum  = c[1] * 0.65f + c[2] * 0.35f;
		const float blue = (c[2] > lum * 0.92f) ? c[2] : LerpF(c[2], lum * 0.95f, 0.80f);
		c[2] = blue;
		c[1] = LerpF(c[1], blue * 0.72f, 0.85f);
		c[0] = (c[0] > blue * 0.38f) ? c[0] : LerpF(c[0], blue * 0.38f, 0.78f);
	}
	const float mx = (std::max)(c[0], (std::max)(c[1], c[2]));
	if (mx > maxPeak && mx > 1e-4f) {
		const float s = maxPeak / mx;
		c[0] *= s; c[1] *= s; c[2] *= s;
	}
}

void ComputeInvViewBasis(const D3DMATRIX &v, float bx[4], float by[4], float bz[4])
{
	const double a00 = v._11, a01 = v._12, a02 = v._13;
	const double a10 = v._21, a11 = v._22, a12 = v._23;
	const double a20 = v._31, a21 = v._32, a22 = v._33;
	const double c00 = a11 * a22 - a12 * a21;
	const double c01 = a12 * a20 - a10 * a22;
	const double c02 = a10 * a21 - a11 * a20;
	const double c10 = a02 * a21 - a01 * a22;
	const double c11 = a00 * a22 - a02 * a20;
	const double c12 = a01 * a20 - a00 * a21;
	const double c20 = a01 * a12 - a02 * a11;
	const double c21 = a02 * a10 - a00 * a12;
	const double c22 = a00 * a11 - a01 * a10;
	const double det = a00 * c00 + a01 * c01 + a02 * c02;
	if (fabs(det) < 1e-10) {
		bx[0] = 1.0f; bx[1] = 0.0f; bx[2] = 0.0f; bx[3] = 0.0f;
		by[0] = 0.0f; by[1] = 1.0f; by[2] = 0.0f; by[3] = 0.0f;
		bz[0] = 0.0f; bz[1] = 0.0f; bz[2] = 1.0f; bz[3] = 0.0f;
		return;
	}
	const double inv = 1.0 / det;
	// M = inv(V_3x3); HLSL computes posRel = posV.x * bx + posV.y * by + posV.z * bz (rows of M).
	bx[0] = static_cast<float>(c00 * inv); bx[1] = static_cast<float>(c10 * inv); bx[2] = static_cast<float>(c20 * inv); bx[3] = 0.0f;
	by[0] = static_cast<float>(c01 * inv); by[1] = static_cast<float>(c11 * inv); by[2] = static_cast<float>(c21 * inv); by[3] = 0.0f;
	bz[0] = static_cast<float>(c02 * inv); bz[1] = static_cast<float>(c12 * inv); bz[2] = static_cast<float>(c22 * inv); bz[3] = 0.0f;
}

struct alignas(16) SkyFxCb {
	float sizeInv[4];      // x=w, y=h, z=1/w, w=1/h
	float invProjXY[4];    // x=1/p11 (signed), y=1/p22 (signed), z=p31, w=p32
	float projZInfo[4];    // x=p34, y=farZ, z=revA, w=revB
	float revZTime[4];     // x=timeSec, y=framePhase, z=fogEndOverride, w=unused
	float camPosW[4];      // xyz=camPos, w=isInterior
	float camBasisX[4];    // row 0 of inv(V_3x3)
	float camBasisY[4];    // row 1 of inv(V_3x3)
	float camBasisZ[4];    // row 2 of inv(V_3x3)
	float sunDirW[4];      // xyz=sun/moon dir, w=isNight
	float sunPosScreen[4]; // x=u, y=v, z=vis, w=sunDotFwd
	float sunColor[4];     // rgb=color, w=sunAmt
	float skyUpper[4];     // rgb=SkyUpper, w=starsAmt
	float skyLower[4];     // rgb=SkyLower, w=cityGlow
	float skylightCol[4];  // rgb=Skylight, w=atmosphereScale
	float uplightCol[4];   // rgb=Uplight, w=movingFogAmt
	float fogColor[4];     // rgb=FogColor, w=fogIntensityScale
	float fogParams[4];    // x=density, y=heightFalloff, z=fogStart, w=maxOpacity
	float cloudUpper[4];   // rgb=CloudUpper, w=cloudDensity
	float cloudLower[4];   // rgb=CloudLower, w=skyCloudsEnabled
	float weatherParams[4];// x=rain, y=wetRoads, z=lightShaftsScale, w=sandAmt
	float fxFlags[4];      // x=sheltered, y=underWater, z=weatherFxEnabled, w=nightClock
};

#if !defined(MC_HAS_PRECOMPILED_SHADERS)
static const char kSkyFxHlsl[] = R"HLSL(
cbuffer SkyFxCb : register(b0) {
	float4 sizeInv;
	float4 invProjXY;
	float4 projZInfo;
	float4 revZTime;
	float4 camPosW;
	float4 camBasisX;
	float4 camBasisY;
	float4 camBasisZ;
	float4 sunDirW;
	float4 sunPosScreen;
	float4 sunColor;
	float4 skyUpper;
	float4 skyLower;
	float4 skylightCol;
	float4 uplightCol;
	float4 fogColor;
	float4 fogParams;
	float4 cloudUpper;
	float4 cloudLower;
	float4 weatherParams;
	float4 fxFlags;
};

Texture2D<float4> gColor : register(t0);
Texture2D<float>  gDepth : register(t1);
SamplerState      gPt    : register(s0);
SamplerState      gLin   : register(s1);

struct VsOut {
	float4 pos : SV_Position;
	float2 uv  : TEXCOORD0;
};

VsOut VsSkyFx(uint id : SV_VertexID) {
	VsOut o;
	o.uv  = float2((id << 1) & 2, id & 2);
	o.pos = float4(o.uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
	return o;
}

static const float kPi = 3.14159265;

float Luma(float3 c) {
	return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float3 SrgbToLinear(float3 c) {
	float3 s = max(c, 0.0);
	return (s <= 0.04045) ? (s / 12.92) : pow((s + 0.055) / 1.055, 2.4);
}

float3 LinearToSrgb(float3 c) {
	float3 l = max(c, 0.0);
	return (l <= 0.0031308) ? (l * 12.92) : (1.055 * pow(l, 1.0 / 2.4) - 0.055);
}

float3 SoftShoulder(float3 x) {
	static const float3x3 ACESIn = float3x3(0.59719, 0.35458, 0.04823, 0.07600, 0.90834, 0.01566, 0.02840, 0.13383, 0.83777);
	static const float3x3 ACESOut = float3x3(1.60475, -0.53108, -0.07367, -0.10208, 1.10813, -0.00605, -0.00327, -0.07276, 1.07602);
	float3 v = mul(ACESIn, max(x, 0.0));
	float3 a = v * (1.02 + v * 1.45);
	float3 b = 1.0 + v * 0.72 + v * v * 1.48;
	return saturate(mul(ACESOut, a / max(b, 1e-5)));
}

float RevZToViewZ(float revZ) {
	if (revZ <= 1e-5) return projZInfo.y;
	return clamp(projZInfo.z / max(revZ + projZInfo.w, 1e-6), 0.1, projZInfo.y);
}

float3 ReconstructRelWorld(float2 uv, float viewZ) {
	float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
	float3 posV = float3(
		(ndc.x * projZInfo.x - invProjXY.z) * invProjXY.x * viewZ,
		(ndc.y * projZInfo.x - invProjXY.w) * invProjXY.y * viewZ,
		viewZ);
	return camBasisX.xyz * posV.x + camBasisY.xyz * posV.y + camBasisZ.xyz * posV.z;
}

float Hash21(float2 p) {
	p = frac(p * float2(123.34, 456.21));
	p += dot(p, p + 45.32);
	return frac(p.x * p.y);
}

float ValueNoise2D(float2 p) {
	float2 i = floor(p);
	float2 f = frac(p);
	f = f * f * (3.0 - 2.0 * f);
	float a = Hash21(i);
	float b = Hash21(i + float2(1.0, 0.0));
	float c = Hash21(i + float2(0.0, 1.0));
	float d = Hash21(i + float2(1.0, 1.0));
	return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

float Fbm3(float2 p) {
	float v = 0.50 * ValueNoise2D(p);
	p = float2(p.x * 1.63 - p.y * 1.22, p.x * 1.22 + p.y * 1.63) + float2(17.1, 31.7);
	v += 0.25 * ValueNoise2D(p);
	p = float2(p.x * 1.63 - p.y * 1.22, p.x * 1.22 + p.y * 1.63) + float2(11.3, 23.9);
	v += 0.125 * ValueNoise2D(p);
	return v / 0.875;
}

float Ign(float2 px) {
	return frac(52.9829189 * frac(dot(px, float2(0.06711056, 0.00583715))));
}

float3 EvalSkyColor(float3 viewDir, float3 origSkyLin, bool fullSky) {
	float elev = saturate(viewDir.z);
	float3 sky = origSkyLin;

	if (fullSky) {
		float3 gradSky = lerp(skyUpper.rgb, skyLower.rgb, pow(1.0 - elev, 2.25));
		float horizGlow = pow(1.0 - elev, 5.2) * (1.0 - fxFlags.w * 0.72) * (1.0 - saturate(weatherParams.x * 0.85));
		gradSky += lerp(skyLower.rgb, sunColor.rgb, 0.28) * (horizGlow * 0.22);
		sky = lerp(origSkyLin, gradSky, (revZTime.w > 0.5) ? 0.96 : 0.62);
	}

	float cityGlow = skyLower.w * skylightCol.w;
	if (cityGlow > 0.005) {
		float glowBand = pow(1.0 - elev, 5.0) * smoothstep(-0.08, 0.04, viewDir.z);
		sky += float3(1.0, 0.62, 0.34) * (cityGlow * glowBand * 0.36);
	}

	if (!fullSky)
		return SoftShoulder(sky);

	float starsVis = skyUpper.w * smoothstep(0.06, 0.38, viewDir.z) * (1.0 - saturate(weatherParams.x * 1.4));
	if (starsVis > 0.01) {
		float2 starGrid = viewDir.xy / (viewDir.z + 0.35) * 140.0;
		float2 cell = floor(starGrid);
		float2 jitOff = (float2(Hash21(cell + 13.7), Hash21(cell + 41.3)) - 0.5) * 0.65;
		float2 f = frac(starGrid) - 0.5 - jitOff;
		float rnd = Hash21(cell);
		if (rnd > 0.985) {
			float twinkle = 0.65 + 0.35 * sin(revZTime.x * (2.5 + rnd * 5.0) + rnd * 62.8);
			sky += float3(0.88, 0.93, 1.0) * (smoothstep(0.11, 0.01, length(f)) * twinkle * starsVis * 1.25);
		}
	}

	float vDotS = dot(viewDir, sunDirW.xyz);
	if (sunDirW.w < 0.5) {
		float sunAmt = max(sunColor.w, 0.20) * (1.0 - saturate(weatherParams.x * 0.85));
		float mie = pow(saturate(vDotS), 6.0) * 0.28 + pow(saturate(vDotS), 64.0) * 0.72 + smoothstep(0.99930, 0.99972, vDotS) * 3.6;
		sky += sunColor.rgb * (mie * sunAmt * smoothstep(-0.04, 0.08, viewDir.z));
	} else {
		float moon = pow(saturate(vDotS), 24.0) * 0.20 + smoothstep(0.99945, 0.99978, vDotS) * 2.1;
		sky += sunColor.rgb * (moon * (1.0 - saturate(weatherParams.x * 0.9)) * smoothstep(0.0, 0.08, viewDir.z));
	}

	if (viewDir.z > 0.03) {
		float cloudDens = saturate(cloudUpper.w);
		if (cloudDens > 0.04) {
			float2 domeUv = viewDir.xy / (viewDir.z + 0.16);
			float t = revZTime.x * 0.0045;
			float n1 = Fbm3(domeUv * 1.05 + float2(t * 0.6, t * 0.22));
			float n2Fade = smoothstep(0.06, 0.28, viewDir.z);
			float n2 = Fbm3(domeUv * 2.45 - float2(t * 1.0, -t * 0.42) + float2(7.3, 2.1));
			float shape = lerp(n1, n1 * 0.60 + n2 * 0.40, n2Fade);
			float cCov = smoothstep(0.51 - cloudDens * 0.26, 0.81 - cloudDens * 0.14, shape);
			cCov *= smoothstep(0.04, 0.22, viewDir.z) * saturate(cloudDens * 1.65);

			float2 sunDir2 = normalize(sunDirW.xy + float2(1e-4, 0.0));
			float nSun = Fbm3((domeUv + sunDir2 * 0.085) * 1.05 + float2(t * 0.6, t * 0.22));
			float selfLit = saturate(0.56 + (n1 - nSun) * 2.6 + n2 * 0.20 * n2Fade);
			float hg = pow(saturate(vDotS), 4.0) * 0.62 + 0.38;
			float3 cLit = lerp(cloudLower.rgb, cloudUpper.rgb * (1.22 + 0.42 * hg), selfLit);
			float silverGate = (1.0 - saturate(weatherParams.x * 0.85)) * (1.0 - fxFlags.w * 0.85);
			cLit += sunColor.rgb * (pow(saturate(vDotS), 14.0) * 0.46 * (1.0 - cCov * 0.42) * silverGate);
			cLit = lerp(cLit, skyLower.rgb, pow(1.0 - elev, 4.0) * 0.65);
			sky = lerp(sky, cLit, cCov * 0.96);
		}
	}

	if (weatherParams.y > 0.22 && weatherParams.x < 0.40 && sunDirW.w < 0.5 && sunDirW.z > 0.06 && sunDirW.z < 0.55) {
		float band = (dot(viewDir, -sunDirW.xyz) - 0.725) / 0.038;
		if (band > 0.0 && band < 1.0 && viewDir.z > 0.03) {
			float3 rb = saturate(float3(
				smoothstep(0.0, 0.35, band) * (1.0 - smoothstep(0.45, 0.75, band)),
				smoothstep(0.20, 0.50, band) * (1.0 - smoothstep(0.65, 0.90, band)),
				smoothstep(0.50, 0.80, band) * (1.0 - smoothstep(0.85, 1.0, band))
			));
			float fade = sin(band * kPi) * smoothstep(0.03, 0.18, viewDir.z) * weatherParams.y * (1.0 - weatherParams.x * 2.2);
			sky += rb * (fade * 0.22);
		}
	}
	return SoftShoulder(sky);
}

float3 EvalSkyFogTarget(float3 rayDir) {
	float elev = saturate(rayDir.z);
	float3 skyTarget = lerp(skyUpper.rgb, skyLower.rgb, pow(1.0 - elev, 2.25));
	float horizGlow = pow(1.0 - elev, 5.2) * (1.0 - fxFlags.w * 0.72) * (1.0 - saturate(weatherParams.x * 0.85));
	skyTarget += lerp(skyLower.rgb, sunColor.rgb, 0.28) * (horizGlow * 0.22);

	float cityGlow = skyLower.w * skylightCol.w;
	if (cityGlow > 0.005) {
		float glowBand = pow(1.0 - elev, 5.0) * smoothstep(-0.08, 0.04, rayDir.z);
		skyTarget += float3(1.0, 0.62, 0.34) * (cityGlow * glowBand * 0.36);
	}

	float vDotS = saturate(dot(rayDir, sunDirW.xyz));
	if (sunDirW.w < 0.5) {
		float sunAmt = max(sunColor.w, 0.20) * (1.0 - saturate(weatherParams.x * 0.85));
		float mie = pow(vDotS, 6.0) * 0.28 + pow(vDotS, 32.0) * 0.35;
		skyTarget += sunColor.rgb * (mie * sunAmt * smoothstep(-0.04, 0.08, rayDir.z));
	} else {
		float moon = pow(vDotS, 24.0) * 0.16;
		skyTarget += sunColor.rgb * (moon * (1.0 - saturate(weatherParams.x * 0.9)) * smoothstep(0.0, 0.08, rayDir.z));
	}
	return SoftShoulder(skyTarget);
}

float3 EvalSunLightShafts(float2 uv, int2 pix, float underW) {
	float dryMask = 1.0 - saturate(underW * 2.0);
	float dirFade = smoothstep(0.12, 0.48, sunPosScreen.w);
	if (weatherParams.z <= 0.01 || sunPosScreen.z < 0.5 || dirFade <= 0.001 ||
	    camPosW.w > 0.5 || fxFlags.x > 0.5 || camPosW.z > 950.0 || fxFlags.w > 0.75 || dryMask <= 0.01)
		return float3(0.0, 0.0, 0.0);

	float2 toSun = sunPosScreen.xy - uv;
	float sunScreenDist = length(toSun);
	if (sunScreenDist >= 0.92) return float3(0.0, 0.0, 0.0);

	float jitter = Ign(float2(pix) + float2(3.7, 9.1) * revZTime.y);
	float shaft = 0.0;
	float2 stepUv = toSun * (0.42 / 12.0);
	[loop]
	for (int s = 1; s <= 12; ++s) {
		float2 suv = uv + stepUv * ((float)s - 0.5 + (jitter - 0.5) * 0.50);
		float2 clamped = clamp(suv, 0.002, 0.998);
		float inBounds = (all(suv >= 0.0) && all(suv <= 1.0)) ? 1.0 : 0.35;
		float revZ = gDepth.SampleLevel(gPt, clamped, 0).r;
		float skyMask = 1.0 - smoothstep(1e-5, 6e-4, revZ);
		shaft += skyMask * (1.0 - (float)s / 13.5) * inBounds;
	}
	shaft *= (1.0 / 12.0);
	float dayF = 1.0 - smoothstep(0.35, 0.75, fxFlags.w);
	float lowSunBoost = lerp(1.20, 0.45, saturate(sunDirW.z * 1.8));
	float radialFade = pow(1.0 - saturate(sunScreenDist / 0.92), 2.0);
	return SoftShoulder(sunColor.rgb * (shaft * radialFade * lowSunBoost * weatherParams.z * dirFade * dayF * dryMask * (1.0 - saturate(weatherParams.x * 0.85)) * 0.24));
}

float3 EvalGeomNormal(float3 relPosW) {
	float3 n = cross(ddy(relPosW), ddx(relPosW));
	float nl = dot(n, n);
	if (nl < 1e-10) return normalize(-relPosW);
	n *= rsqrt(nl);
	if (dot(n, -relPosW) < 0.0) n = -n;
	return n;
}

float3 ApplySkyFxCore(int2 pix, float2 uv, float3 rawSrgb, float revZ) {
	bool isSky = (revZ <= 1e-5) || (RevZToViewZ(revZ) >= projZInfo.y * 0.995);
	float underW = fxFlags.y;
	bool isIndoor = (camPosW.w > 0.5);

	float3 colorLin = SrgbToLinear(rawSrgb);
	if (isSky) {
		float3 rayDir = normalize(ReconstructRelWorld(uv, 1.0));
		float3 lit = colorLin;
		if (!isIndoor && (cloudLower.w > 0.5 || skylightCol.w > 0.005)) {
			lit = EvalSkyColor(rayDir, colorLin, cloudLower.w > 0.5);
		}
		lit += EvalSunLightShafts(uv, pix, underW);
		float3 outSrgb = LinearToSrgb(saturate(lit));
		float r1 = Ign(float2(pix));
		float r2 = Ign(float2(pix) + float2(17.0, 31.0));
		return saturate(outSrgb + (r1 + r2 - 1.0) * (0.65 / 255.0));
	}

	float viewZ = RevZToViewZ(revZ);
	float3 relPosW = ReconstructRelWorld(uv, viewZ);

	// Weather FX: Las Venturas / Desert daytime heat haze (CPU-gated via fxFlags.z)
	[branch]
	if (fxFlags.z > 0.01) {
		float distW0 = length(relPosW);
		if (distW0 > 24.0) {
			float hazeAmt = fxFlags.z * smoothstep(24.0, 90.0, distW0);
			float wave = sin(uv.y * 140.0 - revZTime.x * 6.5 + uv.x * 24.0);
			float2 hUv = clamp(uv + float2(wave * 0.00075 * hazeAmt, 0.0), 0.002, 0.998);
			float hRevZ = gDepth.SampleLevel(gPt, hUv, 0).r;
			if (hRevZ > 1e-5 && abs(RevZToViewZ(hRevZ) - viewZ) < max(viewZ * 0.12, 2.5)) {
				colorLin = SrgbToLinear(gColor.SampleLevel(gLin, hUv, 0).rgb);
			}
		}
	}

	float3 posW = camPosW.xyz + relPosW;
	float  distW = length(relPosW);
	float3 rayDir = relPosW / max(distW, 1e-4);
	float3 lit = colorLin;

	// Atmosphere: zero-fetch derivative normal SkyLight hemisphere + ground uplighting fill
	[branch]
	if (skylightCol.w > 0.005 && !isIndoor && underW < 0.5) {
		float3 N = EvalGeomNormal(relPosW);
		float atm = skylightCol.w * (1.0 - saturate(weatherParams.x * 0.85));
		float nightHemi = lerp(1.0, 0.30, fxFlags.w);
		float3 hemiSky = saturate(skylightCol.rgb * 0.95 + float3(0.03, 0.05, 0.08) * nightHemi);
		float3 hemiGnd = saturate(uplightCol.rgb * 0.45 + float3(0.03, 0.028, 0.025) * nightHemi);
		float3 hemiTint = lerp(hemiGnd, hemiSky, saturate(N.z * 0.5 + 0.5));
		float distFade = 1.0 - smoothstep(140.0, 320.0, distW);
		lit += colorLin * hemiTint * (0.11 * atm * nightHemi * distFade);
	}

	// Height Fog + MovingFog + Horizon Dissolve
	if (fogColor.w > 0.001 && !isIndoor && camPosW.z <= 950.0 && underW < 0.99) {
		float farZ = max(projZInfo.y, 120.0);
		float dFog = max(distW - max(fogParams.z, 0.0), 0.0);
		float aerialFog = 0.0;
		if (dFog > 0.0) {
			float dens = fogParams.x * fogColor.w;
			float kFall = max(fogParams.y, 0.02) * 0.0085;
			float z0 = max(camPosW.z, 0.0);
			float dz = posW.z - camPosW.z;
			float expArg = clamp(dz * kFall, -6.0, 6.0);
			float hInt = (abs(expArg) > 1e-4) ? ((1.0 - exp(-expArg)) / expArg) : 1.0;
			aerialFog = 1.0 - exp(-max(dens * dFog * exp(-z0 * kFall) * hInt, 0.0));
			if (uplightCol.w > 0.02) {
				float mf = Fbm3(posW.xy * 0.018 + float2(revZTime.x * 0.08, revZTime.x * 0.03));
				aerialFog += mf * uplightCol.w * saturate(dFog / 90.0) * 0.14;
			}
			aerialFog = min(aerialFog, fogParams.w);
		}
		float farStart = max(farZ * 0.56, fogParams.z);
		float farEnd   = max(farZ * 0.985, farStart + 40.0);
		float farT     = saturate((viewZ - farStart) / max(farEnd - farStart, 1.0));
		float farDissolve = farT * farT * farT * (farT * (farT * 6.0 - 15.0) + 10.0);
		farDissolve *= saturate(fogColor.w * 2.5);

		float fogAmt = (1.0 - (1.0 - aerialFog) * (1.0 - farDissolve)) * (1.0 - underW);
		if (fogAmt > 1e-4) {
			float3 skyTarget = EvalSkyFogTarget(rayDir);
			float3 nearHaze = lerp(fogColor.rgb, skyTarget, 0.50);
			float3 fCol = lerp(nearHaze, skyTarget, saturate(farDissolve * 1.35));
			float litLuma = Luma(lit);
			lit = lerp(lit, float3(litLuma, litLuma, litLuma), saturate(fogAmt * 0.28));
			lit = lerp(lit, fCol, fogAmt);
		}
	}

	// Sandstorm & Hunter Quarry dust (CPU-gated via weatherParams.w)
	[branch]
	if (weatherParams.w > 0.02) {
		float dustN = Fbm3(posW.xy * 0.035 + float2(revZTime.x * 0.45, revZTime.x * 0.12));
		float dustF = saturate((1.0 - exp(-distW * 0.018)) * weatherParams.w * (0.65 + 0.35 * dustN)) * (1.0 - underW);
		float3 sandCol = float3(0.58, 0.41, 0.24) * (0.45 + 0.55 * saturate(sunDirW.z * 2.0 + 0.25));
		lit = lerp(lit, sandCol, dustF * 0.72);
	}

	lit += EvalSunLightShafts(uv, pix, underW);
	float3 outSrgb = LinearToSrgb(saturate(lit));
	float r1 = Ign(float2(pix));
	float r2 = Ign(float2(pix) + float2(17.0, 31.0));
	return saturate(outSrgb + (r1 + r2 - 1.0) * (0.65 / 255.0));
}

float4 PsSkyFx(VsOut inp) : SV_Target {
	int2 pix = int2(floor(inp.pos.xy));
	float3 rawSrgb = gColor.Load(int3(pix, 0)).rgb;
	float  revZ    = gDepth.Load(int3(pix, 0)).r;
	return float4(ApplySkyFxCore(pix, inp.uv, rawSrgb, revZ), 1.0);
}
)HLSL";

static const char kSkyFxMsHlsl[] = R"HLSL(
cbuffer SkyFxCb : register(b0) {
	float4 sizeInv; float4 invProjXY; float4 projZInfo; float4 revZTime;
	float4 camPosW; float4 camBasisX; float4 camBasisY; float4 camBasisZ;
	float4 sunDirW; float4 sunPosScreen; float4 sunColor;
	float4 skyUpper; float4 skyLower; float4 skylightCol; float4 uplightCol;
	float4 fogColor; float4 fogParams; float4 cloudUpper; float4 cloudLower;
	float4 weatherParams; float4 fxFlags;
};

Texture2DMS<float4> gColorMs : register(t0);
Texture2DMS<float>  gDepthMs : register(t1);
SamplerState        gPt      : register(s0);
SamplerState        gLin     : register(s1);

struct VsOut {
	float4 pos : SV_Position;
	float2 uv  : TEXCOORD0;
};

static const float kPi = 3.14159265;
float Luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
float3 SrgbToLinear(float3 c) { float3 s = max(c, 0.0); return (s <= 0.04045) ? (s / 12.92) : pow((s + 0.055) / 1.055, 2.4); }
float3 LinearToSrgb(float3 c) { float3 l = max(c, 0.0); return (l <= 0.0031308) ? (l * 12.92) : (1.055 * pow(l, 1.0 / 2.4) - 0.055); }
float3 SoftShoulder(float3 x) {
	static const float3x3 ACESIn = float3x3(0.59719, 0.35458, 0.04823, 0.07600, 0.90834, 0.01566, 0.02840, 0.13383, 0.83777);
	static const float3x3 ACESOut = float3x3(1.60475, -0.53108, -0.07367, -0.10208, 1.10813, -0.00605, -0.00327, -0.07276, 1.07602);
	float3 v = mul(ACESIn, max(x, 0.0));
	return saturate(mul(ACESOut, (v * (1.02 + v * 1.45)) / max(1.0 + v * 0.72 + v * v * 1.48, 1e-5)));
}
float RevZToViewZ(float revZ) { return (revZ <= 1e-5) ? projZInfo.y : clamp(projZInfo.z / max(revZ + projZInfo.w, 1e-6), 0.1, projZInfo.y); }

float3 ReconstructRelWorld(float2 uv, float viewZ) {
	float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
	float3 posV = float3((ndc.x * projZInfo.x - invProjXY.z) * invProjXY.x * viewZ, (ndc.y * projZInfo.x - invProjXY.w) * invProjXY.y * viewZ, viewZ);
	return camBasisX.xyz * posV.x + camBasisY.xyz * posV.y + camBasisZ.xyz * posV.z;
}

float Hash21(float2 p) { p = frac(p * float2(123.34, 456.21)); p += dot(p, p + 45.32); return frac(p.x * p.y); }
float ValueNoise2D(float2 p) {
	float2 i = floor(p), f = frac(p); f = f * f * (3.0 - 2.0 * f);
	return lerp(lerp(Hash21(i), Hash21(i + float2(1.0, 0.0)), f.x), lerp(Hash21(i + float2(0.0, 1.0)), Hash21(i + float2(1.0, 1.0)), f.x), f.y);
}
float Fbm3(float2 p) {
	float v = 0.50 * ValueNoise2D(p);
	p = float2(p.x * 1.63 - p.y * 1.22, p.x * 1.22 + p.y * 1.63) + float2(17.1, 31.7); v += 0.25 * ValueNoise2D(p);
	p = float2(p.x * 1.63 - p.y * 1.22, p.x * 1.22 + p.y * 1.63) + float2(11.3, 23.9); v += 0.125 * ValueNoise2D(p);
	return v / 0.875;
}
float Ign(float2 px) { return frac(52.9829189 * frac(dot(px, float2(0.06711056, 0.00583715)))); }

float3 EvalSkyColorMs(float3 viewDir, float3 origSkyLin, bool fullSky) {
	float elev = saturate(viewDir.z);
	float3 sky = origSkyLin;
	if (fullSky) {
		float3 gradSky = lerp(skyUpper.rgb, skyLower.rgb, pow(1.0 - elev, 2.25));
		float horizGlow = pow(1.0 - elev, 5.2) * (1.0 - fxFlags.w * 0.72) * (1.0 - saturate(weatherParams.x * 0.85));
		gradSky += lerp(skyLower.rgb, sunColor.rgb, 0.28) * (horizGlow * 0.22);
		sky = lerp(origSkyLin, gradSky, (revZTime.w > 0.5) ? 0.96 : 0.62);
	}
	float cityGlow = skyLower.w * skylightCol.w;
	if (cityGlow > 0.005) {
		float glowBand = pow(1.0 - elev, 5.0) * smoothstep(-0.08, 0.04, viewDir.z);
		sky += float3(1.0, 0.62, 0.34) * (cityGlow * glowBand * 0.36);
	}
	if (!fullSky) return SoftShoulder(sky);
	float starsVis = skyUpper.w * smoothstep(0.06, 0.38, viewDir.z) * (1.0 - saturate(weatherParams.x * 1.4));
	if (starsVis > 0.01) {
		float2 starGrid = viewDir.xy / (viewDir.z + 0.35) * 140.0;
		float2 cell = floor(starGrid), jitOff = (float2(Hash21(cell + 13.7), Hash21(cell + 41.3)) - 0.5) * 0.65;
		float2 f = frac(starGrid) - 0.5 - jitOff;
		float rnd = Hash21(cell);
		if (rnd > 0.985) {
			float twinkle = 0.65 + 0.35 * sin(revZTime.x * (2.5 + rnd * 5.0) + rnd * 62.8);
			sky += float3(0.88, 0.93, 1.0) * (smoothstep(0.11, 0.01, length(f)) * twinkle * starsVis * 1.25);
		}
	}
	float vDotS = dot(viewDir, sunDirW.xyz);
	if (sunDirW.w < 0.5) {
		float sunAmt = max(sunColor.w, 0.20) * (1.0 - saturate(weatherParams.x * 0.85));
		float mie = pow(saturate(vDotS), 6.0) * 0.28 + pow(saturate(vDotS), 64.0) * 0.72 + smoothstep(0.99930, 0.99972, vDotS) * 3.6;
		sky += sunColor.rgb * (mie * sunAmt * smoothstep(-0.04, 0.08, viewDir.z));
	} else {
		float moon = pow(saturate(vDotS), 24.0) * 0.20 + smoothstep(0.99945, 0.99978, vDotS) * 2.1;
		sky += sunColor.rgb * (moon * (1.0 - saturate(weatherParams.x * 0.9)) * smoothstep(0.0, 0.08, viewDir.z));
	}
	if (viewDir.z > 0.03) {
		float cloudDens = saturate(cloudUpper.w);
		if (cloudDens > 0.04) {
			float2 domeUv = viewDir.xy / (viewDir.z + 0.16); float t = revZTime.x * 0.0045;
			float n1 = Fbm3(domeUv * 1.05 + float2(t * 0.6, t * 0.22));
			float n2Fade = smoothstep(0.06, 0.28, viewDir.z);
			float n2 = Fbm3(domeUv * 2.45 - float2(t * 1.0, -t * 0.42) + float2(7.3, 2.1));
			float shape = lerp(n1, n1 * 0.60 + n2 * 0.40, n2Fade);
			float cCov = smoothstep(0.51 - cloudDens * 0.26, 0.81 - cloudDens * 0.14, shape) * smoothstep(0.04, 0.22, viewDir.z) * saturate(cloudDens * 1.65);
			float2 sunDir2 = normalize(sunDirW.xy + float2(1e-4, 0.0));
			float nSun = Fbm3((domeUv + sunDir2 * 0.085) * 1.05 + float2(t * 0.6, t * 0.22));
			float selfLit = saturate(0.56 + (n1 - nSun) * 2.6 + n2 * 0.20 * n2Fade);
			float hg = pow(saturate(vDotS), 4.0) * 0.62 + 0.38;
			float3 cLit = lerp(cloudLower.rgb, cloudUpper.rgb * (1.22 + 0.42 * hg), selfLit);
			float silverGate = (1.0 - saturate(weatherParams.x * 0.85)) * (1.0 - fxFlags.w * 0.85);
			cLit += sunColor.rgb * (pow(saturate(vDotS), 14.0) * 0.46 * (1.0 - cCov * 0.42) * silverGate);
			cLit = lerp(cLit, skyLower.rgb, pow(1.0 - elev, 4.0) * 0.65);
			sky = lerp(sky, cLit, cCov * 0.96);
		}
	}
	if (weatherParams.y > 0.22 && weatherParams.x < 0.40 && sunDirW.w < 0.5 && sunDirW.z > 0.06 && sunDirW.z < 0.55) {
		float band = (dot(viewDir, -sunDirW.xyz) - 0.725) / 0.038;
		if (band > 0.0 && band < 1.0 && viewDir.z > 0.03) {
			float3 rb = saturate(float3(smoothstep(0.0, 0.35, band) * (1.0 - smoothstep(0.45, 0.75, band)), smoothstep(0.20, 0.50, band) * (1.0 - smoothstep(0.65, 0.90, band)), smoothstep(0.50, 0.80, band) * (1.0 - smoothstep(0.85, 1.0, band))));
			float fade = sin(band * kPi) * smoothstep(0.03, 0.18, viewDir.z) * weatherParams.y * (1.0 - weatherParams.x * 2.2);
			sky += rb * (fade * 0.22);
		}
	}
	return SoftShoulder(sky);
}

float3 EvalSkyFogTargetMs(float3 rayDir) {
	float elev = saturate(rayDir.z);
	float3 skyTarget = lerp(skyUpper.rgb, skyLower.rgb, pow(1.0 - elev, 2.25));
	float horizGlow = pow(1.0 - elev, 5.2) * (1.0 - fxFlags.w * 0.72) * (1.0 - saturate(weatherParams.x * 0.85));
	skyTarget += lerp(skyLower.rgb, sunColor.rgb, 0.28) * (horizGlow * 0.22);
	float cityGlow = skyLower.w * skylightCol.w;
	if (cityGlow > 0.005) skyTarget += float3(1.0, 0.62, 0.34) * (cityGlow * pow(1.0 - elev, 5.0) * smoothstep(-0.08, 0.04, rayDir.z) * 0.36);
	float vDotS = saturate(dot(rayDir, sunDirW.xyz));
	if (sunDirW.w < 0.5) skyTarget += sunColor.rgb * ((pow(vDotS, 6.0) * 0.28 + pow(vDotS, 32.0) * 0.35) * max(sunColor.w, 0.20) * (1.0 - saturate(weatherParams.x * 0.85)) * smoothstep(-0.04, 0.08, rayDir.z));
	else skyTarget += sunColor.rgb * (pow(vDotS, 24.0) * 0.16 * (1.0 - saturate(weatherParams.x * 0.9)) * smoothstep(0.0, 0.08, rayDir.z));
	return SoftShoulder(skyTarget);
}

float3 EvalSunLightShaftsMs(float2 uv, int2 pix, float underW) {
	float dryMask = 1.0 - saturate(underW * 2.0), dirFade = smoothstep(0.12, 0.48, sunPosScreen.w);
	if (weatherParams.z <= 0.01 || sunPosScreen.z < 0.5 || dirFade <= 0.001 || camPosW.w > 0.5 || fxFlags.x > 0.5 || camPosW.z > 950.0 || fxFlags.w > 0.75 || dryMask <= 0.01)
		return float3(0.0, 0.0, 0.0);
	float2 toSun = sunPosScreen.xy - uv;
	float sunScreenDist = length(toSun);
	if (sunScreenDist >= 0.92) return float3(0.0, 0.0, 0.0);
	float jitter = Ign(float2(pix) + float2(3.7, 9.1) * revZTime.y);
	float shaft = 0.0; float2 stepUv = toSun * (0.42 / 12.0);
	int2 maxP = int2(sizeInv.xy) - 1;
	[loop]
	for (int s = 1; s <= 12; ++s) {
		float2 suv = uv + stepUv * ((float)s - 0.5 + (jitter - 0.5) * 0.50);
		float inBounds = (all(suv >= 0.0) && all(suv <= 1.0)) ? 1.0 : 0.35;
		int2 spx = clamp(int2(floor(suv * sizeInv.xy)), int2(0, 0), maxP);
		float revZ = gDepthMs.Load(spx, 0).r;
		shaft += (1.0 - smoothstep(1e-5, 6e-4, revZ)) * (1.0 - (float)s / 13.5) * inBounds;
	}
	shaft *= (1.0 / 12.0);
	float dayF = 1.0 - smoothstep(0.35, 0.75, fxFlags.w);
	float lowSunBoost = lerp(1.20, 0.45, saturate(sunDirW.z * 1.8));
	float radialFade = pow(1.0 - saturate(sunScreenDist / 0.92), 2.0);
	return SoftShoulder(sunColor.rgb * (shaft * radialFade * lowSunBoost * weatherParams.z * dirFade * dayF * dryMask * (1.0 - saturate(weatherParams.x * 0.85)) * 0.24));
}

float4 PsSkyFxMs(VsOut inp, uint sampIdx : SV_SampleIndex) : SV_Target {
	int2 maxP = int2(sizeInv.xy) - 1;
	int2 pix  = clamp(int2(floor(inp.pos.xy)), int2(0, 0), maxP);
	float3 rawSrgb = gColorMs.Load(pix, sampIdx).rgb;
	float  revZ    = gDepthMs.Load(pix, sampIdx).r;
	bool isSky = (revZ <= 1e-5) || (RevZToViewZ(revZ) >= projZInfo.y * 0.995);
	float underW = fxFlags.y;
	bool isIndoor = (camPosW.w > 0.5);

	float3 colorLin = SrgbToLinear(rawSrgb);
	if (isSky) {
		float3 rayDir = normalize(ReconstructRelWorld(inp.uv, 1.0));
		float3 lit = (!isIndoor && (cloudLower.w > 0.5 || skylightCol.w > 0.005)) ? EvalSkyColorMs(rayDir, colorLin, cloudLower.w > 0.5) : colorLin;
		lit += EvalSunLightShaftsMs(inp.uv, pix, underW);
		float3 outSrgb = LinearToSrgb(saturate(lit));
		return float4(saturate(outSrgb + (Ign(float2(pix)) + Ign(float2(pix) + float2(17.0, 31.0)) - 1.0) * (0.65 / 255.0)), 1.0);
	}

	float viewZ = RevZToViewZ(revZ);
	float3 relPosW = ReconstructRelWorld(inp.uv, viewZ);
	[branch]
	if (fxFlags.z > 0.01) {
		float distW0 = length(relPosW);
		if (distW0 > 24.0) {
			float hazeAmt = fxFlags.z * smoothstep(24.0, 90.0, distW0);
			float wave = sin(inp.uv.y * 140.0 - revZTime.x * 6.5 + inp.uv.x * 24.0);
			int2 hPx = clamp(int2(floor((inp.uv + float2(wave * 0.00075 * hazeAmt, 0.0)) * sizeInv.xy)), int2(0, 0), maxP);
			float hRevZ = gDepthMs.Load(hPx, sampIdx).r;
			if (hRevZ > 1e-5 && abs(RevZToViewZ(hRevZ) - viewZ) < max(viewZ * 0.12, 2.5)) {
				colorLin = SrgbToLinear(gColorMs.Load(hPx, sampIdx).rgb);
			}
		}
	}

	float3 posW = camPosW.xyz + relPosW;
	float distW = length(relPosW);
	float3 rayDir = relPosW / max(distW, 1e-4);
	float3 lit = colorLin;

	[branch]
	if (skylightCol.w > 0.005 && !isIndoor && underW < 0.5) {
		float3 n = cross(ddy(relPosW), ddx(relPosW)); float nl = dot(n, n);
		float3 N = (nl < 1e-10) ? normalize(-relPosW) : (n * rsqrt(nl));
		if (dot(N, -relPosW) < 0.0) N = -N;
		float atm = skylightCol.w * (1.0 - saturate(weatherParams.x * 0.85));
		float nightHemi = lerp(1.0, 0.30, fxFlags.w);
		float3 hemiSky = saturate(skylightCol.rgb * 0.95 + float3(0.03, 0.05, 0.08) * nightHemi);
		float3 hemiGnd = saturate(uplightCol.rgb * 0.45 + float3(0.03, 0.028, 0.025) * nightHemi);
		float3 hemiTint = lerp(hemiGnd, hemiSky, saturate(N.z * 0.5 + 0.5));
		lit += colorLin * hemiTint * (0.11 * atm * nightHemi * (1.0 - smoothstep(140.0, 320.0, distW)));
	}

	if (fogColor.w > 0.001 && !isIndoor && camPosW.z <= 950.0 && underW < 0.99) {
		float farZ = max(projZInfo.y, 120.0), dFog = max(distW - max(fogParams.z, 0.0), 0.0), aerialFog = 0.0;
		if (dFog > 0.0) {
			float dens = fogParams.x * fogColor.w, kFall = max(fogParams.y, 0.02) * 0.0085;
			float z0 = max(camPosW.z, 0.0), expArg = clamp((posW.z - camPosW.z) * kFall, -6.0, 6.0);
			float hInt = (abs(expArg) > 1e-4) ? ((1.0 - exp(-expArg)) / expArg) : 1.0;
			aerialFog = 1.0 - exp(-max(dens * dFog * exp(-z0 * kFall) * hInt, 0.0));
			if (uplightCol.w > 0.02) aerialFog += Fbm3(posW.xy * 0.018 + float2(revZTime.x * 0.08, revZTime.x * 0.03)) * uplightCol.w * saturate(dFog / 90.0) * 0.14;
			aerialFog = min(aerialFog, fogParams.w);
		}
		float farStart = max(farZ * 0.56, fogParams.z), farEnd = max(farZ * 0.985, farStart + 40.0);
		float farT = saturate((viewZ - farStart) / max(farEnd - farStart, 1.0));
		float farDissolve = farT * farT * farT * (farT * (farT * 6.0 - 15.0) + 10.0) * saturate(fogColor.w * 2.5);
		float fogAmt = (1.0 - (1.0 - aerialFog) * (1.0 - farDissolve)) * (1.0 - underW);
		if (fogAmt > 1e-4) {
			float3 skyTarget = EvalSkyFogTargetMs(rayDir);
			float3 fCol = lerp(lerp(fogColor.rgb, skyTarget, 0.50), skyTarget, saturate(farDissolve * 1.35));
			float litLuma = Luma(lit);
			lit = lerp(lerp(lit, float3(litLuma, litLuma, litLuma), saturate(fogAmt * 0.28)), fCol, fogAmt);
		}
	}

	[branch]
	if (weatherParams.w > 0.02) {
		float dustN = Fbm3(posW.xy * 0.035 + float2(revZTime.x * 0.45, revZTime.x * 0.12));
		float dustF = saturate((1.0 - exp(-distW * 0.018)) * weatherParams.w * (0.65 + 0.35 * dustN)) * (1.0 - underW);
		float3 sandCol = float3(0.58, 0.41, 0.24) * (0.45 + 0.55 * saturate(sunDirW.z * 2.0 + 0.25));
		lit = lerp(lit, sandCol, dustF * 0.72);
	}

	lit += EvalSunLightShaftsMs(inp.uv, pix, underW);
	float3 outSrgb = LinearToSrgb(saturate(lit));
	return float4(saturate(outSrgb + (Ign(float2(pix)) + Ign(float2(pix) + float2(17.0, 31.0)) - 1.0) * (0.65 / 255.0)), 1.0);
}
)HLSL";
#else
static const char kSkyFxHlsl[] = "";
static const char kSkyFxMsHlsl[] = "";
#endif

void MulMat4Row(const D3DMATRIX &a, const D3DMATRIX &b, float out[16])
{
	const float *pa = &a._11;
	const float *pb = &b._11;
	for (int r = 0; r < 4; ++r) {
		for (int c = 0; c < 4; ++c) {
			double s = 0.0;
			for (int k = 0; k < 4; ++k)
				s += static_cast<double>(pa[r * 4 + k]) * static_cast<double>(pb[k * 4 + c]);
			out[r * 4 + c] = static_cast<float>(s);
		}
	}
}

void FillSkyFxCb(SkyFxCb &cb,
                 const D3DMATRIX &view,
                 const D3DMATRIX &proj,
                 float projScale,
                 const SkyFxEnvState &env,
                 float fogEnd,
                 uint32_t rtW,
                 uint32_t rtH,
                 float timeSec,
                 uint32_t frameIdx)
{
	memset(&cb, 0, sizeof(cb));

	float camPos[3]{};
	mc::input::ExtractViewCamPos(view, camPos);

	const float effScale = (fabsf(projScale - 1.0f) > 1e-4f) ? projScale : 1.0f;
	D3DMATRIX projAdj = proj;
	projAdj._11 *= effScale;
	projAdj._22 *= effScale;

	const float p11 = (fabsf(projAdj._11) > 1e-4f) ? projAdj._11 : 1.0f;
	const float p22 = (fabsf(projAdj._22) > 1e-4f) ? projAdj._22 : 1.0f;
	const float p34 = (fabsf(projAdj._34) > 1e-4f) ? projAdj._34 : 1.0f;
	const float revA = static_cast<float>(-static_cast<double>(projAdj._43));
	const float revB = static_cast<float>(static_cast<double>(projAdj._33) - 1.0);
	float farZ = (revB > 1e-6f) ? (revA / revB) : 1200.0f;
	if (!isfinite(farZ) || farZ < 120.0f) farZ = 1200.0f;
	if (farZ > 5000.0f) farZ = 5000.0f;

	cb.sizeInv[0]   = static_cast<float>(rtW);
	cb.sizeInv[1]   = static_cast<float>(rtH);
	cb.sizeInv[2]   = 1.0f / static_cast<float>(rtW);
	cb.sizeInv[3]   = 1.0f / static_cast<float>(rtH);
	cb.invProjXY[0] = 1.0f / p11;
	cb.invProjXY[1] = 1.0f / p22;
	cb.invProjXY[2] = projAdj._31;
	cb.invProjXY[3] = projAdj._32;
	cb.projZInfo[0] = p34;
	cb.projZInfo[1] = farZ;
	cb.projZInfo[2] = revA;
	cb.projZInfo[3] = revB;
	cb.revZTime[0]  = timeSec;
	cb.revZTime[1]  = static_cast<float>(frameIdx & 255u) * 0.17f;
	cb.revZTime[2]  = fogEnd;
	cb.revZTime[3]  = g_cfg.classicLighting ? 1.0f : 0.0f;

	cb.camPosW[0] = camPos[0];
	cb.camPosW[1] = camPos[1];
	cb.camPosW[2] = camPos[2];
	cb.camPosW[3] = env.inInterior ? 1.0f : 0.0f;
	ComputeInvViewBasis(view, cb.camBasisX, cb.camBasisY, cb.camBasisZ);

	TrilogyHourSample samp{};
	SampleBlendedWeather(env.oldWeather, env.newWeather, env.weatherInterp, env.clockHours, samp);

	const float nightClock = (env.clockHours < 12.0f)
	                       ? (1.0f - SmoothStepF(4.4f, 5.9f, env.clockHours))
	                       : SmoothStepF(20.2f, 21.6f, env.clockHours);
	const bool isNight = (nightClock >= 0.5f);
	const float handoffFade = SmoothStepF(0.06f, 0.34f, fabsf(nightClock - 0.5f) * 2.0f);

	float sunDir[3] = { env.sunDir[0], env.sunDir[1], env.sunDir[2] };
	if (isNight) {
		sunDir[0] = -0.35f; sunDir[1] = 0.55f; sunDir[2] = 0.76f;
	} else if (sunDir[2] < 0.16f) {
		sunDir[2] = 0.16f;
	}
	const float sLen = sqrtf(sunDir[0] * sunDir[0] + sunDir[1] * sunDir[1] + sunDir[2] * sunDir[2]);
	if (sLen > 1e-4f) { sunDir[0] /= sLen; sunDir[1] /= sLen; sunDir[2] /= sLen; }
	else { sunDir[0] = 0.3f; sunDir[1] = 0.5f; sunDir[2] = 0.8f; }

	// Camera forward in world space (row 2 of inv(V_3x3) when V_3x3 maps world -> view).
	float camFwd[3] = { cb.camBasisZ[0], cb.camBasisZ[1], cb.camBasisZ[2] };
	const float fLen = sqrtf(camFwd[0] * camFwd[0] + camFwd[1] * camFwd[1] + camFwd[2] * camFwd[2]);
	if (fLen > 1e-4f) { camFwd[0] /= fLen; camFwd[1] /= fLen; camFwd[2] /= fLen; }
	else { camFwd[0] = 0.0f; camFwd[1] = 1.0f; camFwd[2] = 0.0f; }

	const D3DMATRIX mViewRel = BuildCamRelViewDouble(view, camPos);
	const D3DMATRIX mProjRev = BuildRevZProjDouble(projAdj);
	float mVP[16]{};
	MulMat4Row(mViewRel, mProjRev, mVP);

	const float sunDotFwd = sunDir[0] * camFwd[0] + sunDir[1] * camFwd[1] + sunDir[2] * camFwd[2];
	float sunScreenU = 0.5f, sunScreenV = 0.5f, sunVis = 0.0f;
	if (sunDotFwd > 0.05f) {
		const float fx = sunDir[0] * 500.0f, fy = sunDir[1] * 500.0f, fz = sunDir[2] * 500.0f;
		const float cx = fx * mVP[0] + fy * mVP[4] + fz * mVP[8]  + mVP[12];
		const float cy = fx * mVP[1] + fy * mVP[5] + fz * mVP[9]  + mVP[13];
		const float cw = fx * mVP[3] + fy * mVP[7] + fz * mVP[11] + mVP[15];
		if (cw > 0.1f) {
			sunScreenU = (cx / cw) * 0.5f + 0.5f;
			sunScreenV = 0.5f - (cy / cw) * 0.5f;
			sunVis = 1.0f;
		}
	}

	auto isFogId  = [](int32_t w) -> float { return (w == 9 || w == 19) ? 1.0f : 0.0f; };
	auto isRainId = [](int32_t w) -> float { return (w == 8 || w == 16) ? 1.0f : 0.0f; };
	const float wT         = ClampF(env.weatherInterp, 0.0f, 1.0f);
	const float foggyBlend = LerpF(isFogId(env.oldWeather), isFogId(env.newWeather), wT);
	const float rainyBlend = LerpF(isRainId(env.oldWeather), isRainId(env.newWeather), wT);
	const float sandBlend  = LerpF(env.oldWeather == 19 ? 1.0f : 0.0f, env.newWeather == 19 ? 1.0f : 0.0f, wT);
	const float rainC      = ClampF(env.rain, 0.0f, 1.0f);
	const float rainStorm  = (std::max)(rainC, rainyBlend * 0.78f);
	const float effWet     = (std::max)(ClampF(env.wetRoads, 0.0f, 1.0f), rainC * 0.85f);

	float skyUp[3]    = { samp.skyUpper[0], samp.skyUpper[1], samp.skyUpper[2] };
	float skyLow[3]   = { samp.skyLower[0], samp.skyLower[1], samp.skyLower[2] };
	float fogCol[3]   = { samp.fogColor[0], samp.fogColor[1], samp.fogColor[2] };
	float skylight[3] = { samp.skylight[0], samp.skylight[1], samp.skylight[2] };
	if (skyLow[0] + skyLow[1] + skyLow[2] < 0.008f) {
		if (fogCol[0] + fogCol[1] + fogCol[2] > 0.012f) {
			skyLow[0] = fogCol[0]; skyLow[1] = fogCol[1]; skyLow[2] = fogCol[2];
		} else {
			skyLow[0] = skyUp[0] * 0.8f + 0.015f;
			skyLow[1] = skyUp[1] * 0.8f + 0.020f;
			skyLow[2] = skyUp[2] * 0.8f + 0.032f;
		}
	}
	SanitizeSkyColor(skyUp,    0.80f);
	SanitizeSkyColor(skyLow,   0.92f);
	SanitizeSkyColor(fogCol,   0.58f);
	SanitizeSkyColor(skylight, 0.52f);

	if (env.customWeather) {
		auto s2l = [](float c) -> float { return powf(ClampF(c, 0.0f, 1.0f), 2.2f); };
		for (int i = 0; i < 3; ++i) {
			const float lt = s2l(env.skyTop[i]);
			const float lb = s2l(env.skyBot[i]);
			skyUp[i]    = lt;
			skyLow[i]   = lb;
			fogCol[i]   = lb * 0.85f;
			skylight[i] = LerpF(skylight[i], LerpF(lt, lb, 0.5f) + 0.04f, 0.72f);
		}
	}

	if (rainStorm > 0.01f) {
		const float stormSkyUp[3]  = { LerpF(0.058f, 0.014f, nightClock), LerpF(0.070f, 0.018f, nightClock), LerpF(0.088f, 0.028f, nightClock) };
		const float stormSkyLow[3] = { LerpF(0.078f, 0.020f, nightClock), LerpF(0.092f, 0.025f, nightClock), LerpF(0.110f, 0.036f, nightClock) };
		const float stormFog[3]    = { LerpF(0.052f, 0.011f, nightClock), LerpF(0.062f, 0.015f, nightClock), LerpF(0.076f, 0.022f, nightClock) };
		const float stormLight[3]  = { LerpF(0.098f, 0.042f, nightClock), LerpF(0.135f, 0.054f, nightClock), LerpF(0.155f, 0.072f, nightClock) };
		const float rt = ClampF(rainStorm * 0.90f, 0.0f, 0.92f);
		for (int i = 0; i < 3; ++i) {
			skyUp[i]    = LerpF(skyUp[i],    stormSkyUp[i],  rt);
			skyLow[i]   = LerpF(skyLow[i],   stormSkyLow[i], rt);
			fogCol[i]   = LerpF(fogCol[i],   stormFog[i],    rt);
			skylight[i] = LerpF(skylight[i], stormLight[i],  rt);
		}
	}

	float sunC[3] = { samp.sunColor[0], samp.sunColor[1], samp.sunColor[2] };
	if ((samp.sunColor[3] > 0.02f || rainStorm < 0.25f) && (sunC[0] + sunC[1] + sunC[2] < 0.15f)) {
		sunC[0] = 1.0f; sunC[1] = 0.88f; sunC[2] = 0.72f;
	}
	const float stormSunFade = (1.0f - ClampF(rainStorm * 0.92f, 0.0f, 0.92f)) * handoffFade;
	sunC[0] = LerpF(sunC[0], 0.42f, nightClock) * stormSunFade;
	sunC[1] = LerpF(sunC[1], 0.52f, nightClock) * stormSunFade;
	sunC[2] = LerpF(sunC[2], 0.72f, nightClock) * stormSunFade;

	const float skyUpLuma   = skyUp[0] * 0.2126f + skyUp[1] * 0.7152f + skyUp[2] * 0.0722f;
	const float darkSkyMask = 1.0f - SmoothStepF(0.04f, 0.14f, skyUpLuma);
	const float starsAmt    = SmoothStepF(0.45f, 0.90f, nightClock) * darkSkyMask * (1.0f - rainStorm) * ClampF(samp.extras[3] * 0.75f + 0.25f, 0.0f, 1.0f);

	cb.sunDirW[0]      = sunDir[0];
	cb.sunDirW[1]      = sunDir[1];
	cb.sunDirW[2]      = sunDir[2];
	cb.sunDirW[3]      = isNight ? 1.0f : 0.0f;
	cb.sunPosScreen[0] = sunScreenU;
	cb.sunPosScreen[1] = sunScreenV;
	cb.sunPosScreen[2] = sunVis;
	cb.sunPosScreen[3] = ClampF(sunDotFwd, 0.0f, 1.0f);
	cb.sunColor[0]     = sunC[0];
	cb.sunColor[1]     = sunC[1];
	cb.sunColor[2]     = sunC[2];
	cb.sunColor[3]     = ClampF(samp.extras[0] * 0.45f, 0.25f, 1.5f) * stormSunFade;

	cb.skyUpper[0]     = skyUp[0];
	cb.skyUpper[1]     = skyUp[1];
	cb.skyUpper[2]     = skyUp[2];
	cb.skyUpper[3]     = starsAmt;
	cb.skyLower[0]     = skyLow[0];
	cb.skyLower[1]     = skyLow[1];
	cb.skyLower[2]     = skyLow[2];
	cb.skyLower[3]     = nightClock * ClampF(samp.extras[1], 0.0f, 1.2f);
	cb.skylightCol[0]  = skylight[0];
	cb.skylightCol[1]  = skylight[1];
	cb.skylightCol[2]  = skylight[2];
	cb.skylightCol[3]  = static_cast<float>(g_cfg.atmosphere) * 0.01f;
	cb.uplightCol[0]   = samp.uplight[0];
	cb.uplightCol[1]   = samp.uplight[1];
	cb.uplightCol[2]   = samp.uplight[2];
	cb.uplightCol[3]   = ClampF(samp.extras[2] + foggyBlend * 0.35f, 0.0f, 1.0f);

	const float fogDens  = LerpF(0.00080f + rainC * 0.00035f, 0.0028f, foggyBlend);
	const float fogStart = LerpF(LerpF(95.0f, 85.0f, rainC), 38.0f, foggyBlend);
	const float fogMaxOp = LerpF(0.28f + rainC * 0.06f, 0.56f, foggyBlend);
	cb.fogColor[0]     = (fogCol[0] > 0.01f) ? fogCol[0] : skyLow[0];
	cb.fogColor[1]     = (fogCol[1] > 0.01f) ? fogCol[1] : skyLow[1];
	cb.fogColor[2]     = (fogCol[2] > 0.01f) ? fogCol[2] : skyLow[2];
	cb.fogColor[3]     = static_cast<float>(g_cfg.heightFog) * 0.01f;
	cb.fogParams[0]    = fogDens;
	cb.fogParams[1]    = 0.55f;
	cb.fogParams[2]    = fogStart;
	cb.fogParams[3]    = fogMaxOp;

	const float dayCloudUp[3]   = { LerpF(0.84f, samp.cloudUpper[0] * 1.35f, 0.35f), LerpF(0.82f, samp.cloudUpper[1] * 1.35f, 0.35f), LerpF(0.78f, samp.cloudUpper[2] * 1.35f, 0.35f) };
	const float nightCloudUp[3] = { samp.cloudUpper[0] > 0.02f ? samp.cloudUpper[0] : 0.09f, samp.cloudUpper[1] > 0.02f ? samp.cloudUpper[1] : 0.11f, samp.cloudUpper[2] > 0.02f ? samp.cloudUpper[2] : 0.15f };
	float cUp[3]  = { LerpF(dayCloudUp[0], nightCloudUp[0], nightClock), LerpF(dayCloudUp[1], nightCloudUp[1], nightClock), LerpF(dayCloudUp[2], nightCloudUp[2], nightClock) };
	float cLow[3] = { LerpF(LerpF(0.28f, samp.cloudLower[0] * 1.45f, 0.35f), 0.035f, nightClock),
	                  LerpF(LerpF(0.30f, samp.cloudLower[1] * 1.45f, 0.35f), 0.042f, nightClock),
	                  LerpF(LerpF(0.36f, samp.cloudLower[2] * 1.45f, 0.35f), 0.058f, nightClock) };
	if (rainStorm > 0.01f) {
		const float scUp[3]  = { LerpF(0.22f, 0.055f, nightClock), LerpF(0.25f, 0.062f, nightClock), LerpF(0.29f, 0.078f, nightClock) };
		const float scLow[3] = { LerpF(0.08f, 0.022f, nightClock), LerpF(0.095f, 0.026f, nightClock), LerpF(0.115f, 0.036f, nightClock) };
		for (int i = 0; i < 3; ++i) {
			cUp[i]  = LerpF(cUp[i],  scUp[i],  rainStorm * 0.90f);
			cLow[i] = LerpF(cLow[i], scLow[i], rainStorm * 0.90f);
		}
	}
	const float curveCloud = ClampF(samp.cloudParams[0] * 0.45f + samp.cloudParams[1] * 0.35f, 0.0f, 0.90f);
	cb.cloudUpper[0]   = cUp[0];
	cb.cloudUpper[1]   = cUp[1];
	cb.cloudUpper[2]   = cUp[2];
	cb.cloudUpper[3]   = ClampF((curveCloud > 0.05f ? curveCloud : 0.32f) + rainStorm * 0.50f, 0.18f, 0.94f);
	cb.cloudLower[0]   = cLow[0];
	cb.cloudLower[1]   = cLow[1];
	cb.cloudLower[2]   = cLow[2];
	cb.cloudLower[3]   = g_cfg.skyClouds ? 1.0f : 0.0f;

	const float underW = ClampF(env.underWater, 0.0f, 1.0f);
	float stormAmt = 0.0f;
	float desertHaze = 0.0f;
	if (g_cfg.weatherFx && !env.inInterior && underW < 0.5f) {
		const float qdx = camPos[0] - 590.3f, qdy = camPos[1] + 870.3f, qdz = camPos[2] + 44.3f;
		const float qDist = sqrtf(qdx * qdx + qdy * qdy + qdz * qdz);
		stormAmt = (std::max)(sandBlend * 0.85f, (1.0f - SmoothStepF(140.0f, 250.0f, qDist)) * 0.65f);
		if (nightClock < 0.45f && rainC < 0.15f) {
			const float dMask = SmoothStepF(-500.0f, -150.0f, camPos[0]) * SmoothStepF(450.0f, 750.0f, camPos[1]);
			desertHaze = dMask * (1.0f - rainC * 5.0f);
		}
	}
	cb.weatherParams[0] = rainC;
	cb.weatherParams[1] = effWet;
	cb.weatherParams[2] = static_cast<float>(g_cfg.lightShafts) * 0.01f;
	cb.weatherParams[3] = stormAmt;
	cb.fxFlags[0]       = env.sheltered ? 1.0f : 0.0f;
	cb.fxFlags[1]       = underW;
	cb.fxFlags[2]       = desertHaze;
	cb.fxFlags[3]       = nightClock;
}

} // namespace

SkyFxEnvState CaptureGtaSkyEnv(const float camPos[3], bool menuActive)
{
	SkyFxEnvState out{};
	out.frontEndMenu = menuActive;
	if (!IsGta10US())
		return out;

	auto safeF01 = [](float v) -> float {
		return (isfinite(v) && v > -1e20f && v < 1e20f) ? ClampF(v, 0.0f, 1.0f) : 0.0f;
	};

	const int32_t area       = *reinterpret_cast<const int32_t *>(gta::kCurrArea);
	const void *playerInVeh  = *reinterpret_cast<void *const *>(gta::kPlayerVehiclePtr);
	const float camZ         = camPos ? camPos[2] : 0.0f;
	out.inInterior           = (area != 0) || (!playerInVeh && camZ > 600.0f);
	out.sheltered            = out.inInterior || (((*reinterpret_cast<const uint8_t *>(gta::kCullZonesCurrentFlags)) >> 3) & 1u) != 0u;

	const uint8_t hr         = *reinterpret_cast<const uint8_t *>(gta::kClockHours);
	const uint8_t mn         = *reinterpret_cast<const uint8_t *>(gta::kClockMinutes);
	out.clockHours           = static_cast<float>(hr % 24u) + static_cast<float>(mn % 60u) / 60.0f;

	const int32_t oldW       = static_cast<int32_t>(*reinterpret_cast<const int16_t *>(gta::kWeatherOld));
	const int32_t newW       = static_cast<int32_t>(*reinterpret_cast<const int16_t *>(gta::kWeatherNew));
	out.customWeather        = (oldW < 0 || oldW >= 23);
	out.oldWeather           = (oldW >= 0 && oldW < 23) ? oldW : 15;
	out.newWeather           = (newW >= 0 && newW < 23) ? newW : out.oldWeather;
	out.weatherInterp        = safeF01(*reinterpret_cast<const float *>(gta::kWeatherInterp));

	const uint16_t *st       = reinterpret_cast<const uint16_t *>(gta::kTimeCycleSkyTop);
	const uint16_t *sb       = reinterpret_cast<const uint16_t *>(gta::kTimeCycleSkyBot);
	for (int i = 0; i < 3; ++i) {
		out.skyTop[i] = safeF01(static_cast<float>(st[i]) / 255.0f);
		out.skyBot[i] = safeF01(static_cast<float>(sb[i]) / 255.0f);
	}
	out.rain       = safeF01(*reinterpret_cast<const float *>(gta::kWeatherRain));
	out.wetRoads   = safeF01(*reinterpret_cast<const float *>(gta::kWeatherWetRoads));
	out.underWater = safeF01(*reinterpret_cast<const float *>(gta::kWeatherUnderWater));

	const int32_t sunIdx = *reinterpret_cast<const int32_t *>(gta::kTimeCycleSunIdx);
	if (sunIdx >= 0 && sunIdx < 16) {
		const float *sv = reinterpret_cast<const float *>(gta::kTimeCycleSunVecs + static_cast<uintptr_t>(sunIdx) * 12u);
		if (isfinite(sv[0]) && isfinite(sv[1]) && isfinite(sv[2])) {
			const float l2 = sv[0] * sv[0] + sv[1] * sv[1] + sv[2] * sv[2];
			if (l2 > 0.01f && l2 < 100.0f) {
				const float inv = 1.0f / sqrtf(l2);
				out.sunDir[0] = sv[0] * inv;
				out.sunDir[1] = sv[1] * inv;
				out.sunDir[2] = sv[2] * inv;
			}
		}
	}

	const float fStart = *reinterpret_cast<const float *>(gta::kTimeCycleFogStart);
	if (isfinite(fStart) && fStart > 0.0f && fStart < 5000.0f)
		out.fogStart = fStart;
	out.valid = true;
	return out;
}

bool SkyFxPass::Init(ID3D11Device *dev)
{
	m_dev = dev;
	LARGE_INTEGER q{}, f{};
	QueryPerformanceCounter(&q);
	QueryPerformanceFrequency(&f);
	m_startQpc = static_cast<uint64_t>(q.QuadPart);
	m_qpcFreq  = static_cast<uint64_t>(f.QuadPart ? f.QuadPart : 1);
	return dev != nullptr;
}

void SkyFxPass::ReleaseTargets()
{
	if (m_colorCopySrv) { m_colorCopySrv->Release(); m_colorCopySrv = nullptr; }
	if (m_colorCopyTex) { m_colorCopyTex->Release(); m_colorCopyTex = nullptr; }
	m_copyW = 0u; m_copyH = 0u; m_copyFmt = DXGI_FORMAT_UNKNOWN; m_copySamples = 0u;
	m_clRtW = 0u; m_clRtH = 0u;
}

void SkyFxPass::Shutdown()
{
	ReleaseTargets();
	auto rel = [](auto *&p) { if (p) { p->Release(); p = nullptr; } };
	rel(m_rsNoCull); rel(m_dsOff); rel(m_blendOff);
	rel(m_smpLinear); rel(m_smpPoint); rel(m_cbSkyFx);
	rel(m_psSkyFxMs); rel(m_psSkyFx); rel(m_vsSkyFx);
	m_shadersOk = false;
	m_shaderErr = false;
	m_dev = nullptr;
}

bool SkyFxPass::EnsureShaders()
{
	if (m_shadersOk) return true;
	if (m_shaderErr || !m_dev) return false;

	std::vector<uint8_t> vsB, psB;
	if (CompileHlsl(kSkyFxHlsl, sizeof(kSkyFxHlsl) - 1u, "VsSkyFx", "vs_4_0", vsB, false) &&
	    CompileHlsl(kSkyFxHlsl, sizeof(kSkyFxHlsl) - 1u, "PsSkyFx", "ps_4_0", psB, false)) {
		ShaderCacheFlush();
		m_dev->CreateVertexShader(vsB.data(), vsB.size(), nullptr, &m_vsSkyFx);
		m_dev->CreatePixelShader(psB.data(),  psB.size(),  nullptr, &m_psSkyFx);
		if (m_dev->GetFeatureLevel() >= D3D_FEATURE_LEVEL_10_1) {
			std::vector<uint8_t> psMsB;
			if (CompileHlsl(kSkyFxMsHlsl, sizeof(kSkyFxMsHlsl) - 1u, "PsSkyFxMs", "ps_4_1", psMsB, false)) {
				ShaderCacheFlush();
				m_dev->CreatePixelShader(psMsB.data(), psMsB.size(), nullptr, &m_psSkyFxMs);
			}
		}
	}

	D3D11_BUFFER_DESC cbd{};
	cbd.ByteWidth      = sizeof(SkyFxCb);
	cbd.Usage          = D3D11_USAGE_DYNAMIC;
	cbd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
	cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	m_dev->CreateBuffer(&cbd, nullptr, &m_cbSkyFx);

	D3D11_SAMPLER_DESC sd{};
	sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
	sd.MaxLOD = D3D11_FLOAT32_MAX;
	sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
	m_dev->CreateSamplerState(&sd, &m_smpPoint);
	sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
	m_dev->CreateSamplerState(&sd, &m_smpLinear);

	D3D11_BLEND_DESC bd{};
	bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	m_dev->CreateBlendState(&bd, &m_blendOff);

	D3D11_DEPTH_STENCIL_DESC dsd{};
	dsd.DepthEnable    = FALSE;
	dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
	m_dev->CreateDepthStencilState(&dsd, &m_dsOff);

	D3D11_RASTERIZER_DESC rd{};
	rd.FillMode = D3D11_FILL_SOLID;
	rd.CullMode = D3D11_CULL_NONE;
	m_dev->CreateRasterizerState(&rd, &m_rsNoCull);

	m_shadersOk = (m_vsSkyFx && m_psSkyFx && m_cbSkyFx && m_smpPoint && m_smpLinear && m_blendOff && m_dsOff && m_rsNoCull);
	if (!m_shadersOk) {
		m_shaderErr = true;
		LogError("SkyFxPass: initialization failed");
		return false;
	}
	LogInfo("SkyFxPass: native D3D11 Sky, Clouds, LightShafts, HeightFog & WeatherFX ready");
	return true;
}

bool SkyFxPass::EnsureColorCopy(const D3D11_TEXTURE2D_DESC &srcDesc)
{
	if (m_colorCopyTex && m_colorCopySrv && m_copyW == srcDesc.Width && m_copyH == srcDesc.Height &&
	    m_copyFmt == srcDesc.Format && m_copySamples == srcDesc.SampleDesc.Count) {
		return true;
	}
	ReleaseTargets();
	if (!m_dev || srcDesc.Width < 64u || srcDesc.Height < 64u)
		return false;

	D3D11_TEXTURE2D_DESC td{};
	td.Width      = srcDesc.Width;
	td.Height     = srcDesc.Height;
	td.MipLevels  = 1u;
	td.ArraySize  = 1u;
	td.Format     = srcDesc.Format;
	td.SampleDesc = srcDesc.SampleDesc;
	td.Usage      = D3D11_USAGE_DEFAULT;
	td.BindFlags  = D3D11_BIND_SHADER_RESOURCE;
	if (FAILED(m_dev->CreateTexture2D(&td, nullptr, &m_colorCopyTex)) || !m_colorCopyTex) {
		ReleaseTargets();
		return false;
	}

	D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
	sd.Format = srcDesc.Format;
	if (srcDesc.SampleDesc.Count > 1u) {
		sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
	} else {
		sd.ViewDimension       = D3D11_SRV_DIMENSION_TEXTURE2D;
		sd.Texture2D.MipLevels = 1u;
	}
	if (FAILED(m_dev->CreateShaderResourceView(m_colorCopyTex, &sd, &m_colorCopySrv)) || !m_colorCopySrv) {
		ReleaseTargets();
		return false;
	}
	m_copyW       = srcDesc.Width;
	m_copyH       = srcDesc.Height;
	m_copyFmt     = srcDesc.Format;
	m_copySamples = srcDesc.SampleDesc.Count;
	return true;
}

void SkyFxPass::UpdateReplayClCbs(ID3D11DeviceContext *immCtx, const D3DMATRIX *liveViewOverride,
                                  float projScale, bool firstUpload, uint32_t *outMaps)
{
	(void)firstUpload;
	if (!immCtx || !m_shadersOk || !m_cbSkyFx || m_clRtW < 128u || m_clRtH < 128u || !IsSkyFxActive(g_cfg))
		return;
	const D3DMATRIX &useView = liveViewOverride ? *liveViewOverride : m_clView;
	const float p11 = m_clProj._11 * ((fabsf(projScale - 1.0f) > 1e-4f) ? projScale : 1.0f);
	const float p22 = m_clProj._22 * ((fabsf(projScale - 1.0f) > 1e-4f) ? projScale : 1.0f);
	if (fabsf(p11) < 0.1f || fabsf(p22) < 0.1f || fabsf(m_clProj._43) < 1e-4f)
		return;

	LARGE_INTEGER q{};
	QueryPerformanceCounter(&q);
	const float timeSec = m_qpcFreq ? static_cast<float>(static_cast<double>(q.QuadPart - m_startQpc) / static_cast<double>(m_qpcFreq)) : 0.0f;
	++m_frameIdx;

	D3D11_MAPPED_SUBRESOURCE ms{};
	if (SUCCEEDED(immCtx->Map(m_cbSkyFx, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
		if (ms.pData) {
			SkyFxCb cb{};
			FillSkyFxCb(cb, useView, m_clProj, projScale, m_clEnv, m_clFogEnd, m_clRtW, m_clRtH, timeSec, m_frameIdx);
			memcpy(ms.pData, &cb, sizeof(cb));
		}
		immCtx->Unmap(m_cbSkyFx, 0);
		if (outMaps) ++(*outMaps);
	}
}

void SkyFxPass::Apply(ID3D11DeviceContext *ctx, ID3D11Resource *colorRes, ID3D11RenderTargetView *colorRtv,
                      ID3D11DepthStencilView *curDsv, ID3D11ShaderResourceView *depthSrv,
                      const D3DVIEWPORT9 &vp, uint32_t rtW, uint32_t rtH,
                      const D3DMATRIX &view, const D3DMATRIX &proj, float projScale,
                      const SkyFxEnvState &env, float fogEnd,
                      bool recordingCl, bool *outClUsed, bool *outClAbort)
{
	if (!ctx || !colorRes || !colorRtv || !depthSrv || env.frontEndMenu || !IsSkyFxActive(g_cfg) || rtW < 128u || rtH < 128u)
		return;
	if (vp.X != 0u || vp.Y != 0u || vp.Width != rtW || vp.Height != rtH ||
	    fabsf(vp.MinZ) > 1e-4f || fabsf(vp.MaxZ - 1.0f) > 1e-4f)
		return;
	const float p11 = proj._11 * ((fabsf(projScale - 1.0f) > 1e-4f) ? projScale : 1.0f);
	const float p22 = proj._22 * ((fabsf(projScale - 1.0f) > 1e-4f) ? projScale : 1.0f);
	if (fabsf(p11) < 0.1f || fabsf(p22) < 0.1f || fabsf(proj._43) < 1e-4f)
		return;

	ID3D11Texture2D *colorTex = nullptr;
	if (FAILED(colorRes->QueryInterface(IID_PPV_ARGS(&colorTex))) || !colorTex)
		return;
	D3D11_TEXTURE2D_DESC cDesc{};
	colorTex->GetDesc(&cDesc);
	colorTex->Release();
	if (cDesc.Width != rtW || cDesc.Height != rtH)
		return;

	D3D11_SHADER_RESOURCE_VIEW_DESC dSrvDesc{};
	depthSrv->GetDesc(&dSrvDesc);
	const bool depthMsaa = (dSrvDesc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DMS);
	const bool colorMsaa = (cDesc.SampleDesc.Count > 1u);
	if (depthMsaa != colorMsaa)
		return;
	const bool isMsaa = colorMsaa;

	if (recordingCl) {
		if (!m_shadersOk || (isMsaa && !m_psSkyFxMs) || !m_colorCopyTex || !m_colorCopySrv ||
		    m_copyW != cDesc.Width || m_copyH != cDesc.Height || m_copyFmt != cDesc.Format || m_copySamples != cDesc.SampleDesc.Count) {
			if (outClAbort) *outClAbort = true;
			return;
		}
		m_clView   = view;
		m_clProj   = proj;
		m_clEnv    = env;
		m_clRtW    = rtW;
		m_clRtH    = rtH;
		m_clFogEnd = fogEnd;
		m_clIsMsaa = isMsaa;
		if (outClUsed) *outClUsed = true;
	} else {
		if (!EnsureShaders())
			return;
		if (isMsaa && !m_psSkyFxMs)
			return;
		if (!EnsureColorCopy(cDesc))
			return;
	}

	if (!recordingCl) {
		LARGE_INTEGER q{};
		QueryPerformanceCounter(&q);
		const float timeSec = m_qpcFreq ? static_cast<float>(static_cast<double>(q.QuadPart - m_startQpc) / static_cast<double>(m_qpcFreq)) : 0.0f;
		++m_frameIdx;
		D3D11_MAPPED_SUBRESOURCE ms{};
		if (SUCCEEDED(ctx->Map(m_cbSkyFx, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
			if (ms.pData) {
				SkyFxCb cb{};
				FillSkyFxCb(cb, view, proj, projScale, env, fogEnd, rtW, rtH, timeSec, m_frameIdx);
				memcpy(ms.pData, &cb, sizeof(cb));
			}
			ctx->Unmap(m_cbSkyFx, 0);
		}
	}

	const float bf[4] = { 0, 0, 0, 0 };
	ID3D11ShaderResourceView *nullSrvs[2] = { nullptr, nullptr };
	ID3D11SamplerState *smps[2] = { m_smpPoint, m_smpLinear };
	ID3D11ShaderResourceView *srvs[2] = { m_colorCopySrv, depthSrv };

	ctx->CopyResource(m_colorCopyTex, colorRes);

	D3D11_VIEWPORT vpFull{ 0.0f, 0.0f, static_cast<float>(rtW), static_cast<float>(rtH), 0.0f, 1.0f };
	ctx->IASetInputLayout(nullptr);
	ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ctx->RSSetViewports(1, &vpFull);
	ctx->OMSetRenderTargets(1, &colorRtv, nullptr);
	ctx->OMSetDepthStencilState(m_dsOff, 0);
	ctx->RSSetState(m_rsNoCull);
	ctx->OMSetBlendState(m_blendOff, bf, 0xFFFFFFFFu);
	ctx->VSSetShader(m_vsSkyFx, nullptr, 0);
	ctx->PSSetShader(isMsaa ? m_psSkyFxMs : m_psSkyFx, nullptr, 0);
	ctx->PSSetConstantBuffers(0, 1, &m_cbSkyFx);
	ctx->PSSetSamplers(0, 2, smps);
	ctx->PSSetShaderResources(0, 2, srvs);
	ctx->Draw(3, 0);

	ctx->PSSetShaderResources(0, 2, nullSrvs);
	ctx->OMSetRenderTargets(1, &colorRtv, curDsv);
	D3D11_VIEWPORT rvp{
		static_cast<float>(vp.X), static_cast<float>(vp.Y),
		static_cast<float>(vp.Width), static_cast<float>(vp.Height),
		1.0f - vp.MaxZ, 1.0f - vp.MinZ
	};
	ctx->RSSetViewports(1, &rvp);
}

} // namespace mc::gfx
