#pragma once

#include <PCH.h>

#include "CameraData.hlsli"
#include "RasterView.hlsli"
#include "Types/RasterSettings.h"

namespace Pass::Raster::GPUDriven
{
	inline constexpr uint32_t kMaxViews = 1 + kMaxRasterShadowViews;

	// One CERT shadow depth slice per engine (depth-stencil target, array slice) pair
	struct ShadowSlice
	{
		uint32_t depthStencilTarget = 0;
		uint32_t arraySlice = 0;
	};

	struct ViewSet
	{
		// views[0] is the main camera, shadow views follow in RasterOutputs::shadowViews order
		eastl::fixed_vector<RasterView, kMaxViews, false> views;
		eastl::fixed_vector<ShadowSlice, kMaxRasterShadowViews, false> slices;
		RasterOutputs outputs;
		// BSShaderAccumulator of every shadow view rendered: the game's registrations into these are culled
		eastl::fixed_vector<const void*, kMaxRasterShadowViews, false> shadowAccumulators;
	};

	// Main camera from CameraData; Fallout 4 sun cascades and spot light maps from the world ShadowSceneNode.
	// The engine has already fit this frame's cascades when the caller runs Execute (before the deferred prepass).
	void GatherViews(const CameraData& camera, const RasterSettings& settings, uint2 renderSize, uint32_t maxSlices, ViewSet& out);
}
