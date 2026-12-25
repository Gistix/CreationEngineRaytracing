#pragma once

#include "PCH.h"

#include "Composite.h"
#include "Config.h"
#include "RayReconstruction.h"

namespace Standalone
{
	// Does for Fallout 4 what Community Shaders does as a host: owns the D3D12 device and the shared
	// resources, runs path tracing inside the game's frame and merges the result into its targets.
	class Host
	{
	public:
		static Host& Get();

		// After every plugin is loaded, before the game creates its device
		void Install();

		bool HasFailed() const { return m_Failed; }
		std::string GetStatus() const;

		// The final scene of this frame is already antialiased
		bool ReplacesTAA() const { return m_Reconstructed; }

		// The traced image has its own jitter while it is upscaled, the game's would only shake the rest
		bool ReplacesJitter() const { return !m_Failed && m_Upscaling; }

		// Frame events, all on the render thread
		void OnDeviceCreated(ID3D11Device* a_device);
		void OnResetState();
		void OnUpdateWater();
		void OnPreDeferredPrePass();
		void OnPostForwardSky();
		void OnPreImagespace();
		void OnPostImagespace() { m_Reconstructed = false; }

	private:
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

		void CreateDevice(ID3D11Device* a_device);
		void CreatePasses();
		bool CreateResources();

		SharedTarget CreateShared(uint32_t a_width, uint32_t a_height, DXGI_FORMAT a_format, UINT a_bindFlags);
		Output WrapOutput(ID3D11Texture2D* a_texture);

		void ApplySettings();
		void ReadSettings();
		void UpdateFeatureData();
		void UpdateStatus();
		void UpdateSkyHemisphere();
		void UpdateJitter();
		void UpdateCompositeConstants();
		void Trace();

		// Final scene at native resolution
		bool Reconstruct();

		// Path traced image and sky, before the game draws over them at its own resolution
		bool Upscale();
		void CreateUpscaleTargets();

		bool EvaluateReconstruction(const SharedTarget& a_color, const SharedTarget& a_motionVectors, const SharedTarget& a_output, uint2 a_renderSize);

		// Submits D3D12 work between the D3D11 work before and after it
		template <class F>
		void RunOnD3D12(F&& a_function);

		Composite::Inputs GetInputs() const;

		// Runs a frame event, turning exceptions into a permanent, logged failure
		template <class F>
		void Guard(const char* a_step, F&& a_function);

		void Fail(std::string a_reason);

		bool m_RendererReady = false;
		bool m_ResourcesReady = false;
		bool m_Traced = false;
		bool m_Composited = false;
		bool m_Reconstructed = false;
		bool m_ResetReconstruction = true;
		bool m_Failed = false;
		bool m_JitterWarned = false;

		mutable std::mutex m_StatusMutex;
		std::string m_Status = "Waiting for the game's renderer.";

		Config::Values m_Values;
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
		Composite m_Composite;
		RayReconstruction m_RayReconstruction;
		bool m_RayReconstructionAvailable = false;
		bool m_WantsRayReconstruction = false;
		bool m_Upscaling = false;
		uint2 m_TraceSize{};
		uint32_t m_JitterIndex = 0;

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

		// Ray Reconstruction inputs and output, created when it first runs
		winrt::com_ptr<ID3D12Resource> m_NativeDepth;
		SharedTarget m_ReconstructionColor;
		SharedTarget m_ReconstructionMotionVectors;
		SharedTarget m_ReconstructionOutput;
		float3 m_ReconstructionOrigin{};

		// Sized for the native resolution, a smaller trace fills their top left
		SharedTarget m_UpscaleColor;
		SharedTarget m_UpscaleMotionVectors;
		SharedTarget m_UpscaleOutput;
		winrt::com_ptr<ID3D11UnorderedAccessView> m_UpscaleColorUAV;
		winrt::com_ptr<ID3D11UnorderedAccessView> m_UpscaleMotionVectorsUAV;
		winrt::com_ptr<ID3D11ShaderResourceView> m_UpscaleOutputSRV;
	};
}
