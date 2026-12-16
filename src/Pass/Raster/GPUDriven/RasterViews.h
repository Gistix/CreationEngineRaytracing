#pragma once

#include <PCH.h>

#include "CameraData.hlsli"
#include "RasterView.hlsli"
#include "Types/RasterSettings.h"

namespace Pass::Raster::GPUDriven
{
	inline constexpr uint32_t kMaxViews = 1 + kMaxRasterShadowViews;

	// Where the shadow views draw
	struct ShadowTargets
	{
		// Extent of the slices, the engine's shadow map target size
		uint2 size{};
		// Slices of CERT's shadow depth array
		uint32_t slices = 0;
		// Slices of the engine's own shadow array, 0 when the sun's cascades cannot be copied into it
		uint32_t sunSlices = 0;
	};

	struct ViewSet
	{
		// views[0] is the main camera, shadow views follow: the sun's cascades, then the spot lights
		eastl::fixed_vector<RasterView, kMaxViews, false> views;
		// Slices of CERT's shadow depth array in use. One per map: the engine draws every spot light into the same slice
		// of its target (the first cascade's), one light at a time.
		uint32_t numSlices = 0;
		// Slices of the engine's shadow array the sun's cascades are copied into
		uint32_t sunSliceMask = 0;
		// The shadow views left for the caller to copy
		RasterOutputs outputs;
		// BSShaderAccumulator of every shadow view rendered: the game's registrations into these are culled
		eastl::fixed_vector<const void*, kMaxRasterShadowViews, false> shadowAccumulators;
	};

	// Main camera from CameraData; Fallout 4 sun cascades and spot light maps from the world ShadowSceneNode.
	// The caller fits the sun's cascades first (Hooks::UpdateSunShadowCamerasEarly); spot light maps are a frame behind.
	void GatherViews(const CameraData& camera, const RasterSettings& settings, uint2 renderSize, const ShadowTargets& shadowTargets, ViewSet& out);
}
