#pragma once

#include "PCH.h"

#include "Config.h"
#include "RayReconstruction.h"
#include "Standalone/HostBase.h"

namespace Standalone
{
	// Does for Fallout 4 what Community Shaders does as a host: owns the D3D12 device and the shared
	// resources, runs path tracing inside the game's frame and merges the result into its targets.
	class Host : public HostBase
	{
	public:
		static Host& Get();

		// After every plugin is loaded, before the game creates its device
		void Install();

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
		bool CreateResources();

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

		void OnFailed() override;

		bool m_RendererReady = false;
		bool m_ResourcesReady = false;
		bool m_Traced = false;
		bool m_Composited = false;
		bool m_Reconstructed = false;
		bool m_ResetReconstruction = true;

		Config::Values m_Values;

		RayReconstruction m_RayReconstruction;
		bool m_RayReconstructionAvailable = false;
		bool m_WantsRayReconstruction = false;
		bool m_Upscaling = false;
		uint2 m_TraceSize{};
		uint32_t m_JitterIndex = 0;

		// Ray Reconstruction inputs and output, created when it first runs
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
