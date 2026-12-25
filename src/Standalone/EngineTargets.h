#pragma once

#include "PCH.h"

// Engine state the standalone host reads and replaces.
namespace Standalone
{
	inline void ThrowIfFailed(HRESULT a_result, const char* a_step)
	{
		if (FAILED(a_result))
			throw std::runtime_error(std::format("{} failed with 0x{:08X}", a_step, static_cast<uint32_t>(a_result)));
	}

#if defined(SKYRIM)
	struct GameTarget
	{
		ID3D11Texture2D* texture;
		ID3D11ShaderResourceView* srView;
		ID3D11RenderTargetView* rtView;
	};
	inline constexpr auto kSceneColor = RE::RENDER_TARGET::kMAIN;
	inline constexpr auto kFinalColor = RE::RENDER_TARGET::kMAIN;
	inline constexpr auto kMotionVectors = RE::RENDER_TARGET::kMOTION_VECTOR;

	[[nodiscard]] inline std::optional<GameTarget> ResolveTarget(RE::RENDER_TARGET a_target)
	{
		auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
		if (!renderer)
			return std::nullopt;

		const auto& target = renderer->GetRuntimeData().renderTargets[a_target];
		return GameTarget{ reinterpret_cast<ID3D11Texture2D*>(target.texture), reinterpret_cast<ID3D11ShaderResourceView*>(target.SRV), reinterpret_cast<ID3D11RenderTargetView*>(target.RTV) };
	}

	[[nodiscard]] inline ID3D11Texture2D* TargetTexture(RE::RENDER_TARGET a_target)
	{
		const auto target = ResolveTarget(a_target);
		return target ? target->texture : nullptr;
	}

	[[nodiscard]] inline ID3D11DepthStencilView* MainDepthDSV()
	{
		auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
		return renderer ? reinterpret_cast<ID3D11DepthStencilView*>(renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGET_DEPTHSTENCIL::kMAIN].views[0]) : nullptr;
	}
#elif defined(FALLOUT4)
	// NG/AE use fixed platform slots, OG resolves the logical IDs
	struct TargetSlot
	{
		std::uint32_t ngae;
		RE::BSGraphics::RenderTargetID og;
	};
	inline constexpr TargetSlot kSceneColor{ 4, RE::BSGraphics::RenderTargetID::kMainCopy };
	inline constexpr TargetSlot kMotionVectors{ 29, RE::BSGraphics::RenderTargetID::kGBufferMotionVectors };
	inline constexpr auto kFinalColor = RE::BSGraphics::RenderTargetID::kMain;

	[[nodiscard]] inline RE::BSGraphics::RenderTarget* ResolveTarget(RE::BSGraphics::RenderTargetID a_target)
	{
		auto* data = RE::BSGraphics::GetRendererData();
		auto* manager = RE::BSGraphics::RenderTargetManager::GetSingleton();
		if (!data || !manager)
			return nullptr;

		const auto slot = manager->GetRenderTargetPlatformID(std::to_underlying(a_target));
		return slot < std::size(data->renderTargets) ? &data->renderTargets[slot] : nullptr;
	}

	[[nodiscard]] inline RE::BSGraphics::RenderTarget* ResolveTarget(const TargetSlot& a_slot)
	{
		if (REX::FModule::IsRuntimeOG())
			return ResolveTarget(a_slot.og);

		auto* data = RE::BSGraphics::GetRendererData();
		return data && a_slot.ngae < std::size(data->renderTargets) ? &data->renderTargets[a_slot.ngae] : nullptr;
	}

	[[nodiscard]] inline ID3D11Texture2D* TargetTexture(const TargetSlot& a_slot)
	{
		auto* target = ResolveTarget(a_slot);
		return target ? reinterpret_cast<ID3D11Texture2D*>(target->texture) : nullptr;
	}

	[[nodiscard]] inline ID3D11DepthStencilView* MainDepthDSV()
	{
		auto* data = RE::BSGraphics::GetRendererData();
		auto* manager = RE::BSGraphics::RenderTargetManager::GetSingleton();
		if (!data || !manager)
			return nullptr;

		const auto slot = manager->GetDepthStencilTargetPlatformID(std::to_underlying(RE::BSGraphics::DepthStencilTargetID::kMain));
		return slot < std::size(data->depthStencilTargets) ? reinterpret_cast<ID3D11DepthStencilView*>(data->depthStencilTargets[slot].dsView[0]) : nullptr;
	}
#endif

	[[nodiscard]] inline D3D11_TEXTURE2D_DESC Describe(ID3D11Texture2D* a_texture)
	{
		D3D11_TEXTURE2D_DESC desc{};
		a_texture->GetDesc(&desc);
		return desc;
	}

	// Runs a pass on its own D3D11 state, the engine's cached state stays valid
	class ScopedContextState
	{
	public:
		ScopedContextState(ID3D11DeviceContext1* a_context, ID3DDeviceContextState* a_state) :
			m_Context(a_context)
		{
			m_Context->SwapDeviceContextState(a_state, m_Previous.put());
		}

		~ScopedContextState()
		{
			m_Context->ClearState();
			m_Context->SwapDeviceContextState(m_Previous.get(), nullptr);
		}

		ScopedContextState(const ScopedContextState&) = delete;
		ScopedContextState& operator=(const ScopedContextState&) = delete;

	private:
		ID3D11DeviceContext1* m_Context;
		winrt::com_ptr<ID3DDeviceContextState> m_Previous;
	};
}
