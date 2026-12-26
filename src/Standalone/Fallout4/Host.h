#pragma once

#include "PCH.h"

#include "Config.h"
#include "RasterMerge.h"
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
		void OnPreWorldPrepassBatches();
		void OnShadowLightRendered(const RE::BSShadowLight* a_light);
		void OnPostForwardSky();
		void OnPreImagespace();
		void OnPostImagespace() { m_Reconstructed = false; }

	private:
		struct RasterTarget
		{
			SharedTarget shared;
			winrt::com_ptr<ID3D11ShaderResourceView> srv;
		};

		bool CreateResources();

		void ApplySettings();
		void PushSettings();
		void ReadSettings();
		void UpdateFeatureData();
		void UpdateStatus();
		void UpdateSkyHemisphere();
		void UpdateJitter();
		void UpdateCompositeConstants();
		void Trace();

		// False until the game's prepass targets are known
		bool EnsureRasterTargets();
		void CreateRasterTarget(RasterTarget& a_target, const RasterMerge::Shape& a_shape, UINT a_bindFlags, uint32_t a_arraySize = 1);

		// Final scene at native resolution
		bool Reconstruct();

		void OnFailed() override;

		bool m_RendererReady = false;
		bool m_ResourcesReady = false;
		bool m_Traced = false;
		bool m_Composited = false;
		bool m_Reconstructed = false;

		// This frame or the last culled the game's draws, which can leave non-finite pixels
		bool m_Sanitize = false;

		Config::Values m_Values;

		// Kept while nothing is enabled, the passes don't have to be rebuilt then
		Mode m_Mode = Mode::PathTracing;

		// GPU driven raster targets, created to match the game's
		RasterMerge m_RasterMerge;
		RasterMerge::Shapes m_PrepassShapes{};
		RasterMerge::Shapes m_RasterShapes{};
		std::array<RasterTarget, RasterMerge::kTargets> m_RasterGBuffer;
		RasterTarget m_RasterDepth;
		RasterMerge::Shape m_ShadowShape{};
		RasterTarget m_RasterShadowDepth;
		// This frame's shadow views, for the game's shadow light renders
		RasterOutputs m_RasterOutputs;
		bool m_RasterDrawn = false;
		bool m_PrepassWarned = false;

		bool m_RayReconstructionAvailable = false;
		bool m_WantsRayReconstruction = false;
		bool m_Upscaling = false;
		uint2 m_TraceSize{};

		// Ray Reconstruction inputs and output, created when it first runs
		SharedTarget m_ReconstructionColor;
		SharedTarget m_ReconstructionMotionVectors;
		SharedTarget m_ReconstructionOutput;
	};
}
