#pragma once

namespace Util
{
	namespace Culling
	{
		bool ShouldCull(RE::BSGeometry* geometry);

#if defined(FALLOUT4)
		// Whether the pass's whole technique is culled, only looks at the shader type
		bool ShouldCullTechnique(RE::BSRenderPass* pass);

		// Whether a single pass is culled, adds per pass checks (refraction, eyes) on top of the technique
		bool ShouldCullPass(RE::BSRenderPass* pass);

		// Whether geometry is kept out of the accumulator (main scene and shadow maps), before any render pass is created
		bool ShouldCullRegistration(RE::BSShaderAccumulator* accumulator, RE::BSGeometry* geometry);

		// Whether the raster draws the geometry's prepass depth, G-buffer and shadow maps.
		// Mirrors Classify in shaders/GPUDriven/Cull.hlsl; geometry CERT has no mesh for stays with the game.
		bool ShouldCullForRaster(RE::BSGeometry* geometry);

		// Whether a shadow light's caster walk (scene culling and registration) is skipped entirely: the game then
		// renders the light's shadow maps empty (clear and matrices only). Every shadow light while the path tracing or
		// raster cull applies, except the sun while its godray cascades still need the game's casters.
		bool ShouldSkipShadowCasters(const RE::BSShadowLight* light);

		// Precomputed visibility walks: culled geometry never reaches the visible list (like Skyrim's AppendVirtual hook).
		// While godray cascades render, shadow casters and receivers are kept as the game computes them.
		namespace Previs
		{
			enum class Walk
			{
				kMain,
				kShadowCaster
			};

			enum class CullMode
			{
				kNone,  // Original
				kSkip,  // Culled geometry skips its test, counts as visible
				kTest   // Culled geometry is tested, only for the shadow receiver bounds
			};

			CullMode GetCullMode(Walk walk, bool collectsBounds);

			// std::nullopt when the original walk handles the object
			std::optional<bool> TestCulledObject(Walk walk, RE::NiAVObject* object, void* occlusion, RE::BSPrecomputedVisibility::VisibleBounds* bounds);

			// One BSFadeNode flattened geometry entry
			void TestFadeGeometry(Walk walk, CullMode mode, RE::BSPrecomputedVisibility::FadeGeometryContext* context, const RE::BSFadeNode::FlattenedGeometryData& entry);
		}
#endif
	}
}