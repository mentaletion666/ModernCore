// Copyright (c) 2026 Softik Inquisitor (https://t.me/softik_inquisitor). SPDX-License-Identifier: CC-BY-NC-SA-4.0 (see LICENSE).
#pragma once

#include <d3d9.h>
#include <d3d11.h>
#include <stdint.h>

namespace mc::gfx {

struct SkyFxEnvState {
	float   clockHours    = 12.0f;
	int32_t oldWeather    = 0;
	int32_t newWeather    = 0;
	float   weatherInterp = 0.0f;
	float   rain          = 0.0f;
	float   wetRoads      = 0.0f;
	float   underWater    = 0.0f;
	float   fogStart      = 95.0f;
	float   sunDir[3]     = { 0.3f, 0.5f, 0.8f };
	float   skyTop[3]     = { 0.35f, 0.55f, 0.90f };
	float   skyBot[3]     = { 0.65f, 0.78f, 0.95f };
	bool    customWeather = false;
	bool    inInterior    = false;
	bool    sheltered     = false;
	bool    frontEndMenu  = false;
	bool    valid         = false;
};

SkyFxEnvState CaptureGtaSkyEnv(const float camPos[3], bool menuActive);

// Native D3D11 screen-space Sky, Volumetric Clouds, Light Shafts, Height Fog, Atmosphere & WeatherFX pass.
// Runs at the 3D->2D boundary before HUD; allocates zero VRAM when all 5 features are OFF.
class SkyFxPass {
public:
	bool Init(ID3D11Device *dev);
	void Shutdown();
	void ReleaseRuntimeTargets() { ReleaseTargets(); }

	void Apply(ID3D11DeviceContext *ctx,
	           ID3D11Resource *colorRes,
	           ID3D11RenderTargetView *colorRtv,
	           ID3D11DepthStencilView *curDsv,
	           ID3D11ShaderResourceView *depthSrv,
	           const D3DVIEWPORT9 &vp,
	           uint32_t rtW,
	           uint32_t rtH,
	           const D3DMATRIX &view,
	           const D3DMATRIX &proj,
	           float projScale,
	           const SkyFxEnvState &env,
	           float fogEnd,
	           bool recordingCl = false,
	           bool *outClUsed = nullptr,
	           bool *outClAbort = nullptr);

	void UpdateReplayClCbs(ID3D11DeviceContext *immCtx,
	                       const D3DMATRIX *liveViewOverride,
	                       float projScale,
	                       bool firstUpload,
	                       uint32_t *outMaps = nullptr);

private:
	bool EnsureShaders();
	bool EnsureColorCopy(const D3D11_TEXTURE2D_DESC &srcDesc);
	void ReleaseTargets();

	ID3D11Device             *m_dev        = nullptr;
	bool                      m_shadersOk  = false;
	bool                      m_shaderErr  = false;

	ID3D11VertexShader       *m_vsSkyFx    = nullptr;
	ID3D11PixelShader        *m_psSkyFx    = nullptr;
	ID3D11PixelShader        *m_psSkyFxMs  = nullptr;
	ID3D11Buffer             *m_cbSkyFx    = nullptr;
	ID3D11SamplerState       *m_smpPoint   = nullptr;
	ID3D11SamplerState       *m_smpLinear  = nullptr;
	ID3D11BlendState         *m_blendOff   = nullptr;
	ID3D11DepthStencilState  *m_dsOff      = nullptr;
	ID3D11RasterizerState    *m_rsNoCull   = nullptr;

	ID3D11Texture2D          *m_colorCopyTex = nullptr;
	ID3D11ShaderResourceView *m_colorCopySrv = nullptr;
	uint32_t                  m_copyW        = 0u;
	uint32_t                  m_copyH        = 0u;
	DXGI_FORMAT               m_copyFmt      = DXGI_FORMAT_UNKNOWN;
	uint32_t                  m_copySamples  = 0u;

	uint32_t                  m_frameIdx     = 0u;
	uint64_t                  m_startQpc     = 0u;
	uint64_t                  m_qpcFreq      = 0u;

	D3DMATRIX                 m_clView{};
	D3DMATRIX                 m_clProj{};
	SkyFxEnvState             m_clEnv{};
	uint32_t                  m_clRtW        = 0u;
	uint32_t                  m_clRtH        = 0u;
	float                     m_clFogEnd     = 0.0f;
	bool                      m_clIsMsaa     = false;
};

} // namespace mc::gfx
