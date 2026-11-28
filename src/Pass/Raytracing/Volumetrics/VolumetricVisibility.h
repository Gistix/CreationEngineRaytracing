#pragma once

#include <PCH.h>

#include "Pass/RenderPass.h"
#include "Pass/Raytracing/Common/SceneTLAS.h"
#include "Events/ITLASUpdateListener.h"
#include "Types/VolumetricVisibility.h"

#include "interop/VolumetricData.hlsli"

namespace Pass::Raytracing
{
	// Traces a low resolution froxel volume of sun and local light visibility for Community Shaders
	// volumetrics (fog, god rays, particles). The volume is a D3D11 texture created on the DXVK device,
	// so CS samples it directly without copies. It doubles as its own temporal history (ping-pong).
	class VolumetricVisibility : public RenderPass, ITLASUpdateListener
	{
		struct Volume
		{
			winrt::com_ptr<ID3D11Texture3D> d3d11Texture;
			nvrhi::TextureHandle handle;
		};

		struct RetiredVolume
		{
			Volume volume;
			uint64_t frameIndex = 0;
		};

		static constexpr uint32_t kMaxLightsPerCluster = 32;

		inline static VolumetricVisibility* s_Instance = nullptr;

		SceneTLAS* m_SceneTLAS;

		nvrhi::SamplerHandle m_LinearWrapSampler;
		nvrhi::SamplerHandle m_LinearClampSampler;
		nvrhi::SamplerHandle m_PointWrapSampler;

		nvrhi::BindingLayoutHandle m_BindingLayout;
		nvrhi::ComputePipelineHandle m_TileDepthPipeline;
		nvrhi::ComputePipelineHandle m_LightCullingPipeline;
		nvrhi::ComputePipelineHandle m_VisibilityPipeline;

		nvrhi::BufferHandle m_ConstantBuffer;
		nvrhi::TextureHandle m_TileMaxDepth;
		nvrhi::BufferHandle m_ClusterLightIndices;
		nvrhi::BufferHandle m_ClusterLightCounts;

		eastl::array<Volume, 2> m_Volumes;
		eastl::vector<RetiredVolume> m_RetiredVolumes;

		// [frame slot][write index]
		eastl::array<eastl::array<nvrhi::BindingSetHandle, 2>, Constants::MAX_FRAMES_IN_FLIGHT> m_BindingSets;
		eastl::array<eastl::array<bool, 2>, Constants::MAX_FRAMES_IN_FLIGHT> m_BindingSetDirty {};

		eastl::vector<ShaderDefine> m_Defines;

		eastl::unique_ptr<VolumetricData> m_Data;
		uint32_t m_WriteIndex = 0;
		bool m_HistoryValid = false;
		uint64_t m_LastFrameIndex = Constants::INVALID_FRAME_INDEX;
		bool m_LoggedUnsupported = false;

		::VolumetricVisibility m_Output {};

		void MarkBindingsDirty();
		bool UpdateGrid();
		bool EnsureResources();
		bool CreateVolume(Volume& volume, uint32_t index);
		void RetireResources();
		void ReleaseRetiredVolumes();
		void CheckBindings();

	public:
		VolumetricVisibility(Renderer* renderer, SceneTLAS* sceneTLAS);
		~VolumetricVisibility() override;

		// Latest completed volume. Returns false when no volume is available this frame.
		static bool GetOutput(::VolumetricVisibility& output);

		void SceneTexturesChanged() override { MarkBindingsDirty(); }
		void OnTLASResized([[maybe_unused]] TopLevelAS& tlas) override { MarkBindingsDirty(); }

		virtual void Initialize() override;
		virtual void CreatePipeline() override;
		virtual void SettingsChanged(const Settings& settings) override;
		virtual void ResolutionChanged(uint2 resolution) override;
		virtual void ReloadShaders() override;
		virtual void Execute(nvrhi::ICommandList* commandList) override;
	};
}
