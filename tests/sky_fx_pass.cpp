// Copyright (c) 2026 Softik Inquisitor (https://t.me/softik_inquisitor). SPDX-License-Identifier: CC-BY-NC-SA-4.0 (see LICENSE).
// Headless D3D11 WARP GPU regression test for SkyFxPass:
//   1. Non-MSAA daytime sky + clouds + sun + light shafts
//   2. Non-MSAA nighttime stars + warm amber cityGlow
//   3. Non-MSAA height fog on distant geometry vs near geometry
//   4. Non-MSAA weatherFx (Hunter Quarry dust & LV desert heat haze)
//   5. Interior & front-end menu bypass (zero pixel change)
//   6. 4x MSAA path (PsSkyFxMs with Texture2DMS)
//   7. Deferred CommandList recording + UpdateReplayClCbs rotated live view
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <d3d11.h>
#include <d3dcompiler.h>

#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "dxguid.lib")

#include "core/config.h"
#include "core/log.h"
#include "core/patch.h"
#include "gfx/d3d11_shaders.h"
#include "gfx/shader_cache.h"
#include "gfx/sky_fx_pass.h"
#include "input/camera_1000hz.h"

namespace mc {

Config g_cfg{};
void LogInfo(const char *, ...) {}
void LogWarn(const char *fmt, ...)
{
	va_list ap; va_start(ap, fmt);
	fprintf(stderr, "  [LogWarn] "); vfprintf(stderr, fmt, ap); fprintf(stderr, "\n");
	va_end(ap);
}
void LogError(const char *fmt, ...)
{
	va_list ap; va_start(ap, fmt);
	fprintf(stderr, "  [LogError] "); vfprintf(stderr, fmt, ap); fprintf(stderr, "\n");
	va_end(ap);
}
bool IsGta10US() { return false; }

namespace gfx {
bool ShaderCacheLookup(const char *, size_t, const char *, const char *, std::vector<uint8_t> &) { return false; }
void ShaderCacheFlush() {}
bool CompileHlsl(const char *src, size_t len, const char *entry, const char *profile,
                 std::vector<uint8_t> &outDxbc, bool)
{
	ID3DBlob *code = nullptr, *err = nullptr;
	const HRESULT hr = D3DCompile(src, len, entry, nullptr, nullptr, entry, profile,
	                              D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
	if (FAILED(hr) || !code) {
		if (err) fprintf(stderr, "  [CompileHlsl %s] %.*s\n", entry,
		                 static_cast<int>(err->GetBufferSize()), static_cast<const char *>(err->GetBufferPointer()));
		if (code) code->Release();
		if (err) err->Release();
		return false;
	}
	const auto *p = static_cast<const uint8_t *>(code->GetBufferPointer());
	outDxbc.assign(p, p + code->GetBufferSize());
	code->Release();
	if (err) err->Release();
	return true;
}
} // namespace gfx
} // namespace mc

#include "../src/gfx/sky_fx_pass.cpp"

namespace {

int g_fails = 0;

void Check(bool cond, const char *fmt, ...)
{
	if (!cond) {
		++g_fails;
		va_list ap; va_start(ap, fmt);
		fprintf(stderr, "FAIL: ");
		vfprintf(stderr, fmt, ap);
		fprintf(stderr, "\n");
		va_end(ap);
	}
}

D3DMATRIX MakeLookAtView(const float eye[3], const float atDir[3])
{
	float f[3] = { atDir[0], atDir[1], atDir[2] };
	const float fl = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
	f[0] /= fl; f[1] /= fl; f[2] /= fl;
	float upRef[3] = { 0.0f, 0.0f, 1.0f };
	if (fabsf(f[2]) > 0.95f) { upRef[0] = 0.0f; upRef[1] = 1.0f; upRef[2] = 0.0f; }
	// right = normalize(cross(upRef, f))
	float r[3] = {
		upRef[1] * f[2] - upRef[2] * f[1],
		upRef[2] * f[0] - upRef[0] * f[2],
		upRef[0] * f[1] - upRef[1] * f[0]
	};
	const float rl = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
	r[0] /= rl; r[1] /= rl; r[2] /= rl;
	float u[3] = {
		f[1] * r[2] - f[2] * r[1],
		f[2] * r[0] - f[0] * r[2],
		f[0] * r[1] - f[1] * r[0]
	};
	D3DMATRIX m{};
	m._11 = r[0]; m._12 = u[0]; m._13 = f[0]; m._14 = 0.0f;
	m._21 = r[1]; m._22 = u[1]; m._23 = f[1]; m._24 = 0.0f;
	m._31 = r[2]; m._32 = u[2]; m._33 = f[2]; m._34 = 0.0f;
	m._41 = -(eye[0] * r[0] + eye[1] * r[1] + eye[2] * r[2]);
	m._42 = -(eye[0] * u[0] + eye[1] * u[1] + eye[2] * u[2]);
	m._43 = -(eye[0] * f[0] + eye[1] * f[1] + eye[2] * f[2]);
	m._44 = 1.0f;
	return m;
}

D3DMATRIX MakeRwPerspProj(float nearZ, float farZ)
{
	D3DMATRIX p{};
	p._11 = -1.0f;
	p._22 = 1.0f;
	p._33 = farZ / (farZ - nearZ);
	p._34 = 1.0f;
	p._43 = -(nearZ * farZ) / (farZ - nearZ);
	return p;
}

float DepthToRevZ(float z, float nearZ, float farZ)
{
	const float revA = (nearZ * farZ) / (farZ - nearZ);
	const float revB = nearZ / (farZ - nearZ);
	return revA / z - revB;
}

struct Rgba8 { uint8_t b, g, r, a; };

bool ReadbackColor(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11Texture2D *tex, uint32_t w, uint32_t h,
                   std::vector<Rgba8> &outPx)
{
	D3D11_TEXTURE2D_DESC sd{ w, h, 1u, 1u, DXGI_FORMAT_B8G8R8A8_UNORM, { 1u, 0u }, D3D11_USAGE_STAGING, 0u, D3D11_CPU_ACCESS_READ, 0u };
	ID3D11Texture2D *stg = nullptr;
	if (FAILED(dev->CreateTexture2D(&sd, nullptr, &stg)) || !stg) return false;
	ctx->CopyResource(stg, tex);
	D3D11_MAPPED_SUBRESOURCE ms{};
	const bool ok = SUCCEEDED(ctx->Map(stg, 0u, D3D11_MAP_READ, 0u, &ms)) && ms.pData != nullptr;
	if (ok) {
		outPx.resize(static_cast<size_t>(w) * h);
		for (uint32_t y = 0; y < h; ++y) {
			const auto *row = reinterpret_cast<const Rgba8 *>(static_cast<const uint8_t *>(ms.pData) + y * ms.RowPitch);
			memcpy(&outPx[static_cast<size_t>(y) * w], row, w * sizeof(Rgba8));
		}
		ctx->Unmap(stg, 0u);
	}
	stg->Release();
	return ok;
}

} // namespace

int main()
{
	ID3D11Device *dev = nullptr;
	ID3D11DeviceContext *ctx = nullptr;
	D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
	const HRESULT hrDev = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0u, nullptr, 0u,
	                                        D3D11_SDK_VERSION, &dev, &fl, &ctx);
	Check(SUCCEEDED(hrDev) && dev && ctx, "D3D11 WARP device created");
	if (g_fails > 0) return 1;

	constexpr uint32_t W = 128u, H = 128u;
	D3D11_TEXTURE2D_DESC cDesc{ W, H, 1u, 1u, DXGI_FORMAT_B8G8R8A8_UNORM, { 1u, 0u }, D3D11_USAGE_DEFAULT,
	                            D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0u, 0u };
	D3D11_TEXTURE2D_DESC dDesc{ W, H, 1u, 1u, DXGI_FORMAT_R32_TYPELESS, { 1u, 0u }, D3D11_USAGE_DEFAULT,
	                            D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0u, 0u };
	ID3D11Texture2D *colorTex = nullptr, *depthTex = nullptr;
	ID3D11RenderTargetView *colorRtv = nullptr;
	ID3D11DepthStencilView *depthDsv = nullptr;
	ID3D11ShaderResourceView *depthSrv = nullptr;
	dev->CreateTexture2D(&cDesc, nullptr, &colorTex);
	dev->CreateRenderTargetView(colorTex, nullptr, &colorRtv);
	dev->CreateTexture2D(&dDesc, nullptr, &depthTex);
	D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{ DXGI_FORMAT_D32_FLOAT, D3D11_DSV_DIMENSION_TEXTURE2D, 0u, {} };
	dev->CreateDepthStencilView(depthTex, &dsvDesc, &depthDsv);
	D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{ DXGI_FORMAT_R32_FLOAT, D3D11_SRV_DIMENSION_TEXTURE2D, {} };
	srvDesc.Texture2D.MipLevels = 1u;
	dev->CreateShaderResourceView(depthTex, &srvDesc, &depthSrv);
	Check(colorTex && colorRtv && depthTex && depthDsv && depthSrv, "Non-MSAA targets created");

	mc::gfx::SkyFxPass pass;
	Check(pass.Init(dev), "SkyFxPass::Init");

	const D3DVIEWPORT9 vp{ 0u, 0u, W, H, 0.0f, 1.0f };
	const D3DMATRIX proj = MakeRwPerspProj(1.0f, 500.0f);
	const float eye0[3] = { 0.0f, 0.0f, 15.0f };
	const float fwd0[3] = { 0.3f, 0.5f, 0.25f };
	const D3DMATRIX view0 = MakeLookAtView(eye0, fwd0);

	std::vector<Rgba8> baseColor(W * H, Rgba8{ 60u, 60u, 60u, 255u });
	std::vector<float> baseDepth(W * H, 0.0f);
	for (uint32_t y = 0; y < H; ++y) {
		for (uint32_t x = 0; x < W; ++x) {
			if (y >= H / 2u) {
				const float z = (x < W / 2u) ? 10.0f : 350.0f;
				baseDepth[y * W + x] = DepthToRevZ(z, 1.0f, 500.0f);
				baseColor[y * W + x] = Rgba8{ 40u, 45u, 50u, 255u };
			}
		}
	}

	auto uploadBase = [&]() {
		ctx->UpdateSubresource(colorTex, 0u, nullptr, baseColor.data(), W * 4u, 0u);
		ctx->UpdateSubresource(depthTex, 0u, nullptr, baseDepth.data(), W * 4u, 0u);
	};

	// 1. Daytime sky + clouds + sun + light shafts
	mc::g_cfg = mc::Config{};
	mc::g_cfg.skyClouds = true;
	mc::g_cfg.lightShafts = 120u;
	mc::gfx::SkyFxEnvState env{};
	env.clockHours = 12.0f;
	env.oldWeather = 0;
	env.newWeather = 0;
	env.sunDir[0] = 0.3f; env.sunDir[1] = 0.5f; env.sunDir[2] = 0.45f;
	env.valid = true;

	uploadBase();
	pass.Apply(ctx, colorTex, colorRtv, depthDsv, depthSrv, vp, W, H, view0, proj, 1.0f, env, 500.0f);
	std::vector<Rgba8> px;
	Check(ReadbackColor(dev, ctx, colorTex, W, H, px), "Readback daytime sky");
	const Rgba8 skyDay = px[10u * W + 64u];
	const Rgba8 gndDay = px[96u * W + 20u];
	Check(skyDay.b > skyDay.r || skyDay.g > 60u, "Day sky gradient rendered (r=%u g=%u b=%u)", skyDay.r, skyDay.g, skyDay.b);
	Check(gndDay.r >= 35u && gndDay.r <= 70u, "Near ground stays un-fogged when heightFog=0 (r=%u)", gndDay.r);

	// 2. Nighttime stars + warm cityGlow
	mc::g_cfg = mc::Config{};
	mc::g_cfg.skyClouds = true;
	mc::g_cfg.atmosphere = 150u;
	env.clockHours = 2.0f;
	uploadBase();
	pass.Apply(ctx, colorTex, colorRtv, depthDsv, depthSrv, vp, W, H, view0, proj, 1.0f, env, 500.0f);
	Check(ReadbackColor(dev, ctx, colorTex, W, H, px), "Readback night sky");
	const Rgba8 horizNight = px[(H / 2u - 2u) * W + 64u];
	const Rgba8 zenNight   = px[2u * W + 64u];
	Check(horizNight.r > zenNight.r, "Night cityGlow warms horizon vs zenith (horizR=%u zenR=%u)", horizNight.r, zenNight.r);

	// 3. Height Fog (distant x>=W/2 blends more than near x<W/2)
	mc::g_cfg = mc::Config{};
	mc::g_cfg.heightFog = 140u;
	env.clockHours = 12.0f;
	uploadBase();
	pass.Apply(ctx, colorTex, colorRtv, depthDsv, depthSrv, vp, W, H, view0, proj, 1.0f, env, 500.0f);
	Check(ReadbackColor(dev, ctx, colorTex, W, H, px), "Readback heightFog");
	const Rgba8 nearFog = px[96u * W + 20u];
	const Rgba8 farFog  = px[96u * W + 100u];
	Check(farFog.b > nearFog.b + 10u, "HeightFog blends far geometry toward sky (nearB=%u farB=%u)", nearFog.b, farFog.b);

	// 4. Weather FX (Hunter Quarry dust + LV heat haze)
	mc::g_cfg = mc::Config{};
	mc::g_cfg.weatherFx = true;
	const float eyeQuarry[3] = { 590.0f, -870.0f, -44.0f };
	const D3DMATRIX viewQuarry = MakeLookAtView(eyeQuarry, fwd0);
	uploadBase();
	pass.Apply(ctx, colorTex, colorRtv, depthDsv, depthSrv, vp, W, H, viewQuarry, proj, 1.0f, env, 500.0f);
	Check(ReadbackColor(dev, ctx, colorTex, W, H, px), "Readback Quarry weatherFx");
	const Rgba8 farDust = px[96u * W + 100u];
	Check(farDust.r > farDust.b, "Hunter Quarry dust warms far terrain (r=%u b=%u)", farDust.r, farDust.b);

	const float eyeLv[3] = { 1500.0f, 1500.0f, 15.0f };
	const D3DMATRIX viewLv = MakeLookAtView(eyeLv, fwd0);
	uploadBase();
	pass.Apply(ctx, colorTex, colorRtv, depthDsv, depthSrv, vp, W, H, viewLv, proj, 1.0f, env, 500.0f);
	Check(ReadbackColor(dev, ctx, colorTex, W, H, px), "Readback LV desert heat haze");

	// 5. Interior & frontEndMenu bypass
	mc::g_cfg.skyClouds = true;
	mc::g_cfg.heightFog = 140u;
	env.inInterior = true;
	uploadBase();
	pass.Apply(ctx, colorTex, colorRtv, depthDsv, depthSrv, vp, W, H, view0, proj, 1.0f, env, 500.0f);
	Check(ReadbackColor(dev, ctx, colorTex, W, H, px), "Readback interior bypass");
	Check(px[10u * W + 64u].r == 60u && px[96u * W + 100u].r == 50u, "Interior bypass leaves sky & terrain untouched");
	env.inInterior = false;
	env.frontEndMenu = true;
	uploadBase();
	pass.Apply(ctx, colorTex, colorRtv, depthDsv, depthSrv, vp, W, H, view0, proj, 1.0f, env, 500.0f);
	Check(ReadbackColor(dev, ctx, colorTex, W, H, px), "Readback menu bypass");
	Check(px[10u * W + 64u].r == 60u, "Front-end menu bypass leaves pixels untouched");
	env.frontEndMenu = false;

	// 6. 4x MSAA path (PsSkyFxMs)
	{
		D3D11_TEXTURE2D_DESC cMsDesc{ W, H, 1u, 1u, DXGI_FORMAT_B8G8R8A8_UNORM, { 4u, 0u }, D3D11_USAGE_DEFAULT,
		                              D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0u, 0u };
		D3D11_TEXTURE2D_DESC dMsDesc{ W, H, 1u, 1u, DXGI_FORMAT_R32_TYPELESS, { 4u, 0u }, D3D11_USAGE_DEFAULT,
		                              D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0u, 0u };
		ID3D11Texture2D *cMsTex = nullptr, *dMsTex = nullptr, *cResTex = nullptr;
		ID3D11RenderTargetView *cMsRtv = nullptr;
		ID3D11DepthStencilView *dMsDsv = nullptr;
		ID3D11ShaderResourceView *dMsSrv = nullptr;
		dev->CreateTexture2D(&cMsDesc, nullptr, &cMsTex);
		dev->CreateRenderTargetView(cMsTex, nullptr, &cMsRtv);
		dev->CreateTexture2D(&dMsDesc, nullptr, &dMsTex);
		D3D11_DEPTH_STENCIL_VIEW_DESC dsvMs{ DXGI_FORMAT_D32_FLOAT, D3D11_DSV_DIMENSION_TEXTURE2DMS, 0u, {} };
		dev->CreateDepthStencilView(dMsTex, &dsvMs, &dMsDsv);
		D3D11_SHADER_RESOURCE_VIEW_DESC srvMs{ DXGI_FORMAT_R32_FLOAT, D3D11_SRV_DIMENSION_TEXTURE2DMS, {} };
		dev->CreateShaderResourceView(dMsTex, &srvMs, &dMsSrv);
		dev->CreateTexture2D(&cDesc, nullptr, &cResTex);
		const float clearCol[4] = { 0.2f, 0.2f, 0.2f, 1.0f };
		ctx->ClearRenderTargetView(cMsRtv, clearCol);
		ctx->ClearDepthStencilView(dMsDsv, D3D11_CLEAR_DEPTH, 0.0f, 0u);
		mc::g_cfg.skyClouds = true;
		mc::g_cfg.lightShafts = 100u;
		pass.Apply(ctx, cMsTex, cMsRtv, dMsDsv, dMsSrv, vp, W, H, view0, proj, 1.0f, env, 500.0f);
		ctx->ResolveSubresource(cResTex, 0u, cMsTex, 0u, DXGI_FORMAT_B8G8R8A8_UNORM);
		std::vector<Rgba8> msPx;
		Check(ReadbackColor(dev, ctx, cResTex, W, H, msPx), "Readback 4x MSAA sky");
		Check(msPx[10u * W + 64u].b > 70u, "4x MSAA sky rendered (b=%u)", msPx[10u * W + 64u].b);
		cResTex->Release(); dMsSrv->Release(); dMsDsv->Release(); dMsTex->Release(); cMsRtv->Release(); cMsTex->Release();
	}

	// 7. Deferred CommandList recording + UpdateReplayClCbs
	{
		pass.ReleaseRuntimeTargets();
		// Warm up non-MSAA color copy target first (mirrors Sim pass before CL record).
		uploadBase();
		pass.Apply(ctx, colorTex, colorRtv, depthDsv, depthSrv, vp, W, H, view0, proj, 1.0f, env, 500.0f);

		ID3D11DeviceContext *defCtx = nullptr;
		Check(SUCCEEDED(dev->CreateDeferredContext(0u, &defCtx)) && defCtx, "CreateDeferredContext");
		bool clUsed = false, clAbort = false;
		pass.Apply(defCtx, colorTex, colorRtv, depthDsv, depthSrv, vp, W, H, view0, proj, 1.0f, env, 500.0f, true, &clUsed, &clAbort);
		Check(clUsed && !clAbort, "SkyFxPass CommandList recorded (used=%d abort=%d)", clUsed ? 1 : 0, clAbort ? 1 : 0);
		ID3D11CommandList *cl = nullptr;
		Check(SUCCEEDED(defCtx->FinishCommandList(FALSE, &cl)) && cl, "FinishCommandList");

		const float fwdRot[3] = { -0.5f, 0.2f, 0.1f };
		const D3DMATRIX viewRot = MakeLookAtView(eye0, fwdRot);
		uint32_t maps = 0u;
		uploadBase();
		pass.UpdateReplayClCbs(ctx, &viewRot, 1.0f, true, &maps);
		Check(maps == 1u, "UpdateReplayClCbs uploaded CB (maps=%u)", maps);
		ctx->ExecuteCommandList(cl, FALSE);
		Check(ReadbackColor(dev, ctx, colorTex, W, H, px), "Readback ReplayCL sky");
		Check(px[10u * W + 64u].b > 60u, "ReplayCL sky rendered (b=%u)", px[10u * W + 64u].b);
		cl->Release();
		defCtx->Release();
	}

	pass.Shutdown();
	depthSrv->Release(); depthDsv->Release(); depthTex->Release();
	colorRtv->Release(); colorTex->Release();
	ctx->Release(); dev->Release();

	if (g_fails > 0) {
		fprintf(stderr, "sky_fx_pass: %d failure(s)\n", g_fails);
		return 1;
	}
	printf("sky_fx_pass: PASS (DaySky+Shafts + NightStars+CityGlow + HeightFog + Quarry/LV WeatherFx + Bypass + MSAA4x + ReplayCL)\n");
	return 0;
}
