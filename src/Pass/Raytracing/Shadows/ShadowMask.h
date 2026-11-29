#pragma once

#include <PCH.h>

#include "Pass/RenderPass.h"
#include "Pass/Raytracing/Common/SceneTLAS.h"
#include "Events/ITLASUpdateListener.h"

#include "interop/ShadowMaskData.hlsli"

namespace Pass::Raytracing
{
	// Ray-traced replacement for the engine's screen-space shadow mask. Runs in the Early phase
	// (after the z-prepass, before opaque geometry) so Community Shaders can use it in place of
	// kSHADOW_MASK. Channels follow BSShadowLight::maskIndex, so LLF's shadowLightIndex still applies.
	class ShadowMask : public RenderPass, ITLASUpdateListener
	{
		inline static ShadowMask* s_Instance = nullptr;

		SceneTLAS* m_SceneTLAS;

		nvrhi::SamplerHandle m_LinearWrapSampler;
		nvrhi::SamplerHandle m_LinearClampSampler;
		nvrhi::SamplerHandle m_PointWrapSampler;

		nvrhi::BindingLayoutHandle m_BindingLayout;
		nvrhi::ComputePipelineHandle m_Pipeline;

		nvrhi::BufferHandle m_ConstantBuffer;

		eastl::array<nvrhi::BindingSetHandle, Constants::MAX_FRAMES_IN_FLIGHT> m_BindingSets;
		eastl::array<bool, Constants::MAX_FRAMES_IN_FLIGHT> m_BindingSetDirty {};

		eastl::vector<ShaderDefine> m_Defines;

		eastl::unique_ptr<ShadowMaskData> m_Data;
		nvrhi::ITexture* m_BoundOutput = nullptr;
		uint64_t m_LastFrameIndex = Constants::INVALID_FRAME_INDEX;

		void MarkBindingsDirty();
		void CheckBindings();

	public:
		ShadowMask(Renderer* renderer, SceneTLAS* sceneTLAS);
		~ShadowMask() override;

		// True when the mask was written this frame.
		static bool IsValid();

		// True when the mask was written this frame or the previous one (still being produced).
		static bool IsRunning();

		void SceneTexturesChanged() override { MarkBindingsDirty(); }
		void OnTLASResized([[maybe_unused]] TopLevelAS& tlas) override { MarkBindingsDirty(); }

		virtual void CreatePipeline() override;
		virtual void SettingsChanged(const Settings& settings) override;
		virtual void ResolutionChanged(uint2 resolution) override;
		virtual void ReloadShaders() override;
		virtual void Execute(nvrhi::ICommandList* commandList) override;
	};
}
