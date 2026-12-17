#pragma once

#include <PCH.h>

#include "Pass/RenderPass.h"
#include "CameraData.hlsli"
#include "framework/DescriptorTableManager.h"
#include "Util.h"

#include "Pass/Raytracing/Common/SceneTLAS.h"
#include "Pass/Raytracing/Common/LightTLAS.h"
#include "Pass/Raytracing/Common/SHaRC.h"

#include "Types/ShaderDefine.h"

#include "Events/ITLASUpdateListener.h"

namespace Pass
{
	namespace Raytracing
	{
		class ReSTIRDIPass;
		class ReSTIRGIPass;
	}

	class PathTracing : public RenderPass, ITLASUpdateListener
	{
		// Reference mode (original single-pass) pipeline
		nvrhi::ShaderLibraryHandle m_ShaderLibrary;
		nvrhi::rt::PipelineHandle m_RayPipeline;
		nvrhi::rt::ShaderTableHandle m_ShaderTable;
		nvrhi::ShaderHandle m_ComputeShader;
		nvrhi::ComputePipelineHandle m_ComputePipeline;

		// Stable Planes BUILD pass pipeline
		nvrhi::ShaderHandle m_BuildComputeShader;
		nvrhi::ComputePipelineHandle m_BuildComputePipeline;
		nvrhi::rt::PipelineHandle m_BuildRayPipeline;
		nvrhi::rt::ShaderTableHandle m_BuildShaderTable;

		// Stable Planes FILL pass pipeline
		nvrhi::ShaderHandle m_FillComputeShader;
		nvrhi::ComputePipelineHandle m_FillComputePipeline;
		nvrhi::rt::PipelineHandle m_FillRayPipeline;
		nvrhi::rt::ShaderTableHandle m_FillShaderTable;

		nvrhi::BindingLayoutHandle m_BindingLayout;
		eastl::array<nvrhi::BindingSetHandle, Constants::MAX_FRAMES_IN_FLIGHT> m_BindingSets;

		nvrhi::SamplerHandle m_LinearWrapSampler;
		nvrhi::SamplerHandle m_LinearClampSampler;
		nvrhi::SamplerHandle m_PointWrapSampler;

		SceneTLAS* m_SceneTLAS;

		SHaRC* m_SHaRC;

		Raytracing::ReSTIRDIPass* m_ReSTIRDI;
		Raytracing::ReSTIRGIPass* m_ReSTIRGI;

		eastl::vector<ShaderDefine> m_Defines;

		eastl::array<bool, Constants::MAX_FRAMES_IN_FLIGHT> m_BindingSetDirty {};
		bool m_UseStablePlanes = false;  // Toggle for stable planes vs reference mode
		bool m_UseRestirGI = false;
		bool m_UseRestirDI = false;
		bool m_UseRayQuery = true;  // Backend snapshot used by the current layout/pipeline (see Renderer::UseRayQuery)
	public:
		void SceneTexturesChanged() override { m_BindingSetDirty.fill(true); }
		PathTracing(Renderer* renderer, SceneTLAS* m_SceneTLAS, SHaRC* sharc, Raytracing::ReSTIRDIPass* restirDI, Raytracing::ReSTIRGIPass* restirGI);

		virtual void Initialize() override;

		void OnTLASResized([[maybe_unused]] TopLevelAS& tlas) override
		{
			m_BindingSetDirty.fill(true);
		}

		virtual void ResolutionChanged(uint2 resolution) override;

		virtual void SettingsChanged(const Settings& settings) override;

		void CreateBindingLayout();

		virtual void CreatePipeline() override;

		void CreateRayTracingPipeline();
		void CreateRayTracingPipelineForMode(int mode, nvrhi::rt::PipelineHandle& outPipeline, nvrhi::rt::ShaderTableHandle& outShaderTable);

		void CreateComputePipeline();
		void CreateComputePipelineForMode(int mode, nvrhi::ShaderHandle& outShader, nvrhi::ComputePipelineHandle& outPipeline);

		void CheckBindings();

		virtual void Execute(nvrhi::ICommandList* commandList) override;

		void ExecuteDispatch(nvrhi::ICommandList* commandList, nvrhi::rt::PipelineHandle rayPipeline, nvrhi::rt::ShaderTableHandle shaderTable, nvrhi::ComputePipelineHandle computePipeline);
	};
}