#include "Composite.h"

#include "EngineTargets.h"
#include "Scene.h"

#include <d3dcompiler.h>

namespace Standalone
{
	namespace
	{
		// Matches SceneConstants.hlsli
		struct Constants
		{
			uint32_t traceExtent[2];
			uint32_t fogEnabled;
			uint32_t pad;
			float4x4 clipToCameraRelative;
			float4 cameraRelative;
			float4 distanceAndLowHeightRamps;
			float4 color[4];
			float4 heightRamps;
			float4 sunDirection;
			float4 sunColor;
			uint32_t outputExtent[2];
			float2 traceJitter;
		};
		static_assert(sizeof(Constants) == 240);

#if defined(FALLOUT4)
		// BSDFCompositeShader::SetupGeometry
		constexpr float kSunGlarePower = 8.0f;

		float4 Linear(const RE::NiColor& a_color, float a_w)
		{
			const auto channel = [](float a_value) { return std::pow(eastl::max(a_value, 0.0f), 2.2f); };
			return { channel(a_color.r), channel(a_color.g), channel(a_color.b), a_w };
		}

		// The engine's per frame fog constants, packed from State::fogState
		void PackFog(const RE::BSGraphics::FogStateType& a_fog, Constants& a_constants)
		{
			struct Ramp
			{
				float scale;
				float offset;
			};
			// An all zero range means no fog, the engine moves it out of reach
			const auto ramp = [](float a_low, float a_high) {
				if (a_low == 0.0f && a_high == 0.0f) {
					a_low = 1.0e8f;
					a_high = 1.0e9f;
				}
				const float range = a_high - a_low;
				const float scale = range != 0.0f ? 1.0f / range : 0.0f;
				return Ramp{ scale, a_low * scale };
			};

			const auto& heights = a_fog.highLowRangeData;
			const auto distance = ramp(a_fog.rangeData.x, a_fog.rangeData.y);
			const auto low = ramp(heights.x - heights.y, heights.x + heights.y);
			const auto high = ramp(heights.z - heights.w, heights.z + heights.w);

			a_constants.distanceAndLowHeightRamps = { distance.scale, low.scale, distance.offset, low.offset };
			a_constants.heightRamps = { low.scale, high.scale, low.offset, high.offset };
			a_constants.color[0] = Linear(a_fog.nearLowColor, a_fog.power);
			a_constants.color[1] = Linear(a_fog.nearHighColor, a_fog.clamp);
			a_constants.color[2] = Linear(a_fog.farLowColor, a_fog.highDensityScale);
			a_constants.color[3] = Linear(a_fog.farHighColor, a_fog.padding);
		}

		// The deferred composite tints fog towards the sun
		void PackSunGlare(Constants& a_constants)
		{
			a_constants.sunColor.w = kSunGlarePower;

			const auto* sky = RE::Sky::GetSingleton();
			if (!sky || !sky->sun || !sky->sun->light || !sky->sun->sunBase || sky->mode.get() != RE::Sky::Mode::kFull)
				return;

			const auto* property = netimmerse_cast<RE::BSSkyShaderProperty*>(sky->sun->sunBase->properties[1].get());
			if (!property)
				return;

			const auto* light = reinterpret_cast<const RE::NiLight*>(sky->sun->light.get());
			auto color = Linear(light->diff, 0.0f) * light->dimmer;

			// Row zero is the direction the light travels in
			const auto& row = light->world.rotate.entry[0];
			float3 direction{ -row.x, -row.y, -row.z };
			direction.Normalize();

			a_constants.sunDirection = { direction.x, direction.y, direction.z, property->kBlendColor.a };
			a_constants.sunColor = { color.x, color.y, color.z, kSunGlarePower };
		}
#endif
	}

	winrt::com_ptr<ID3DBlob> CompileShader(const wchar_t* a_file, const char* a_target)
	{
		const auto path = std::wstring(L"Data\\Shaders\\standalone\\") + a_file;

#if defined(SKYRIM)
		constexpr D3D_SHADER_MACRO defines[]{ { "SKYRIM", "1" }, {} };
#elif defined(FALLOUT4)
		constexpr D3D_SHADER_MACRO defines[]{ { "FALLOUT4", "1" }, {} };
#endif

		winrt::com_ptr<ID3DBlob> blob;
		winrt::com_ptr<ID3DBlob> messages;
		const auto result = D3DCompileFromFile(path.c_str(), defines, D3D_COMPILE_STANDARD_FILE_INCLUDE, "main", a_target,
			D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, blob.put(), messages.put());

		if (FAILED(result)) {
			const auto name = stl::utf16_to_utf8(a_file).value_or("shader"s);
			throw std::runtime_error(std::format("Compiling {} failed with 0x{:08X}: {}", name, static_cast<uint32_t>(result),
				messages ? static_cast<const char*>(messages->GetBufferPointer()) : "file not found or unreadable"));
		}
		return blob;
	}

	void Composite::Create(ID3D11Device* a_device, ID3D11Buffer* a_colorConstants)
	{
		m_Device.copy_from(a_device);

		const auto createCompute = [&](const wchar_t* a_file, winrt::com_ptr<ID3D11ComputeShader>& a_shader) {
			const auto blob = CompileShader(a_file, "cs_5_0");
			ThrowIfFailed(a_device->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, a_shader.put()), "CreateComputeShader");
		};
		createCompute(L"CompositeCS.hlsl", m_CompositeCS);
		createCompute(L"SanitizeColorCS.hlsl", m_SanitizeCS);
		createCompute(L"UpscaleInputsCS.hlsl", m_UpscaleInputsCS);
		createCompute(L"UpscaledColorCS.hlsl", m_UpscaledColorCS);

		const auto fullscreen = CompileShader(L"FullscreenVS.hlsl", "vs_5_0");
		ThrowIfFailed(a_device->CreateVertexShader(fullscreen->GetBufferPointer(), fullscreen->GetBufferSize(), nullptr, m_FullscreenVS.put()), "CreateVertexShader");

		const auto copy = CompileShader(L"CopyDepthMotionVectorsPS.hlsl", "ps_5_0");
		ThrowIfFailed(a_device->CreatePixelShader(copy->GetBufferPointer(), copy->GetBufferSize(), nullptr, m_DepthMotionVectorsPS.put()), "CreatePixelShader");

		D3D11_BUFFER_DESC bufferDesc{};
		bufferDesc.ByteWidth = sizeof(Constants);
		bufferDesc.Usage = D3D11_USAGE_DEFAULT;
		bufferDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		ThrowIfFailed(a_device->CreateBuffer(&bufferDesc, nullptr, m_Constants.put()), "CreateBuffer");

		m_ColorConstants.copy_from(a_colorConstants);

		D3D11_DEPTH_STENCIL_DESC depthDesc{};
		depthDesc.DepthEnable = TRUE;
		depthDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
		depthDesc.DepthFunc = D3D11_COMPARISON_ALWAYS;
		ThrowIfFailed(a_device->CreateDepthStencilState(&depthDesc, m_DepthState.put()), "CreateDepthStencilState");

		// Traced motion vectors replace the game's where a primary ray hit (source alpha)
		D3D11_BLEND_DESC blendDesc{};
		auto& blend = blendDesc.RenderTarget[0];
		blend.BlendEnable = TRUE;
		blend.SrcBlend = D3D11_BLEND_SRC_ALPHA;
		blend.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
		blend.BlendOp = D3D11_BLEND_OP_ADD;
		blend.SrcBlendAlpha = D3D11_BLEND_ZERO;
		blend.DestBlendAlpha = D3D11_BLEND_ONE;
		blend.BlendOpAlpha = D3D11_BLEND_OP_ADD;
		blend.RenderTargetWriteMask = static_cast<UINT8>(D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN);
		ThrowIfFailed(a_device->CreateBlendState(&blendDesc, m_BlendState.put()), "CreateBlendState");

		D3D11_RASTERIZER_DESC rasterizerDesc{};
		rasterizerDesc.FillMode = D3D11_FILL_SOLID;
		rasterizerDesc.CullMode = D3D11_CULL_NONE;
		ThrowIfFailed(a_device->CreateRasterizerState(&rasterizerDesc, m_RasterizerState.put()), "CreateRasterizerState");
	}

	void Composite::UpdateConstants(ID3D11DeviceContext1* a_context, uint2 a_traceExtent, uint2 a_outputExtent, float2 a_traceJitter)
	{
		m_TraceExtent = a_traceExtent;
		m_OutputExtent = a_outputExtent;

		const auto* scene = Scene::GetSingleton();
		const auto& camera = scene->GetCameraRuntimeData();
		const auto origin = camera.viewMat.Invert().Translation();

		Constants constants{};
		constants.traceExtent[0] = a_traceExtent.x;
		constants.traceExtent[1] = a_traceExtent.y;
		constants.outputExtent[0] = a_outputExtent.x;
		constants.outputExtent[1] = a_outputExtent.y;
		constants.traceJitter = a_traceJitter;
		constants.clipToCameraRelative = camera.viewProjMatrixUnjittered.Invert();
		constants.cameraRelative = { origin.x, origin.y, origin.z, camera.posAdjust.z };
#if defined(FALLOUT4)
		// Skyrim fogs the opaque scene after it is composited
		constants.fogEnabled = 1;
		PackFog(Util::Adapter::GetGraphicsState().fogState, constants);
		PackSunGlare(constants);
#endif

		a_context->UpdateSubresource(m_Constants.get(), 0, nullptr, &constants, 0, 0);
	}

	void Composite::EnsureScratch(Scratch& a_scratch, ID3D11Texture2D* a_target)
	{
		auto desc = Describe(a_target);
		if (a_scratch.texture) {
			const auto current = Describe(a_scratch.texture.get());
			if (current.Width == desc.Width && current.Height == desc.Height && current.Format == desc.Format)
				return;
		}

		desc.MipLevels = 1;
		desc.ArraySize = 1;
		desc.SampleDesc = { 1, 0 };
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
		desc.CPUAccessFlags = 0;
		desc.MiscFlags = 0;

		a_scratch = {};
		ThrowIfFailed(m_Device->CreateTexture2D(&desc, nullptr, a_scratch.texture.put()), "Creating a composite target");
		ThrowIfFailed(m_Device->CreateUnorderedAccessView(a_scratch.texture.get(), nullptr, a_scratch.uav.put()), "Creating a composite UAV");
	}

	void Composite::Replace(ID3D11DeviceContext1* a_context, ID3DDeviceContextState* a_state, ID3D11ComputeShader* a_shader,
		std::initializer_list<ID3D11ShaderResourceView*> a_srvs, Scratch& a_scratch, ID3D11Texture2D* a_target)
	{
		EnsureScratch(a_scratch, a_target);
		const auto desc = Describe(a_target);

		{
			ScopedContextState scope(a_context, a_state);
			auto* uav = a_scratch.uav.get();
			ID3D11Buffer* constants[] = { m_Constants.get(), m_ColorConstants.get() };
			a_context->CSSetShader(a_shader, nullptr, 0);
			a_context->CSSetShaderResources(0, static_cast<UINT>(a_srvs.size()), a_srvs.begin());
			a_context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
			a_context->CSSetConstantBuffers(0, static_cast<UINT>(std::size(constants)), constants);
			a_context->Dispatch((desc.Width + 7) / 8, (desc.Height + 7) / 8, 1);
		}

		a_context->CopySubresourceRegion(a_target, 0, 0, 0, 0, a_scratch.texture.get(), 0, nullptr);
	}

	void Composite::Color(ID3D11DeviceContext1* a_context, ID3DDeviceContextState* a_state, const Inputs& a_inputs)
	{
		const auto target = ResolveTarget(kSceneColor);
		if (!target || !target->texture || !target->srView)
			return;

		Replace(a_context, a_state, m_CompositeCS.get(),
			{ a_inputs.main, reinterpret_cast<ID3D11ShaderResourceView*>(target->srView), a_inputs.depth },
			m_CompositeScratch, reinterpret_cast<ID3D11Texture2D*>(target->texture));
	}

	bool Composite::UpscaleInputs(ID3D11DeviceContext1* a_context, ID3DDeviceContextState* a_state, const Inputs& a_inputs,
		ID3D11UnorderedAccessView* a_color, ID3D11UnorderedAccessView* a_motionVectors)
	{
		const auto scene = ResolveTarget(kSceneColor);
		const auto motionVectors = ResolveTarget(kMotionVectors);
		if (!scene || !scene->srView || !motionVectors || !motionVectors->srView)
			return false;

		ScopedContextState scope(a_context, a_state);
		ID3D11ShaderResourceView* srvs[] = { a_inputs.main, a_inputs.depth, a_inputs.motionVectors,
			reinterpret_cast<ID3D11ShaderResourceView*>(scene->srView), reinterpret_cast<ID3D11ShaderResourceView*>(motionVectors->srView) };
		ID3D11UnorderedAccessView* uavs[] = { a_color, a_motionVectors };
		ID3D11Buffer* constants[] = { m_Constants.get(), m_ColorConstants.get() };
		a_context->CSSetShader(m_UpscaleInputsCS.get(), nullptr, 0);
		a_context->CSSetShaderResources(0, static_cast<UINT>(std::size(srvs)), srvs);
		a_context->CSSetUnorderedAccessViews(0, static_cast<UINT>(std::size(uavs)), uavs, nullptr);
		a_context->CSSetConstantBuffers(0, static_cast<UINT>(std::size(constants)), constants);
		a_context->Dispatch((m_TraceExtent.x + 7) / 8, (m_TraceExtent.y + 7) / 8, 1);
		return true;
	}

	void Composite::UpscaledColor(ID3D11DeviceContext1* a_context, ID3DDeviceContextState* a_state, ID3D11ShaderResourceView* a_upscaled)
	{
		const auto target = ResolveTarget(kSceneColor);
		if (!target || !target->texture || !target->srView)
			return;

		Replace(a_context, a_state, m_UpscaledColorCS.get(),
			{ a_upscaled, reinterpret_cast<ID3D11ShaderResourceView*>(target->srView) },
			m_CompositeScratch, reinterpret_cast<ID3D11Texture2D*>(target->texture));
	}

	void Composite::Sanitize(ID3D11DeviceContext1* a_context, ID3DDeviceContextState* a_state)
	{
		const auto target = ResolveTarget(kFinalColor);
		if (!target || !target->texture || !target->srView)
			return;

		Replace(a_context, a_state, m_SanitizeCS.get(),
			{ reinterpret_cast<ID3D11ShaderResourceView*>(target->srView) },
			m_SanitizeScratch, reinterpret_cast<ID3D11Texture2D*>(target->texture));
	}

	void Composite::DepthMotionVectors(ID3D11DeviceContext1* a_context, ID3DDeviceContextState* a_state, const Inputs& a_inputs, bool a_motionVectors)
	{
		auto* depth = MainDepthDSV();
		if (!depth)
			return;

		ID3D11RenderTargetView* motionVectors = nullptr;
		if (a_motionVectors) {
			const auto target = ResolveTarget(kMotionVectors);
			motionVectors = target ? reinterpret_cast<ID3D11RenderTargetView*>(target->rtView) : nullptr;
			if (!motionVectors)
				return;
		}

		ScopedContextState scope(a_context, a_state);

		D3D11_VIEWPORT viewport{};
		viewport.Width = static_cast<float>(m_OutputExtent.x);
		viewport.Height = static_cast<float>(m_OutputExtent.y);
		viewport.MaxDepth = 1.0f;

		ID3D11ShaderResourceView* srvs[] = { a_inputs.depth, a_inputs.motionVectors, a_inputs.main };
		auto* constants = m_Constants.get();

		a_context->RSSetViewports(1, &viewport);
		a_context->RSSetState(m_RasterizerState.get());
		a_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		a_context->OMSetRenderTargets(motionVectors ? 1 : 0, motionVectors ? &motionVectors : nullptr, depth);
		a_context->OMSetDepthStencilState(m_DepthState.get(), 0);
		a_context->OMSetBlendState(m_BlendState.get(), nullptr, 0xFFFFFFFF);
		a_context->VSSetShader(m_FullscreenVS.get(), nullptr, 0);
		a_context->PSSetShader(m_DepthMotionVectorsPS.get(), nullptr, 0);
		a_context->PSSetShaderResources(0, static_cast<UINT>(std::size(srvs)), srvs);
		a_context->PSSetConstantBuffers(0, 1, &constants);
		a_context->Draw(3, 0);
	}
}
