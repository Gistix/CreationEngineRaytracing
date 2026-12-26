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
		// Slices of the engine's own shadow array, 0 when nothing can be copied into it
		uint32_t sunSlices = 0;
	};

	// Part of a depth target's slice
	struct DepthRegion
	{
		uint2 offset{};
		uint2 size{};
		uint32_t slice = 0;
	};

	struct ViewSet
	{
		// views[0] is the main camera, shadow views follow: the sun's cascades, then the spot and omni lights
		eastl::fixed_vector<RasterView, kMaxViews, false> views;
		// Per view, whether its projection mirrors the winding
		std::array<bool, kMaxViews> mirrored{};
		// Per view, the part of the viewport to draw, all of it when empty
		std::array<std::optional<nvrhi::Rect>, kMaxViews> scissors{};
		// Per view, whether it is copied into the engine's shadow array, RasterView::Slice is a slice of that one then
		std::array<bool, kMaxViews> direct{};
		// Slices of CERT's shadow depth array the sun's cascades take, the spot and omni light maps are packed into the others
		uint32_t numSlices = 0;
		// Slices of the engine's shadow array the sun's cascades are copied into
		uint32_t sunSliceMask = 0;
		// The spot or omni light copied there instead, and its slices
		const void* directLight = nullptr;
		uint32_t directLightSliceMask = 0;
		// Views packed into CERT's shadow depth array, by index in `views` and in `outputs`
		struct PackedView
		{
			uint32_t view;
			uint32_t output;
		};
		eastl::fixed_vector<PackedView, kMaxRasterShadowViews, false> packedViews;
		// The shadow views left for the caller to copy
		RasterOutputs outputs;
		// BSShaderAccumulator of every shadow view rendered: the game's registrations into these are culled
		eastl::fixed_vector<const void*, kMaxRasterShadowViews, false> shadowAccumulators;
	};

	// Main camera from CameraData; Fallout 4 sun cascades and spot light maps from the world ShadowSceneNode.
	// The caller fits the shadow cameras first (Hooks::UpdateShadowCamerasEarly).
	void GatherViews(const CameraData& camera, const RasterSettings& settings, uint2 renderSize, const ShadowTargets& shadowTargets, ViewSet& out);
}
