#include "SceneDepth.h"
#include "Renderer.h"

namespace Pass::Raster::GPUDriven
{
	SceneDepth::SceneDepth(Renderer* renderer) :
		RenderPass(renderer),
		m_Context(eastl::make_unique<Context>(renderer))
	{
	}

	void SceneDepth::CreatePipeline()
	{
		m_Context->CreatePipelines();
	}

	void SceneDepth::ResolutionChanged([[maybe_unused]] uint2 resolution)
	{
		m_Context->ResolutionChanged();
	}

	void SceneDepth::Execute(nvrhi::ICommandList* commandList)
	{
		if (!m_Context->BeginFrame(commandList))
			return;

		auto* depth = m_Context->GetMainDepth();
		auto* framebuffer = m_Context->GetMainDepthFramebuffer();

		commandList->clearDepthStencilTexture(depth, nvrhi::AllSubresources, true, 1.0f, false, 0);

		// Phase 0: every view, the main view against last frame's pyramid
		m_Context->Cull(commandList, 0);
		m_Context->DrawDepth(commandList, framebuffer, Context::DepthPipeline::Main, 0, false);

		if (!m_Context->UsesRecovery())
			return;

		// Phase 1: what last frame's pyramid hid, against this frame's
		m_Context->BuildHiZ(commandList);
		m_Context->Cull(commandList, 1);
		m_Context->DrawDepth(commandList, framebuffer, Context::DepthPipeline::Main, 0, true);

		// Complete pyramid for the next frame's phase 0
		m_Context->BuildHiZ(commandList);
	}
}
