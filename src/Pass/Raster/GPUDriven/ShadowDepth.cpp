#include "ShadowDepth.h"

namespace Pass::Raster::GPUDriven
{
	void ShadowDepth::Execute(nvrhi::ICommandList* commandList)
	{
		if (!m_Context->IsFrameActive())
			return;

		auto* shadowDepth = m_Context->GetShadowDepth();
		auto* sharedShadowDepth = m_Context->GetSharedShadowDepth();
		if (!shadowDepth || !sharedShadowDepth)
			return;

		const auto& viewSet = m_Context->GetViewSet();
		if (viewSet.slices.empty())
			return;

		for (uint32_t slice = 0; slice < viewSet.slices.size(); slice++)
			commandList->clearDepthStencilTexture(shadowDepth, nvrhi::TextureSubresourceSet(0, 1, slice, 1), true, 1.0f, false, 0);

		for (uint32_t viewIndex = 1; viewIndex < viewSet.views.size(); viewIndex++) {
			const auto& view = viewSet.views[viewIndex];

			const auto pipeline = (view.Flags & RasterViewFlags::SunShadow) ? Context::DepthPipeline::SunShadow : Context::DepthPipeline::LocalShadow;

			m_Context->DrawDepth(commandList, m_Context->GetShadowFramebuffer(view.Slice), pipeline, viewIndex, false);
		}

		m_Context->ResolveDepth(commandList, shadowDepth, sharedShadowDepth, static_cast<uint32_t>(viewSet.slices.size()));
	}
}
