#pragma once

#include "SceneGraph.h"

#include "Renderer/RenderNode.h"

#include "interop/CameraData.hlsli"
#include "interop/SharedData.hlsli"

#include "Types/CameraRuntimeData.h"
#include "Types/MenuState.h"
#include "Types/RasterSettings.h"
#include "Types/Settings.h"

#include "INISettings.h"

namespace Pass::Raster::GPUDriven
{
	class Context;
}

struct Scene
{
	eastl::unique_ptr<SceneGraph> m_SceneGraph;

	eastl::unique_ptr<CameraData> m_CameraData;

#if defined(FALLOUT4)	
	mutable CameraRuntimeData m_PrevCameraRuntimeData{};
#endif

	mutable CameraRuntimeData m_CameraRuntimeData{};

	nvrhi::BufferHandle m_CameraBuffer;

	eastl::unique_ptr<FeatureData> m_FeatureData;
	bool m_DirtyFeatureData = true;
	uint64_t m_LightingRevision = 0;
	nvrhi::BufferHandle m_FeatureBuffer;

	void* m_SkyHemisphereResource = nullptr;
	nvrhi::TextureHandle m_SkyHemisphereTexture;

	void* m_SkinDetailNormalResource = nullptr;
	winrt::com_ptr<IUnknown> m_SkinDetailNormalOwner;
	nvrhi::TextureHandle m_SkinDetailNormalTexture;

	mutable nvrhi::TextureHandle m_ProjNoiseTexture;

	nvrhi::BufferHandle m_SobolBuffer;
	bool m_NeedsSobolUpload = false;
	eastl::vector<uint32_t> m_SobolData;
	void CreateSobolBuffer();

	void* m_WaterFlowMapResource = nullptr;
	nvrhi::TextureHandle m_WaterFlowMapTexture;

	int32_t* g_FlowMapSize = nullptr;
	float4* g_DisplacementCellTexCoordOffset = nullptr;
	RE::NiPoint2* g_DisplacementMeshPos = nullptr;
	RE::NiPoint2* g_DisplacementMeshFlowCellOffset = nullptr;

	// High Resolution time, updated every frame
	float* g_Time = nullptr;

	RE::NiPointer<RE::NiSourceTexture>* g_TreeLODAtlasTex = nullptr;
	RE::NiPointer<RE::NiSourceTexture>* g_TreeLODAtlasNormalTex = nullptr;

	// Used to draw full LOD when world map is open
	bool* g_BypassSubIndexVisibility = nullptr;

#if defined(FALLOUT4)
	std::mutex m_BufferMutex;
	eastl::unordered_map<ID3D11Buffer*, winrt::com_ptr<ID3D12Resource>> m_Buffers;
#endif

	CESEAdapter::REX::EnumSet<MenuState> m_MenuState;
	uint m_MenuStateUpdateFrame = 0;

	Settings m_Settings;

	// Raster (depth prepass, deferred G-buffer, shadow maps), set by the caller apart from Settings
	RasterSettings m_RasterSettings;
	RasterTargets m_RasterTargets;
	// Owned by the Raster Scene Depth node, null while the render graph has none
	Pass::Raster::GPUDriven::Context* m_RasterContext = nullptr;

	bool m_IsDXVK = false;

#if defined(SKYRIM)
	// Without it the feature data stays empty and lights carry none of its extra data
	bool m_HasCommunityShaders = false;

	// No other plugin initialized the renderer, the standalone host runs it
	bool m_IsStandalone = false;

	// The game's scene is linear, Community Shaders' linear lighting does that. Only set by the standalone host.
	bool m_LinearScene = false;
#endif

	INISettings m_INISettings;

	spdlog::level::level_enum logLevel = spdlog::level::info;

	Scene();

	void Load();

	void PostPostLoad();

	void DataLoaded();

	void SetLogLevel(spdlog::level::level_enum a_level = spdlog::level::info);
	spdlog::level::level_enum GetLogLevel();

	bool IsDXVK() const { return m_IsDXVK; }

	static Scene* GetSingleton()
	{
		static Scene singleton;
		return &singleton;
	}

	SceneGraph* GetSceneGraph() const;

	inline auto GetCameraData() const { return m_CameraData.get(); }
	inline const CameraRuntimeData& GetCameraRuntimeData() const { return m_CameraRuntimeData; }

	inline auto GetCameraBuffer() const { return m_CameraBuffer; }

	inline auto GetFeatureBuffer() const { return m_FeatureBuffer; }
	uint64_t GetLightingRevision() const { return m_LightingRevision; }

	auto GetMenuState()
	{
		auto frameCount = Util::Adapter::GetGraphicsFrameCount();

		if (m_MenuStateUpdateFrame != frameCount) {
			m_MenuState = Util::Adapter::GetMenuState();

			m_MenuStateUpdateFrame = frameCount;
		}

		return m_MenuState;
	}

	bool CanCull()
	{
		return GetMenuState().none(MenuState::MainMenu, MenuState::LoadingMenu);
	}

	inline bool IsPathTracingActive() const { return m_Settings.Enabled && m_Settings.GeneralSettings.Mode == Mode::PathTracing; };

	inline bool IsRasterActive() const { return m_Settings.Enabled && m_RasterSettings.Enabled && m_RasterTargets.albedo && m_RasterTargets.depth; }

	// Geometry the raster draws is kept out of the game's prepass and shadow map registration
	inline bool ApplyRasterCull() { return IsRasterActive() && CanCull(); }

	// Without a shadow target the game renders its own shadow maps
	inline bool ApplyRasterShadowCull() { return m_RasterTargets.shadowDepth && ApplyRasterCull(); }

	// Whether a raster view of this frame can draw a world space sphere (true until the views exist)
	bool IsVisibleToRaster(const RE::NiBound& bound) const;

	// The shadow map behind this accumulator is one CERT rendered this frame
	bool IsRasterShadowAccumulator(const void* accumulator) const;

	inline bool ApplyPathTracingCull() 
	{ 
		return IsPathTracingActive() &&
			m_Settings.ExperimentalSettings.PathTracingCull != PTCullMode::Disabled && CanCull();
	}

	inline bool ApplyFullPathTracingCull()
	{
		return IsPathTracingActive() &&
			m_Settings.ExperimentalSettings.PathTracingCull == PTCullMode::Full && CanCull();
	}

	inline nvrhi::ITexture* GetSkyHemiTexture() const { return m_SkyHemisphereTexture; }
	nvrhi::ITexture* GetSkinDetailNormalTexture() const;

	nvrhi::ITexture* GetProjNoiseTexture() const;
	inline nvrhi::IBuffer* GetSobolBuffer() const { return m_SobolBuffer; }

	inline nvrhi::ITexture* GetFlowMapTexture() const { return m_WaterFlowMapTexture; }

	void UpdateMode(Mode mode);

	void Initialize();

	void Execute();

	void UpdateCameraData() const;

	void UpdateFeatureData(void* data, uint32_t size);

	void SetSkyHemisphere(void* skyHemi);
	void SetSkinDetailNormal(void* skinDetailNormal);
	void SetWaterFlowMap(void* skyHemi);

	float GetResolutionScale() const;

	void UpdateSettings(Settings settings);

	void UpdateRasterSettings(const RasterSettings& settings);
	void SetRasterTargets(const RasterTargets& targets);
	RasterOutputs GetRasterOutputs();

	// Whether the last Execute drew into the raster targets
	bool HasRasterFrame() const;

	// Around the sun's shadow render, see Context::TakeSunShadowSlices
	uint32_t TakeRasterSunShadowSlices();
	uint32_t TakeRasterLocalShadowSlices(const void* light);
	void OnRasterSunShadowsCleared();

	// Inserts the raster passes after Transform Composition
	void AddRasterNodes();
	void PushRasterState();

	void ReloadShaders();

#if defined(FALLOUT4)
	void TryShareBuffer(REX::W32::ID3D11Buffer* buffer);

	ID3D12Resource* GetSharedBuffer(REX::W32::ID3D11Buffer* buffer);

	void TryReleaseBuffer(REX::W32::ID3D11Buffer* buffer);
#endif
};