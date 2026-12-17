// Copyright (c) 2026 Softik Inquisitor (https://t.me/softik_inquisitor). SPDX-License-Identifier: CC-BY-NC-SA-4.0 (see LICENSE).
// Regression test for GitHub #5 (Square Radar / radar map overflowing round radardisc):
// Exercises the REAL D3D11Executor + VsFfpRHW + PsFfp* on D3D11 WARP across all 3 GTA:SA Z-buffer radar mask paths:
//   1. Live-camera Replay turn (radarDYaw = 45 deg) with SetRadarTransform(mode=1) wrapping CRadar::DrawRadarMask + DrawMap
//   2. Hardware MSAA 4x with DrawUP Z-masked radar map (z = 0.0001f, scanRadarMode = 0) + post-radar sharp 2D HUD
//   3. Tight-delta RHW Z-masked radar (dz = 1e-6f) verifying coplanarOv (+64 ULP) does not leak onto 2D RHW overlays
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>

#include <atomic>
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
#include "core/debug_diag.h"
#include "core/debug_session.h"
#include "core/debug_session_cam_deep.h"
#include "core/log.h"
#include "core/render_debug.h"
#include "gfx/d3d11_cmd_stream.h"
#include "gfx/d3d11_shaders.h"
#include "gfx/shader_cache.h"
#include "input/camera_1000hz.h"
#include "retained/local_live_pose.h"

namespace mc {

Config g_cfg{};
std::atomic<bool> g_debugSessionActive{ false };
const char *PluginDir() { return ""; }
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
DiagCounters &Diag() { static DiagCounters d{}; return d; }

bool IsRenderDebugRecording() { return false; }
bool UiIsDebugHud() { return false; }
bool ShouldLogAnomaly(std::atomic<uint32_t> &, uint32_t) { return false; }
bool DebugDumpBeginRenderExec(uint32_t, bool) { return false; }
void DebugDumpLine(const char *, ...) {}
void DebugSessionRecordExecInfo(const DebugExecSnapshot &) {}
void DebugSessionRecordExecSlow(uint32_t, bool, float, float, uint32_t, float, uint32_t, float, uint32_t, float, float, float, float, uint32_t, uint32_t) {}
void DebugSessionRecordMsaaFrame(uint32_t, bool, uint32_t, uint32_t) {}
void DebugSessionRecordBlitGamma() {}
void DebugSessionRecordCfReject(uint32_t, const char *) {}
void DebugSessionRecordClInvalidation(uint32_t, const char *) {}
void DebugSessionRecordPassthrough(bool, bool, bool, bool, bool) {}
void DebugSessionRecordVisualDraw(bool, uint32_t, uint32_t, float, float, uint32_t, uint8_t, bool, bool, bool) {}
void DebugDeepRecordClSkip(uint8_t) {}

namespace input {
Camera1000Hz &Camera1000Hz::Instance() { static Camera1000Hz s; return s; }
} // namespace input

namespace retained {
bool HasLocalLivePose() { return false; }
} // namespace retained

namespace gfx {
bool ShaderCacheLookup(const char *, size_t, const char *, const char *, std::vector<uint8_t> &) { return false; }
void ShaderCacheStore(const char *, size_t, const char *, const char *, const std::vector<uint8_t> &) {}
void ShaderCacheFlush() {}

// Minimal no-op stubs for auxiliary renderers not exercised by RHW radar tests.
void TexArrayPool::Shutdown() {}
void TexArrayPool::SetMipGenPipeline(ID3D11VertexShader *, ID3D11PixelShader *, ID3D11SamplerState *, ID3D11BlendState *, ID3D11DepthStencilState *, ID3D11RasterizerState *) {}
bool RetainedGpuRenderer::Init(ID3D11Device *, ID3D11DeviceContext *, bool, bool) { return false; }
void RetainedGpuRenderer::Shutdown() {}
void RetainedGpuRenderer::SetNextBatchRawEnv(const RetainedFrameEnv &, bool) {}
void RetainedGpuRenderer::BeginReplayClRecord() {}
bool RetainedGpuRenderer::EndReplayClRecord(bool &, float[3]) { return true; }
void RetainedGpuRenderer::UpdateReplayClFrameCbs(ID3D11DeviceContext *, const D3DMATRIX *, float, float, bool, uint32_t, uint32_t *) {}
void RetainedGpuRenderer::FlushPrepSkipUploads() {}
bool RetainedGpuRenderer::IsReplayViewInWideGuard(const D3DMATRIX &, float) const { return true; }
void RetainedGpuRenderer::UploadMeshVerts(uint32_t, const CanonicalRigidVertex *, uint32_t) {}
void RetainedGpuRenderer::UploadMeshIndices(uint32_t, const uint32_t *, uint32_t) {}
void RetainedGpuRenderer::UploadSkinnedVerts(uint32_t, const CanonicalSkinnedVertex *, uint32_t) {}
void RetainedGpuRenderer::UploadSkinnedIndices(uint32_t, const uint32_t *, uint32_t) {}
void RetainedGpuRenderer::UploadMotionDeltas(const GpuMotionDelta *, uint32_t) {}
bool RetainedGpuRenderer::GetMotionDelta(uint32_t, GpuMotionDelta &) const { return false; }
void RetainedGpuRenderer::EvictTexture(uint64_t) {}
void RetainedGpuRenderer::TrimPools() {}
void RetainedGpuRenderer::BeginFrame(uint32_t, bool, float, bool) {}
void RetainedGpuRenderer::InvalidateCache() {}
void RetainedGpuRenderer::ExecuteBatch(const RetainedFrameEnv &, const RetainedDrawSubmit *, uint32_t,
                                       ID3D11RenderTargetView *, ID3D11DepthStencilView *, ID3D11ShaderResourceView *, bool, uint32_t) {}
void RetainedGpuRenderer::ExecuteSkinnedBatch(const RetainedFrameEnv &, const SkinnedDrawSubmit *, uint32_t,
                                              const float *, uint32_t, bool, uint32_t) {}
void RetainedGpuRenderer::ExecuteIm3DBatch(const RetainedFrameEnv &, const WorldIm3DVertex *, uint32_t,
                                           const uint32_t *, uint32_t, const Im3DDrawSubmit *, uint32_t, bool, uint32_t) {}

bool WorldTextGpuRenderer::Init(ID3D11Device *, bool) { return false; }
void WorldTextGpuRenderer::Shutdown() {}
void WorldTextGpuRenderer::Draw(ID3D11DeviceContext *, const D3DMATRIX &, const D3DMATRIX &, uint32_t, uint32_t,
                                const WorldTextAnchor *, uint32_t, float, uint64_t, bool, bool *, bool *) {}
void WorldTextGpuRenderer::UpdateReplayClCb(ID3D11DeviceContext *, const D3DMATRIX &, const D3DMATRIX &,
                                            uint32_t, uint32_t, float, uint32_t *) {}

bool HbaoPass::Init(ID3D11Device *) { return false; }
void HbaoPass::Shutdown() {}
void HbaoPass::ReleaseTargets() {}
void HbaoPass::Apply(ID3D11DeviceContext *, ID3D11RenderTargetView *, ID3D11DepthStencilView *, ID3D11ShaderResourceView *,
                     const D3DVIEWPORT9 &, uint32_t, uint32_t, const D3DMATRIX &, float, uint32_t, float, bool, bool *, bool *, bool) {}
void HbaoPass::UpdateReplayClCbs(ID3D11DeviceContext *, float, bool, uint32_t *) {}

SkyFxEnvState CaptureGtaSkyEnv(const float *, bool) { return SkyFxEnvState{}; }
bool SkyFxPass::Init(ID3D11Device *) { return false; }
void SkyFxPass::Shutdown() {}
void SkyFxPass::ReleaseTargets() {}
void SkyFxPass::Apply(ID3D11DeviceContext *, ID3D11Resource *, ID3D11RenderTargetView *, ID3D11DepthStencilView *,
                      ID3D11ShaderResourceView *, const D3DVIEWPORT9 &, uint32_t, uint32_t, const D3DMATRIX &,
                      const D3DMATRIX &, float, const SkyFxEnvState &, float, bool, bool *, bool *) {}
void SkyFxPass::UpdateReplayClCbs(ID3D11DeviceContext *, const D3DMATRIX *, float, bool, uint32_t *) {}

bool World2DReproj::Init(ID3D11Device *) { return false; }
void World2DReproj::Shutdown() {}
void World2DReproj::BeginSimFrame(const CmdWorld2DAnchors *, const World2DAnchor *, uint32_t) {}
void World2DReproj::ClearFrame() {}
bool World2DReproj::TagIndexedDraw(ID3D11DeviceContext *, const uint8_t *, uint32_t, uint32_t, const uint8_t *, uint32_t, DXGI_FORMAT,
                                   uint32_t, uint32_t, int32_t, uint32_t, uint32_t, uint32_t, bool, const D3DMATRIX &,
                                   uint32_t, uint32_t, uint32_t, uint32_t, bool, const RECT &, uint32_t &) { return false; }
bool World2DReproj::TagNonIndexedDraw(ID3D11DeviceContext *, const uint8_t *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
                                      bool, const D3DMATRIX &, uint32_t, uint32_t, uint32_t, uint32_t, bool, const RECT &, uint32_t &) { return false; }
bool World2DReproj::TagVertsOnlyDraw(ID3D11DeviceContext *, const uint8_t *, uint32_t, uint32_t, uint32_t, uint32_t,
                                     bool, const D3DMATRIX &, uint32_t, uint32_t, uint32_t, uint32_t, bool, const RECT &, uint32_t &) { return false; }
void World2DReproj::UploadDeltaCb(ID3D11DeviceContext *, const D3DMATRIX &, float, float, uint32_t *, uint32_t) {}

void D3D11Executor::TryTagW2dIndexed(const uint8_t *, uint32_t, uint32_t, const uint8_t *, uint32_t, DXGI_FORMAT, D3DPRIMITIVETYPE, uint32_t, int32_t, uint32_t, uint32_t, uint32_t, uint32_t &outTagBase) { outTagBase = UINT32_MAX; }
void D3D11Executor::TryTagW2dVertsOnly(const uint8_t *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t &outTagBase) { outTagBase = UINT32_MAX; }
void D3D11Executor::TryTagW2dNonIndexed(const uint8_t *, uint32_t, uint32_t, D3DPRIMITIVETYPE, uint32_t, uint32_t, uint32_t &outTagBase) { outTagBase = UINT32_MAX; }
void D3D11Executor::BindW2dTagVb(uint32_t) {}
void D3D11Executor::UnbindW2dTagVb() {}
} // namespace gfx
} // namespace mc

// Pull in the REAL ModernCore D3D11Executor & FFP shaders directly.
#include "../src/gfx/d3d11_shaders.cpp"
#include "../src/gfx/d3d11_shader_transpile.cpp"
#include "../src/gfx/d3d11_cmd_buffer.cpp"
#define ColorToFloat4 ColorToFloat4Stream
#include "../src/gfx/d3d11_cmd_stream.cpp"
#undef ColorToFloat4
#include "../src/gfx/d3d11_exec_init.cpp"
#include "../src/gfx/d3d11_exec_bind.cpp"
#include "../src/gfx/d3d11_exec_retained.cpp"
#include "../src/gfx/d3d11_hud_cache.cpp"
#define kMaxFanTris kMaxFanTrisSnap
#define MapTopology MapTopologySnap
#include "../src/gfx/d3d11_buf_snapshot.cpp"
#undef kMaxFanTris
#undef MapTopology
#include "../src/gfx/d3d11_replay_cl.cpp"

namespace {

int g_fails = 0;

void Check(bool cond, const char *fmt, ...)
{
	if (!cond) {
		++g_fails;
		va_list ap; va_start(ap, fmt);
		fprintf(stderr, "[FAIL] "); vfprintf(stderr, fmt, ap); fprintf(stderr, "\n");
		va_end(ap);
	}
}

struct Bgra8 { uint8_t b, g, r, a; };

struct RhwVert {
	float    x, y, z, rhw;
	uint32_t diffuse; // D3DCOLOR (0xAARRGGBB)
};

constexpr uint32_t kW = 64u, kH = 64u;
constexpr float    kCx = 32.0f, kCy = 32.0f, kR = 24.0f;

struct TargetPair {
	ID3D11Texture2D        *colorTex = nullptr;
	ID3D11RenderTargetView *rtv      = nullptr;
	ID3D11Texture2D        *depthTex = nullptr;
	ID3D11DepthStencilView *dsv      = nullptr;
	uint32_t                samples  = 1u;

	bool Create(ID3D11Device *dev, uint32_t sampleCount)
	{
		samples = sampleCount;
		D3D11_TEXTURE2D_DESC cd{};
		cd.Width = kW; cd.Height = kH; cd.MipLevels = 1; cd.ArraySize = 1;
		cd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		cd.SampleDesc.Count = sampleCount;
		cd.Usage = D3D11_USAGE_DEFAULT;
		cd.BindFlags = D3D11_BIND_RENDER_TARGET | ((sampleCount == 1u) ? D3D11_BIND_SHADER_RESOURCE : 0u);
		if (FAILED(dev->CreateTexture2D(&cd, nullptr, &colorTex)) || !colorTex) return false;
		if (FAILED(dev->CreateRenderTargetView(colorTex, nullptr, &rtv)) || !rtv) return false;

		D3D11_TEXTURE2D_DESC dd{};
		dd.Width = kW; dd.Height = kH; dd.MipLevels = 1; dd.ArraySize = 1;
		dd.Format = DXGI_FORMAT_R32G8X24_TYPELESS;
		dd.SampleDesc.Count = sampleCount;
		dd.Usage = D3D11_USAGE_DEFAULT;
		dd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
		if (FAILED(dev->CreateTexture2D(&dd, nullptr, &depthTex)) || !depthTex) return false;
		D3D11_DEPTH_STENCIL_VIEW_DESC dsvd{};
		dsvd.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
		dsvd.ViewDimension = (sampleCount > 1u) ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D;
		if (FAILED(dev->CreateDepthStencilView(depthTex, &dsvd, &dsv)) || !dsv) return false;
		return true;
	}
	void Release()
	{
		if (dsv) dsv->Release();
		if (depthTex) depthTex->Release();
		if (rtv) rtv->Release();
		if (colorTex) colorTex->Release();
		dsv = nullptr; depthTex = nullptr; rtv = nullptr; colorTex = nullptr;
	}
};

bool ReadbackBgra(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11Texture2D *src, std::vector<Bgra8> &out)
{
	D3D11_TEXTURE2D_DESC sd{};
	src->GetDesc(&sd);
	ID3D11Texture2D *resolved = src;
	ID3D11Texture2D *tmpRes = nullptr;
	if (sd.SampleDesc.Count > 1u) {
		D3D11_TEXTURE2D_DESC rd = sd;
		rd.SampleDesc.Count = 1u; rd.SampleDesc.Quality = 0u;
		rd.BindFlags = 0u; rd.Usage = D3D11_USAGE_DEFAULT;
		if (FAILED(dev->CreateTexture2D(&rd, nullptr, &tmpRes)) || !tmpRes) return false;
		ctx->ResolveSubresource(tmpRes, 0, src, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
		resolved = tmpRes;
	}
	D3D11_TEXTURE2D_DESC stgd{};
	stgd.Width = kW; stgd.Height = kH; stgd.MipLevels = 1; stgd.ArraySize = 1;
	stgd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	stgd.SampleDesc.Count = 1;
	stgd.Usage = D3D11_USAGE_STAGING;
	stgd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ID3D11Texture2D *stg = nullptr;
	if (FAILED(dev->CreateTexture2D(&stgd, nullptr, &stg)) || !stg) {
		if (tmpRes) tmpRes->Release();
		return false;
	}
	ctx->CopyResource(stg, resolved);
	D3D11_MAPPED_SUBRESOURCE map{};
	const HRESULT hr = ctx->Map(stg, 0, D3D11_MAP_READ, 0, &map);
	if (SUCCEEDED(hr) && map.pData) {
		out.resize(static_cast<size_t>(kW) * kH);
		for (uint32_t y = 0; y < kH; ++y) {
			memcpy(out.data() + static_cast<size_t>(y) * kW,
			       static_cast<const uint8_t *>(map.pData) + static_cast<size_t>(y) * map.RowPitch,
			       static_cast<size_t>(kW) * 4u);
		}
		ctx->Unmap(stg, 0);
	}
	stg->Release();
	if (tmpRes) tmpRes->Release();
	return SUCCEEDED(hr);
}

void EmitRS(mc::gfx::FrameCmdBuffer &buf, uint32_t rs, uint32_t val)
{
	buf.Emit(mc::gfx::CmdOp::SetRS, mc::gfx::CmdSetU32{ rs, val });
}

void EmitDrawQuadUP(mc::gfx::FrameCmdBuffer &buf, float x0, float y0, float x1, float y1,
                    float z, float rhw, uint32_t color)
{
	const RhwVert v[4] = {
		{ x0, y0, z, rhw, color },
		{ x1, y0, z, rhw, color },
		{ x1, y1, z, rhw, color },
		{ x0, y1, z, rhw, color },
	};
	const uint32_t off = buf.AllocArena(v, sizeof(v));
	buf.Emit(mc::gfx::CmdOp::DrawUP, mc::gfx::CmdDrawUP{ D3DPT_TRIANGLEFAN, 2u, off, sizeof(v), sizeof(RhwVert) });
}

// Emits exact GTA:SA 1.0 US CRadar::DrawRadarMask (0x00585700):
// 1) Full radar square at z = 1.0f (FarScreenZ) with Z=(1,1,ALWAYS), alpha=0
// 2) 4 outer corner fans (corner + 7 quarter-circle arc points) at z = 0.0f (NearScreenZ) with Z=(1,1,ALWAYS), alpha=0
void EmitGtaRadarMask(mc::gfx::FrameCmdBuffer &buf)
{
	EmitRS(buf, D3DRS_ALPHABLENDENABLE, TRUE);
	EmitRS(buf, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
	EmitRS(buf, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
	EmitRS(buf, D3DRS_ALPHATESTENABLE, FALSE);
	EmitRS(buf, D3DRS_ZENABLE, D3DZB_TRUE);
	EmitRS(buf, D3DRS_ZWRITEENABLE, TRUE);
	EmitRS(buf, D3DRS_ZFUNC, D3DCMP_ALWAYS);
	EmitRS(buf, D3DRS_CULLMODE, D3DCULL_NONE);

	// Step 1: full radar square -> FarScreenZ (1.0f -> RevZ 0.0f)
	EmitDrawQuadUP(buf, kCx - kR, kCy - kR, kCx + kR, kCy + kR, 1.0f, 1.111f, 0x00000000u);

	// Step 2: 4 outer corners -> NearScreenZ (0.0f -> RevZ 1.0f)
	static constexpr float kCorners[4][2] = { { 1.0f, -1.0f }, { 1.0f, 1.0f }, { -1.0f, 1.0f }, { -1.0f, -1.0f } };
	static constexpr float kHalfPi = 1.57079632679f;
	for (int c = 0; c < 4; ++c) {
		RhwVert fan[8]{};
		fan[0] = { kCx + kCorners[c][0] * kR, kCy + kCorners[c][1] * kR, 0.0f, 1.111f, 0x00000000u };
		for (int j = 0; j < 7; ++j) {
			const float ang = static_cast<float>(j) * (kHalfPi / 6.0f);
			fan[j + 1] = {
				kCx + kCorners[c][0] * cosf(ang) * kR,
				kCy + kCorners[c][1] * sinf(ang) * kR,
				0.0f, 1.111f, 0x00000000u
			};
		}
		const uint32_t off = buf.AllocArena(fan, sizeof(fan));
		buf.Emit(mc::gfx::CmdOp::DrawUP, mc::gfx::CmdDrawUP{ D3DPT_TRIANGLEFAN, 6u, off, sizeof(fan), sizeof(RhwVert) });
	}
}

void EmitFramePrologue(mc::gfx::FrameCmdBuffer &buf, const TargetPair &tp)
{
	buf.Emit(mc::gfx::CmdOp::ResetState, uint32_t{ 0u });
	mc::gfx::CmdSetTargets st{};
	st.rtv = tp.rtv; st.dsv = tp.dsv; st.rtW = kW; st.rtH = kH;
	buf.Emit(mc::gfx::CmdOp::SetTargets, st);
	D3DVIEWPORT9 vp{ 0u, 0u, kW, kH, 0.0f, 1.0f };
	buf.Emit(mc::gfx::CmdOp::SetViewport, mc::gfx::CmdSetViewport{ vp });
	mc::gfx::CmdClear clr{};
	clr.rtv = tp.rtv; clr.dsv = tp.dsv;
	clr.flags = D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL;
	clr.color = 0xFF000000u; clr.z = 1.0f; clr.stencil = 0u;
	buf.Emit(mc::gfx::CmdOp::Clear, clr);

	// Set TSS0 = SELECTARG2 (DIFFUSE) + untextured FVF XYZRHW|DIFFUSE
	buf.Emit(mc::gfx::CmdOp::SetFvf, mc::gfx::CmdSetU32{ 0u, D3DFVF_XYZRHW | D3DFVF_DIFFUSE });
	buf.Emit(mc::gfx::CmdOp::SetTSS, mc::gfx::CmdSetStageU32{ 0u, D3DTSS_COLOROP, D3DTOP_SELECTARG2 });
	buf.Emit(mc::gfx::CmdOp::SetTSS, mc::gfx::CmdSetStageU32{ 0u, D3DTSS_COLORARG2, D3DTA_DIFFUSE });
	buf.Emit(mc::gfx::CmdOp::SetTSS, mc::gfx::CmdSetStageU32{ 0u, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2 });
	buf.Emit(mc::gfx::CmdOp::SetTSS, mc::gfx::CmdSetStageU32{ 0u, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE });

	// Simulate 3D scene depth (z = 0.5 -> RevZ = 0.5) across the full screen (black background).
	EmitRS(buf, D3DRS_ZENABLE, D3DZB_TRUE);
	EmitRS(buf, D3DRS_ZWRITEENABLE, TRUE);
	EmitRS(buf, D3DRS_ZFUNC, D3DCMP_ALWAYS);
	EmitRS(buf, D3DRS_ALPHABLENDENABLE, FALSE);
	EmitRS(buf, D3DRS_CULLMODE, D3DCULL_NONE);
	EmitDrawQuadUP(buf, 0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH), 0.5f, 1.0f, 0xFF000000u);
}

void EmitRadarMapQuad(mc::gfx::FrameCmdBuffer &buf, float mapZ)
{
	EmitRS(buf, D3DRS_ALPHABLENDENABLE, FALSE);
	EmitRS(buf, D3DRS_ALPHATESTENABLE, FALSE);
	EmitRS(buf, D3DRS_ZENABLE, D3DZB_TRUE);
	EmitRS(buf, D3DRS_ZWRITEENABLE, FALSE);
	EmitRS(buf, D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
	EmitRS(buf, D3DRS_CULLMODE, D3DCULL_NONE);
	// Bright red radar map covering multi-tile map grid (like GTA:SA 3x3 radar sections).
	EmitDrawQuadUP(buf, kCx - kR * 2.0f, kCy - kR * 2.0f, kCx + kR * 2.0f, kCy + kR * 2.0f, mapZ, 1.111f, 0xFFFF0000u);
}

void VerifyCirclePixels(const char *tag, const std::vector<Bgra8> &px)
{
	const Bgra8 center = px[32u * kW + 32u];
	Check(center.r >= 220u && center.g <= 10u && center.b <= 10u,
	      "[%s] Radar center (32,32) must be red, got (%u,%u,%u)", tag, center.r, center.g, center.b);

	// 4 outer corners inside square [8..56]x[8..56] but outside circle (dist ~31.1 > r=24):
	static constexpr uint32_t kPts[4][2] = { { 10u, 10u }, { 54u, 10u }, { 10u, 54u }, { 54u, 54u } };
	for (int i = 0; i < 4; ++i) {
		const Bgra8 c = px[kPts[i][1] * kW + kPts[i][0]];
		Check(c.r <= 10u && c.g <= 10u && c.b <= 10u,
		      "[%s] Radar outer corner (%u,%u) leaked map pixels (%u,%u,%u) -> SQUARE RADAR!",
		      tag, kPts[i][0], kPts[i][1], c.r, c.g, c.b);
	}
}

void Test1_ReplayTurningRadarMask(ID3D11Device *dev, ID3D11DeviceContext *ctx, mc::gfx::D3D11Executor &exec)
{
	TargetPair tp{};
	Check(tp.Create(dev, 1u), "Test1: TargetPair(1x) create failed");
	if (!tp.rtv) return;

	mc::gfx::FrameCmdBuffer buf;
	buf.Reset(10u);
	EmitFramePrologue(buf, tp);
	// Exact hkRadarDrawMap() wrapping: SetRadarTransform(mode=1) -> DrawRadarMask -> DrawMap -> SetRadarTransform(mode=0)
	buf.Emit(mc::gfx::CmdOp::SetRadarTransform, mc::gfx::CmdSetRadarTransform{ kCx, kCy, kR, kR, 1u });
	EmitGtaRadarMask(buf);
	EmitRadarMapQuad(buf, 0.0001f);
	buf.Emit(mc::gfx::CmdOp::SetRadarTransform, mc::gfx::CmdSetRadarTransform{ 0.0f, 0.0f, 1.0f, 1.0f, 0u });

	// Sim frame (radarDYaw = 0), then Replay #1 (immediate), Replay #2 (records ReplayCL), Replay #3 (executes ReplayCL @ 45 deg)!
	D3DMATRIX liveView{};
	liveView._11 = liveView._22 = liveView._33 = liveView._44 = 1.0f;
	exec.Execute(buf, false, nullptr, tp.rtv);
	exec.Execute(buf, true, &liveView, tp.rtv, nullptr, nullptr, 1.0f, false, 1.0f, 0.78539816f);

	std::vector<Bgra8> px;
	Check(ReadbackBgra(dev, ctx, tp.colorTex, px), "Test1: Readback failed");
	if (!px.empty()) VerifyCirclePixels("Test1_ReplayTurn45deg", px);

	exec.Execute(buf, true, &liveView, tp.rtv, nullptr, nullptr, 1.0f, false, 1.0f, 0.0f);
	exec.Execute(buf, true, &liveView, tp.rtv, nullptr, nullptr, 1.0f, false, 1.0f, 0.78539816f);
	px.clear();
	Check(ReadbackBgra(dev, ctx, tp.colorTex, px), "Test1_CL: Readback failed");
	if (!px.empty()) VerifyCirclePixels("Test1_ReplayCLTurn45deg", px);
	tp.Release();
}

void Test2_Msaa4xDrawUpRadarMask(ID3D11Device *dev, ID3D11DeviceContext *ctx, mc::gfx::D3D11Executor &exec)
{
	TargetPair tp{};
	Check(tp.Create(dev, 4u), "Test2: TargetPair(4x MSAA) create failed");
	if (!tp.rtv) return;

	mc::gfx::FrameCmdBuffer buf;
	buf.Reset(20u);
	EmitFramePrologue(buf, tp);
	// CameraInterp=0 / modded DrawMap (scanRadarMode == 0), DrawUP with GTA:SA z = 0.0001f (<= 1e-4f -> flatUp2d!)
	EmitGtaRadarMask(buf);
	EmitRadarMapQuad(buf, 0.0001f);
	// Post-radar 2D HUD (radardisc / SA-MP chat) with Z=(0,0,8): must still render cleanly in msaa2d!
	EmitRS(buf, D3DRS_ZENABLE, D3DZB_FALSE);
	EmitRS(buf, D3DRS_ZWRITEENABLE, FALSE);
	EmitRS(buf, D3DRS_ZFUNC, D3DCMP_ALWAYS);
	EmitDrawQuadUP(buf, 0.0f, 0.0f, 6.0f, 6.0f, 0.0f, 1.0f, 0xFF00FF00u);

	exec.Execute(buf, false, nullptr, tp.rtv);

	// Read from resolved MSAA 2D SRV when active (same path as Present!), otherwise resolve mainColor.
	ID3D11Texture2D *outTex = tp.colorTex;
	ID3D11Resource *resFromSrv = nullptr;
	if (ID3D11ShaderResourceView *msaaSrv = exec.LastResolvedMainSrv()) {
		msaaSrv->GetResource(&resFromSrv);
		if (resFromSrv) outTex = static_cast<ID3D11Texture2D *>(resFromSrv);
	}
	Check(resFromSrv != nullptr, "Test2: post-radar 2D HUD must still trigger msaa2d for sharp text");

	std::vector<Bgra8> px;
	Check(ReadbackBgra(dev, ctx, outTex, px), "Test2: Readback failed");
	if (!px.empty()) {
		VerifyCirclePixels("Test2_Msaa4xDrawUP", px);
		const Bgra8 hud = px[2u * kW + 2u];
		Check(hud.g >= 220u && hud.r <= 10u,
		      "[Test2_Msaa4xDrawUP] Post-radar HUD (2,2) must be green, got (%u,%u,%u)", hud.r, hud.g, hud.b);
	}
	if (resFromSrv) resFromSrv->Release();
	tp.Release();
}

void Test3_TightDeltaRhwCoplanarBias(ID3D11Device *dev, ID3D11DeviceContext *ctx, mc::gfx::D3D11Executor &exec)
{
	TargetPair tp{};
	Check(tp.Create(dev, 1u), "Test3: TargetPair(1x) create failed");
	if (!tp.rtv) return;

	mc::gfx::FrameCmdBuffer buf;
	buf.Reset(30u);
	EmitFramePrologue(buf, tp);
	EmitGtaRadarMask(buf);
	// Tight depth delta (1e-6f < 64 ULPs = 3.81e-6f): if coplanarOv leaks onto RHW, map passes Z-test in corners!
	EmitRadarMapQuad(buf, 1.0e-6f);

	exec.Execute(buf, false, nullptr, tp.rtv);

	std::vector<Bgra8> px;
	Check(ReadbackBgra(dev, ctx, tp.colorTex, px), "Test3: Readback failed");
	if (!px.empty()) VerifyCirclePixels("Test3_TightDeltaRhwBias", px);
	tp.Release();
}

} // namespace

int main()
{
	ID3D11Device *dev = nullptr;
	ID3D11DeviceContext *ctx = nullptr;
	D3D_FEATURE_LEVEL fl{};
	const D3D_FEATURE_LEVEL fls[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
	HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, fls, 2, D3D11_SDK_VERSION, &dev, &fl, &ctx);
	if (FAILED(hr) || !dev || !ctx) {
		fprintf(stderr, "[FAIL] D3D11CreateDevice(WARP) failed hr=0x%08lX\n", static_cast<unsigned long>(hr));
		return 1;
	}

	mc::gfx::D3D11Executor exec;
	if (!exec.Init(dev, ctx)) {
		fprintf(stderr, "[FAIL] D3D11Executor::Init failed\n");
		ctx->Release(); dev->Release();
		return 1;
	}

	Test1_ReplayTurningRadarMask(dev, ctx, exec);
	Test2_Msaa4xDrawUpRadarMask(dev, ctx, exec);
	Test3_TightDeltaRhwCoplanarBias(dev, ctx, exec);

	exec.Shutdown();
	ctx->Release();
	dev->Release();

	if (g_fails != 0) {
		fprintf(stderr, "radar_zmask: %d failure(s)\n", g_fails);
		return 1;
	}
	printf("radar_zmask: PASS (ReplayTurn45deg + Msaa4xDrawUP + TightDeltaRhwBias)\n");
	return 0;
}
