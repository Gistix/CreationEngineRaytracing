#include "Game.h"
#include "Utils/Adapter.h"

namespace Util
{
	namespace Game
	{
		float4 GetClippingData()
		{
#if defined(SKYRIM)
			static float& cameraNear = (*(float*)(REL::RelocationID(517032, 403540).address() + 0x40));
			static float& cameraFar = (*(float*)(REL::RelocationID(517032, 403540).address() + 0x44));
#elif defined(FALLOUT4)
			const auto* mainCam = RE::Main::WorldRootCamera();

			const auto* viewFrustum = &mainCam->viewFrustum;

			// near and far are MSVC keywords, defined in minwindef.h
			float cameraNear = *(float*)((std::uintptr_t)viewFrustum + 0x10);
			float cameraFar = *(float*)((std::uintptr_t)viewFrustum + 0x14);
#endif

			float4 cameraData{};
			cameraData.x = cameraFar;
			cameraData.y = cameraNear;
			cameraData.z = cameraFar - cameraNear;
			cameraData.w = cameraFar * cameraNear;

			return cameraData;
		}

#if defined(SKYRIM)
		bool IsGlobalLight(RE::BSLight* a_light)
		{
#if defined(SKYRIM)
			return !(a_light->portalStrict || !a_light->portalGraph);
#elif defined(FALLOUT4)
			return true;
#endif
		}
#elif defined(FALLOUT4)
		bool IsGlobalLight([[maybe_unused]] RE::BSLight* a_light)
		{
			// FO4 BSLight does not have portalStrict/portalGraph members
			return true;
		}
#endif

		bool IsHidden(RE::NiAVObject* object, RE::NiAVObject* root) {
			if (!object)
				return false;

			if (Util::Adapter::IsNiAVObjectHidden(object))
				return true;

			if (auto* multiBoundNode = netimmerse_cast<RE::BSMultiBoundNode*>(object)) {
				if (Util::Adapter::IsMultiBoundNodeAllFail(multiBoundNode))
					return true;
			}

			if (!object->parent) {
				// If the last node is not the WorldRoot Node, the object is detached
				if (object != Util::Adapter::GetWorldRootNode())
					return true;

				return false;
			}

#if defined(SKYRIM)
			// If object parent index is not active on its parent NiSwitchNode, it is effectively hidden
			if (auto* switchNode = netimmerse_cast<RE::NiSwitchNode*>(object->parent)) {
				// This looks backwards, but its the way it seem to work
				if (static_cast<uint32_t>(switchNode->index) == object->parentIndex)
					return true;
			}
#endif

			// Stop recursion if parent is the root (do not check the root)
			if (object->parent == root)
				return false;

			return IsHidden(object->parent, root);
		}

		RE::NiCamera* FindNiCamera(RE::NiAVObject* object)
		{
			if (auto* camera = netimmerse_cast<RE::NiCamera*>(object))
				return camera;

			auto* node = Util::Adapter::AsNode(object);
			if (!node)
				return nullptr;

			for (auto& child : Util::Adapter::GetChildren(node)) {
				if (child) {
					if (auto* res = FindNiCamera(child.get()))
						return res;
				}
			}
			return nullptr;
		}

#if defined(FALLOUT4)
		MenuScreen GetMenuScreen()
		{
			MenuScreen result{};
			using namespace RE::Interface3D;

			static_assert(offsetof(RE::BSGraphics::RenderTargetManager, renderTargetID) == 0xDF4,
				"RenderTargetManager::SetTextureRenderTarget maps render targets through the table at 0xDF4");

			// Only the terminal and Pip-Boy renderers display world attached screens (MainScreen_SetWorldAttached3D)
			static const RE::BSFixedString rendererNames[] = {
				RE::BSFixedString(RE::TerminalMenu::MENU_NAME),
				RE::BSFixedString(RE::PipboyMenu::MENU_NAME)
			};

			// Set per menu by PipboyMenu/TerminalMenu and fed to the screen shaders alongside the renderer intensities
			static auto* glassDepth = RE::GetINISetting("fPipboyScreenGlassDepth:Display");
			static auto* refractionStrength = RE::GetINISetting("fPipboyScreenRefractionStrength:Display");

			auto* rendererData = RE::BSGraphics::GetRendererData();
			auto* renderTargetManager = RE::BSGraphics::RenderTargetManager::GetSingleton();
			if (!rendererData || !renderTargetManager)
				return result;

			for (const auto& name : rendererNames) {
				auto* renderer = Renderer::GetByName(name);

				// Interface3D tags the screen geometry with kPipboyScreen/kMenuScreen and adds it to displayGeometry
				if (!renderer || !renderer->enabled || renderer->screenmode != ScreenMode::kWorldAttached || renderer->displayGeometry.empty())
					continue;

				// Display target the screen geometry samples, selected as in the game's Interface3D offscreen render.
				// It persists until the menu renders again, the game samples it in the next frame's geometry pass.
				int32_t target = renderer->customRenderTarget;
				if (target == -1) {
					const auto postEffect = renderer->postfx.get();
					if (postEffect == PostEffect::kHUDGlass || postEffect == PostEffect::kHUDGlassWithMod) {
						target = 63;
					} else {
						switch (renderer->omsize.get()) {
						case OffscreenMenuSize::kPipboy:
							target = 60;
							break;
						case OffscreenMenuSize::kFullFrame:
							target = 63;
							break;
						case OffscreenMenuSize::kFullFrameText:
							target = 64;
							break;
						}
					}
				}

				if (target < 0 || target >= static_cast<int32_t>(std::size(renderTargetManager->renderTargetID)))
					continue;

				// The target is a render target enum, not an index into renderTargets
				const uint32_t slot = renderTargetManager->renderTargetID[target];
				if (slot >= std::size(rendererData->renderTargets))
					continue;

				auto* texture = reinterpret_cast<ID3D11Texture2D*>(rendererData->renderTargets[slot].texture);
				if (!texture)
					continue;

				result.texture = texture;
				result.diffuseIntensity = renderer->menuDiffuseIntensityWA;
				result.emitIntensity = renderer->menuEmitIntensityWA;
				result.glassDepth = glassDepth ? glassDepth->GetFloat() : 0.0f;
				result.refractionStrength = refractionStrength ? refractionStrength->GetFloat() : 0.0f;
				break;
			}

			return result;
		}
#endif
	}
}