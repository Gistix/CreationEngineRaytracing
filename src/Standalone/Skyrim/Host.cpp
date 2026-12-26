#include "Host.h"

#include "API.h"
#include "Hooks.h"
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
				// The game's resources have to be shareable from the first one
				if (SUCCEEDED(result) && a_device && *a_device)
					Hooks::InstallD3D11(*a_device);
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

		// Picks this frame's jitter, before the camera is built with it
		struct Main_UpdateJitter
		{
			static void thunk(RE::BSGraphics::State* a_state)
			{
				func(a_state);
				if (Host::Get().ReplacesJitter())
					a_state->projectionPosScaleX = a_state->projectionPosScaleY = 0.0f;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// The post processing chain, TAA is part of it
		struct Main_PostProcessing
		{
			static void thunk(RE::ImageSpaceManager* a_manager, uint32_t a_arg2, RE::RENDER_TARGET a_target, void* a_arg4, bool a_arg5)
			{
				auto* temporalAA = Host::Get().ConsumeReconstructed() && a_manager ? a_manager->GetRuntimeData().BSImagespaceShaderISTemporalAA : nullptr;
				const bool enabled = temporalAA && std::exchange(temporalAA->taaEnabled, false);
				func(a_manager, a_arg2, a_target, a_arg4, a_arg5);
				if (enabled)
					temporalAA->taaEnabled = true;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// Address of a call inside an engine function. Fails if the game's code isn't what we expect there.
		std::uintptr_t FindCall(const char* a_name, std::uintptr_t a_site, REL::RelocationID a_target)
		{
			std::uint8_t opcode;
			std::int32_t displacement;
			std::memcpy(&opcode, reinterpret_cast<const void*>(a_site), sizeof(opcode));
			std::memcpy(&displacement, reinterpret_cast<const void*>(a_site + 1), sizeof(displacement));
			if (opcode != 0xE8)
				throw std::runtime_error(std::format("{} is not called where expected in this game version", a_name));

			const auto target = a_site + 5 + displacement;
			if (target != a_target.address()) {
				// Another plugin's hook lives outside the game's code, it is called as the original
				const auto text = REL::Module::get().segment(REL::Segment::textx);
				if (target >= text.address() && target < text.address() + text.size())
					throw std::runtime_error(std::format("something else is called in place of {} in this game version", a_name));
				logger::info("[Standalone] {} is already hooked by another plugin, chaining", a_name);
			}
			return a_site;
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
			logger::info("[Standalone] DXVK needs a plugin that hosts the renderer, standalone mode is off");
			return;
		}

		try {
			// Checked before anything is patched
			const auto blendedDecals = FindCall("RenderBlendedDecals",
				REL::RelocationID(99938, 106583).address() + REL::Relocate(0x319, 0x308), REL::RelocationID(99942, 106587));
			// The GOG version is built differently
			const bool isGOG = !GetModuleHandleW(L"steam_api64.dll");
			const auto jitter = FindCall("UpdateJitter",
				REL::RelocationID(75460, 77245).address() + REL::Relocate(0xE5, isGOG ? 0x133 : 0xE2), REL::RelocationID(75709, 77518));
			const auto postProcessing = FindCall("The post processing",
				REL::RelocationID(100430, 107148).address() + REL::Relocate(0x1F0, 0x1E7), REL::RelocationID(99023, 105674));

			const auto original = SKSE::PatchIAT(CreateDeviceAndSwapChain::thunk, "d3d11.dll", "D3D11CreateDeviceAndSwapChain");
			if (!original)
				throw std::runtime_error("the game does not import D3D11CreateDeviceAndSwapChain");
			CreateDeviceAndSwapChain::func = reinterpret_cast<decltype(CreateDeviceAndSwapChain::func)>(original);

			stl::write_thunk_call<BSShaderAccumulator_RenderBlendedDecals>(blendedDecals);
			stl::write_thunk_call<Main_UpdateJitter>(jitter);
			// Community Shaders sets up TAA in its own hook on this call, the function itself runs after that
			if (Scene::GetSingleton()->m_HasCommunityShaders)
				stl::detour_thunk<Main_PostProcessing>(REL::RelocationID(99023, 105674));
			else
				stl::write_thunk_call<Main_PostProcessing>(postProcessing);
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
		if (!m_Installed || m_Failed || m_Hosted)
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
		m_Reconstructed = false;
		SuppressAmbientOcclusion(false);
	}

	void Host::OnRenderTargetsCreated()
	{
		if (m_ResourcesReady || m_Hosted)
			return;

		// A host initializes the renderer in its own hook on this function, it is installed before ours and ran already
		if (Renderer::GetSingleton()->IsInitialized()) {
			m_Hosted = true;
			logger::info("[Standalone] Another plugin hosts the renderer, standalone mode is off");
			return;
		}

		// The renderer tracks the game's buffers and textures, so it has to be ready before the first menu frees any
		Guard("Setup", [&] {
			CreateDevice(::Renderer::GetNativeD3D11Device());
			CreatePasses();
			CreateRenderer(Config::Get().GetValues().renderer);
			m_RayReconstruction.Initialize(m_Device12.get());

			Scene::GetSingleton()->m_IsStandalone = true;
			logger::info("[Standalone] Renderer initialized");

			m_ResourcesReady = CreateResources();
		});
	}

	bool Host::CreateResources()
	{
		auto* sceneColor = TargetTexture(kSceneColor);
		if (!sceneColor)
			throw std::runtime_error("the game has no scene color target");

		const auto sceneDesc = Describe(sceneColor);
		CreateInputs({ sceneDesc.Width, sceneDesc.Height });

		ReadSettings();
		::Initialize(m_Values.settings);

		UpdateFeatureData();

		ConnectOutputs();

		const auto status = std::format("Path tracing at {}x{}", sceneDesc.Width, sceneDesc.Height);
		logger::info("[Standalone] {}", status);
		SetStatus(status);
		return true;
	}

	void Host::ApplySettings()
	{
		// Ray Reconstruction can turn itself off
		const bool changed = Config::Get().Update();
		const auto ratios = Util::Adapter::GetDynamicResolutionRatios();
		const bool upscaled = ratios.x < 1.0f || ratios.y < 1.0f;
		if (!changed && upscaled == m_GameUpscaled && m_RayReconstruction.IsAvailable() == m_RayReconstructionAvailable)
			return;
		m_GameUpscaled = upscaled;
		ReadSettings();
		::UpdateSettings(m_Values.settings);
		UpdateFeatureData();
	}

	void Host::ReadSettings()
	{
		m_Values = Config::Get().GetValues();
		m_RayReconstructionAvailable = m_RayReconstruction.IsAvailable();

		auto* scene = Scene::GetSingleton();
		scene->m_LinearScene = m_Values.linearLighting && scene->m_HasCommunityShaders;
		SetLinearScene(scene->m_LinearScene);

		auto& denoiser = m_Values.settings.GeneralSettings.Denoiser;
		if (denoiser == Denoiser::DLSS_RR && !m_RayReconstructionAvailable) {
			logger::warn("[Standalone] DLSS Ray Reconstruction is off, {}. Using NRD Reblur", m_RayReconstruction.GetUnavailableReason());
			denoiser = Denoiser::NRD_Reblur;
		} else if (denoiser == Denoiser::DLSS_RR && m_GameUpscaled) {
			logger::warn("[Standalone] DLSS Ray Reconstruction is off while the game itself is upscaled. Using NRD Reblur");
			denoiser = Denoiser::NRD_Reblur;
		}

		m_Reconstructing = m_Values.enabled && denoiser == Denoiser::DLSS_RR;
		m_TraceSize = m_Reconstructing ? GetTraceSize(m_Values.upscaling) : m_SceneSize;
		// Set at native resolution too, the renderer takes its jitter from us then
		Renderer::GetSingleton()->SetRenderExtent(m_Reconstructing ? m_TraceSize : uint2{});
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
		const auto& hairOverride = m_Values.hairOverride;
		data.HairSpecular.Enabled = hairOverride.enabled ? 1 : 0;
		data.HairSpecular.HairGlossiness = hairOverride.smoothness * 100.0f;
		data.HairSpecular.BaseColorMult = hairOverride.baseColorMult;
		::UpdateFeatureData(&data, sizeof(data));
	}

	void Host::CopyWaterFlowMap()
	{
		// Created with the first cell that has flowing water
		static const REL::Relocation<RE::NiPointer<RE::NiSourceTexture>*> flowMap{ REL::RelocationID(527694, 414616) };
		const auto* source = flowMap->get();
		if (!source || !source->rendererTexture || !source->rendererTexture->texture)
			return;

		auto* texture = reinterpret_cast<ID3D11Texture2D*>(source->rendererTexture->texture);
		const auto from = Describe(texture);
		const auto to = Describe(m_WaterFlowMap.texture.get());
		if (from.Width != to.Width || from.Height != to.Height || from.Format != to.Format || from.MipLevels != to.MipLevels) {
			if (!std::exchange(m_FlowMapWarned, true))
				logger::warn("[Standalone] The game's water flow map is {}x{} with format {}, water will not flow", from.Width, from.Height, static_cast<uint32_t>(from.Format));
			return;
		}
		m_Context11->CopyResource(m_WaterFlowMap.texture.get(), texture);
	}

	void Host::Trace()
	{
		if (m_Reconstructing) {
			UpdateTraceJitter(m_TraceSize);
		} else {
			// Clip space offsets to rendered pixels
			const auto* state = RE::BSGraphics::State::GetSingleton();
			const auto ratios = Util::Adapter::GetDynamicResolutionRatios();
			SetJitter({ -state->projectionPosScaleX * state->screenWidth * ratios.x * 0.5f, state->projectionPosScaleY * state->screenHeight * ratios.y * 0.5f });
		}
		::UpdateCamera();

		if (auto* cube = SkyCube::GetSRV())
			ProjectSky(cube);
		CopyWaterFlowMap();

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
		m_Reconstructed = false;
		if (!m_ResourcesReady)
			return;

		// A skipped frame breaks the history
		if (!std::exchange(m_HistoryValid, false))
			m_ResetReconstruction = true;

		Guard("Path tracing", [&] {
			ApplySettings();
			if (!m_Values.enabled || !HasWorld()) {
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

			auto* renderer = Renderer::GetSingleton();
			const auto extent = renderer->GetDynamicResolution();
			m_Composite.UpdateConstants(m_Context11.get(), extent, m_Reconstructing ? m_SceneSize : extent, m_Reconstructing ? renderer->GetJitter() : float2{});

			if (m_Reconstructing) {
				try {
					// Not every mode exists at every resolution
					const auto upscaling = m_TraceSize != m_SceneSize ? m_Values.upscaling : Upscaling::Native;
					m_Reconstructed = m_HistoryValid = Upscale(m_TraceSize, upscaling, m_Values.reconstructionModel);
				} catch (const std::exception& error) {
					// Path tracing continues with NRD
					m_RayReconstruction.Disable(error.what());
				}
			}
			if (!m_Reconstructed)
				m_Composite.Color(m_Context11.get(), m_PassState.get(), GetInputs());
			// A single non-finite pixel would stay in the game's auto exposure
			m_Composite.Sanitize(m_Context11.get(), m_PassState.get());
			m_Composite.DepthMotionVectors(m_Context11.get(), m_PassState.get(), GetInputs(), true);
			CopyDepth();
		});
	}
}
