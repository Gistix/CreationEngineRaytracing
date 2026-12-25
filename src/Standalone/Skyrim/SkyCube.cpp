#include "SkyCube.h"

namespace Standalone::SkyCube
{
	namespace
	{
		using Reflections = RE::TESWaterReflections;

		RE::NiPointer<Reflections> g_Reflections;

		void CreateReflections()
		{
			g_Reflections = RE::NiPointer(new Reflections());
			// World origin centers the cube on the world camera and draws nothing but the sky
			g_Reflections->flags.set(true, Reflections::Flags::kDirty, Reflections::Flags::kDynamicCubemap, Reflections::Flags::kWorldOrigin);
			for (uint32_t i = 0; i < std::size(g_Reflections->cubeMapSides); i++)
				g_Reflections->cubeMapSides[i] = { i, 0.0f };
		}

		void Register()
		{
			auto* waterSystem = RE::TESWaterSystem::GetSingleton();
			if (!waterSystem)
				return;

			{
				RE::BSSpinLockGuard locker(waterSystem->lock);
				auto& reflections = waterSystem->waterReflections;
				if (std::ranges::find(reflections, g_Reflections) == reflections.end())
					reflections.push_back(g_Reflections);
			}

			waterSystem->Enable();
		}

		class CellEventHandler : public RE::BSTEventSink<RE::BGSActorCellEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::BGSActorCellEvent* a_event, RE::BSTEventSource<RE::BGSActorCellEvent>*) override
			{
				if (!a_event || a_event->flags.underlying() != static_cast<uint32_t>(RE::BGSActorCellEvent::CellFlag::kEnter))
					return RE::BSEventNotifyControl::kContinue;

				// The game skips the water system in interiors without water
				if (auto* cell = RE::TESForm::LookupByID<RE::TESObjectCELL>(a_event->cellID); cell && cell->IsInteriorCell())
					cell->cellFlags.set(true, RE::TESObjectCELL::Flag::kHasWater);

				Register();

				return RE::BSEventNotifyControl::kContinue;
			}
		};

		void SetGameSetting(const char* a_name, bool a_value)
		{
			if (auto* setting = RE::GetINISetting(a_name))
				setting->data.b = a_value;
			else
				logger::warn("[Standalone] The game has no {} setting", a_name);
		}
	}

	void Install()
	{
		// Reflections around water share the cube, they have to be sky only too
		SetGameSetting("bReflectLODLand:Water", false);
		SetGameSetting("bReflectLODObjects:Water", false);
		SetGameSetting("bReflectLODTrees:Water", false);
		SetGameSetting("bReflectSky:Water", true);

		CreateReflections();

		static CellEventHandler handler;
		RE::PlayerCharacter::GetSingleton()->AsBGSActorCellEventSource()->AddEventSink(&handler);
	}

	ID3D11ShaderResourceView* GetSRV()
	{
		auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
		return renderer ? reinterpret_cast<ID3D11ShaderResourceView*>(renderer->GetRendererData().cubemapRenderTargets[RE::RENDER_TARGET_CUBEMAP::kREFLECTIONS].SRV) : nullptr;
	}
}
