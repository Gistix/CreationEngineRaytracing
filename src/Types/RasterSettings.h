#pragma once

// Raster: CERT draws the main depth prepass, the deferred G-buffer and the sun, spot and omni light shadow maps of the
// geometry it owns, and the game skips those draws. The caller (Community Shaders) owns every texture shared with D3D11 and writes CERT's
// depth back into the engine's depth-stencil targets.
// Mirrored by the caller: keep the layouts in sync.

struct RasterSettings
{
	bool Enabled = false;
	// Two phase HiZ occlusion culling of the main view
	bool OcclusionCulling = true;
};

// ID3D12Resource of textures the caller shares with D3D11 (as SetSharedTextures), opened on CERT's device.
// G-buffer targets: the engine's prepass formats, render target flag, screen size.
// Depth targets: R32_FLOAT, unordered access flag. The shadow views CERT reports share the slices of the shadow depth.
// Without a shadow depth the game renders its own shadow maps.
struct RasterTargets
{
	void* albedo = nullptr;
	void* normal = nullptr;
	void* material = nullptr;
	void* auxA = nullptr;
	void* specTint = nullptr;
	void* motionVectors = nullptr;
	void* depth = nullptr;
	void* shadowDepth = nullptr;
};

inline constexpr uint32_t kMaxRasterShadowViews = 32;

// One shadow view: CERT rendered it into slice `slice` of RasterTargets::shadowDepth at `source`, at `scale` of its size
// in the engine's target (below 1 when the maps would not fit otherwise). The caller writes it to `viewport`, the part of
// the target the engine gave the light's map, in the engine's depth-stencil target `depthStencilTarget`, array slice
// `arraySlice`, during the owning light's shadow render (after the game's clear).
struct RasterShadowView
{
	void* light = nullptr;  // RE::BSShadowLight*, to match the caller's shadow light render hook
	uint32_t depthStencilTarget = 0;
	uint32_t arraySlice = 0;
	uint32_t slice = 0;
	int32_t viewport[4]{};  // left, right, top, bottom (top < bottom)
	int32_t source[4]{};    // same
	float scale = 1.0f;
};

// Valid after Execute, for the frame Execute rendered. The sun's cascades are not in it when CERT puts them into the
// engine's shadow maps itself.
struct RasterOutputs
{
	uint32_t shadowViewCount = 0;
	RasterShadowView shadowViews[kMaxRasterShadowViews]{};
};
