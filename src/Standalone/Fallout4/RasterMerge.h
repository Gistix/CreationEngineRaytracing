#pragma once

#include "PCH.h"

#include "Types/RasterSettings.h"

namespace Standalone
{
	// Copies the GPU driven raster's results into the game's targets: the G-buffer and depth into what the deferred
	// prepass has bound, the shadow views into the game's shadow maps.
	class RasterMerge
	{
	public:
		// Prepass order: albedo, normal, material, auxA, specTint, motion vectors
		static constexpr uint32_t kTargets = 6;

		struct Shape
		{
			uint32_t width = 0;
			uint32_t height = 0;
			DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;

			bool operator==(const Shape&) const = default;
		};
		using Shapes = std::array<Shape, kTargets>;

		// What the prepass draws into
		struct Bindings
		{
			std::array<winrt::com_ptr<ID3D11RenderTargetView>, kTargets> targets;
			winrt::com_ptr<ID3D11DepthStencilView> depth;
			Shapes shapes;
		};

		struct Inputs
		{
			std::array<ID3D11ShaderResourceView*, kTargets> gbuffer{};
			ID3D11ShaderResourceView* depth = nullptr;
		};

		void Create(ID3D11Device* a_device);

		// Empty unless every target is bound
		static std::optional<Bindings> GetBindings(ID3D11DeviceContext1* a_context);

		void Draw(ID3D11DeviceContext1* a_context, ID3DDeviceContextState* a_state, const Bindings& a_bindings, const Inputs& a_inputs, uint2 a_extent);

		// Into the game's shadow map a_target, from the slice of the shared shadow depth the view was drawn into
		void DrawShadow(ID3D11DeviceContext1* a_context, ID3DDeviceContextState* a_state, ID3D11DepthStencilView* a_target, ID3D11ShaderResourceView* a_shadowDepth, const RasterShadowView& a_view);

	private:
		winrt::com_ptr<ID3D11VertexShader> m_VertexShader;
		winrt::com_ptr<ID3D11PixelShader> m_PixelShader;
		winrt::com_ptr<ID3D11PixelShader> m_ShadowPixelShader;
		winrt::com_ptr<ID3D11Buffer> m_ShadowConstants;
		winrt::com_ptr<ID3D11DepthStencilState> m_DepthState;
		winrt::com_ptr<ID3D11RasterizerState> m_RasterizerState;
	};
}
