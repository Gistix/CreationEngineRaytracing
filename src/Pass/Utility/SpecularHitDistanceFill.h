#pragma once

#include <PCH.h>

#include "Pass/RenderPass.h"
#include "ShaderUtils.h"

namespace Pass::Utility
{
	// Fills the specular hit distance of pixels whose path didn't sample the specular lobe from their neighbours, for DLSS-RR
	class SpecularHitDistanceFill : public RenderPass
	{
		// Into the scratch texture and back
		static constexpr size_t kSteps = 2;

		eastl::array<nvrhi::ComputePipelineHandle, kSteps> m_ComputePipelines;

		nvrhi::BindingLayoutHandle m_BindingLayout;
		eastl::array<eastl::array<nvrhi::BindingSetHandle, kSteps>, Constants::MAX_FRAMES_IN_FLIGHT> m_BindingSets;
		eastl::array<bool, Constants::MAX_FRAMES_IN_FLIGHT> m_BindingSetDirty {};
	public:
		SpecularHitDistanceFill(Renderer* renderer);

		virtual void CreatePipeline() override;
		void CheckBindings();

		virtual void SettingsChanged(const Settings& settings) override;
		virtual void ResolutionChanged(uint2 resolution) override;
		virtual void Execute(nvrhi::ICommandList* commandList) override;
	};
}
