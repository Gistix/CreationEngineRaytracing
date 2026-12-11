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

			// Pip-Boy and terminal screens, the menu cursor stops working while the screen isn't drawn
			using EShaderPropertyFlag = RE::BSShaderProperty::EShaderPropertyFlag;
			if (Util::Adapter::GetShaderProperty(geometry)->flags.any(EShaderPropertyFlag::kPipboyScreen, EShaderPropertyFlag::kMenuScreen))
				return false;
#endif

			return true;
		}

#if defined(FALLOUT4)
		static bool IsShaderTypeCulled(Scene* scene, RE::BSShaderManager::ShaderEnum shaderType)
		{
			if (!scene->IsPathTracingActive())
				return false;

			// Water rendering toggle during path tracing. Unlike Skyrim, occlusion culling is done at registration
			// (ShouldCullRegistration), the passes left here must keep drawing (blood splatter, VATS, local map).
			return shaderType == RE::BSShaderManager::ShaderEnum::kWater;
		}

		bool ShouldCullTechnique(RE::BSRenderPass* pass)
		{
			if (!pass || !pass->shader)
				return false;

			return IsShaderTypeCulled(Scene::GetSingleton(), static_cast<RE::BSShaderManager::ShaderEnum>(pass->shader->shaderType));
		}

		bool ShouldCullPass(RE::BSRenderPass* pass)
		{
			if (!pass || !pass->shader)
				return false;

			auto* scene = Scene::GetSingleton();
			if (!scene->IsPathTracingActive())
				return false;

			const auto shaderType = static_cast<RE::BSShaderManager::ShaderEnum>(pass->shader->shaderType);
			if (IsShaderTypeCulled(scene, shaderType))
				return true;

			auto* shaderProperty = pass->shaderProperty;
			if (!shaderProperty || !shaderProperty->material)
				return false;

			// Cull non-effect refractive geometry during path tracing
			if (shaderType != RE::BSShaderManager::ShaderEnum::kEffect && shaderProperty->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kRefraction))
				return true;

			// Cull eyes since they are transparent and draw after PT is composited.
			// kEnvmap is a common Fallout 4 material, so unlike Skyrim it isn't treated as an eye here.
			if (shaderType == RE::BSShaderManager::ShaderEnum::kLighting && shaderProperty->material->GetFeature() == RE::BSShaderMaterial::Feature::kEye)
				return true;

			return false;
		}

		// Sun cascades sampled by NVGodrays ("gr maxcascade", default 2); cascade 0 holds occluders near the camera
		bool KeepsGodrayCasters()
		{
			return Scene::GetSingleton()->m_Settings.ExperimentalSettings.GodrayShadows && RE::NVGodrays::IsEnabled();
		}

		static bool IsGodrayCascade(const RE::BSShaderAccumulator* accumulator)
		{
			static constexpr uint32_t GodrayCascadeCount = 2;

			if (!Scene::GetSingleton()->m_Settings.ExperimentalSettings.GodrayShadows)
				return false;

			auto* shadowSceneNode = Util::Adapter::GetShadowSceneNode(0);
			auto* sunShadowLight = shadowSceneNode ? static_cast<RE::BSShadowLight*>(shadowSceneNode->directionalShadowLight) : nullptr;
			if (!sunShadowLight || !sunShadowLight->shadowMapData)
				return false;

			const uint32_t cascadeCount = std::min(sunShadowLight->shadowMapCount, GodrayCascadeCount);
			for (uint32_t cascade = 0; cascade < cascadeCount; ++cascade) {
				if (sunShadowLight->shadowMapData[cascade].accumulator == accumulator)
					return RE::NVGodrays::IsEnabled();
			}
			return false;
		}

		// Cull render modes registering through the standard or shadow map function (looked up in the
		// RegisterObject table by render mode). Standard registration is shared with Interface3D (workshop
		// and item previews, Pip-Boy), so it's only culled for accumulators on the main ShadowSceneNode.
		static bool IsCulledRegistration(const RE::BSShaderAccumulator* accumulator)
		{
			static constexpr uint32_t RenderModeCount = 40;

			static REL::Relocation<std::uintptr_t*> registerFuncs{ RE::ID::BSShaderAccumulator::RegisterObjectFuncs };
			static REL::Relocation<std::uintptr_t> registerStandard{ RE::ID::BSShaderAccumulator::RegisterObject_Standard };
			static REL::Relocation<std::uintptr_t> registerShadowMapOrMask{ RE::ID::BSShaderAccumulator::RegisterObject_ShadowMapOrMask };

			const auto renderMode = static_cast<uint32_t>(accumulator->renderMode);
			if (renderMode >= RenderModeCount)
				return false;

			const auto registerFunc = registerFuncs.get()[renderMode];
			if (registerFunc == registerShadowMapOrMask.address())
				return !IsGodrayCascade(accumulator);

			return registerFunc == registerStandard.address() && accumulator->activeShadowSceneNode == Util::Adapter::GetShadowSceneNode(0);
		}

		bool ShouldCullRegistration(RE::BSShaderAccumulator* accumulator, RE::BSGeometry* geometry)
		{
			return geometry && Scene::GetSingleton()->ApplyPathTracingCull() &&
			       IsCulledRegistration(accumulator) && ShouldCull(geometry);
		}
#endif
	}
}