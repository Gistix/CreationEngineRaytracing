#include "Culling.h"
#include "Adapter.h"
#include "Scene.h"
#include "Types/RE/RE.h"

namespace Util
{
	namespace Culling
	{
		bool ShouldCull(RE::BSGeometry* geometry)
		{
			static const REL::Relocation<const RE::NiRTTI*> skyRTTI{ NiRTTI(BSSkyShaderProperty) };
#if defined(SKYRIM)
			static const REL::Relocation<const RE::NiRTTI*> particleRTTI{ NiRTTI(BSParticleShaderProperty) };
#elif defined(FALLOUT4)
			// Fallout 4 particles and FX use the effect shader, which path tracing doesn't replace
			static const REL::Relocation<const RE::NiRTTI*> effectRTTI{ NiRTTI(BSEffectShaderProperty) };
#endif

			auto runtimeData = Util::Adapter::GetGeometryRuntimeData(geometry);
			if (!runtimeData.shaderProperty)
				return false;

			auto* shaderPropertyRTTI = runtimeData.shaderProperty->GetRTTI();

			if (shaderPropertyRTTI == skyRTTI.get())
				return false;

#if defined(SKYRIM)
			if (shaderPropertyRTTI == particleRTTI.get())
				return false;
#elif defined(FALLOUT4)
			if (shaderPropertyRTTI == effectRTTI.get())
				return false;
#endif

			return true;
		}

#if defined(FALLOUT4)
		static bool IsShaderTypeCulled(Scene* scene, RE::BSShaderType shaderType)
		{
			if (!scene->IsPathTracingActive())
				return false;

			// Water rendering toggle during path tracing
			if (shaderType == RE::BSShaderType::kWater)
				return true;

			// Path tracing occlusion-based culling. Unlike Skyrim this is an explicit list,
			// image space and deferred lighting passes also go through the batch renderer here.
			if (scene->ApplyPathTracingCull()) {
				switch (shaderType) {
				case RE::BSShaderType::kUtility:
				case RE::BSShaderType::kDistantTree:
				case RE::BSShaderType::kLighting:
				case RE::BSShaderType::kBloodSplatter:
					return true;
				default:
					break;
				}
			}

			return false;
		}

		bool ShouldCullTechnique(RE::BSRenderPass* pass)
		{
			if (!pass || !pass->shader)
				return false;

			return IsShaderTypeCulled(Scene::GetSingleton(), static_cast<RE::BSShaderType>(pass->shader->shaderType));
		}

		bool ShouldCullPass(RE::BSRenderPass* pass)
		{
			if (!pass || !pass->shader)
				return false;

			auto* scene = Scene::GetSingleton();
			if (!scene->IsPathTracingActive())
				return false;

			const auto shaderType = static_cast<RE::BSShaderType>(pass->shader->shaderType);
			if (IsShaderTypeCulled(scene, shaderType))
				return true;

			auto* shaderProperty = pass->shaderProperty;
			if (!shaderProperty || !shaderProperty->material)
				return false;

			// Cull non-effect refractive geometry during path tracing
			if (shaderType != RE::BSShaderType::kEffect && shaderProperty->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kRefraction))
				return true;

			// Cull eyes since they are transparent and draw after PT is composited.
			// kEnvmap is a common Fallout 4 material, so unlike Skyrim it isn't treated as an eye here.
			if (shaderType == RE::BSShaderType::kLighting && shaderProperty->material->GetFeature() == RE::BSShaderMaterial::Feature::kEye)
				return true;

			return false;
		}

		// Only cull render modes using the standard or shadow map registration, others (local map, VATS,
		// occlusion map, screen splatter) are left alone. Picked by the registration function rather than
		// a list of modes, BSShaderAccumulator::RegisterObject dispatches through this table by render mode.
		static bool IsCulledRenderMode(uint32_t renderMode)
		{
			static constexpr uint32_t RenderModeCount = 40;

			static REL::Relocation<std::uintptr_t*> registerFuncs{ REL::ID(2712707) };
			static REL::Relocation<std::uintptr_t> registerStandard{ REL::ID(2317856) };
			static REL::Relocation<std::uintptr_t> registerShadowMapOrMask{ REL::ID(2317861) };  // BSShaderAccumulator::RegisterObject_ShadowMapOrMask

			if (renderMode >= RenderModeCount)
				return false;

			const auto registerFunc = registerFuncs.get()[renderMode];
			return registerFunc == registerStandard.address() || registerFunc == registerShadowMapOrMask.address();
		}

		bool ShouldCullRegistration(RE::BSShaderAccumulator* accumulator, RE::BSGeometry* geometry)
		{
			return geometry && Scene::GetSingleton()->ApplyPathTracingCull() &&
			       IsCulledRenderMode(static_cast<uint32_t>(accumulator->renderMode)) && ShouldCull(geometry);
		}
#endif
	}
}