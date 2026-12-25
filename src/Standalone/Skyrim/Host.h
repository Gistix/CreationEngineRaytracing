#pragma once

#include "PCH.h"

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

		// Frame events, all on the render thread
		void OnDeviceCreated(ID3D11Device* a_device);
		void OnRenderTargetsCreated();
		void OnPreRenderWorld();
		void OnPostRenderWorld() { m_Traced = false; }
		void OnPostBlendedDecals();

	private:
		void OnFailed() override;

		bool CreateResources();
		void ApplySettings();
		void UpdateFeatureData();
		void Trace();

		// The game's screen space effects run after the composite, path tracing already includes them
		void SuppressAmbientOcclusion(bool a_suppress);
		void ClearReflectionMask();

		// Culled geometry no longer covers what the last frame left in the depth and motion vectors
		void ClearCulledTargets();

		// Decals, soft particles and fog read copies of the main depth
		void CopyDepth();

		bool m_Installed = false;
		bool m_RendererReady = false;
		bool m_ResourcesReady = false;
		bool m_Traced = false;

		// The game's setting while it is replaced
		std::optional<bool> m_AmbientOcclusion;
	};
}
