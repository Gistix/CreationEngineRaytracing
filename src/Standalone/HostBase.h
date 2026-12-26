#pragma once

#include "PCH.h"

#include "Composite.h"
#include "EngineTargets.h"
#include "RayReconstruction.h"
#include "Types/Settings.h"

namespace Standalone
{
	// What a host does the same way in every game: owns the D3D12 device and the resources shared with the
	// renderer, hands the frame between D3D11 and D3D12 and turns errors into a permanent, logged failure.
	class HostBase
	{
	public:
		bool HasFailed() const { return m_Failed; }
		std::string GetStatus() const;

	protected:
		struct SharedTarget
		{
			winrt::com_ptr<ID3D11Texture2D> texture;
			winrt::com_ptr<ID3D12Resource> native;
		};

		struct Output
		{
			winrt::com_ptr<ID3D11Texture2D> texture;
			winrt::com_ptr<ID3D11ShaderResourceView> srv;
		};

		HostBase() = default;
		~HostBase() = default;

		void CreateDevice(ID3D11Device* a_device);
		void CreatePasses();
		void CreateRenderer(RendererSettings a_settings);

		// Everything the renderer reads, before it is initialized
		void CreateInputs(uint2 a_sceneSize);

		// The renderer's results, after it is initialized
		void ConnectOutputs();

		SharedTarget CreateShared(uint32_t a_width, uint32_t a_height, DXGI_FORMAT a_format, UINT a_bindFlags, uint32_t a_arraySize = 1);
		Output WrapOutput(ID3D11Texture2D* a_texture);

		// Whether the game's own scene is linear, see GameColor.hlsli
		void SetLinearScene(bool a_linear);

		void ProjectSky(ID3D11ShaderResourceView* a_cube);
		void ClearSky();

		// In pixels
		void SetJitter(float2 a_jitter);

		Composite::Inputs GetInputs() const;

		// Resolution to trace at for Ray Reconstruction, the game's if DLSS doesn't support the mode
		uint2 GetTraceSize(Upscaling a_upscaling);

		// The traced image's own jitter, for a renderer extent of its own
		void UpdateTraceJitter(uint2 a_traceSize);

		// Path traced image and sky, before the game draws over them at its own resolution
		bool Upscale(uint2 a_traceSize, Upscaling a_upscaling, ReconstructionModel a_model);

		bool EvaluateReconstruction(const SharedTarget& a_color, const SharedTarget& a_motionVectors, const SharedTarget& a_output, uint2 a_renderSize,
			Upscaling a_upscaling, ReconstructionModel a_model);

		// Submits D3D12 work between the D3D11 work before and after it
		template <class F>
		void RunOnD3D12(F&& a_function)
		{
			ThrowIfFailed(m_Context11->Signal(m_Fence11.get(), ++m_FenceValue), "Signaling D3D12");
			// An unflushed signal would leave the queue waiting on commands that were never submitted
			m_Context11->Flush();
			ThrowIfFailed(m_DirectQueue->Wait(m_Fence12.get(), m_FenceValue), "Waiting for D3D11");

			a_function();

			ThrowIfFailed(m_DirectQueue->Signal(m_Fence12.get(), ++m_FenceValue), "Signaling D3D11");
			ThrowIfFailed(m_Context11->Wait(m_Fence11.get(), m_FenceValue), "Waiting for D3D12");
		}

		// Runs a frame event, turning exceptions into a permanent, logged failure
		template <class F>
		void Guard(const char* a_step, F&& a_function)
		{
			if (m_Failed)
				return;
			try {
				a_function();
			} catch (const std::exception& error) {
				Fail(std::format("{} failed: {}", a_step, error.what()));
			} catch (const winrt::hresult_error& error) {
				Fail(std::format("{} failed with 0x{:08X}", a_step, static_cast<uint32_t>(error.code())));
			}
		}

		void Fail(std::string a_reason);
		void SetStatus(std::string a_status);

		// Drop the state of the current frame
		virtual void OnFailed() {}

		bool m_Failed = false;
		bool m_JitterWarned = false;

		mutable std::mutex m_StatusMutex;
		std::string m_Status = "Waiting for the game's renderer.";

		uint2 m_SceneSize{};

		winrt::com_ptr<ID3D11Device5> m_Device11;
		winrt::com_ptr<ID3D11DeviceContext4> m_Context11;
		winrt::com_ptr<ID3D12Device5> m_Device12;
		winrt::com_ptr<ID3D12CommandQueue> m_DirectQueue;
		winrt::com_ptr<ID3D12CommandQueue> m_ComputeQueue;
		winrt::com_ptr<ID3D12CommandQueue> m_CopyQueue;

		// D3D11 and D3D12 hand the frame to each other through one shared fence
		winrt::com_ptr<ID3D11Fence> m_Fence11;
		winrt::com_ptr<ID3D12Fence> m_Fence12;
		uint64_t m_FenceValue = 0;

		winrt::com_ptr<ID3DDeviceContextState> m_PassState;
		winrt::com_ptr<ID3D11ComputeShader> m_CubeToHemiCS;
		winrt::com_ptr<ID3D11SamplerState> m_LinearSampler;
		winrt::com_ptr<ID3D11Buffer> m_ColorConstants;
		Composite m_Composite;

		SharedTarget m_SkyHemisphere;
		winrt::com_ptr<ID3D11UnorderedAccessView> m_SkyHemisphereUAV;
		bool m_SkyCleared = true;
		SharedTarget m_WaterFlowMap;
		SharedTarget m_Albedo;
		SharedTarget m_NormalRoughness;
		SharedTarget m_Material;

		Output m_Main;
		Output m_Depth;
		Output m_MotionVectors;
		winrt::com_ptr<ID3D12Resource> m_NativeDepth;

		RayReconstruction m_RayReconstruction;
		bool m_ResetReconstruction = true;

	private:
		void CreateUpscaleTargets();

		float3 m_ReconstructionOrigin{};
		uint32_t m_JitterIndex = 0;

		// Sized for the native resolution, a smaller trace fills their top left
		SharedTarget m_UpscaleColor;
		SharedTarget m_UpscaleMotionVectors;
		SharedTarget m_UpscaleOutput;
		winrt::com_ptr<ID3D11UnorderedAccessView> m_UpscaleColorUAV;
		winrt::com_ptr<ID3D11UnorderedAccessView> m_UpscaleMotionVectorsUAV;
		winrt::com_ptr<ID3D11ShaderResourceView> m_UpscaleOutputSRV;
	};
}
