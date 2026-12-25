// Adapted from src/Render/SkyReflectionCube.cpp by Kuz, Fallout 4 Community Shaders (GPL-3.0)
// https://github.com/Gistix/fallout4-community-shaders

#include "SkyCube.h"

#include "Scene.h"

#include <REX/TScopeExit.h>

// Windows.h defines far, NiFrustum has a member with that name
#ifdef far
#	undef far
#endif

namespace Standalone::SkyCube
{
	namespace
	{
		using CubeCamera = RE::BSCubeMapCamera;

		constexpr uint32_t kAllFaces = 0x3F;
		constexpr uint32_t kSideFaceCount = 4;
		constexpr uint32_t kPolarFirstFace = 4;

		// Sky-Lower, the color below the dome
		constexpr size_t kSkyLowerColor = 7;

		// Never destroyed, static teardown must not free into the game heap
		RE::NiPointer<CubeCamera>* g_Camera = nullptr;

		State g_State = State::Pending;
		uint32_t g_FaceMask = 0;
		uint32_t g_NextPolar = 0;
		uint32_t g_NextSide = 0;
		std::optional<uint32_t> g_LastFrame;
		ID3D11Texture2D* g_Texture = nullptr;
		bool g_Disabled = false;

		void Invalidate(State a_state)
		{
			g_State = a_state;
			g_FaceMask = 0;
			g_NextPolar = 0;
			g_NextSide = 0;
		}

		RE::BSGraphics::CubeMapRenderTarget* GetEngineCube()
		{
			auto* data = RE::BSGraphics::GetRendererData();
			auto* manager = RE::BSGraphics::RenderTargetManager::GetSingleton();
			if (!data || !manager)
				return nullptr;

			const auto slot = manager->GetCubeMapRenderTargetPlatformID(std::to_underlying(RE::BSGraphics::CubeMapRenderTargetID::kReflections));
			if (slot >= std::size(data->cubeMapRenderTargets))
				return nullptr;

			auto& cube = data->cubeMapRenderTargets[slot];
			return cube.srView ? &cube : nullptr;
		}

		bool HasOpenSky(const RE::Sky& a_sky)
		{
			const auto* tes = RE::TES::GetSingleton();
			return tes && !tes->interiorCell && tes->worldSpace &&
				!tes->worldSpace->flags.any(RE::TESWorldSpace::FLAG::kNoSky) &&
				a_sky.mode.get() == RE::Sky::Mode::kFull &&
				!a_sky.flags.all(RE::Sky::Flags::kHideSky);
		}

		bool EnsureCamera()
		{
			if (g_Camera)
				return true;

			auto camera = CubeCamera::Create();
			REL::Relocation<std::uintptr_t> vtable{ RE::VTABLE::BSCubeMapCamera[0] };
			if (!camera || *reinterpret_cast<const std::uintptr_t*>(camera.get()) != vtable.address()) {
				logger::error("[Standalone] BSCubeMapCamera could not be created, the path traced sky stays black");
				g_Disabled = true;
				return false;
			}

			g_Camera = new RE::NiPointer<CubeCamera>(std::move(camera));
			return true;
		}

		// Faces are drawn at full size, without jitter
		class UnscaledRendering
		{
		public:
			UnscaledRendering(RE::BSGraphics::RenderTargetManager& a_manager, RE::BSGraphics::State& a_state) :
				m_Manager(a_manager), m_State(a_state),
				m_Ratios{ a_manager.GetDynamicWidthRatio(), a_manager.GetDynamicHeightRatio() },
				m_Activated(a_manager.IsDynamicResolutionCurrentlyActivated()),
				m_ViewportAsDefault(a_manager.IsUsingDynamicResolutionViewportAsDefaultViewport()),
				m_Jitter{ a_state.offsetX, a_state.offsetY }
			{
				if (!m_Activated)
					return;
				m_Manager.SetDynamicResolutionState(1.0f, 1.0f, false);
				m_Manager.SetUseDynamicResolutionViewportAsDefaultViewport(false);
				m_State.offsetX = m_State.offsetY = 0.0f;
			}

			~UnscaledRendering()
			{
				if (!m_Activated)
					return;
				m_Manager.SetDynamicResolutionState(m_Ratios[0], m_Ratios[1], true);
				m_Manager.SetUseDynamicResolutionViewportAsDefaultViewport(m_ViewportAsDefault);
				m_State.offsetX = m_Jitter[0];
				m_State.offsetY = m_Jitter[1];
			}

			UnscaledRendering(const UnscaledRendering&) = delete;
			UnscaledRendering& operator=(const UnscaledRendering&) = delete;

		private:
			RE::BSGraphics::RenderTargetManager& m_Manager;
			RE::BSGraphics::State& m_State;
			float m_Ratios[2];
			bool m_Activated;
			bool m_ViewportAsDefault;
			float m_Jitter[2];
		};

		void RenderFace(CubeCamera& a_camera, RE::BSMultiBoundNode& a_skyRoot, uint32_t a_face)
		{
			a_camera.AddCubeMapScene(&a_skyRoot);
			// Clearing the scene keeps its list from growing
			a_camera.Click(static_cast<CubeCamera::FaceEnableFlags>(1u << a_face), false, true, false);
			g_FaceMask |= 1u << a_face;
		}
	}

	void Render(bool a_wanted)
	{
		if (g_Disabled)
			return;

		auto& graphicsState = Util::Adapter::GetGraphicsState();
		if (g_LastFrame == graphicsState.frameCount)
			return;
		g_LastFrame = graphicsState.frameCount;

		const auto* player = RE::PlayerCharacter::GetSingleton();
		if (!a_wanted || !player || !player->parentCell || !Scene::GetSingleton()->CanCull()) {
			Invalidate(State::Pending);
			return;
		}

		auto* sky = RE::Sky::GetSingleton();
		if (!sky || !sky->root || !HasOpenSky(*sky)) {
			Invalidate(State::NoSky);
			return;
		}

		auto* worldCamera = RE::Main::WorldRootCamera();
		auto* manager = RE::BSGraphics::RenderTargetManager::GetSingleton();
		auto* context = RE::BSGraphics::GetGlobalContext();
		auto* cube = GetEngineCube();
		if (!worldCamera || !manager || !context || !cube) {
			Invalidate(State::Pending);
			return;
		}

		const auto eye = worldCamera->world.translate;
		if (!std::isfinite(eye.x) || !std::isfinite(eye.y) || !std::isfinite(eye.z) || !EnsureCamera())
			return;

		// A recreated cube starts empty
		if (auto* texture = reinterpret_cast<ID3D11Texture2D*>(cube->texture); texture != g_Texture) {
			Invalidate(State::Pending);
			g_Texture = texture;
		}

		if (g_State == State::NoSky)
			g_State = State::Pending;

		UnscaledRendering unscaled(*manager, graphicsState);

		// The cube only replaces the first target, sky shaders write a second one
		auto& shadowState = context->shadowState;
		for (std::int32_t slot = 1; slot < static_cast<std::int32_t>(std::size(shadowState.renderTargets)); slot++) {
			constexpr auto unbound = std::to_underlying(RE::BSGraphics::RenderTargetID::kNone);
			if (shadowState.renderTargets[slot] != unbound)
				manager->SetCurrentRenderTarget(slot, unbound, RE::BSGraphics::SetRenderTargetMode::kNoClear);
		}

		auto& camera = **g_Camera;
		camera.local.translate = eye;
		auto frustum = camera.viewFrustum;
		frustum.far = worldCamera->viewFrustum.far;
		camera.SetViewFrustum(frustum);

		// The engine's own cube update draws the sky root unconditionally too
		constexpr auto alwaysDraw = static_cast<std::uint64_t>(RE::NiAVObject::Flag::kAlwaysDraw);
		auto& skyRoot = *sky->root;
		const bool alwaysDrawWasSet = (skyRoot.flags.flags & alwaysDraw) != 0;
		skyRoot.flags.flags |= alwaysDraw;

		float previousClear[4];
		std::memcpy(previousClear, shadowState.clearColor, sizeof(previousClear));
		const auto& lower = sky->skyColor[kSkyLowerColor];
		const float clear[4]{ std::pow(lower.r, 2.2f), std::pow(lower.g, 2.2f), std::pow(lower.b, 2.2f), 0.0f };
		std::memcpy(shadowState.clearColor, clear, sizeof(clear));

		const REX::TScopeExit restore{ [&]() noexcept {
			std::memcpy(shadowState.clearColor, previousClear, sizeof(previousClear));
			if (!alwaysDrawWasSet)
				skyRoot.flags.flags &= ~alwaysDraw;
			// Faces leave cube mode set, later draws would land in the cube
			manager->SetCurrentCubeMapRenderTarget(std::to_underlying(RE::BSGraphics::CubeMapRenderTargetID::kNone), RE::BSGraphics::SetRenderTargetMode::kNoClear, 0);
		} };

		RenderFace(camera, skyRoot, kPolarFirstFace + g_NextPolar);
		RenderFace(camera, skyRoot, g_NextSide);
		g_NextPolar ^= 1;
		g_NextSide = (g_NextSide + 1) % kSideFaceCount;

		if (g_FaceMask == kAllFaces)
			g_State = State::Ready;
	}

	State GetState()
	{
		return g_State;
	}

	ID3D11ShaderResourceView* GetSRV()
	{
		auto* cube = GetEngineCube();
		return cube ? reinterpret_cast<ID3D11ShaderResourceView*>(cube->srView) : nullptr;
	}
}
