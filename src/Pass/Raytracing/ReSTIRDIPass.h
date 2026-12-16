#pragma once

#include <PCH.h>

#include "Pass/RenderPass.h"
#include "Pass/Raytracing/Common/SceneTLAS.h"
#include "Events/ITLASUpdateListener.h"
#include "Types/ShaderDefine.h"

namespace Pass::Raytracing
{
	// ReSTIR DI for the point and spot lights of primary hits. The path tracer writes the surface and a
	// light candidate per pixel, this pass resamples, shades and adds the result to the path tracer's output.
	class ReSTIRDIPass : public RenderPass, ITLASUpdateListener
	{
		SceneTLAS* m_SceneTLAS;

		nvrhi::BufferHandle m_ConstantBuffer;

		// Sized to the render resolution, only allocated while enabled
		nvrhi::BufferHandle m_ReservoirBuffer;    // RTXDI_PackedDIReservoir, 2 arrays (ping-pong)
		nvrhi::BufferHandle m_SurfaceDataBuffer;  // DISurfaceData, 2 planes (ping-pong)

		nvrhi::BufferHandle m_NeighborOffsetBuffer;

		nvrhi::SamplerHandle m_LinearWrapSampler;
		nvrhi::SamplerHandle m_LinearClampSampler;
		nvrhi::SamplerHandle m_PointWrapSampler;

		nvrhi::BindingLayoutHandle m_BindingLayout;
		nvrhi::ComputePipelineHandle m_Pipeline;

		eastl::array<nvrhi::BindingSetHandle, Constants::MAX_FRAMES_IN_FLIGHT> m_BindingSets;
		eastl::array<bool, Constants::MAX_FRAMES_IN_FLIGHT> m_BindingSetDirty {};

		eastl::vector<ShaderDefine> m_Defines;

		// The history is only valid when the last frame ran at the same resolution, with the same lighting
		uint64_t m_LastFrameIndex = Constants::INVALID_FRAME_INDEX;
		uint64_t m_LightingRevision = UINT64_MAX;
		uint2 m_LastResolution { 0, 0 };

		void CreateBuffers();
		void CreateNeighborOffsets(nvrhi::ICommandList* commandList);
		void ReleaseBuffers();
		void CreateBindingLayout();
		void CheckBindings();
		void ResetHistory() { m_LastFrameIndex = Constants::INVALID_FRAME_INDEX; }

	public:
		ReSTIRDIPass(Renderer* renderer, SceneTLAS* sceneTLAS);

		// Written by the path tracer, which runs first: creates the buffers when needed
		nvrhi::IBuffer* GetSurfaceDataBuffer();

		void SceneTexturesChanged() override { m_BindingSetDirty.fill(true); }
		void OnTLASResized([[maybe_unused]] TopLevelAS& tlas) override { m_BindingSetDirty.fill(true); }

		virtual void CreatePipeline() override;
		virtual void SettingsChanged(const Settings& settings) override;
		virtual void ResolutionChanged(uint2 resolution) override;
		virtual void ReloadShaders() override;
		virtual void Execute(nvrhi::ICommandList* commandList) override;
		virtual uint64_t GetAllocatedMemory() const override;
	};
}
