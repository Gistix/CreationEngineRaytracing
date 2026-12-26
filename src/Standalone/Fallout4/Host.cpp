#include "Host.h"

#include "API.h"
#include "Menu.h"
#include "Renderer.h"
#include "Scene.h"
#include "SkyCube.h"

namespace Standalone
{
	namespace
	{
		// Plugins that drive this one through API.h
		constexpr std::array kHosts{ L"FO4CommunityShaders.dll", L"Raytracing.dll" };

		// Address of a call inside an engine function. Fails if the game's code isn't what we expect there.
		std::uintptr_t FindCall(const char* a_name, const REL::VariantID& a_function, const std::array<std::ptrdiff_t, 3>& a_offsets, const REL::VariantID& a_target)
		{
			const auto site = a_function.address() + a_offsets[static_cast<size_t>(REX::FModule::GetRuntimeIndex())];

			std::uint8_t opcode;
			std::int32_t displacement;
			std::memcpy(&opcode, reinterpret_cast<const void*>(site), sizeof(opcode));
			std::memcpy(&displacement, reinterpret_cast<const void*>(site + 1), sizeof(displacement));
			if (opcode != 0xE8)
				throw std::runtime_error(std::format("{} is not a call in this game version", a_name));

			const auto target = site + 5 + displacement;
			if (target != a_target.address()) {
				// Another plugin's hook lives outside the game's code, it is called as the original
				const auto text = REX::FModule::GetExecutingModule().GetSection(".text");
				if (target >= text.GetAddress() && target < text.GetAddress() + text.GetSize())
					throw std::runtime_error(std::format("{} calls something else in this game version", a_name));
				logger::info("[Standalone] {} is already hooked by another plugin, chaining", a_name);
			}
			return site;
		}

		template <class T>
		void HookCall(std::uintptr_t a_site)
		{
			T::func = REL::GetTrampoline().write_call<5>(a_site, T::thunk);
		}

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
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct Renderer_ResetState
		{
			static void thunk(RE::BSGraphics::Renderer* a_renderer)
			{
				func(a_renderer);
				Host::Get().OnResetState();
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// The water update callback is the first thing a frame's world rendering runs
		struct DrawWorld_SetUpdateWaterFunc
		{
			using Callback = RE::DrawWorld::UpdateWaterFunc;

			static void Update(RE::BSGeometryListCullingProcess* a_cullingProcess)
			{
				Host::Get().OnUpdateWater();
				callback(a_cullingProcess);
			}

			static void thunk(Callback a_callback)
			{
				callback = a_callback;
				func(a_callback ? &Update : nullptr);
			}
			static inline REL::Relocation<decltype(thunk)> func;
			static inline Callback callback = nullptr;
		};

		// Picks this frame's jitter, before the camera is built with it
		struct DrawWorld_Begin_UpdateTemporalData
		{
			static void thunk(RE::BSGraphics::State* a_state)
			{
				func(a_state);
				if (Host::Get().ReplacesJitter())
					a_state->offsetX = a_state->offsetY = 0.0f;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct DrawWorld_DeferredPrePass
		{
			static void thunk()
			{
				Host::Get().OnPreDeferredPrePass();
				func();
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// The world's opaque batches, the first person model has a call of its own
		struct DrawWorld_DeferredPrePass_WorldBatches
		{
			static void thunk(RE::BSShaderAccumulator* a_accumulator, std::int32_t a_shaderType, bool a_alpha, std::int32_t a_group)
			{
				Host::Get().OnPreWorldPrepassBatches();
				func(a_accumulator, a_shaderType, a_alpha, a_group);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// Lights render their shadow maps one at a time, right before the lighting reads them
		template <class Light>
		struct ShadowLight_Render
		{
			static void thunk(Light* a_light, std::uint32_t a_mask)
			{
				func(a_light, a_mask);
				Host::Get().OnShadowLightRendered(a_light);
			}
			static inline REL::Relocation<decltype(thunk)> func;

			static void Install()
			{
				REL::Relocation<std::uintptr_t> vtbl{ Light::VTABLE[0] };
				func = vtbl.write_vfunc(RE::BSShadowLight::RENDER_SLOT, thunk);
			}
		};

		// Without a sun the spot lights still use this target
		ID3D11Texture2D* ShadowMapTexture()
		{
			return Util::Adapter::GetDepthStencilTexture(static_cast<uint32_t>(RE::BSGraphics::RenderTargetManager::QShadowMapArrayDepthStencil()));
		}

		// DrawWorld::Forward draws the sky, then the clouds with this call. Water, alpha and effects follow
		// and must be drawn over the path traced scene.
		struct DrawWorld_Forward_Clouds
		{
			static void thunk(RE::BSShaderAccumulator* a_accumulator, std::uint32_t a_group, bool a_alpha)
			{
				func(a_accumulator, a_group, a_alpha);
				Host::Get().OnPostForwardSky();
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// First call of the post processing chain, the scene is complete
		struct DrawWorld_RenderUI_RenderEffectRange
		{
			static void thunk(void* a_manager, std::uint32_t a_first, std::uint32_t a_last, std::uint32_t a_arg4, std::uint32_t a_arg5)
			{
				Host::Get().OnPreImagespace();
				func(a_manager, a_first, a_last, a_arg4, a_arg5);
				Host::Get().OnPostImagespace();
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// The game keeps jittering the camera while its TAA is enabled, only the pass itself is skipped
		struct ImageSpaceEffectTemporalAA_IsActive
		{
			static bool thunk(RE::ImageSpaceEffectTemporalAA* a_this)
			{
				return !Host::Get().ReplacesTAA() && func(a_this);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// The camera the renderer reads, missing until the world is first drawn
		bool HasWorldCamera()
		{
			const auto* camera = RE::Main::WorldRootCamera();
			for (const auto& cache : Util::Adapter::GetGraphicsState().cameraDataCache) {
				if (camera && cache.referenceCamera == camera && cache.useJitter)
					return true;
			}
			return false;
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
		for (const auto* module : kHosts) {
			if (GetModuleHandleW(module)) {
				logger::info("[Standalone] {} is loaded and hosts the renderer, standalone mode is off", stl::utf16_to_utf8(module).value_or("Another plugin"s));
				return;
			}
		}

		if (Scene::GetSingleton()->IsDXVK()) {
			logger::error("[Standalone] DXVK is not supported without Community Shaders, standalone mode is off");
			return;
		}

		// The renderer has to track the game's resources from the first one
		if (const auto* data = RE::BSGraphics::GetRendererData(); data && data->device) {
			logger::error("[Standalone] The game's renderer already exists, standalone mode is off");
			return;
		}

		try {
			// All are checked before anything is patched
			const auto createDevice = FindCall("CreateD3DAndSwapChain", RE::ID::BSGraphics::CreateD3DAndSwapChain,
				{ 0x419, 0x411, 0x410 }, RE::ID::BSGraphics::D3D11CreateDeviceAndSwapChainImportStub);
			const auto clouds = FindCall("DrawWorld::Forward", RE::ID::DrawWorld::Forward,
				{ 0x2C9, 0x2D5, 0x2D5 }, RE::ID::BSShaderAccumulator::RenderGeometryGroup);
			const auto imagespace = FindCall("DrawWorld::Render_UI", RE::ID::DrawWorld::Render_UI,
				{ 0x9F, 0x83, 0x83 }, RE::ID::ImageSpaceManager::RenderEffectRange);

			const auto temporalData = FindCall("DrawWorld::Begin", RE::ID::DrawWorld::Begin,
				{ 0x3C1, 0x38C, 0x38C }, RE::ID::BSGraphics::State::UpdateTemporalData);

			const auto worldBatches = FindCall("DrawWorld::DeferredPrePass", RE::ID::DrawWorld::DeferredPrePass,
				{ 0x36A, 0x371, 0x371 }, RE::ID::BSShaderAccumulator::RenderBatches);

			HookCall<CreateDeviceAndSwapChain>(createDevice);
			HookCall<DrawWorld_DeferredPrePass_WorldBatches>(worldBatches);
			HookCall<DrawWorld_Begin_UpdateTemporalData>(temporalData);
			HookCall<DrawWorld_Forward_Clouds>(clouds);
			HookCall<DrawWorld_RenderUI_RenderEffectRange>(imagespace);
		} catch (const std::exception& error) {
			logger::error("[Standalone] {}, standalone mode is off", error.what());
			return;
		}

		stl::detour_thunk<Renderer_ResetState>(RE::ID::BSGraphics::Renderer::ResetState);
		stl::detour_thunk<DrawWorld_SetUpdateWaterFunc>(RE::ID::DrawWorld::SetUpdateWaterFunc);
		stl::detour_thunk<DrawWorld_DeferredPrePass>(RE::ID::DrawWorld::DeferredPrePass);
		ShadowLight_Render<RE::BSShadowDirectionalLight>::Install();
		ShadowLight_Render<RE::BSShadowFrustumLight>::Install();
		ShadowLight_Render<RE::BSShadowParabolicLight>::Install();

		REL::Relocation<std::uintptr_t> temporalAA{ RE::VTABLE::ImageSpaceEffectTemporalAA[0] };
		ImageSpaceEffectTemporalAA_IsActive::func = temporalAA.write_vfunc(0x8, ImageSpaceEffectTemporalAA_IsActive::thunk);

		Config::Get().Load();
		Menu::Register();

		logger::info("[Standalone] Installed");
	}

	void Host::OnFailed()
	{
		m_Traced = false;
		m_Composited = false;
		m_Reconstructed = false;
		m_RasterDrawn = false;
		m_RasterOutputs = {};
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
			m_RasterMerge.Create(m_Device11.get());

			CreateRenderer(Config::Get().Snapshot().renderer);

			m_RayReconstruction.Initialize(m_Device12.get());

			m_RendererReady = true;
			logger::info("[Standalone] Renderer initialized");
		});
	}

	bool Host::CreateResources()
	{
		auto* sceneColor = TargetTexture(kSceneColor);
		if (!sceneColor)
			return false;

		const auto sceneDesc = Describe(sceneColor);
		CreateInputs({ sceneDesc.Width, sceneDesc.Height });

		Config::Get().ConsumeChanges();
		ReadSettings();
		::Initialize(m_Values.settings);
		if (m_Values.raster)
			::UpdateRasterSettings(m_Values.rasterSettings);
		UpdateFeatureData();

		ConnectOutputs();

		logger::info("[Standalone] Resources ready at {}x{}", sceneDesc.Width, sceneDesc.Height);
		UpdateStatus();
		return true;
	}

	void Host::OnResetState()
	{
		// The renderer tracks the game's buffers and textures, so it has to be ready before the first menu frees any
		if (!m_RendererReady || m_ResourcesReady)
			return;
		Guard("Creating resources", [&] { m_ResourcesReady = CreateResources(); });
	}

	void Host::OnUpdateWater()
	{
		if (!m_ResourcesReady)
			return;
		Guard("Rendering the sky", [&] { SkyCube::Render(m_Values.enabled); });
	}

	void Host::ApplySettings()
	{
		// Ray Reconstruction can turn itself off
		const bool changed = Config::Get().ConsumeChanges();
		if (!changed && m_RayReconstruction.IsAvailable() == m_RayReconstructionAvailable)
			return;
		ReadSettings();
		PushSettings();
		UpdateFeatureData();
		UpdateStatus();
	}

	void Host::PushSettings()
	{
		// Both rebuild the passes, this order never builds path tracing with the raster on
		if (!m_Values.raster)
			::UpdateRasterSettings(m_Values.rasterSettings);
		::UpdateSettings(m_Values.settings);
		if (m_Values.raster)
			::UpdateRasterSettings(m_Values.rasterSettings);
	}

	void Host::ReadSettings()
	{
		m_Values = Config::Get().Snapshot();
		if (m_Values.enabled || m_Values.raster)
			m_Mode = m_Values.settings.GeneralSettings.Mode;
		m_Values.settings.GeneralSettings.Mode = m_Mode;
		m_RayReconstructionAvailable = m_RayReconstruction.IsAvailable();
		m_WantsRayReconstruction = !m_Values.raster && m_Values.settings.GeneralSettings.Denoiser == Denoiser::DLSS_RR;
		if (m_WantsRayReconstruction && !m_RayReconstructionAvailable)
			m_Values.settings.GeneralSettings.Denoiser = Denoiser::NRD_Reblur;

		m_TraceSize = m_SceneSize;
		if (m_Values.enabled && m_Values.settings.GeneralSettings.Denoiser == Denoiser::DLSS_RR && m_Values.upscaling != Upscaling::Native)
			m_TraceSize = GetTraceSize(m_Values.upscaling);
		m_Upscaling = m_TraceSize != m_SceneSize;
		Renderer::GetSingleton()->SetRenderExtent(m_Upscaling ? m_TraceSize : uint2{});
	}

	void Host::UpdateFeatureData()
	{
		// Everything else stays off, path tracing reads no other hair fields
		FeatureData data{};
		data.HairSpecular.Enabled = m_Values.hairOverride.enabled ? 1 : 0;
		data.HairSpecular.HairGlossiness = m_Values.hairOverride.smoothness * 100.0f;
		data.HairSpecular.BaseColorMult = m_Values.hairOverride.baseColorMult;
		::UpdateFeatureData(&data, sizeof(data));
	}

	void Host::UpdateStatus()
	{
		auto status = std::format("Running at {}x{}.", m_SceneSize.x, m_SceneSize.y);
		if (m_Values.raster)
			status += " GPU driven renderer is on.";
		if (m_Upscaling)
			status += std::format(" Path tracing at {}x{}, upscaled.", m_TraceSize.x, m_TraceSize.y);
		if (m_WantsRayReconstruction && !m_RayReconstructionAvailable)
			status += std::format(" DLSS Ray Reconstruction is off, {}. Using NRD Reblur.", m_RayReconstruction.GetUnavailableReason());

		SetStatus(std::move(status));
	}

	void Host::UpdateSkyHemisphere()
	{
		const auto state = SkyCube::GetState();
		if (state == SkyCube::State::Pending)
			return;

		if (state == SkyCube::State::NoSky) {
			ClearSky();
			return;
		}

		auto* cube = SkyCube::GetSRV();
		if (!cube)
			return;

		ProjectSky(cube);
	}

	void Host::UpdateJitter()
	{
		if (m_Upscaling) {
			UpdateTraceJitter(m_TraceSize);
			return;
		}

		// Clip space offsets to pixels
		const auto& state = Util::Adapter::GetGraphicsState();
		SetJitter({ -state.offsetX * state.screenWidth * 0.5f, state.offsetY * state.screenHeight * 0.5f });
	}

	void Host::UpdateCompositeConstants()
	{
		auto* renderer = Renderer::GetSingleton();
		const auto traced = renderer->GetDynamicResolution();
		m_Composite.UpdateConstants(m_Context11.get(), traced, m_Upscaling ? m_SceneSize : traced, m_Upscaling ? renderer->GetJitter() : float2{});
	}

	void Host::Trace()
	{
		UpdateJitter();
		::UpdateCamera();
		if (m_Values.enabled)
			UpdateSkyHemisphere();

		RunOnD3D12([] {
			::Execute();
			::PostExecution();
		});
	}

	bool Host::Reconstruct()
	{
		auto* target = ResolveTarget(RE::BSGraphics::RenderTargetID::kMain);
		auto* main = target ? reinterpret_cast<ID3D11Texture2D*>(target->texture) : nullptr;
		auto* motionVectors = TargetTexture(kMotionVectors);
		if (!main || !motionVectors)
			return false;

		const auto mainDesc = Describe(main);
		const auto motionVectorsDesc = Describe(motionVectors);
		const auto extent = Renderer::GetSingleton()->GetDynamicResolution();
		const auto matches = [&](uint32_t a_width, uint32_t a_height) { return a_width == m_SceneSize.x && a_height == m_SceneSize.y; };
		if (!matches(mainDesc.Width, mainDesc.Height) || !matches(motionVectorsDesc.Width, motionVectorsDesc.Height) || !matches(extent.x, extent.y))
			return false;

		if (!m_ReconstructionOutput.native) {
			constexpr UINT storage = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
			m_ReconstructionColor = CreateShared(mainDesc.Width, mainDesc.Height, mainDesc.Format, D3D11_BIND_SHADER_RESOURCE);
			m_ReconstructionMotionVectors = CreateShared(mainDesc.Width, mainDesc.Height, motionVectorsDesc.Format, D3D11_BIND_SHADER_RESOURCE);
			m_ReconstructionOutput = CreateShared(mainDesc.Width, mainDesc.Height, mainDesc.Format, storage);
		}

		m_Context11->CopySubresourceRegion(m_ReconstructionColor.texture.get(), 0, 0, 0, 0, main, 0, nullptr);
		m_Context11->CopySubresourceRegion(m_ReconstructionMotionVectors.texture.get(), 0, 0, 0, 0, motionVectors, 0, nullptr);

		if (!EvaluateReconstruction(m_ReconstructionColor, m_ReconstructionMotionVectors, m_ReconstructionOutput, m_SceneSize, Upscaling::Native, m_Values.reconstructionModel))
			return false;

		m_Context11->CopySubresourceRegion(main, 0, 0, 0, 0, m_ReconstructionOutput.texture.get(), 0, nullptr);
		return true;
	}

	void Host::CreateRasterTarget(RasterTarget& a_target, const RasterMerge::Shape& a_shape, UINT a_bindFlags, uint32_t a_arraySize)
	{
		a_target.shared = CreateShared(a_shape.width, a_shape.height, a_shape.format, D3D11_BIND_SHADER_RESOURCE | a_bindFlags, a_arraySize);
		a_target.srv = nullptr;
		ThrowIfFailed(m_Device11->CreateShaderResourceView(a_target.shared.texture.get(), nullptr, a_target.srv.put()), "Creating a raster target view");
	}

	bool Host::EnsureRasterTargets()
	{
		if (m_PrepassShapes[0].format == DXGI_FORMAT_UNKNOWN)
			return false;

		// The game renders its own shadow maps until this exists
		auto shadowShape = m_ShadowShape;
		if (auto* texture = ShadowMapTexture()) {
			const auto desc = Describe(texture);
			shadowShape = { desc.Width, desc.Height, DXGI_FORMAT_R32_FLOAT };
		}

		if (m_RasterShapes == m_PrepassShapes && m_ShadowShape == shadowShape)
			return true;

		if (m_RasterShapes != m_PrepassShapes) {
			for (uint32_t i = 0; i < RasterMerge::kTargets; i++)
				CreateRasterTarget(m_RasterGBuffer[i], m_PrepassShapes[i], D3D11_BIND_RENDER_TARGET);
			CreateRasterTarget(m_RasterDepth, { m_SceneSize.x, m_SceneSize.y, DXGI_FORMAT_R32_FLOAT }, D3D11_BIND_UNORDERED_ACCESS);
		}
		if (m_ShadowShape != shadowShape)
			// Spot and omni light maps, packed. Fewer slices when each takes 128 MB.
			CreateRasterTarget(m_RasterShadowDepth, shadowShape, D3D11_BIND_UNORDERED_ACCESS, shadowShape.width > 2048 ? 5 : 9);

		::RasterTargets targets{};
		targets.albedo = m_RasterGBuffer[0].shared.native.get();
		targets.normal = m_RasterGBuffer[1].shared.native.get();
		targets.material = m_RasterGBuffer[2].shared.native.get();
		targets.auxA = m_RasterGBuffer[3].shared.native.get();
		targets.specTint = m_RasterGBuffer[4].shared.native.get();
		targets.motionVectors = m_RasterGBuffer[5].shared.native.get();
		targets.depth = m_RasterDepth.shared.native.get();
		targets.shadowDepth = m_RasterShadowDepth.shared.native.get();
		::SetRasterTargets(targets);

		m_RasterShapes = m_PrepassShapes;
		m_ShadowShape = shadowShape;
		logger::info("[Standalone] GPU driven renderer at {}x{}, shadow maps at {}x{}", m_RasterShapes[0].width, m_RasterShapes[0].height, m_ShadowShape.width, m_ShadowShape.height);
		return true;
	}

	void Host::OnShadowLightRendered(const RE::BSShadowLight* a_light)
	{
		if (!m_RasterOutputs.shadowViewCount)
			return;

		Guard("Merging the GPU driven shadows", [&] {
			auto* manager = RE::BSGraphics::RenderTargetManager::GetSingleton();
			for (uint32_t i = 0; i < m_RasterOutputs.shadowViewCount; i++) {
				const auto& view = m_RasterOutputs.shadowViews[i];
				if (view.light != a_light)
					continue;

				auto& target = manager->GetDepthStencilTarget(view.depthStencilTarget);
				auto* depth = view.arraySlice < std::size(target.dsView) ? reinterpret_cast<ID3D11DepthStencilView*>(target.dsView[view.arraySlice]) : nullptr;
				if (depth)
					m_RasterMerge.DrawShadow(m_Context11.get(), m_PassState.get(), depth, m_RasterShadowDepth.srv.get(), view);
			}
		});
	}

	void Host::OnPreWorldPrepassBatches()
	{
		const bool drawn = std::exchange(m_RasterDrawn, false);
		if (!m_ResourcesReady || !m_Values.raster)
			return;

		Guard("Merging the GPU driven raster", [&] {
			const auto bindings = RasterMerge::GetBindings(m_Context11.get());
			if (!bindings) {
				if (!std::exchange(m_PrepassWarned, true))
					logger::warn("[Standalone] The game's prepass has other targets than expected, the GPU driven renderer can't draw");
				return;
			}
			m_PrepassShapes = bindings->shapes;
			if (!drawn || m_RasterShapes != m_PrepassShapes)
				return;

			RasterMerge::Inputs inputs;
			for (uint32_t i = 0; i < RasterMerge::kTargets; i++)
				inputs.gbuffer[i] = m_RasterGBuffer[i].srv.get();
			inputs.depth = m_RasterDepth.srv.get();
			m_RasterMerge.Draw(m_Context11.get(), m_PassState.get(), *bindings, inputs, Renderer::GetSingleton()->GetDynamicResolution());
		});
	}

	void Host::OnPreDeferredPrePass()
	{
		m_RasterDrawn = false;
		m_RasterOutputs = {};
		m_Traced = false;
		m_Composited = false;
		m_Reconstructed = false;
		if (!m_ResourcesReady)
			return;

		Guard("Rendering", [&] {
			const auto active = [&] { return m_Values.enabled || m_Values.raster; };
			m_Sanitize = active();
			ApplySettings();
			m_Sanitize |= active();
			if (!active() || !HasWorldCamera())
				return;

			if (auto* sceneColor = TargetTexture(kSceneColor)) {
				const auto desc = Describe(sceneColor);
				if (desc.Width != m_SceneSize.x || desc.Height != m_SceneSize.y)
					throw std::runtime_error("the game's resolution changed, restart it to continue");
			}

			if (m_Values.raster) {
				if (!EnsureRasterTargets())
					return;
				Trace();
				m_RasterDrawn = Scene::GetSingleton()->HasRasterFrame();
				::GetRasterOutputs(m_RasterOutputs);
				return;
			}

			const bool rasterCulled = m_Values.settings.ExperimentalSettings.PathTracingCull != PTCullMode::Disabled;
			if (rasterCulled && m_Values.godrays == GodrayMode::Disabled)
				Util::Adapter::GetShaderManagerState().GetForceDisableGodrays() = true;

			Trace();

			// Godrays stop at the main depth, which culling leaves empty. The copy after the sky repeats this.
			if (rasterCulled && m_Values.godrays != GodrayMode::Disabled) {
				UpdateCompositeConstants();
				m_Composite.DepthMotionVectors(m_Context11.get(), m_PassState.get(), GetInputs(), false);
			}

			m_Traced = true;
		});
	}

	void Host::OnPostForwardSky()
	{
		if (!std::exchange(m_Traced, false))
			return;

		Guard("Compositing", [&] {
			// The fog has to match what the deferred composite just used
			UpdateCompositeConstants();

			if (m_Upscaling) {
				try {
					m_Reconstructed = Upscale(m_TraceSize, m_Values.upscaling, m_Values.reconstructionModel);
				} catch (const std::exception& error) {
					// Path tracing continues with NRD
					m_RayReconstruction.Disable(error.what());
				}
			}
			if (!m_Reconstructed)
				m_Composite.Color(m_Context11.get(), m_PassState.get(), GetInputs());
			m_Composite.DepthMotionVectors(m_Context11.get(), m_PassState.get(), GetInputs(), true);
			m_Composited = true;
		});
	}

	void Host::OnPreImagespace()
	{
		if (!m_ResourcesReady)
			return;
		if (m_Sanitize) {
			Guard("Sanitizing the scene", [&] {
				m_Composite.Sanitize(m_Context11.get(), m_PassState.get());
			});
		}
		if (!m_Values.enabled)
			return;

		Guard("DLSS Ray Reconstruction", [&] {
			if (std::exchange(m_Composited, false) && !m_Upscaling && m_Values.settings.GeneralSettings.Denoiser == Denoiser::DLSS_RR) {
				try {
					m_Reconstructed = Reconstruct();
				} catch (const std::exception& error) {
					// Path tracing continues with NRD
					m_RayReconstruction.Disable(error.what());
				}
			}
			// A skipped frame breaks the history
			if (!m_Reconstructed)
				m_ResetReconstruction = true;
		});
	}
}
