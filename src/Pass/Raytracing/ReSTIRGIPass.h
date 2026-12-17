#pragma once

#include <PCH.h>

#include "Pass/RenderPass.h"
#include "Pass/Raytracing/Common/SceneTLAS.h"
#include "Events/ITLASUpdateListener.h"
#include "Types/ShaderDefine.h"

#include <Rtxdi/GI/ReSTIRGI.h>

namespace Pass::Raytracing
{
	// ReSTIR GI for the first bounce of the path tracer. The path tracer writes the surface and the indirect
	// sample of each pixel, this pass resamples, shades and adds the result to the path tracer's output.
	class ReSTIRGIPass : public RenderPass, ITLASUpdateListener
	{
		SceneTLAS* m_SceneTLAS;

		// RTXDI context (parameters and reservoir buffer indices)
		eastl::unique_ptr<rtxdi::ReSTIRGIContext> m_Context;

		nvrhi::BufferHandle m_ConstantBuffer;

		// Sized to the render resolution, only allocated while enabled
		nvrhi::BufferHandle m_ReservoirBuffer;           // RTXDI_PackedGIReservoir, 2 arrays
		nvrhi::BufferHandle m_SurfaceDataBuffer;         // PackedSurfaceData, 2 planes (ping-pong)
		nvrhi::TextureHandle m_SecondaryPositionNormal;  // RGBA32_FLOAT: position.xyz + packed normal
		nvrhi::TextureHandle m_SecondaryRadiance;        // RGBA32_FLOAT: radiance.xyz + pdf
		nvrhi::TextureHandle m_Throughput;               // RGBA16_FLOAT: path throughput up to the surface

		nvrhi::BufferHandle m_NeighborOffsetBuffer;

		nvrhi::SamplerHandle m_LinearWrapSampler;
		nvrhi::SamplerHandle m_LinearClampSampler;
		nvrhi::SamplerHandle m_PointWrapSampler;

		nvrhi::BindingLayoutHandle m_BindingLayout;
		nvrhi::ComputePipelineHandle m_TemporalPipeline;
		nvrhi::ComputePipelineHandle m_SpatialPipeline;
		nvrhi::ComputePipelineHandle m_FusedPipeline;
		nvrhi::ComputePipelineHandle m_FinalShadingPipeline;

		eastl::array<nvrhi::BindingSetHandle, Constants::MAX_FRAMES_IN_FLIGHT> m_BindingSets;
		eastl::array<bool, Constants::MAX_FRAMES_IN_FLIGHT> m_BindingSetDirty {};

		eastl::vector<ShaderDefine> m_Defines;

		// The history is only valid when the last frame ran at the same resolution, with the same lighting
		uint64_t m_LastFrameIndex = Constants::INVALID_FRAME_INDEX;
		uint64_t m_LightingRevision = UINT64_MAX;
		uint2 m_LastResolution { 0, 0 };

		void CreateContext();
		void ApplySettings(const Settings& settings);
		void CreateBuffers();
		void CreateNeighborOffsets(nvrhi::ICommandList* commandList);
		void ReleaseBuffers();
		void CreateBindingLayout();
		void CheckBindings();
		void FillConstantBuffer(nvrhi::ICommandList* commandList);
		void ResetHistory() { m_LastFrameIndex = Constants::INVALID_FRAME_INDEX; }

	public:
		ReSTIRGIPass(Renderer* renderer, SceneTLAS* sceneTLAS);

		// Resources written by the path tracer, which runs first: creates them when needed
		static void AddPathTracerBindings(nvrhi::BindingLayoutDesc& layoutDesc);
		void AddPathTracerBindings(nvrhi::BindingSetDesc& bindingSetDesc);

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
