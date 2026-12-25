#include "RayReconstruction.h"

#include "Standalone/EngineTargets.h"

#if defined(CERT_NGX)
#	include <nvsdk_ngx.h>
#	include <nvsdk_ngx_helpers.h>
#	include <nvsdk_ngx_helpers_dlssd_d3d.h>
#endif

namespace Standalone
{
	void RayReconstruction::Disable(std::string a_reason)
	{
		m_Available = false;
		m_Reason = std::move(a_reason);
		logger::warn("[Standalone] DLSS Ray Reconstruction is off, {}", m_Reason);
	}

#if defined(CERT_NGX)
	namespace
	{
		// Identifies this plugin to NGX
		constexpr auto kProjectID = "3c5e1f0a-7b7d-4c58-9a35-0d6f2b8e41c7";

		bool Failed(NVSDK_NGX_Result a_result)
		{
			return (static_cast<uint32_t>(a_result) & 0xFFF00000u) == static_cast<uint32_t>(NVSDK_NGX_Result_Fail);
		}

		struct Mode
		{
			NVSDK_NGX_PerfQuality_Value quality;
			const char* preset;
		};

		Mode GetMode(Upscaling a_upscaling)
		{
			switch (a_upscaling) {
			case Upscaling::Quality:
				return { NVSDK_NGX_PerfQuality_Value_MaxQuality, NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Quality };
			case Upscaling::Balanced:
				return { NVSDK_NGX_PerfQuality_Value_Balanced, NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Balanced };
			case Upscaling::Performance:
				return { NVSDK_NGX_PerfQuality_Value_MaxPerf, NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Performance };
			case Upscaling::UltraPerformance:
				return { NVSDK_NGX_PerfQuality_Value_UltraPerformance, NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_UltraPerformance };
			default:
				return { NVSDK_NGX_PerfQuality_Value_DLAA, NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_DLAA };
			}
		}

		NVSDK_NGX_RayReconstruction_Hint_Render_Preset GetPreset(ReconstructionModel a_model)
		{
			switch (a_model) {
			case ReconstructionModel::D:
				return NVSDK_NGX_RayReconstruction_Hint_Render_Preset_D;
			case ReconstructionModel::E:
				return NVSDK_NGX_RayReconstruction_Hint_Render_Preset_E;
			case ReconstructionModel::F:
				return NVSDK_NGX_RayReconstruction_Hint_Render_Preset_F;
			default:
				return NVSDK_NGX_RayReconstruction_Hint_Render_Preset_Default;
			}
		}

		void NVSDK_CONV Log(const char* a_message, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature)
		{
			std::string_view message(a_message ? a_message : "");
			while (message.ends_with('\n') || message.ends_with('\r'))
				message.remove_suffix(1);
			logger::debug("[NGX] {}", message);
		}

		void Transition(std::vector<D3D12_RESOURCE_BARRIER>& a_barriers, ID3D12Resource* a_resource, D3D12_RESOURCE_STATES a_before, D3D12_RESOURCE_STATES a_after)
		{
			auto& barrier = a_barriers.emplace_back();
			barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
			barrier.Transition.pResource = a_resource;
			barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
			barrier.Transition.StateBefore = a_before;
			barrier.Transition.StateAfter = a_after;
		}
	}

	void RayReconstruction::Initialize(ID3D12Device* a_device)
	{
		try {
			m_Device.copy_from(a_device);

			// NGX looks for nvngx_dlssd.dll next to the game otherwise
			const auto pluginFolder = std::filesystem::absolute(PLUGIN_FOLDER_W).make_preferred().wstring();
			const wchar_t* paths[] = { pluginFolder.c_str() };
			NVSDK_NGX_FeatureCommonInfo info{};
			info.PathListInfo.Path = paths;
			info.PathListInfo.Length = static_cast<unsigned int>(std::size(paths));
			info.LoggingInfo.LoggingCallback = &Log;
			info.LoggingInfo.MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_ON;
			info.LoggingInfo.DisableOtherLoggingSinks = true;

			const auto dataFolder = std::filesystem::temp_directory_path().wstring();
			auto result = NVSDK_NGX_D3D12_Init_with_ProjectID(kProjectID, NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0.0", dataFolder.c_str(), a_device, &info);
			if (Failed(result))
				return Disable(std::format("this GPU or its driver does not support NGX (0x{:08X})", static_cast<uint32_t>(result)));

			result = NVSDK_NGX_D3D12_GetCapabilityParameters(&m_Parameters);
			if (Failed(result))
				return Disable(std::format("NGX has no capability parameters (0x{:08X})", static_cast<uint32_t>(result)));

			int needsDriver = 0;
			if (!Failed(m_Parameters->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_NeedsUpdatedDriver, &needsDriver)) && needsDriver)
				return Disable("the graphics driver is too old");

			int available = 0;
			if (Failed(m_Parameters->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_Available, &available)) || !available) {
				int reason = 0;
				(void)m_Parameters->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_FeatureInitResult, &reason);
				return Disable(std::format("the GPU does not support it or nvngx_dlssd.dll is missing (0x{:08X})", static_cast<uint32_t>(reason)));
			}

			for (auto& frame : m_Frames)
				ThrowIfFailed(a_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(frame.allocator.put())), "CreateCommandAllocator");
			ThrowIfFailed(a_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_Frames[0].allocator.get(), nullptr, IID_PPV_ARGS(m_CommandList.put())), "CreateCommandList");
			ThrowIfFailed(m_CommandList->Close(), "Closing a command list");
			ThrowIfFailed(a_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(m_Fence.put())), "CreateFence");

			m_Available = true;
			m_Reason.clear();
			logger::info("[Standalone] DLSS Ray Reconstruction is available");
		} catch (const std::exception& error) {
			Disable(error.what());
		}
	}

	std::optional<uint2> RayReconstruction::GetRenderSize(uint2 a_outputSize, Upscaling a_upscaling)
	{
		if (!m_Available)
			return std::nullopt;
		if (a_upscaling == Upscaling::Native)
			return a_outputSize;

		uint32_t width = 0, height = 0, maxWidth = 0, maxHeight = 0, minWidth = 0, minHeight = 0;
		float sharpness = 0.0f;
		const auto result = NGX_DLSSD_GET_OPTIMAL_SETTINGS(m_Parameters, a_outputSize.x, a_outputSize.y, GetMode(a_upscaling).quality,
			&width, &height, &maxWidth, &maxHeight, &minWidth, &minHeight, &sharpness);
		if (Failed(result) || !width || !height || width > a_outputSize.x || height > a_outputSize.y)
			return std::nullopt;
		return uint2{ width, height };
	}

	bool RayReconstruction::Evaluate(ID3D12CommandQueue* a_queue, const Inputs& a_inputs)
	{
		if (!m_Available)
			return false;

		if (m_Feature && (m_RenderSize != a_inputs.renderSize || m_OutputSize != a_inputs.outputSize || m_Upscaling != a_inputs.upscaling || m_Model != a_inputs.model)) {
			// The GPU may still be using it
			if (m_Fence->GetCompletedValue() < m_FenceValue)
				ThrowIfFailed(m_Fence->SetEventOnCompletion(m_FenceValue, nullptr), "Waiting for DLSS Ray Reconstruction");
			NVSDK_NGX_D3D12_ReleaseFeature(m_Feature);
			m_Feature = nullptr;
		}

		auto& frame = m_Frames[m_FrameIndex];
		m_FrameIndex = (m_FrameIndex + 1) % m_Frames.size();

		// Blocks without an event
		if (m_Fence->GetCompletedValue() < frame.fenceValue)
			ThrowIfFailed(m_Fence->SetEventOnCompletion(frame.fenceValue, nullptr), "Waiting for DLSS Ray Reconstruction");
		ThrowIfFailed(frame.allocator->Reset(), "Resetting a command allocator");
		ThrowIfFailed(m_CommandList->Reset(frame.allocator.get(), nullptr), "Resetting a command list");

		const bool create = !m_Feature;
		auto result = NVSDK_NGX_Result_Success;
		if (create) {
			const auto mode = GetMode(a_inputs.upscaling);
			m_Parameters->Set(mode.preset, static_cast<unsigned int>(GetPreset(a_inputs.model)));

			NVSDK_NGX_DLSSD_Create_Params params{};
			params.InDenoiseMode = NVSDK_NGX_DLSS_Denoise_Mode_DLUnified;
			params.InRoughnessMode = NVSDK_NGX_DLSS_Roughness_Mode_Packed;
			params.InUseHWDepth = NVSDK_NGX_DLSS_Depth_Type_HW;
			params.InWidth = a_inputs.renderSize.x;
			params.InHeight = a_inputs.renderSize.y;
			params.InTargetWidth = a_inputs.outputSize.x;
			params.InTargetHeight = a_inputs.outputSize.y;
			params.InPerfQualityValue = mode.quality;
			params.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
			result = NGX_D3D12_CREATE_DLSSD_EXT(m_CommandList.get(), 1, 1, &m_Feature, m_Parameters, &params);

			m_RenderSize = a_inputs.renderSize;
			m_OutputSize = a_inputs.outputSize;
			m_Upscaling = a_inputs.upscaling;
			m_Model = a_inputs.model;
		}

		if (!Failed(result)) {
			constexpr auto common = D3D12_RESOURCE_STATE_COMMON;
			constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
			constexpr auto write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

			std::vector<D3D12_RESOURCE_BARRIER> barriers;
			Transition(barriers, a_inputs.color, common, read);
			Transition(barriers, a_inputs.motionVectors, common, read);
			Transition(barriers, a_inputs.output, common, write);
			for (auto* guide : { a_inputs.diffuseAlbedo, a_inputs.specularAlbedo, a_inputs.specularHitDistance })
				Transition(barriers, guide, write, read);
			m_CommandList->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());

			auto worldToView = a_inputs.worldToView;
			auto viewToClip = a_inputs.viewToClip;

			NVSDK_NGX_D3D12_DLSSD_Eval_Params params{};
			params.pInColor = a_inputs.color;
			params.pInOutput = a_inputs.output;
			params.pInDepth = a_inputs.depth;
			params.pInMotionVectors = a_inputs.motionVectors;
			params.pInDiffuseAlbedo = a_inputs.diffuseAlbedo;
			params.pInSpecularAlbedo = a_inputs.specularAlbedo;
			params.pInNormals = a_inputs.normalRoughness;
			params.pInRoughness = a_inputs.normalRoughness;
			params.pInSpecularHitDistance = a_inputs.specularHitDistance;
			params.pInWorldToViewMatrix = reinterpret_cast<float*>(&worldToView);
			params.pInViewToClipMatrix = reinterpret_cast<float*>(&viewToClip);
			params.InJitterOffsetX = -a_inputs.jitter.x;
			params.InJitterOffsetY = -a_inputs.jitter.y;
			params.InRenderSubrectDimensions = { a_inputs.renderSize.x, a_inputs.renderSize.y };
			// Motion vectors are in UV space, like the game's
			params.InMVScaleX = static_cast<float>(a_inputs.renderSize.x);
			params.InMVScaleY = static_cast<float>(a_inputs.renderSize.y);
			params.InPreExposure = 1.0f;
			params.InExposureScale = 1.0f;
			params.InReset = a_inputs.reset || create ? 1 : 0;
			result = NGX_D3D12_EVALUATE_DLSSD_EXT(m_CommandList.get(), m_Feature, m_Parameters, &params);

			for (auto& barrier : barriers)
				std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
			m_CommandList->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
		}

		// Submitted even after a failure, creating the feature may have recorded work
		ThrowIfFailed(m_CommandList->Close(), "Closing a command list");
		ID3D12CommandList* lists[] = { m_CommandList.get() };
		a_queue->ExecuteCommandLists(1, lists);
		frame.fenceValue = ++m_FenceValue;
		ThrowIfFailed(a_queue->Signal(m_Fence.get(), frame.fenceValue), "Signaling DLSS Ray Reconstruction");

		if (Failed(result)) {
			Disable(std::format("{} it failed (0x{:08X})", create ? "creating" : "running", static_cast<uint32_t>(result)));
			return false;
		}
		if (create)
			logger::info("[Standalone] DLSS Ray Reconstruction runs at {}x{}, output {}x{}, model {}", a_inputs.renderSize.x, a_inputs.renderSize.y, a_inputs.outputSize.x, a_inputs.outputSize.y, magic_enum::enum_name(a_inputs.model));
		return true;
	}
#else
	void RayReconstruction::Initialize(ID3D12Device*)
	{
		Disable("this build does not include it");
	}

	std::optional<uint2> RayReconstruction::GetRenderSize(uint2, Upscaling)
	{
		return std::nullopt;
	}

	bool RayReconstruction::Evaluate(ID3D12CommandQueue*, const Inputs&)
	{
		return false;
	}
#endif
}
