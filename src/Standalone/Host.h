#pragma once

#include "PCH.h"

#include "Composite.h"
#include "Config.h"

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

		// Frame events, all on the render thread
		void OnDeviceCreated(ID3D11Device* a_device);
		void OnResetState();
		void OnUpdateWater();
		void OnPreDeferredPrePass();
		void OnPostForwardSky();
		void OnPreImagespace();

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
		void UpdateSkyHemisphere();
		void UpdateJitter();
		void Trace();

		Composite::Inputs GetInputs() const;

		// Runs a frame event, turning exceptions into a permanent, logged failure
		template <class F>
		void Guard(const char* a_step, F&& a_function);

		void Fail(std::string a_reason);

		bool m_RendererReady = false;
		bool m_ResourcesReady = false;
		bool m_Traced = false;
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
	};
}
