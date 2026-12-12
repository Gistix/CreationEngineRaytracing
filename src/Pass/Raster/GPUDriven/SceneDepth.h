#pragma once

#include <PCH.h>

#include "Pass/RenderPass.h"
#include "RasterContext.h"

namespace Pass::Raster::GPUDriven
{
	// Main camera depth prepass with two phase occlusion culling; owns the GPU driven raster context.
	// Runs after TransformComposition (GPU local transforms) and before ShadowDepth / DeferredGBuffer.
	class SceneDepth : public RenderPass
	{
		eastl::unique_ptr<Context> m_Context;

	public:
		SceneDepth(Renderer* renderer);

		Context* GetContext() const { return m_Context.get(); }

		virtual void CreatePipeline() override;
		virtual void ResolutionChanged(uint2 resolution) override;
		virtual void SceneTexturesChanged() override { m_Context->SceneTexturesChanged(); }
		virtual void ReloadShaders() override { CreatePipeline(); }

		virtual void Execute(nvrhi::ICommandList* commandList) override;
	};
}
