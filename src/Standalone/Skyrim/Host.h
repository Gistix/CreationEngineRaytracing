#pragma once

#include "PCH.h"

#include "Config.h"
#include "Standalone/HostBase.h"

namespace Standalone
{
	// Does for Skyrim what Community Shaders does as a host: runs path tracing inside the game's frame
	// and merges the result into its targets.
	class Host : public HostBase
	{
	public:
		static Host& Get();

		// After every plugin is loaded, before the game creates its device
		void Install();
		void OnDataLoaded();

		// The traced image has its own jitter with Ray Reconstruction, the game's would only shake the rest
		bool ReplacesJitter() const { return !m_Failed && m_Reconstructing; }

		// The scene of this frame is already antialiased. Asked once, before the game's post processing.
		bool ConsumeReconstructed() { return std::exchange(m_Reconstructed, false); }

		// Frame events, all on the render thread
		void OnRenderTargetsCreated();
		void OnPreRenderWorld();
		void OnPostRenderWorld() { m_Traced = false; }
		void OnPostBlendedDecals();

	private:
		void OnFailed() override;

		bool CreateResources();
		void ApplySettings();
		void ReadSettings();
		void UpdateFeatureData();
		void Trace();

		// The game streams the currents of the cells around the player into one texture
		void CopyWaterFlowMap();

		// The game's screen space effects run after the composite, path tracing already includes them
		void SuppressAmbientOcclusion(bool a_suppress);
		void ClearReflectionMask();

		// Culled geometry no longer covers what the last frame left in the depth and motion vectors
		void ClearCulledTargets();

		// Decals, soft particles and fog read copies of the main depth
		void CopyDepth();

		bool m_Installed = false;
		bool m_Hosted = false;
		bool m_ResourcesReady = false;
		bool m_Traced = false;

		Config::Values m_Values;

		// Whether Ray Reconstruction denoises, and what it traces at
		bool m_Reconstructing = false;
		bool m_RayReconstructionAvailable = false;

		// The game renders below its output resolution, Community Shaders' upscaling does that
		bool m_GameUpscaled = false;
		uint2 m_TraceSize{};

		// This frame is reconstructed, and the last one was
		bool m_Reconstructed = false;
		bool m_HistoryValid = false;

		bool m_FlowMapWarned = false;

		// The game's setting while it is replaced
		std::optional<bool> m_AmbientOcclusion;
	};
}
