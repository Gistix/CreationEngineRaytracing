#include "HostBase.h"

#include "AgilitySDK.h"
#include "API.h"
#include "Renderer.h"
#include "Scene.h"
#include "Utils/SharedVRAM.h"

namespace Standalone
{
	namespace
	{
		constexpr uint32_t kSkyHemisphereSize = 512;
		constexpr uint32_t kWaterFlowMapSize = 320;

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
	}

	std::string HostBase::GetStatus() const
	{
		std::scoped_lock lock(m_StatusMutex);
		return m_Status;
	}

	void HostBase::SetStatus(std::string a_status)
	{
		std::scoped_lock lock(m_StatusMutex);
		m_Status = std::move(a_status);
	}

	void HostBase::Fail(std::string a_reason)
	{
		logger::error("[Standalone] {}", a_reason);

		m_Failed = true;
		OnFailed();
		SetStatus(std::move(a_reason));

		// Give the raster scene back, culling stays on otherwise
		auto& settings = Scene::GetSingleton()->m_Settings;
		settings.Enabled = false;
		settings.ExperimentalSettings.PathTracingCull = PTCullMode::Disabled;
	}

	void HostBase::CreateDevice(ID3D11Device* a_device)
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

		if (FAILED(AgilitySDK::CreateDevice(adapter.get(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(m_Device12.put()))))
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

	void HostBase::CreatePasses()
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

		constexpr uint32_t colorConstants[4]{};
		D3D11_SUBRESOURCE_DATA colorData{ colorConstants };
		D3D11_BUFFER_DESC bufferDesc{};
		bufferDesc.ByteWidth = sizeof(colorConstants);
		bufferDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		ThrowIfFailed(m_Device11->CreateBuffer(&bufferDesc, &colorData, m_ColorConstants.put()), "CreateBuffer");

		m_Composite.Create(m_Device11.get(), m_ColorConstants.get());
	}

	void HostBase::CreateRenderer(RendererSettings a_settings)
	{
		if (!::InitializeRenderer(&a_settings, m_Device11.get(), m_Device12.get(), m_DirectQueue.get(), m_ComputeQueue.get(), m_CopyQueue.get()))
			throw std::runtime_error("the renderer did not initialize");
	}

	HostBase::SharedTarget HostBase::CreateShared(uint32_t a_width, uint32_t a_height, DXGI_FORMAT a_format, UINT a_bindFlags)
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
		::SharedVRAM::Track(target.native.get());
		return target;
	}

	HostBase::Output HostBase::WrapOutput(ID3D11Texture2D* a_texture)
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

	void HostBase::CreateInputs(uint2 a_sceneSize)
	{
		// The renderer applies the engine's dynamic resolution to this size itself
		m_SceneSize = a_sceneSize;
		::SetResolution(a_sceneSize.x, a_sceneSize.y);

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

		// Stays empty unless the host copies the game's
		m_WaterFlowMap = CreateShared(kWaterFlowMapSize, kWaterFlowMapSize, DXGI_FORMAT_R8G8B8A8_UNORM, renderTarget);
		clear(m_WaterFlowMap);

		// G-buffer inputs of the global illumination mode, path tracing only needs them to exist
		m_Material = CreateShared(1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, renderTarget);
		clear(m_Material);
		m_Albedo = CreateShared(a_sceneSize.x, a_sceneSize.y, DXGI_FORMAT_R11G11B10_FLOAT, storage);
		m_NormalRoughness = CreateShared(a_sceneSize.x, a_sceneSize.y, DXGI_FORMAT_R16G16B16A16_FLOAT, storage);

		::SetSkyHemisphere(m_SkyHemisphere.native.get());
		::SetWaterFlowMap(m_WaterFlowMap.native.get());
	}

	void HostBase::ConnectOutputs()
	{
		::SetSharedTextures(m_Albedo.native.get(), m_NormalRoughness.native.get(), m_Material.native.get());

		SharedTexture depth, motionVectors, main;
		::GetSharedTextures(depth, motionVectors, main);
		m_Depth = WrapOutput(depth.shared);
		m_NativeDepth.copy_from(depth.native);
		m_MotionVectors = WrapOutput(motionVectors.shared);
		m_Main = WrapOutput(main.shared);
	}

	void HostBase::SetLinearScene(bool a_linear)
	{
		const uint32_t constants[4]{ a_linear };
		m_Context11->UpdateSubresource(m_ColorConstants.get(), 0, nullptr, constants, 0, 0);
	}

	void HostBase::ProjectSky(ID3D11ShaderResourceView* a_cube)
	{
		ScopedContextState scope(m_Context11.get(), m_PassState.get());
		auto* sampler = m_LinearSampler.get();
		auto* uav = m_SkyHemisphereUAV.get();
		auto* constants = m_ColorConstants.get();
		m_Context11->CSSetShader(m_CubeToHemiCS.get(), nullptr, 0);
		m_Context11->CSSetShaderResources(0, 1, &a_cube);
		m_Context11->CSSetSamplers(0, 1, &sampler);
		m_Context11->CSSetConstantBuffers(1, 1, &constants);
		m_Context11->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
		m_Context11->Dispatch(kSkyHemisphereSize / 8, kSkyHemisphereSize / 8, 1);
		m_SkyCleared = false;
	}

	void HostBase::ClearSky()
	{
		constexpr float zero[4]{};
		if (!m_SkyCleared)
			m_Context11->ClearUnorderedAccessViewFloat(m_SkyHemisphereUAV.get(), zero);
		m_SkyCleared = true;
	}

	void HostBase::SetJitter(float2 a_jitter)
	{
		// NRD rejects its whole settings update outside of half a pixel
		const float2 clamped{ std::clamp(a_jitter.x, -0.5f, 0.5f), std::clamp(a_jitter.y, -0.5f, 0.5f) };
		if (clamped != a_jitter && !m_JitterWarned) {
			logger::warn("[Standalone] Jitter ({}, {}) is larger than half a pixel, clamping", a_jitter.x, a_jitter.y);
			m_JitterWarned = true;
		}
		::UpdateJitter(clamped);
	}

	Composite::Inputs HostBase::GetInputs() const
	{
		return { m_Main.srv.get(), m_Depth.srv.get(), m_MotionVectors.srv.get() };
	}

	uint2 HostBase::GetTraceSize(Upscaling a_upscaling)
	{
		if (a_upscaling == Upscaling::Native)
			return m_SceneSize;
		if (const auto size = m_RayReconstruction.GetRenderSize(m_SceneSize, a_upscaling))
			return *size;
		logger::warn("[Standalone] DLSS Ray Reconstruction has no {} mode at {}x{}, using native resolution", magic_enum::enum_name(a_upscaling), m_SceneSize.x, m_SceneSize.y);
		return m_SceneSize;
	}

	void HostBase::UpdateTraceJitter(uint2 a_traceSize)
	{
		// Lower resolutions need more samples to cover every output pixel
		const float ratio = static_cast<float>(m_SceneSize.y) / a_traceSize.y;
		const auto phases = static_cast<uint32_t>(std::ceil(8.0f * ratio * ratio));
		m_JitterIndex = (m_JitterIndex + 1) % phases;
		::UpdateJitter(float2{ 0.5f - Halton(m_JitterIndex + 1, 2), 0.5f - Halton(m_JitterIndex + 1, 3) });
	}

	void HostBase::CreateUpscaleTargets()
	{
		if (m_UpscaleOutputSRV)
			return;

#if defined(SKYRIM)
		// Linear, unlike the game's target
		const auto format = DXGI_FORMAT_R16G16B16A16_FLOAT;
#else
		auto* sceneColor = TargetTexture(kSceneColor);
		if (!sceneColor)
			throw std::runtime_error("the game has no scene color target");
		const auto format = Describe(sceneColor).Format;
#endif

		constexpr UINT storage = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		m_UpscaleColor = CreateShared(m_SceneSize.x, m_SceneSize.y, format, storage);
		m_UpscaleMotionVectors = CreateShared(m_SceneSize.x, m_SceneSize.y, DXGI_FORMAT_R16G16_FLOAT, storage);
		m_UpscaleOutput = CreateShared(m_SceneSize.x, m_SceneSize.y, format, storage);
		ThrowIfFailed(m_Device11->CreateUnorderedAccessView(m_UpscaleColor.texture.get(), nullptr, m_UpscaleColorUAV.put()), "CreateUnorderedAccessView");
		ThrowIfFailed(m_Device11->CreateUnorderedAccessView(m_UpscaleMotionVectors.texture.get(), nullptr, m_UpscaleMotionVectorsUAV.put()), "CreateUnorderedAccessView");
		ThrowIfFailed(m_Device11->CreateShaderResourceView(m_UpscaleOutput.texture.get(), nullptr, m_UpscaleOutputSRV.put()), "CreateShaderResourceView");
	}

	bool HostBase::Upscale(uint2 a_traceSize, Upscaling a_upscaling, ReconstructionModel a_model)
	{
		CreateUpscaleTargets();

		if (!m_Composite.UpscaleInputs(m_Context11.get(), m_PassState.get(), GetInputs(), m_UpscaleColorUAV.get(), m_UpscaleMotionVectorsUAV.get()))
			return false;
		if (!EvaluateReconstruction(m_UpscaleColor, m_UpscaleMotionVectors, m_UpscaleOutput, a_traceSize, a_upscaling, a_model))
			return false;

		m_Composite.UpscaledColor(m_Context11.get(), m_PassState.get(), m_UpscaleOutputSRV.get());
		return true;
	}

	bool HostBase::EvaluateReconstruction(const SharedTarget& a_color, const SharedTarget& a_motionVectors, const SharedTarget& a_output, uint2 a_renderSize,
		Upscaling a_upscaling, ReconstructionModel a_model)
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
		inputs.upscaling = a_upscaling;
		inputs.model = a_model;
		inputs.jitter = Renderer::GetSingleton()->GetJitter();
		inputs.worldToView = float4x4::CreateTranslation(m_ReconstructionOrigin - camera.posAdjust) * camera.viewMat;
		inputs.viewToClip = camera.viewMat.Invert() * camera.viewProjMatrixUnjittered;
		inputs.reset = reset;

		bool succeeded = false;
		RunOnD3D12([&] { succeeded = m_RayReconstruction.Evaluate(m_DirectQueue.get(), inputs); });
		return succeeded;
	}
}
