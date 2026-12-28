#pragma once

#include "PCH.h"

#include "Config.h"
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

		void OnFailed() override;

		bool m_RendererReady = false;
		bool m_ResourcesReady = false;
		bool m_Traced = false;
		bool m_Composited = false;
		bool m_Reconstructed = false;

		Config::Values m_Values;

		bool m_RayReconstructionAvailable = false;
		bool m_WantsRayReconstruction = false;
		bool m_Upscaling = false;
		uint2 m_TraceSize{};

		// The game renders below its output resolution, Community Shaders' upscaling does that
		bool m_GameUpscaled = false;

		// Ray Reconstruction inputs and output, created when it first runs
		SharedTarget m_ReconstructionColor;
		SharedTarget m_ReconstructionMotionVectors;
		SharedTarget m_ReconstructionOutput;
	};
}
