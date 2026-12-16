#include "ShadowDepth.h"

namespace Pass::Raster::GPUDriven
{
	void ShadowDepth::Execute(nvrhi::ICommandList* commandList)
	{
		if (!m_Context->IsFrameActive())
			return;

		const auto& viewSet = m_Context->GetViewSet();

		for (uint32_t viewIndex = 1; viewIndex < viewSet.views.size(); viewIndex++) {
			const auto& view = viewSet.views[viewIndex];

			const bool sun = (view.Flags & RasterViewFlags::SunShadow) != 0;
			auto* target = sun && m_Context->GetSunShadowDepth() ? m_Context->GetSunShadowDepth() : m_Context->GetShadowDepth();
			const auto pipeline = sun ? Context::DepthPipeline::SunShadow : Context::DepthPipeline::LocalShadow;

			// Every view has a slice of its own
			commandList->clearDepthStencilTexture(target, nvrhi::TextureSubresourceSet(0, 1, view.Slice, 1), true, 1.0f, false, 0);
			m_Context->DrawDepth(commandList, m_Context->GetShadowFramebuffer(view), pipeline, viewIndex, false);
		}
	}

	void ShadowResolve::Execute(nvrhi::ICommandList* commandList)
	{
		if (!m_Context->IsFrameActive())
			return;

		if (auto* engineDepth = m_Context->GetEngineShadowDepth()) {
			for (const auto& view : m_Context->GetViewSet().views) {
				if (!(view.Flags & RasterViewFlags::SunShadow))
					continue;

				const auto slice = nvrhi::TextureSlice().setArraySlice(view.Slice);
				commandList->copyTexture(engineDepth, slice, m_Context->GetSunShadowDepth(), slice);
			}
		}

		if (const uint32_t slices = m_Context->GetViewSet().numSlices; slices > 0)
			m_Context->ResolveDepth(commandList, m_Context->GetShadowDepth(), m_Context->GetSharedShadowDepth(), slices);
	}
}
