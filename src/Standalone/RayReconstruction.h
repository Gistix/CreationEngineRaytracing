#pragma once

#include "PCH.h"

struct NVSDK_NGX_Handle;
struct NVSDK_NGX_Parameter;

namespace Standalone
{
	// Trace resolution of DLSS Ray Reconstruction, which upscales to the game's
	enum class Upscaling
	{
		Native,
		Quality,
		Balanced,
		Performance,
		UltraPerformance
	};

	// Ray Reconstruction model, named after NVIDIA's presets
	enum class ReconstructionModel
	{
		Default,
		D,
		E,
		F
	};

	// DLSS Ray Reconstruction through NGX. Denoises, antialiases and upscales in place of NRD and the game's TAA.
	class RayReconstruction
	{
	public:
		struct Inputs
		{
			// D3D11 shared, in the common state
			ID3D12Resource* color = nullptr;
			ID3D12Resource* motionVectors = nullptr;
			ID3D12Resource* output = nullptr;

			// The renderer keeps these as shader resources
			ID3D12Resource* depth = nullptr;
			ID3D12Resource* normalRoughness = nullptr;

			// The renderer keeps these as unordered access
			ID3D12Resource* diffuseAlbedo = nullptr;
			ID3D12Resource* specularAlbedo = nullptr;
			ID3D12Resource* specularHitDistance = nullptr;

			// The inputs fill the top left of their textures
			uint2 renderSize{};
			uint2 outputSize{};
			Upscaling upscaling = Upscaling::Native;
			ReconstructionModel model = ReconstructionModel::Default;
			float2 jitter{};
			float4x4 worldToView{};
			float4x4 viewToClip{};
			bool reset = false;
		};

		// Never throws, a missing feature is normal
		void Initialize(ID3D12Device* a_device);

		bool IsAvailable() const { return m_Available; }
		const std::string& GetUnavailableReason() const { return m_Reason; }

		// Resolution to trace at, empty if DLSS doesn't support the mode
		std::optional<uint2> GetRenderSize(uint2 a_outputSize, Upscaling a_upscaling);

		// Records and submits. On failure the feature turns itself off and returns false.
		bool Evaluate(ID3D12CommandQueue* a_queue, const Inputs& a_inputs);

		// Permanent, the host falls back to NRD
		void Disable(std::string a_reason);

	private:
		struct Frame
		{
			winrt::com_ptr<ID3D12CommandAllocator> allocator;
			uint64_t fenceValue = 0;
		};

		bool m_Available = false;
		std::string m_Reason = "it was not initialized";

		winrt::com_ptr<ID3D12Device> m_Device;
		winrt::com_ptr<ID3D12GraphicsCommandList> m_CommandList;
		winrt::com_ptr<ID3D12Fence> m_Fence;
		std::array<Frame, 3> m_Frames;
		size_t m_FrameIndex = 0;
		uint64_t m_FenceValue = 0;

		NVSDK_NGX_Parameter* m_Parameters = nullptr;
		NVSDK_NGX_Handle* m_Feature = nullptr;

		// What the feature was created for
		uint2 m_RenderSize{};
		uint2 m_OutputSize{};
		Upscaling m_Upscaling = Upscaling::Native;
		ReconstructionModel m_Model = ReconstructionModel::Default;
	};
}
