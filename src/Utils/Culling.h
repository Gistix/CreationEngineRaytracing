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

		// Whether the sun shadow casters are still needed by the godray cascades
		bool KeepsGodrayCasters();
#endif
	}
}