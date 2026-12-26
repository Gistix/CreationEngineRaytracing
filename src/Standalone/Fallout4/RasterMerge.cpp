#include "RasterMerge.h"

#include "Standalone/Composite.h"
#include "Standalone/EngineTargets.h"

namespace Standalone
{
	namespace
	{
		// RasterShadowPS.hlsl
		struct ShadowConstants
		{
			float offset[2];
			float scale;
			uint32_t slice;
		};
	}

	void RasterMerge::Create(ID3D11Device* a_device)
	{
		const auto vertex = CompileShader(L"FullscreenVS.hlsl", "vs_5_0");
		ThrowIfFailed(a_device->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(), nullptr, m_VertexShader.put()), "CreateVertexShader");

		const auto pixel = CompileShader(L"RasterGBufferPS.hlsl", "ps_5_0");
		ThrowIfFailed(a_device->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), nullptr, m_PixelShader.put()), "CreatePixelShader");

		const auto shadow = CompileShader(L"RasterShadowPS.hlsl", "ps_5_0");
		ThrowIfFailed(a_device->CreatePixelShader(shadow->GetBufferPointer(), shadow->GetBufferSize(), nullptr, m_ShadowPixelShader.put()), "CreatePixelShader");

		D3D11_BUFFER_DESC bufferDesc{};
		bufferDesc.ByteWidth = sizeof(ShadowConstants);
		bufferDesc.Usage = D3D11_USAGE_DEFAULT;
		bufferDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		ThrowIfFailed(a_device->CreateBuffer(&bufferDesc, nullptr, m_ShadowConstants.put()), "CreateBuffer");

		D3D11_DEPTH_STENCIL_DESC depthDesc{};
		depthDesc.DepthEnable = TRUE;
		depthDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
		depthDesc.DepthFunc = D3D11_COMPARISON_LESS;
		ThrowIfFailed(a_device->CreateDepthStencilState(&depthDesc, m_DepthState.put()), "CreateDepthStencilState");

		D3D11_RASTERIZER_DESC rasterizerDesc{};
		rasterizerDesc.FillMode = D3D11_FILL_SOLID;
		rasterizerDesc.CullMode = D3D11_CULL_NONE;
		ThrowIfFailed(a_device->CreateRasterizerState(&rasterizerDesc, m_RasterizerState.put()), "CreateRasterizerState");
	}

	std::optional<RasterMerge::Bindings> RasterMerge::GetBindings(ID3D11DeviceContext1* a_context)
	{
		std::array<ID3D11RenderTargetView*, kTargets> targets{};
		Bindings bindings;
		a_context->OMGetRenderTargets(kTargets, targets.data(), bindings.depth.put());
		for (uint32_t i = 0; i < kTargets; i++)
			bindings.targets[i].attach(targets[i]);

		if (!bindings.depth)
			return std::nullopt;

		for (uint32_t i = 0; i < kTargets; i++) {
			if (!bindings.targets[i])
				return std::nullopt;

			winrt::com_ptr<ID3D11Resource> resource;
			bindings.targets[i]->GetResource(resource.put());
			const auto texture = resource.try_as<ID3D11Texture2D>();
			if (!texture)
				return std::nullopt;

			D3D11_RENDER_TARGET_VIEW_DESC viewDesc{};
			bindings.targets[i]->GetDesc(&viewDesc);
			const auto desc = Describe(texture.get());
			bindings.shapes[i] = { desc.Width, desc.Height, viewDesc.Format };
		}
		return bindings;
	}

	void RasterMerge::Draw(ID3D11DeviceContext1* a_context, ID3DDeviceContextState* a_state, const Bindings& a_bindings, const Inputs& a_inputs, uint2 a_extent)
	{
		ScopedContextState scope(a_context, a_state);

		D3D11_VIEWPORT viewport{};
		viewport.Width = static_cast<float>(a_extent.x);
		viewport.Height = static_cast<float>(a_extent.y);
		viewport.MaxDepth = 1.0f;

		std::array<ID3D11RenderTargetView*, kTargets> targets{};
		std::array<ID3D11ShaderResourceView*, kTargets + 1> srvs{};
		for (uint32_t i = 0; i < kTargets; i++) {
			targets[i] = a_bindings.targets[i].get();
			srvs[i] = a_inputs.gbuffer[i];
		}
		srvs[kTargets] = a_inputs.depth;

		a_context->RSSetViewports(1, &viewport);
		a_context->RSSetState(m_RasterizerState.get());
		a_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		a_context->OMSetRenderTargets(kTargets, targets.data(), a_bindings.depth.get());
		a_context->OMSetDepthStencilState(m_DepthState.get(), 0);
		a_context->VSSetShader(m_VertexShader.get(), nullptr, 0);
		a_context->PSSetShader(m_PixelShader.get(), nullptr, 0);
		a_context->PSSetShaderResources(0, static_cast<UINT>(srvs.size()), srvs.data());
		a_context->Draw(3, 0);
	}

	void RasterMerge::DrawShadow(ID3D11DeviceContext1* a_context, ID3DDeviceContextState* a_state, ID3D11DepthStencilView* a_target, ID3D11ShaderResourceView* a_shadowDepth, const RasterShadowView& a_view)
	{
		ScopedContextState scope(a_context, a_state);

		const auto& [left, right, top, bottom] = a_view.viewport;

		ShadowConstants constants{};
		constants.offset[0] = static_cast<float>(a_view.source[0]) - static_cast<float>(left) * a_view.scale;
		constants.offset[1] = static_cast<float>(a_view.source[2]) - static_cast<float>(top) * a_view.scale;
		constants.scale = a_view.scale;
		constants.slice = a_view.slice;
		a_context->UpdateSubresource(m_ShadowConstants.get(), 0, nullptr, &constants, 0, 0);

		D3D11_VIEWPORT viewport{};
		viewport.TopLeftX = static_cast<float>(left);
		viewport.TopLeftY = static_cast<float>(top);
		viewport.Width = static_cast<float>(right - left);
		viewport.Height = static_cast<float>(bottom - top);
		viewport.MaxDepth = 1.0f;

		auto* buffer = m_ShadowConstants.get();
		a_context->RSSetViewports(1, &viewport);
		a_context->RSSetState(m_RasterizerState.get());
		a_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		a_context->OMSetRenderTargets(0, nullptr, a_target);
		a_context->OMSetDepthStencilState(m_DepthState.get(), 0);
		a_context->VSSetShader(m_VertexShader.get(), nullptr, 0);
		a_context->PSSetShader(m_ShadowPixelShader.get(), nullptr, 0);
		a_context->PSSetShaderResources(0, 1, &a_shadowDepth);
		a_context->PSSetConstantBuffers(0, 1, &buffer);
		a_context->Draw(3, 0);
	}
}
