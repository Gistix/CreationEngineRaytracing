#include "Host.h"

#include "API.h"
#include "EngineTargets.h"
#include "Menu.h"
#include "Renderer.h"
#include "Scene.h"
#include "SkyCube.h"

namespace Standalone
{
	namespace
	{
		constexpr uint32_t kSkyHemisphereSize = 512;
		constexpr uint32_t kWaterFlowMapSize = 320;

		// Plugins that drive this one through API.h
		constexpr std::array kHosts{ L"FO4CommunityShaders.dll", L"Raytracing.dll" };

		float Halton(uint32_t a_index, uint32_t a_base)
		{
			float fraction = 1.0f;
			float result = 0.0f;
			for (; a_index > 0; a_index /= a_base) {
				fraction /= static_cast<float>(a_base);
				result += fraction * static_cast<float>(a_index % a_base);
			}
			return result;
		}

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

			HookCall<CreateDeviceAndSwapChain>(createDevice);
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

		REL::Relocation<std::uintptr_t> temporalAA{ RE::VTABLE::ImageSpaceEffectTemporalAA[0] };
		ImageSpaceEffectTemporalAA_IsActive::func = temporalAA.write_vfunc(0x8, ImageSpaceEffectTemporalAA_IsActive::thunk);

		Config::Get().Load();
		Menu::Register();

		logger::info("[Standalone] Installed");
	}

	std::string Host::GetStatus() const
	{
		std::scoped_lock lock(m_StatusMutex);
		return m_Status;
	}

	void Host::Fail(std::string a_reason)
	{
		logger::error("[Standalone] {}", a_reason);

		m_Failed = true;
		m_Traced = false;
		m_Composited = false;
		m_Reconstructed = false;
		{
			std::scoped_lock lock(m_StatusMutex);
			m_Status = std::move(a_reason);
		}

		// Give the raster scene back, culling stays on otherwise
		auto& settings = Scene::GetSingleton()->m_Settings;
		settings.Enabled = false;
		settings.ExperimentalSettings.PathTracingCull = PTCullMode::Disabled;
	}

	template <class F>
	void Host::Guard(const char* a_step, F&& a_function)
	{
		if (m_Failed)
			return;
		try {
			a_function();
		} catch (const std::exception& error) {
			Fail(std::format("{} failed: {}", a_step, error.what()));
		} catch (const winrt::hresult_error& error) {
			Fail(std::format("{} failed with 0x{:08X}", a_step, static_cast<uint32_t>(error.code())));
		}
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

			auto rendererSettings = Config::Get().Snapshot().renderer;
			if (!::InitializeRenderer(&rendererSettings, m_Device11.get(), m_Device12.get(), m_DirectQueue.get(), m_ComputeQueue.get(), m_CopyQueue.get()))
				throw std::runtime_error("the renderer did not initialize");

			m_RayReconstruction.Initialize(m_Device12.get());

			m_RendererReady = true;
			logger::info("[Standalone] Renderer initialized");
		});
	}

	void Host::CreateDevice(ID3D11Device* a_device)
	{
		ThrowIfFailed(a_device->QueryInterface(IID_PPV_ARGS(m_Device11.put())), "Getting ID3D11Device5");

		winrt::com_ptr<ID3D11DeviceContext> context;
		a_device->GetImmediateContext(context.put());
		ThrowIfFailed(context->QueryInterface(IID_PPV_ARGS(m_Context11.put())), "Getting ID3D11DeviceContext4");

		// Resources are shared, both devices have to be on the same adapter
		winrt::com_ptr<IDXGIDevice> dxgiDevice;
		winrt::com_ptr<IDXGIAdapter> adapter;
		ThrowIfFailed(a_device->QueryInterface(IID_PPV_ARGS(dxgiDevice.put())), "Getting IDXGIDevice");
		ThrowIfFailed(dxgiDevice->GetAdapter(adapter.put()), "Getting the adapter");

		if (FAILED(D3D12CreateDevice(adapter.get(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(m_Device12.put()))))
			throw std::runtime_error("this GPU does not support D3D12 feature level 12_1");

		D3D12_FEATURE_DATA_D3D12_OPTIONS5 options{};
		if (FAILED(m_Device12->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options, sizeof(options))) || options.RaytracingTier < D3D12_RAYTRACING_TIER_1_1)
			throw std::runtime_error("this GPU or its driver does not support DXR 1.1");

		const auto createQueue = [&](D3D12_COMMAND_LIST_TYPE a_type, const wchar_t* a_name) {
			D3D12_COMMAND_QUEUE_DESC desc{};
			desc.Type = a_type;
			winrt::com_ptr<ID3D12CommandQueue> queue;
			ThrowIfFailed(m_Device12->CreateCommandQueue(&desc, IID_PPV_ARGS(queue.put())), "CreateCommandQueue");
			queue->SetName(a_name);
			return queue;
		};
		m_DirectQueue = createQueue(D3D12_COMMAND_LIST_TYPE_DIRECT, L"Standalone Direct Queue");
		m_ComputeQueue = createQueue(D3D12_COMMAND_LIST_TYPE_COMPUTE, L"Standalone Compute Queue");
		m_CopyQueue = createQueue(D3D12_COMMAND_LIST_TYPE_COPY, L"Standalone Copy Queue");

		ThrowIfFailed(m_Device12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(m_Fence12.put())), "CreateFence");
		winrt::handle handle;
		ThrowIfFailed(m_Device12->CreateSharedHandle(m_Fence12.get(), nullptr, GENERIC_ALL, nullptr, handle.put()), "Sharing the fence");
		ThrowIfFailed(m_Device11->OpenSharedFence(handle.get(), IID_PPV_ARGS(m_Fence11.put())), "OpenSharedFence");
	}

	void Host::CreatePasses()
	{
		const auto featureLevel = m_Device11->GetFeatureLevel();
		ThrowIfFailed(m_Device11->CreateDeviceContextState(0, &featureLevel, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device), nullptr, m_PassState.put()), "CreateDeviceContextState");

		const auto cubeToHemi = CompileShader(L"CubeToHemiCS.hlsl", "cs_5_0");
		ThrowIfFailed(m_Device11->CreateComputeShader(cubeToHemi->GetBufferPointer(), cubeToHemi->GetBufferSize(), nullptr, m_CubeToHemiCS.put()), "CreateComputeShader");

		D3D11_SAMPLER_DESC samplerDesc{};
		samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		samplerDesc.AddressU = samplerDesc.AddressV = samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		samplerDesc.MaxAnisotropy = 1;
		samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
		ThrowIfFailed(m_Device11->CreateSamplerState(&samplerDesc, m_LinearSampler.put()), "CreateSamplerState");

		m_Composite.Create(m_Device11.get());
	}

	Host::SharedTarget Host::CreateShared(uint32_t a_width, uint32_t a_height, DXGI_FORMAT a_format, UINT a_bindFlags)
	{
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = a_width;
		desc.Height = a_height;
		desc.MipLevels = 1;
		desc.ArraySize = 1;
		desc.Format = a_format;
		desc.SampleDesc = { 1, 0 };
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = a_bindFlags;
		desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;

		SharedTarget target;
		ThrowIfFailed(m_Device11->CreateTexture2D(&desc, nullptr, target.texture.put()), "Creating a shared texture");

		winrt::com_ptr<IDXGIResource1> resource;
		ThrowIfFailed(target.texture->QueryInterface(IID_PPV_ARGS(resource.put())), "Getting IDXGIResource1");
		winrt::handle handle;
		ThrowIfFailed(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, handle.put()), "Sharing a texture");
		ThrowIfFailed(m_Device12->OpenSharedHandle(handle.get(), IID_PPV_ARGS(target.native.put())), "Opening a shared texture");
		return target;
	}

	Host::Output Host::WrapOutput(ID3D11Texture2D* a_texture)
	{
		if (!a_texture)
			throw std::runtime_error("the renderer has no shared outputs");

		D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
		desc.Format = Describe(a_texture).Format;
		if (desc.Format == DXGI_FORMAT_R32_TYPELESS)
			desc.Format = DXGI_FORMAT_R32_FLOAT;
		desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		desc.Texture2D.MipLevels = 1;

		Output output;
		output.texture.copy_from(a_texture);
		ThrowIfFailed(m_Device11->CreateShaderResourceView(a_texture, &desc, output.srv.put()), "Creating an output view");
		return output;
	}

	bool Host::CreateResources()
	{
		auto* sceneColor = TargetTexture(kSceneColor);
		if (!sceneColor)
			return false;

		// The renderer applies the engine's dynamic resolution to this size itself
		const auto sceneDesc = Describe(sceneColor);
		m_SceneSize = { sceneDesc.Width, sceneDesc.Height };
		::SetResolution(sceneDesc.Width, sceneDesc.Height);

		constexpr float zero[4]{};
		constexpr UINT storage = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		constexpr UINT renderTarget = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
		const auto clear = [&](const SharedTarget& a_target) {
			winrt::com_ptr<ID3D11RenderTargetView> view;
			ThrowIfFailed(m_Device11->CreateRenderTargetView(a_target.texture.get(), nullptr, view.put()), "CreateRenderTargetView");
			m_Context11->ClearRenderTargetView(view.get(), zero);
		};

		m_SkyHemisphere = CreateShared(kSkyHemisphereSize, kSkyHemisphereSize, DXGI_FORMAT_R16G16B16A16_FLOAT, storage);
		ThrowIfFailed(m_Device11->CreateUnorderedAccessView(m_SkyHemisphere.texture.get(), nullptr, m_SkyHemisphereUAV.put()), "CreateUnorderedAccessView");
		m_Context11->ClearUnorderedAccessViewFloat(m_SkyHemisphereUAV.get(), zero);

		// Fallout 4 has no flow map
		m_WaterFlowMap = CreateShared(kWaterFlowMapSize, kWaterFlowMapSize, DXGI_FORMAT_R8G8B8A8_UNORM, renderTarget);
		clear(m_WaterFlowMap);

		// G-buffer inputs of the global illumination mode, path tracing only needs them to exist
		m_Material = CreateShared(1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, renderTarget);
		clear(m_Material);
		m_Albedo = CreateShared(sceneDesc.Width, sceneDesc.Height, DXGI_FORMAT_R11G11B10_FLOAT, storage);
		m_NormalRoughness = CreateShared(sceneDesc.Width, sceneDesc.Height, DXGI_FORMAT_R16G16B16A16_FLOAT, storage);

		::SetSkyHemisphere(m_SkyHemisphere.native.get());
		::SetWaterFlowMap(m_WaterFlowMap.native.get());

		Config::Get().ConsumeChanges();
		ReadSettings();
		::Initialize(m_Values.settings);
		UpdateFeatureData();

		::SetSharedTextures(m_Albedo.native.get(), m_NormalRoughness.native.get(), m_Material.native.get());

		SharedTexture depth, motionVectors, main;
		::GetSharedTextures(depth, motionVectors, main);
		m_Depth = WrapOutput(depth.shared);
		m_NativeDepth.copy_from(depth.native);
		m_MotionVectors = WrapOutput(motionVectors.shared);
		m_Main = WrapOutput(main.shared);

		logger::info("[Standalone] Path tracing at {}x{}", sceneDesc.Width, sceneDesc.Height);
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
		::UpdateSettings(m_Values.settings);
		UpdateFeatureData();
		UpdateStatus();
	}

	void Host::ReadSettings()
	{
		m_Values = Config::Get().Snapshot();
		m_RayReconstructionAvailable = m_RayReconstruction.IsAvailable();
		m_WantsRayReconstruction = m_Values.settings.GeneralSettings.Denoiser == Denoiser::DLSS_RR;
		if (m_WantsRayReconstruction && !m_RayReconstructionAvailable)
			m_Values.settings.GeneralSettings.Denoiser = Denoiser::NRD_Reblur;

		m_TraceSize = m_SceneSize;
		if (m_Values.enabled && m_Values.settings.GeneralSettings.Denoiser == Denoiser::DLSS_RR && m_Values.upscaling != Upscaling::Native) {
			if (const auto size = m_RayReconstruction.GetRenderSize(m_SceneSize, m_Values.upscaling))
				m_TraceSize = *size;
			else
				logger::warn("[Standalone] DLSS Ray Reconstruction has no {} mode at {}x{}, using native resolution", magic_enum::enum_name(m_Values.upscaling), m_SceneSize.x, m_SceneSize.y);
		}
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
		if (m_Upscaling)
			status += std::format(" Path tracing at {}x{}, upscaled.", m_TraceSize.x, m_TraceSize.y);
		if (m_WantsRayReconstruction && !m_RayReconstructionAvailable)
			status += std::format(" DLSS Ray Reconstruction is off, {}. Using NRD Reblur.", m_RayReconstruction.GetUnavailableReason());

		std::scoped_lock lock(m_StatusMutex);
		m_Status = std::move(status);
	}

	void Host::UpdateSkyHemisphere()
	{
		const auto state = SkyCube::GetState();
		if (state == SkyCube::State::Pending)
			return;

		if (state == SkyCube::State::NoSky) {
			constexpr float zero[4]{};
			if (!m_SkyCleared)
				m_Context11->ClearUnorderedAccessViewFloat(m_SkyHemisphereUAV.get(), zero);
			m_SkyCleared = true;
			return;
		}

		auto* cube = SkyCube::GetSRV();
		if (!cube)
			return;

		ScopedContextState scope(m_Context11.get(), m_PassState.get());
		auto* sampler = m_LinearSampler.get();
		auto* uav = m_SkyHemisphereUAV.get();
		m_Context11->CSSetShader(m_CubeToHemiCS.get(), nullptr, 0);
		m_Context11->CSSetShaderResources(0, 1, &cube);
		m_Context11->CSSetSamplers(0, 1, &sampler);
		m_Context11->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
		m_Context11->Dispatch(kSkyHemisphereSize / 8, kSkyHemisphereSize / 8, 1);
		m_SkyCleared = false;
	}

	void Host::UpdateJitter()
	{
		if (m_Upscaling) {
			// Lower resolutions need more samples to cover every output pixel
			const float ratio = static_cast<float>(m_SceneSize.y) / m_TraceSize.y;
			const auto phases = static_cast<uint32_t>(std::ceil(8.0f * ratio * ratio));
			m_JitterIndex = (m_JitterIndex + 1) % phases;
			::UpdateJitter(float2{ 0.5f - Halton(m_JitterIndex + 1, 2), 0.5f - Halton(m_JitterIndex + 1, 3) });
			return;
		}

		// Clip space offsets to pixels
		const auto& state = Util::Adapter::GetGraphicsState();
		float2 jitter{ -state.offsetX * state.screenWidth * 0.5f, state.offsetY * state.screenHeight * 0.5f };

		// NRD rejects its whole settings update outside of half a pixel
		const float2 clamped{ std::clamp(jitter.x, -0.5f, 0.5f), std::clamp(jitter.y, -0.5f, 0.5f) };
		if (clamped != jitter && !m_JitterWarned) {
			logger::warn("[Standalone] Jitter ({}, {}) is larger than half a pixel, clamping", jitter.x, jitter.y);
			m_JitterWarned = true;
		}
		::UpdateJitter(clamped);
	}

	void Host::UpdateCompositeConstants()
	{
		auto* renderer = Renderer::GetSingleton();
		const auto traced = renderer->GetDynamicResolution();
		m_Composite.UpdateConstants(m_Context11.get(), traced, m_Upscaling ? m_SceneSize : traced, m_Upscaling ? renderer->GetJitter() : float2{});
	}

	template <class F>
	void Host::RunOnD3D12(F&& a_function)
	{
		ThrowIfFailed(m_Context11->Signal(m_Fence11.get(), ++m_FenceValue), "Signaling D3D12");
		// An unflushed signal would leave the queue waiting on commands that were never submitted
		m_Context11->Flush();
		ThrowIfFailed(m_DirectQueue->Wait(m_Fence12.get(), m_FenceValue), "Waiting for D3D11");

		a_function();

		ThrowIfFailed(m_DirectQueue->Signal(m_Fence12.get(), ++m_FenceValue), "Signaling D3D11");
		ThrowIfFailed(m_Context11->Wait(m_Fence11.get(), m_FenceValue), "Waiting for D3D12");
	}

	void Host::Trace()
	{
		UpdateJitter();
		::UpdateCamera();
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

		if (!EvaluateReconstruction(m_ReconstructionColor, m_ReconstructionMotionVectors, m_ReconstructionOutput, m_SceneSize))
			return false;

		m_Context11->CopySubresourceRegion(main, 0, 0, 0, 0, m_ReconstructionOutput.texture.get(), 0, nullptr);
		return true;
	}

	void Host::CreateUpscaleTargets()
	{
		if (m_UpscaleOutputSRV)
			return;

		auto* sceneColor = TargetTexture(kSceneColor);
		if (!sceneColor)
			throw std::runtime_error("the game has no scene color target");

		constexpr UINT storage = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		const auto format = Describe(sceneColor).Format;
		m_UpscaleColor = CreateShared(m_SceneSize.x, m_SceneSize.y, format, storage);
		m_UpscaleMotionVectors = CreateShared(m_SceneSize.x, m_SceneSize.y, DXGI_FORMAT_R16G16_FLOAT, storage);
		m_UpscaleOutput = CreateShared(m_SceneSize.x, m_SceneSize.y, format, storage);
		ThrowIfFailed(m_Device11->CreateUnorderedAccessView(m_UpscaleColor.texture.get(), nullptr, m_UpscaleColorUAV.put()), "CreateUnorderedAccessView");
		ThrowIfFailed(m_Device11->CreateUnorderedAccessView(m_UpscaleMotionVectors.texture.get(), nullptr, m_UpscaleMotionVectorsUAV.put()), "CreateUnorderedAccessView");
		ThrowIfFailed(m_Device11->CreateShaderResourceView(m_UpscaleOutput.texture.get(), nullptr, m_UpscaleOutputSRV.put()), "CreateShaderResourceView");
	}

	bool Host::Upscale()
	{
		CreateUpscaleTargets();

		if (!m_Composite.UpscaleInputs(m_Context11.get(), m_PassState.get(), GetInputs(), m_UpscaleColorUAV.get(), m_UpscaleMotionVectorsUAV.get()))
			return false;
		if (!EvaluateReconstruction(m_UpscaleColor, m_UpscaleMotionVectors, m_UpscaleOutput, m_TraceSize))
			return false;

		m_Composite.UpscaledColor(m_Context11.get(), m_PassState.get(), m_UpscaleOutputSRV.get());
		return true;
	}

	bool Host::EvaluateReconstruction(const SharedTarget& a_color, const SharedTarget& a_motionVectors, const SharedTarget& a_output, uint2 a_renderSize)
	{
		void* diffuseAlbedo = nullptr;
		void* specularAlbedo = nullptr;
		void* specularHitDistance = nullptr;
		::GetRRInput(diffuseAlbedo, specularAlbedo, specularHitDistance);

		const auto& camera = Scene::GetSingleton()->GetCameraRuntimeData();
		const bool reset = std::exchange(m_ResetReconstruction, false);
		// Positions near the origin keep their precision, it can only move when the history restarts
		if (reset)
			m_ReconstructionOrigin = camera.posAdjust;

		RayReconstruction::Inputs inputs;
		inputs.color = a_color.native.get();
		inputs.motionVectors = a_motionVectors.native.get();
		inputs.output = a_output.native.get();
		inputs.depth = m_NativeDepth.get();
		inputs.normalRoughness = m_NormalRoughness.native.get();
		inputs.diffuseAlbedo = static_cast<ID3D12Resource*>(diffuseAlbedo);
		inputs.specularAlbedo = static_cast<ID3D12Resource*>(specularAlbedo);
		inputs.specularHitDistance = static_cast<ID3D12Resource*>(specularHitDistance);
		inputs.renderSize = a_renderSize;
		inputs.outputSize = m_SceneSize;
		inputs.upscaling = m_Upscaling ? m_Values.upscaling : Upscaling::Native;
		inputs.model = m_Values.reconstructionModel;
		inputs.jitter = Renderer::GetSingleton()->GetJitter();
		inputs.worldToView = float4x4::CreateTranslation(m_ReconstructionOrigin - camera.posAdjust) * camera.viewMat;
		inputs.viewToClip = camera.viewMat.Invert() * camera.viewProjMatrixUnjittered;
		inputs.reset = reset;

		bool succeeded = false;
		RunOnD3D12([&] { succeeded = m_RayReconstruction.Evaluate(m_DirectQueue.get(), inputs); });
		return succeeded;
	}

	Composite::Inputs Host::GetInputs() const
	{
		return { m_Main.srv.get(), m_Depth.srv.get(), m_MotionVectors.srv.get() };
	}

	void Host::OnPreDeferredPrePass()
	{
		m_Traced = false;
		m_Composited = false;
		m_Reconstructed = false;
		if (!m_ResourcesReady)
			return;

		Guard("Path tracing", [&] {
			ApplySettings();
			if (!m_Values.enabled || !HasWorldCamera())
				return;

			if (auto* sceneColor = TargetTexture(kSceneColor)) {
				const auto desc = Describe(sceneColor);
				if (desc.Width != m_SceneSize.x || desc.Height != m_SceneSize.y)
					throw std::runtime_error("the game's resolution changed, restart it to continue");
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
					m_Reconstructed = Upscale();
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
		if (!m_ResourcesReady || !m_Values.enabled)
			return;
		Guard("Sanitizing the scene", [&] { m_Composite.Sanitize(m_Context11.get(), m_PassState.get()); });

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
