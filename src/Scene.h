#pragma once

#include "SceneGraph.h"

#include <chrono>

#include "Renderer/RenderNode.h"

#include "interop/CameraData.hlsli"
#include "interop/SharedData.hlsli"

#include "Types/CameraRuntimeData.h"
#include "Types/MenuState.h"
#include "Types/Settings.h"

#include "INISettings.h"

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

	// Frame split between ExecuteEarly (scene geometry, TLAS, shadow mask) and Execute (lighting)
	uint64_t m_EarlyFrameIndex = Constants::INVALID_FRAME_INDEX;
	bool m_FrameTimerActive = false;
	float m_FrameCpuTime = 0.0f;
	std::chrono::high_resolution_clock::time_point m_FrameCpuStart;

	nvrhi::ICommandList* BeginExecution();
	void FinishExecution(nvrhi::ICommandList* commandList);
	void PauseFrameCpuTimer();

	// ExecuteEarly ran this frame and the frame is still open
	bool IsEarlyFrameOpen() const;
	// Continues an open frame in the reopened command list
	nvrhi::ICommandList* ResumeFrame();
	// Ends the submission after a phase: closes the frame when nothing later is left, otherwise flushes
	void EndPhase(nvrhi::ICommandList* commandList, bool laterWork);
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

	// Ray-traced engine shadow mask: Global Illumination mode, or standalone when no mode is selected
	inline bool IsRaytracedShadowsActive() const
	{
		const auto mode = m_Settings.GeneralSettings.Mode;
		return m_Settings.Enabled && m_Settings.GeneralSettings.RaytracedShadows && (mode == Mode::GlobalIllumination || mode == Mode::None);
	}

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

	// Runs the Early render phase right after the game's shadow maps (scene update, TLAS, volumetric
	// visibility). Returns false when nothing ran, in which case Execute runs everything.
	bool ExecuteEarly();

	// Runs the ShadowMask render phase right after the game's z-prepass. Returns true when the
	// ray-traced shadow mask was written; false means the host should render the engine shadow mask.
	bool ExecuteShadowMask();

	void Execute();

	void UpdateCameraData() const;

	void UpdateFeatureData(void* data, uint32_t size);

	void SetSkyHemisphere(void* skyHemi);
	void SetSkinDetailNormal(void* skinDetailNormal);
	void SetWaterFlowMap(void* skyHemi);

	float GetResolutionScale() const;

	void UpdateSettings(Settings settings);

	void ReloadShaders();

#if defined(FALLOUT4)
	void TryShareBuffer(REX::W32::ID3D11Buffer* buffer);

	ID3D12Resource* GetSharedBuffer(REX::W32::ID3D11Buffer* buffer);

	void TryReleaseBuffer(REX::W32::ID3D11Buffer* buffer);
#endif
};