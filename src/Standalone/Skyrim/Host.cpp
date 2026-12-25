#include "Host.h"

#include "API.h"
#include "Config.h"
#include "Renderer.h"
#include "Scene.h"
#include "SkyCube.h"

namespace Standalone
{
	namespace
	{
		struct CreateDeviceAndSwapChain
		{
			static HRESULT WINAPI thunk(IDXGIAdapter* a_adapter, D3D_DRIVER_TYPE a_driverType, HMODULE a_software, UINT a_flags,
				const D3D_FEATURE_LEVEL* a_featureLevels, UINT a_featureLevelCount, UINT a_sdkVersion, const DXGI_SWAP_CHAIN_DESC* a_swapChainDesc,
				IDXGISwapChain** a_swapChain, ID3D11Device** a_device, D3D_FEATURE_LEVEL* a_featureLevel, ID3D11DeviceContext** a_context)
			{
				const auto result = func(a_adapter, a_driverType, a_software, a_flags, a_featureLevels, a_featureLevelCount, a_sdkVersion,
					a_swapChainDesc, a_swapChain, a_device, a_featureLevel, a_context);
				if (SUCCEEDED(result) && a_device && *a_device)
					Host::Get().OnDeviceCreated(*a_device);
				return result;
			}
			static inline decltype(&thunk) func = nullptr;
		};

		struct BSShaderRenderTargets_Create
		{
			static void thunk()
			{
				func();
				Host::Get().OnRenderTargetsCreated();
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// The world camera is set and the shadow maps are done
		struct Main_RenderWorld
		{
			static void thunk(bool a_arg1)
			{
				Host::Get().OnPreRenderWorld();
				func(a_arg1);
				Host::Get().OnPostRenderWorld();
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// Last draw of the opaque scene, the sky is already behind it. Water, effects and the game's fog follow
		// and must be drawn over the path traced scene.
		struct BSShaderAccumulator_RenderBlendedDecals
		{
			static void thunk(RE::BSShaderAccumulator* a_accumulator, uint32_t a_flags)
			{
				func(a_accumulator, a_flags);
				Host::Get().OnPostBlendedDecals();
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// Address of the blended decals call. Fails if the game's code isn't what we expect there.
		std::uintptr_t FindBlendedDecalsCall()
		{
			const auto site = REL::RelocationID(99938, 106583).address() + REL::Relocate(0x319, 0x308);

			std::uint8_t opcode;
			std::int32_t displacement;
			std::memcpy(&opcode, reinterpret_cast<const void*>(site), sizeof(opcode));
			std::memcpy(&displacement, reinterpret_cast<const void*>(site + 1), sizeof(displacement));
			if (opcode != 0xE8)
				throw std::runtime_error("the blended decals are not drawn where expected in this game version");

			const auto target = site + 5 + displacement;
			if (target != REL::RelocationID(99942, 106587).address()) {
				// Another plugin's hook lives outside the game's code, it is called as the original
				const auto text = REL::Module::get().segment(REL::Segment::textx);
				if (target >= text.address() && target < text.address() + text.size())
					throw std::runtime_error("something else is drawn in place of the blended decals in this game version");
				logger::info("[Standalone] The blended decals are already hooked by another plugin, chaining");
			}
			return site;
		}

		// Missing in the main menu, which draws the world without a cell
		bool HasWorld()
		{
			const auto* player = RE::PlayerCharacter::GetSingleton();
			if (!player || !player->GetParentCell() || !RE::Main::WorldRootCamera())
				return false;

			auto* shadowSceneNode = Util::Adapter::GetShaderManagerState().shadowSceneNode[0];
			if (!shadowSceneNode)
				return false;
			const auto* sunLight = shadowSceneNode->GetRuntimeData().sunLight;
			return sunLight && sunLight->light;
		}
	}

	Host& Host::Get()
	{
		// Leaked, releasing D3D objects during static teardown isn't safe
		static auto* instance = new Host();
		return *instance;
	}

	void Host::Install()
	{
		if (REL::Module::IsVR()) {
			logger::error("[Standalone] Skyrim VR is not supported without Community Shaders, standalone mode is off");
			return;
		}

		if (Scene::GetSingleton()->IsDXVK()) {
			logger::error("[Standalone] DXVK is not supported without Community Shaders, standalone mode is off");
			return;
		}

		try {
			// Checked before anything is patched
			const auto blendedDecals = FindBlendedDecalsCall();

			const auto original = SKSE::PatchIAT(CreateDeviceAndSwapChain::thunk, "d3d11.dll", "D3D11CreateDeviceAndSwapChain");
			if (!original)
				throw std::runtime_error("the game does not import D3D11CreateDeviceAndSwapChain");
			CreateDeviceAndSwapChain::func = reinterpret_cast<decltype(CreateDeviceAndSwapChain::func)>(original);

			stl::write_thunk_call<BSShaderAccumulator_RenderBlendedDecals>(blendedDecals);
		} catch (const std::exception& error) {
			logger::error("[Standalone] {}, standalone mode is off", error.what());
			return;
		}

		stl::detour_thunk<BSShaderRenderTargets_Create>(REL::RelocationID(100458, 107175));
		stl::detour_thunk<Main_RenderWorld>(REL::RelocationID(100424, 107142));

		Config::Get().Load();

		m_Installed = true;
		logger::info("[Standalone] Installed");
	}

	void Host::OnDataLoaded()
	{
		if (!m_Installed || m_Failed)
			return;

		if (!m_ResourcesReady) {
			logger::error("[Standalone] The renderer was never set up, path tracing is off");
			return;
		}

		SkyCube::Install();

		// Adds the raster snow's highlights to the final scene
		if (auto* setting = RE::GetINISetting("bEnableImprovedSnow:Display"))
			setting->data.b = false;
	}

	void Host::OnFailed()
	{
		m_Traced = false;
		SuppressAmbientOcclusion(false);
	}

	void Host::OnDeviceCreated(ID3D11Device* a_device)
	{
		if (m_RendererReady) {
			logger::warn("[Standalone] The game created a second D3D11 device, keeping the first");
			return;
		}

		Guard("Setup", [&] {
			CreateDevice(a_device);
			CreatePasses();
			CreateRenderer(Config::Get().GetValues().renderer);

			m_RendererReady = true;
			logger::info("[Standalone] Renderer initialized");
		});
	}

	void Host::OnRenderTargetsCreated()
	{
		// The renderer tracks the game's buffers and textures, so it has to be ready before the first menu frees any
		if (!m_RendererReady || m_ResourcesReady)
			return;
		Guard("Creating resources", [&] { m_ResourcesReady = CreateResources(); });
	}

	bool Host::CreateResources()
	{
		auto* sceneColor = TargetTexture(kSceneColor);
		if (!sceneColor)
			throw std::runtime_error("the game has no scene color target");

		const auto sceneDesc = Describe(sceneColor);
		CreateInputs({ sceneDesc.Width, sceneDesc.Height });

		::Initialize(Config::Get().GetValues().settings);

		UpdateFeatureData();

		ConnectOutputs();

		const auto status = std::format("Path tracing at {}x{}", sceneDesc.Width, sceneDesc.Height);
		logger::info("[Standalone] {}", status);
		SetStatus(status);
		return true;
	}

	void Host::ApplySettings()
	{
		if (!Config::Get().Update())
			return;
		::UpdateSettings(Config::Get().GetValues().settings);
		UpdateFeatureData();
	}

	void Host::UpdateFeatureData()
	{
		// Same light balance as Community Shaders' linear lighting, without it the sun outshines everything else.
		// Only the path tracer is linear, the standalone shaders convert from and to the game's gamma.
		FeatureData data{};
		auto& linearLighting = data.LinearLighting;
		linearLighting.enableLinearLighting = 1;
		linearLighting.vanillaDiffuseColorMult = 1.0f;
		// The game's light colors are what a white surface reflects
		linearLighting.directionalLightMult = DirectX::XM_PI;
		linearLighting.pointLightMult = DirectX::XM_PI;
		linearLighting.ambientMult = 1.0f;
		linearLighting.glowmapMult = 0.66f;
		linearLighting.effectLightingMult = 0.32f;
		linearLighting.membraneEffectMult = 1.0f;
		linearLighting.bloodEffectMult = 1.0f;
		linearLighting.projectedEffectMult = 1.0f;
		linearLighting.deferredEffectMult = 1.0f;
		linearLighting.otherEffectMult = 1.0f;
		linearLighting.emitColorMult = 1.0f;

		// Distant terrain and objects are black without these
		auto& lodBlending = data.LODBlending;
		lodBlending.LODTerrainBrightness = 1.0f;
		lodBlending.LODObjectBrightness = 1.0f;
		lodBlending.LODObjectSnowBrightness = 1.0f;
		lodBlending.LODTerrainGamma = 1.0f;
		lodBlending.LODObjectGamma = 1.0f;
		lodBlending.LODObjectSnowGamma = 1.0f;

		// Path tracing reads no other hair fields
		const auto& hairOverride = Config::Get().GetValues().hairOverride;
		data.HairSpecular.Enabled = hairOverride.enabled ? 1 : 0;
		data.HairSpecular.HairGlossiness = hairOverride.smoothness * 100.0f;
		data.HairSpecular.BaseColorMult = hairOverride.baseColorMult;
		::UpdateFeatureData(&data, sizeof(data));
	}

	void Host::Trace()
	{
		// Clip space offsets to pixels
		const auto* state = RE::BSGraphics::State::GetSingleton();
		SetJitter({ -state->projectionPosScaleX * state->screenWidth * 0.5f, state->projectionPosScaleY * state->screenHeight * 0.5f });
		::UpdateCamera();

		if (auto* cube = SkyCube::GetSRV())
			ProjectSky(cube);

		RunOnD3D12([] {
			::Execute();
			::PostExecution();
		});
	}

	void Host::SuppressAmbientOcclusion(bool a_suppress)
	{
		auto* manager = RE::ImageSpaceManager::GetSingleton();
		auto* effect = manager ? manager->GetRuntimeData().BSImagespaceShaderISSAOBlurH : nullptr;
		if (!effect)
			return;

		if (a_suppress && !m_AmbientOcclusion)
			m_AmbientOcclusion = std::exchange(effect->enableSAO, false);
		else if (!a_suppress && m_AmbientOcclusion)
			effect->enableSAO = *std::exchange(m_AmbientOcclusion, std::nullopt);
	}

	void Host::ClearReflectionMask()
	{
		// The normals target of this frame, its other channels mark where the opaque scene gets reflections.
		// Water writes its own afterwards.
		std::array<ID3D11RenderTargetView*, 3> targets{};
		m_Context11->OMGetRenderTargets(static_cast<UINT>(targets.size()), targets.data(), nullptr);

		const auto normals = ResolveTarget(RE::RENDER_TARGET::kNORMAL_TAAMASK_SSRMASK);
		const auto normalsSwap = ResolveTarget(RE::RENDER_TARGET::kNORMAL_TAAMASK_SSRMASK_SWAP);
		constexpr float zero[4]{};
		if (targets[2] && ((normals && targets[2] == normals->rtView) || (normalsSwap && targets[2] == normalsSwap->rtView)))
			m_Context11->ClearRenderTargetView(targets[2], zero);

		for (auto* target : targets) {
			if (target)
				target->Release();
		}
	}

	void Host::ClearCulledTargets()
	{
		const auto& depthStencils = RE::BSGraphics::Renderer::GetSingleton()->GetDepthStencilData().depthStencils;
		for (const auto target : { RE::RENDER_TARGET_DEPTHSTENCIL::kMAIN, RE::RENDER_TARGET_DEPTHSTENCIL::kMAIN_COPY, RE::RENDER_TARGET_DEPTHSTENCIL::kPOST_ZPREPASS_COPY }) {
			if (auto* view = reinterpret_cast<ID3D11DepthStencilView*>(depthStencils[target].views[0]))
				m_Context11->ClearDepthStencilView(view, D3D11_CLEAR_DEPTH, 1.0f, 0);
		}

		constexpr float zero[4]{};
		if (const auto motionVectors = ResolveTarget(RE::RENDER_TARGET::kMOTION_VECTOR); motionVectors && motionVectors->rtView)
			m_Context11->ClearRenderTargetView(motionVectors->rtView, zero);
	}

	void Host::CopyDepth()
	{
		const auto& targets = RE::BSGraphics::Renderer::GetSingleton()->GetDepthStencilData().depthStencils;
		auto* depth = reinterpret_cast<ID3D11Texture2D*>(targets[RE::RENDER_TARGET_DEPTHSTENCIL::kMAIN].texture);
		for (const auto copy : { RE::RENDER_TARGET_DEPTHSTENCIL::kMAIN_COPY, RE::RENDER_TARGET_DEPTHSTENCIL::kPOST_ZPREPASS_COPY }) {
			if (auto* texture = reinterpret_cast<ID3D11Texture2D*>(targets[copy].texture))
				m_Context11->CopyResource(texture, depth);
		}
	}

	void Host::OnPreRenderWorld()
	{
		m_Traced = false;
		if (!m_ResourcesReady)
			return;

		Guard("Path tracing", [&] {
			ApplySettings();
			if (!Config::Get().GetValues().enabled || !HasWorld()) {
				SuppressAmbientOcclusion(false);
				return;
			}

			Trace();
			SuppressAmbientOcclusion(true);
			if (Scene::GetSingleton()->ApplyPathTracingCull())
				ClearCulledTargets();
			m_Traced = true;
		});
	}

	void Host::OnPostBlendedDecals()
	{
		if (!std::exchange(m_Traced, false))
			return;

		Guard("Compositing", [&] {
			ClearReflectionMask();

			const auto extent = Renderer::GetSingleton()->GetDynamicResolution();
			m_Composite.UpdateConstants(m_Context11.get(), extent, extent, {});
			m_Composite.Color(m_Context11.get(), m_PassState.get(), GetInputs());
			// A single non-finite pixel would stay in the game's auto exposure
			m_Composite.Sanitize(m_Context11.get(), m_PassState.get());
			m_Composite.DepthMotionVectors(m_Context11.get(), m_PassState.get(), GetInputs(), true);
			CopyDepth();
		});
	}
}
