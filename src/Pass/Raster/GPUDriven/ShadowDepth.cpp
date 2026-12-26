#include "ShadowDepth.h"

namespace Pass::Raster::GPUDriven
{
	void ShadowDepth::Execute(nvrhi::ICommandList* commandList)
	{
		if (!m_Context->IsFrameActive())
			return;

		const auto& viewSet = m_Context->GetViewSet();

		// Per array, the slices cleared so far: packed maps share them
		uint32_t cleared[2]{};

		for (uint32_t viewIndex = 1; viewIndex < viewSet.views.size(); viewIndex++) {
			const auto& view = viewSet.views[viewIndex];

			const bool sun = (view.Flags & RasterViewFlags::SunShadow) != 0;
			const bool direct = viewSet.direct[viewIndex];
			const bool mirrored = viewSet.mirrored[viewIndex];
			auto* target = direct ? m_Context->GetSunShadowDepth() : m_Context->GetShadowDepth();
			const auto pipeline = sun    ? Context::DepthPipeline::SunShadow :
			                      direct ? (mirrored ? Context::DepthPipeline::DirectShadowMirrored : Context::DepthPipeline::DirectShadow) :
			                               (mirrored ? Context::DepthPipeline::LocalShadowMirrored : Context::DepthPipeline::LocalShadow);

			if (const uint32_t slice = 1u << view.Slice; !(cleared[direct] & slice)) {
				cleared[direct] |= slice;
				commandList->clearDepthStencilTexture(target, nvrhi::TextureSubresourceSet(0, 1, view.Slice, 1), true, 1.0f, false, 0);
			}
			m_Context->DrawDepth(commandList, m_Context->GetShadowFramebuffer(viewIndex), pipeline, viewIndex, false);
		}
	}

	void ShadowResolve::Execute(nvrhi::ICommandList* commandList)
	{
		if (!m_Context->IsFrameActive())
			return;

		if (auto* engineDepth = m_Context->GetEngineShadowDepth()) {
			const auto& viewSet = m_Context->GetViewSet();
			for (uint32_t viewIndex = 1; viewIndex < viewSet.views.size(); viewIndex++) {
				if (!viewSet.direct[viewIndex])
					continue;

				const auto slice = nvrhi::TextureSlice().setArraySlice(viewSet.views[viewIndex].Slice);
				commandList->copyTexture(engineDepth, slice, m_Context->GetSunShadowDepth(), slice);
			}
		}

		// Only the part of each slice the caller copies
		eastl::fixed_vector<DepthRegion, kMaxRasterShadowViews, false> regions;
		const auto& outputs = m_Context->GetViewSet().outputs;
		for (uint32_t i = 0; i < outputs.shadowViewCount; i++) {
			const auto& view = outputs.shadowViews[i];
			const auto& [left, right, top, bottom] = view.source;
			regions.push_back({ uint2(left, top), uint2(right - left, bottom - top), view.slice });
		}

		if (!regions.empty())
			m_Context->ResolveDepth(commandList, m_Context->GetShadowDepth(), m_Context->GetSharedShadowDepth(), { regions.data(), regions.size() });
	}
}
