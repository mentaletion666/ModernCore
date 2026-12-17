// Copyright (c) 2026 Softik Inquisitor (https://t.me/softik_inquisitor). SPDX-License-Identifier: CC-BY-NC-SA-4.0 (see LICENSE).
// Regression test: compiles & reflects all 61 ModernCore HLSL shaders (register & CB size contracts)
// and verifies real D3D9 SM 2.0/3.0 -> D3D11 shader transpilation on D3D11 WARP.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <d3d11shader.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "dxguid.lib")

#include "core/config.h"
#include "core/log.h"
#include "gfx/d3d11_cmd_stream.h"
#include "gfx/d3d11_shaders.h"
#include "gfx/retained_gpu.h"

namespace mc {

Config g_cfg{};
const char *PluginDir() { return ""; }
void LogInfo(const char *, ...) {}
void LogWarn(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fprintf(stderr, "  [LogWarn] ");
	vfprintf(stderr, fmt, ap);
	fprintf(stderr, "\n");
	va_end(ap);
}
void LogError(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fprintf(stderr, "  [LogError] ");
	vfprintf(stderr, fmt, ap);
	fprintf(stderr, "\n");
	va_end(ap);
}

namespace gfx {

bool CompileHlsl(const char *src, size_t len, const char *entry, const char *profile,
                 std::vector<uint8_t> &outDxbc, bool silent)
{
	ID3DBlob *code = nullptr, *err = nullptr;
	const HRESULT hr = D3DCompile(src, len, entry, nullptr, nullptr, entry, profile,
	                              D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
	if (FAILED(hr) || !code) {
		if (!silent && err) {
			fprintf(stderr, "  [CompileHlsl FAIL %s/%s] %.*s\n", entry, profile,
			        static_cast<int>(err->GetBufferSize()), static_cast<const char *>(err->GetBufferPointer()));
		}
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

// Include the REAL D3D9->D3D11 shader transpiler directly into the test binary.
#include "../src/gfx/d3d11_shader_transpile.cpp"

namespace {

int g_fails = 0;

void Check(bool cond, const char *fmt, ...)
{
	if (!cond) {
		++g_fails;
		va_list ap;
		va_start(ap, fmt);
		fprintf(stderr, "[FAIL] ");
		vfprintf(stderr, fmt, ap);
		fprintf(stderr, "\n");
		va_end(ap);
	}
}

std::string ReadWholeFile(const char *path)
{
	std::ifstream f(path, std::ios::binary);
	if (!f) return {};
	std::ostringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

std::string ExtractRaw(const std::string &src, const char *marker, const char *delim)
{
	const size_t p = src.find(marker);
	if (p == std::string::npos) return {};
	const std::string open = std::string("R\"") + delim + "(";
	const std::string close = std::string(")") + delim + "\"";
	size_t s = src.find(open, p);
	if (s == std::string::npos) return {};
	s += open.size();
	const size_t e = src.find(close, s);
	if (e == std::string::npos) return {};
	return src.substr(s, e - s);
}

struct BindingExpect {
	const char *name;
	UINT        slot;
	UINT        cbSize; // 0 if not a cbuffer or don't check exact size
};

void VerifyShaderReflection(const char *entry, const char *profile, const std::string &src,
                            const std::vector<BindingExpect> &expects)
{
	std::vector<uint8_t> dxbc;
	if (!mc::gfx::CompileHlsl(src.data(), src.size(), entry, profile, dxbc, false)) {
		Check(false, "%s (%s): D3DCompile failed", entry, profile);
		return;
	}

	ID3D11ShaderReflection *refl = nullptr;
	const HRESULT hr = D3DReflect(dxbc.data(), dxbc.size(), IID_ID3D11ShaderReflection,
	                              reinterpret_cast<void **>(&refl));
	if (FAILED(hr) || !refl) {
		Check(false, "%s (%s): D3DReflect failed (hr=0x%08X)", entry, profile, static_cast<unsigned>(hr));
		return;
	}

	D3D11_SHADER_DESC sd{};
	refl->GetDesc(&sd);

	for (UINT i = 0; i < sd.BoundResources; ++i) {
		D3D11_SHADER_INPUT_BIND_DESC bd{};
		if (FAILED(refl->GetResourceBindingDesc(i, &bd))) continue;
		for (const auto &exp : expects) {
			if (strcmp(bd.Name, exp.name) == 0) {
				Check(bd.BindPoint == exp.slot,
				      "%s (%s): resource '%s' bound at slot %u, expected %u (REGISTER DRIFT!)",
				      entry, profile, bd.Name, bd.BindPoint, exp.slot);
				if (exp.cbSize != 0u && bd.Type == D3D_SIT_CBUFFER) {
					ID3D11ShaderReflectionConstantBuffer *cb = refl->GetConstantBufferByName(bd.Name);
					D3D11_SHADER_BUFFER_DESC cbd{};
					if (cb && SUCCEEDED(cb->GetDesc(&cbd))) {
						Check(cbd.Size == exp.cbSize,
						      "%s (%s): cbuffer '%s' size=%u bytes, expected C++ sizeof=%u bytes",
						      entry, profile, bd.Name, cbd.Size, exp.cbSize);
					}
				}
			}
		}
	}
	refl->Release();
}

void TestAllBuiltinShaders()
{
	const std::string ffpFile  = ReadWholeFile("src\\gfx\\d3d11_shaders.cpp");
	const std::string retFile  = ReadWholeFile("src\\gfx\\retained_shaders.cpp");
	const std::string hbaoFile = ReadWholeFile("src\\gfx\\hbao_pass.cpp");
	const std::string skyFile  = ReadWholeFile("src\\gfx\\sky_fx_pass.cpp");
	const std::string wtFile   = ReadWholeFile("src\\gfx\\world_text_gpu.cpp");
	const std::string ovFile   = ReadWholeFile("src\\ui\\overlay_renderer.cpp");

	const std::string ffpVs  = ExtractRaw(ffpFile,  "kFfpVsHlsl",          "HLSL");
	const std::string ffpPs  = ExtractRaw(ffpFile,  "kFfpPsHlsl",          "HLSL");
	const std::string ret1A  = ExtractRaw(retFile,  "kRetainedHlslPart1A", "HLSL");
	const std::string ret1B  = ExtractRaw(retFile,  "kRetainedHlslPart1B", "HLSL");
	const std::string ret2   = ExtractRaw(retFile,  "kRetainedHlslPart2",  "HLSL");
	const std::string retAll = ret1A + "\n" + ret1B + "\n" + ret2;
	const std::string hbao   = ExtractRaw(hbaoFile, "kHbaoHlsl",           "HLSL");
	const std::string hbaoMs = ExtractRaw(hbaoFile, "kHbaoMsHlsl",         "HLSL");
	const std::string skyFx  = ExtractRaw(skyFile,  "kSkyFxHlsl",          "HLSL");
	const std::string skyMs  = ExtractRaw(skyFile,  "kSkyFxMsHlsl",        "HLSL");
	const std::string wtSrc  = ExtractRaw(wtFile,   "kWorldTextShaderSrc", "");
	const std::string ovSrc  = ExtractRaw(ovFile,   "kUiSdfShaderSrc",     "");

	Check(!ffpVs.empty() && !ffpPs.empty(), "Extract FFP HLSL");
	Check(!ret1A.empty() && !ret1B.empty() && !ret2.empty(), "Extract Retained HLSL");
	Check(!hbao.empty() && !hbaoMs.empty(), "Extract HBAO HLSL");
	Check(!skyFx.empty() && !skyMs.empty(), "Extract SkyFx HLSL");
	Check(!wtSrc.empty() && !ovSrc.empty(), "Extract WorldText/Overlay HLSL");
	if (g_fails > 0) return;

	const std::vector<BindingExpect> kFfpVsExpect = {
		{ "FfpVsFrameCB",    0u, static_cast<UINT>(sizeof(mc::gfx::FfpVsFrameCB)) },
		{ "FfpVsDrawCB",     1u, static_cast<UINT>(sizeof(mc::gfx::FfpVsDrawCB)) },
		{ "FfpVsTexCB",      2u, 256u },
		{ "D3D9VsReproj",    3u, 80u },
		{ "World2DAnchorCB", 4u, 8192u },
		{ "g_passMotions",   7u, 0u },
	};
	const std::vector<BindingExpect> kFfpPsExpect = {
		{ "FfpPsCB", 0u, 112u },
		{ "PsCfCB",  2u, 16u },
		{ "g_tex0",  0u, 0u },
		{ "g_tex1",  1u, 0u },
		{ "g_tex2",  2u, 0u },
		{ "g_tex3",  3u, 0u },
		{ "g_smp0",  0u, 0u },
		{ "g_smp1",  1u, 0u },
		{ "g_smp2",  2u, 0u },
		{ "g_smp3",  3u, 0u },
	};
	const std::vector<BindingExpect> kRetExpect = {
		{ "RetainedFrameCB", 0u, 368u },
		{ "RetainedCsCB",    1u, 48u },
		{ "g_draws",         0u, 0u },
		{ "g_bonePalette",   1u, 0u },
		{ "g_texArray",      2u, 0u },
		{ "g_texSingle",     3u, 0u },
		{ "g_megaVbRaw",     4u, 0u },
		{ "g_texEnv",        5u, 0u },
		{ "g_motions",       7u, 0u },
		{ "g_smpLinear",     0u, 0u },
	};

	const char *kFfpVsEntries[] = { "VsFfp3D", "VsFfpRHW" };
	for (const char *e : kFfpVsEntries)
		VerifyShaderReflection(e, "vs_5_0", ffpVs, kFfpVsExpect);

	const char *kFfpPsEntries[] = {
		"PsFfp", "PsFfpATMsaa", "PsFfpTexModNoAT", "PsFfpTexModAT", "PsFfpTexModATMsaa",
		"PsFfpTexOnlyNoAT", "PsFfpColorNoAT", "PsFfpColorAT", "PsFfpTfacNoAT",
		"PsFfpTfacTexAlphaAT", "PsFfpConstTexAlpha", "PsFfpCarEnvNoAT", "PsFfpCarEnvAT",
		"PsBlit", "PsBlitGamma", "PsSolid", "PsHudComp"
	};
	for (const char *e : kFfpPsEntries)
		VerifyShaderReflection(e, "ps_5_0", ffpPs, kFfpPsExpect);

	const char *kFfpBlitVs[] = { "VsBlit", "VsBlitRect", "VsHudTile" };
	for (const char *e : kFfpBlitVs)
		VerifyShaderReflection(e, "vs_5_0", ffpPs, {});

	const char *kRetVs[] = {
		"VsRetainedRigid", "VsRetainedMerged", "VsRetainedMergedOpaque",
		"VsRetainedMergedCutout", "VsRetainedSkinned", "VsRetainedIm3D"
	};
	for (const char *e : kRetVs)
		VerifyShaderReflection(e, "vs_5_0", retAll, kRetExpect);

	const char *kRetPs[] = {
		"PsRetainedArray", "PsRetainedArrayMsaa", "PsRetainedSingle", "PsRetainedSingleMsaa",
		"PsRetainedArrayOpaque", "PsRetainedArrayMergedOpaque", "PsRetainedArrayMergedCutout",
		"PsRetainedArrayMergedCutoutMsaa", "PsRetainedSingleOpaque", "PsRetainedArrayCar",
		"PsRetainedSingleCar", "PsRetainedIm3D", "PsRetainedIm3DOpaque"
	};
	for (const char *e : kRetPs)
		VerifyShaderReflection(e, "ps_5_0", retAll, kRetExpect);

	const char *kRetCs[] = {
		"CsHiZInit4Mips", "CsHiZDown3Mips", "CsCullDraws",
		"CsCullSuperBuckets", "CsPackMergedRefs", "CsPackStaticRefs"
	};
	for (const char *e : kRetCs)
		VerifyShaderReflection(e, "cs_5_0", retAll, kRetExpect);

	const struct { const char *e; const char *p; const std::string *s; } kExtra[] = {
		{ "VsFull",      "vs_4_0", &hbao },
		{ "PsLinZ",      "ps_4_0", &hbao },
		{ "PsDownZ",     "ps_4_0", &hbao },
		{ "PsHbaoMed",   "ps_4_0", &hbao },
		{ "PsHbaoHi",    "ps_4_0", &hbao },
		{ "PsBlur",      "ps_4_0", &hbao },
		{ "PsApply",     "ps_4_0", &hbao },
		{ "PsLinZMs",    "ps_4_1", &hbaoMs },
		{ "PsApplyMs",   "ps_4_1", &hbaoMs },
		{ "VsSkyFx",     "vs_4_0", &skyFx },
		{ "PsSkyFx",     "ps_4_0", &skyFx },
		{ "PsSkyFxMs",   "ps_4_1", &skyMs },
		{ "WtVSMain",    "vs_4_0", &wtSrc },
		{ "WtPSOutline", "ps_4_0", &wtSrc },
		{ "WtPSMain",    "ps_4_0", &wtSrc },
		{ "OvVSMain",    "vs_4_0", &ovSrc },
		{ "OvPSMain",    "ps_4_0", &ovSrc },
	};
	for (const auto &it : kExtra)
		VerifyShaderReflection(it.e, it.p, *it.s, {});
}

bool CompileD3D9Bytecode(const char *hlsl, const char *profile, std::vector<DWORD> &outDwords)
{
	ID3DBlob *code = nullptr, *err = nullptr;
	const HRESULT hr = D3DCompile(hlsl, strlen(hlsl), "d3d9_test", nullptr, nullptr, "main", profile, 0, 0, &code, &err);
	if (FAILED(hr) || !code) {
		if (err) fprintf(stderr, "  [D3D9 Compile %s] %.*s\n", profile,
		                 static_cast<int>(err->GetBufferSize()), static_cast<const char *>(err->GetBufferPointer()));
		if (code) code->Release();
		if (err) err->Release();
		return false;
	}
	const size_t n = code->GetBufferSize() / sizeof(DWORD);
	outDwords.resize(n);
	memcpy(outDwords.data(), code->GetBufferPointer(), n * sizeof(DWORD));
	code->Release();
	if (err) err->Release();
	return true;
}

void ReleaseTranspiled(mc::gfx::TranspiledShader &ts)
{
	if (ts.vs) { ts.vs->Release(); ts.vs = nullptr; }
	if (ts.ps) { ts.ps->Release(); ts.ps = nullptr; }
	if (ts.psAlphaTest) { ts.psAlphaTest->Release(); ts.psAlphaTest = nullptr; }
}

void TestD3D9TranspilerOnWarp()
{
	ID3D11Device *dev = nullptr;
	ID3D11DeviceContext *ctx = nullptr;
	const D3D_FEATURE_LEVEL reqFl = D3D_FEATURE_LEVEL_11_0;
	D3D_FEATURE_LEVEL gotFl = D3D_FEATURE_LEVEL_11_0;
	const HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
	                                     &reqFl, 1, D3D11_SDK_VERSION, &dev, &gotFl, &ctx);
	Check(SUCCEEDED(hr) && dev && ctx, "Create D3D11 WARP device (hr=0x%08X)", static_cast<unsigned>(hr));
	if (!dev) return;

	// Case 1: SM 2.0 VS with MVP transform + fog output (typical SkyGFX/Amazing/GTA custom VS)
	{
		static const char kVs20Fog[] = R"(
			float4x4 mWVP : register(c0);
			float4 fogP : register(c4);
			struct In { float4 pos : POSITION; float4 col : COLOR0; float2 uv : TEXCOORD0; };
			struct Out { float4 pos : POSITION; float4 col : COLOR0; float2 uv : TEXCOORD0; float fog : FOG; };
			Out main(In i) {
				Out o;
				o.pos = mul(i.pos, mWVP);
				o.col = i.col;
				o.uv = i.uv;
				o.fog = saturate((fogP.y - o.pos.w) * fogP.z);
				return o;
			}
		)";
		std::vector<DWORD> bc;
		Check(CompileD3D9Bytecode(kVs20Fog, "vs_2_0", bc), "Compile SM 2.0 Fog VS");
		mc::gfx::TranspiledShader ts{};
		Check(mc::gfx::TranspileD3D9Shader(dev, bc.data(), bc.size(), ts), "Transpile SM 2.0 Fog VS");
		Check(ts.vs != nullptr && !ts.isPixelShader && ts.wroteFog, "SM 2.0 Fog VS flags (wroteFog=%d)", ts.wroteFog ? 1 : 0);
		Check(ts.maxConstF >= 5u, "SM 2.0 Fog VS maxConstF=%u", ts.maxConstF);
		ReleaseTranspiled(ts);
	}

	// Case 2: SM 3.0 Skinned VS with relative bone indexing (a0.x)
	{
		static const char kVs30Skin[] = R"(
			float4x4 mVP : register(c0);
			float4 bones[48] : register(c4);
			struct In { float4 pos : POSITION; float4 idx : BLENDINDICES; float4 w : BLENDWEIGHT; float2 uv : TEXCOORD0; };
			struct Out { float4 pos : POSITION; float2 uv : TEXCOORD0; };
			Out main(In i) {
				Out o;
				int b0 = (int)i.idx.x * 3;
				float3 p;
				p.x = dot(i.pos, bones[b0 + 0]);
				p.y = dot(i.pos, bones[b0 + 1]);
				p.z = dot(i.pos, bones[b0 + 2]);
				o.pos = mul(float4(p, 1.0), mVP);
				o.uv = i.uv;
				return o;
			}
		)";
		std::vector<DWORD> bc;
		Check(CompileD3D9Bytecode(kVs30Skin, "vs_3_0", bc), "Compile SM 3.0 Skinned VS");
		mc::gfx::TranspiledShader ts{};
		Check(mc::gfx::TranspileD3D9Shader(dev, bc.data(), bc.size(), ts), "Transpile SM 3.0 Skinned VS");
		Check(ts.vs != nullptr && ts.usesRelativeConst, "SM 3.0 Skinned VS relative const");
		ReleaseTranspiled(ts);
	}

	// Case 3: SM 2.0 PS with tex2D + diffuse modulation + clip (texkill)
	{
		static const char kPs20[] = R"(
			sampler2D s0 : register(s0);
			float4 tint : register(c0);
			float4 main(float4 col : COLOR0, float2 uv : TEXCOORD0) : COLOR0 {
				float4 t = tex2D(s0, uv) * col * tint;
				clip(t.a - 0.25);
				return t;
			}
		)";
		std::vector<DWORD> bc;
		Check(CompileD3D9Bytecode(kPs20, "ps_2_0", bc), "Compile SM 2.0 texkill PS");
		mc::gfx::TranspiledShader ts{};
		Check(mc::gfx::TranspileD3D9Shader(dev, bc.data(), bc.size(), ts), "Transpile SM 2.0 texkill PS");
		Check(ts.ps != nullptr && ts.psAlphaTest != nullptr, "SM 2.0 PS + AlphaTest variant created");
		Check((ts.samplerMask & 1u) != 0u, "SM 2.0 PS samplerMask=0x%X", ts.samplerMask);
		ReleaseTranspiled(ts);
	}

	// Case 4: SM 3.0 PS with 2 samplers + VFACE (two-sided foliage / car env)
	{
		static const char kPs30[] = R"(
			sampler2D s0 : register(s0);
			sampler2D s1 : register(s1);
			float4 envP : register(c0);
			float4 main(float4 col : COLOR0, float2 uv0 : TEXCOORD0, float2 uv1 : TEXCOORD1, float face : VFACE) : COLOR0 {
				float4 base = tex2D(s0, uv0) * col;
				float4 env = tex2D(s1, uv1) * envP.x;
				float signF = (face > 0.0) ? 1.0 : 0.7;
				return float4(base.rgb * signF + env.rgb, base.a);
			}
		)";
		std::vector<DWORD> bc;
		Check(CompileD3D9Bytecode(kPs30, "ps_3_0", bc), "Compile SM 3.0 2-sampler VFACE PS");
		mc::gfx::TranspiledShader ts{};
		Check(mc::gfx::TranspileD3D9Shader(dev, bc.data(), bc.size(), ts), "Transpile SM 3.0 2-sampler VFACE PS");
		Check(ts.ps != nullptr && ts.psAlphaTest != nullptr, "SM 3.0 PS + AlphaTest variant created");
		Check((ts.samplerMask & 3u) == 3u, "SM 3.0 PS samplerMask=0x%X (expected bits 0+1)", ts.samplerMask);
		ReleaseTranspiled(ts);
	}

	ctx->Release();
	dev->Release();
}

} // namespace

int main()
{
	TestAllBuiltinShaders();
	TestD3D9TranspilerOnWarp();
	if (g_fails != 0) {
		fprintf(stderr, "shader_reflection: FAILED (%d errors)\n", g_fails);
		return 1;
	}
	printf("shader_reflection: PASS (61 built-in shaders reflected + 4 D3D9 SM2/SM3 transpiler WARP cases)\n");
	return 0;
}
