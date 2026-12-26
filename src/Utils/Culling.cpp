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
		// Whether the sun shadow casters are still needed by the godray cascades
		static bool KeepsGodrayCasters()
		{
			return Scene::GetSingleton()->m_Settings.ExperimentalSettings.GodrayShadows && RE::NVGodrays::IsEnabled();
		}

		bool ShouldSkipShadowCasters(const RE::BSShadowLight* light)
		{
			auto* scene = Scene::GetSingleton();

			auto* shadowSceneNode = Util::Adapter::GetShadowSceneNode(0);
			const bool isSun = shadowSceneNode && light == static_cast<const RE::BSShadowLight*>(shadowSceneNode->directionalShadowLight);

			if (scene->ApplyPathTracingCull())
				return !(isSun && KeepsGodrayCasters());

			if (!scene->ApplyRasterShadowCull())
				return false;

			// CERT draws all of the world's shadows. Other scenes (Interface3D) keep theirs.
			if (isSun || !light)
				return true;
			const auto isLight = [&](const auto& other) { return other.get() == light; };
			return shadowSceneNode && std::any_of(shadowSceneNode->shadowLights.begin(), shadowSceneNode->shadowLights.end(), isLight);
		}

		bool ShouldSkipSunShadowCasters()
		{
			auto* shadowSceneNode = Util::Adapter::GetShadowSceneNode(0);
			return ShouldSkipShadowCasters(shadowSceneNode ? static_cast<const RE::BSShadowLight*>(shadowSceneNode->directionalShadowLight) : nullptr);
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

		static bool IsShadowRegistration(const RE::BSShaderAccumulator* accumulator)
		{
			static REL::Relocation<std::uintptr_t*> registerFuncs{ RE::ID::BSShaderAccumulator::RegisterObjectFuncs };
			static REL::Relocation<std::uintptr_t> registerShadowMapOrMask{ RE::ID::BSShaderAccumulator::RegisterObject_ShadowMapOrMask };

			const auto renderMode = static_cast<uint32_t>(accumulator->renderMode);
			return renderMode < 40 && registerFuncs.get()[renderMode] == registerShadowMapOrMask.address();
		}

		bool ShouldCullForRaster(RE::BSGeometry* geometry)
		{
			using EShaderPropertyFlag = RE::BSShaderProperty::EShaderPropertyFlag;

			auto runtimeData = Util::Adapter::GetGeometryRuntimeData(geometry);
			auto* shaderProperty = runtimeData.shaderProperty;

			// BSLightingShaderProperty only (CERT's Lighting material type)
			if (!shaderProperty || !shaderProperty->material || shaderProperty->GetMaterialType() != 2)
				return false;

			if (runtimeData.alphaProperty && runtimeData.alphaProperty->GetAlphaBlending())
				return false;

			if (shaderProperty->flags.any(EShaderPropertyFlag::kRefraction, EShaderPropertyFlag::kPipboyScreen, EShaderPropertyFlag::kMenuScreen))
				return false;

			if (shaderProperty->material->GetFeature() == RE::BSShaderMaterial::Feature::kEye)
				return false;

			return Scene::GetSingleton()->GetSceneGraph()->HasVisibleMesh(geometry);
		}

		bool ShouldCullRegistration(RE::BSShaderAccumulator* accumulator, RE::BSGeometry* geometry)
		{
			if (!geometry)
				return false;

			auto* scene = Scene::GetSingleton();

			if (scene->ApplyPathTracingCull())
				return IsCulledRegistration(accumulator) && ShouldCull(geometry);

			if (scene->ApplyRasterCull()) {
				if (!IsCulledRegistration(accumulator))
					return false;

				// Shadow walks are skipped while the raster cull applies (ShouldSkipShadowCasters); should one register,
				// maps CERT did not render keep the geometry
				if (IsShadowRegistration(accumulator) && !scene->IsRasterShadowAccumulator(accumulator))
					return false;

				return ShouldCullForRaster(geometry);
			}

			return false;
		}

		namespace Previs
		{
			using VisibleBounds = RE::BSPrecomputedVisibility::VisibleBounds;

			CullMode GetCullMode(Walk walk, bool collectsBounds)
			{
				auto* scene = Scene::GetSingleton();

				if (scene->ApplyPathTracingCull()) {
					if (!KeepsGodrayCasters())
						return CullMode::kSkip;

					if (walk == Walk::kShadowCaster)
						return CullMode::kNone;

					return collectsBounds ? CullMode::kTest : CullMode::kSkip;
				}

				if (scene->ApplyRasterCull()) {
					// DoQuery's shadow caster walk feeds only the sun's caster walk, skipped (ShouldSkipShadowCasters)
					if (walk == Walk::kShadowCaster)
						return scene->ApplyRasterShadowCull() ? CullMode::kSkip : CullMode::kNone;

					// The result also sets the object's visibility flag and calls its visibility callbacks
					return CullMode::kTest;
				}

				return CullMode::kNone;
			}

			// Geometry CERT draws in place of the game: everything it replaces when path tracing, the
			// the raster's own draws otherwise
			static bool ShouldCullGeometry(RE::BSGeometry* geometry)
			{
				if (!geometry)
					return false;

				return Scene::GetSingleton()->ApplyPathTracingCull() ? ShouldCull(geometry) : ShouldCullForRaster(geometry);
			}

			static bool Test(Walk walk, void* occlusion, const RE::NiPoint3* min, const RE::NiPoint3* max)
			{
				if (walk == Walk::kMain) {
					using func_t = std::uint32_t (*)(void*, const RE::NiPoint3*, const RE::NiPoint3*, std::uint32_t, float*);
					static REL::Relocation<func_t> func{ RE::ID::Umbra::OcclusionBuffer::TestAABBVisibility };
					return func(occlusion, min, max, 0, nullptr) != 0;
				}

				using func_t = std::uint8_t (*)(void*, const RE::NiPoint3*, const RE::NiPoint3*);
				static REL::Relocation<func_t> func{ RE::ID::BSPrecomputedVisibility::TestShadowCasterAABB };
				return func(occlusion, min, max) != 0;
			}

			static void AppendBounds(VisibleBounds* bounds, const RE::NiPoint3& min, const RE::NiPoint3& max)
			{
				if (!bounds)
					return;

				bounds->push_back(min);
				bounds->push_back(max);
			}

			std::optional<bool> TestCulledObject(Walk walk, RE::NiAVObject* object, void* occlusion, VisibleBounds* bounds)
			{
				const auto& bound = object->worldBound;
				const bool appCulled = (object->flags.flags & std::to_underlying(RE::NiAVObject::Flag::kAppCulled)) != 0;
				if (appCulled || bound.fRadius <= 0.0f)
					return std::nullopt;

				const auto mode = GetCullMode(walk, bounds != nullptr);
				if (mode == CullMode::kNone || !ShouldCullGeometry(object->IsGeometry()))
					return std::nullopt;

				// Same AABB as the original
				const RE::NiPoint3 extent{ bound.fRadius, bound.fRadius, bound.fRadius };
				const RE::NiPoint3 min = bound.center - extent;
				const RE::NiPoint3 max = bound.center + extent;

				const bool isVisible = mode == CullMode::kSkip || Test(walk, occlusion, &min, &max);
				if (isVisible)
					AppendBounds(bounds, min, max);

				return isVisible;
			}

			void TestFadeGeometry(Walk walk, CullMode mode, RE::BSPrecomputedVisibility::FadeGeometryContext* context, const RE::BSFadeNode::FlattenedGeometryData& entry)
			{
				auto* geometry = entry.geometry.get();
				auto& min = *context->min;
				auto& max = *context->max;

				bool isVisible = false;
				bool isCulled = false;

				const float radius = entry.bound.fRadius;
				if ((entry.flags & 1) == 0 && radius > 0.0f) {
					const RE::NiPoint3 extent{ radius, radius, radius };
					min = entry.bound.center - extent;
					max = entry.bound.center + extent;

					isCulled = ShouldCullGeometry(geometry);
					isVisible = isCulled && mode == CullMode::kSkip ? true : Test(walk, *context->occlusion, &min, &max);
				}

				(*context->visible)->push_back({ geometry, isVisible && !isCulled ? entry.flags : entry.flags | 1 });

				if (isVisible)
					AppendBounds(*context->bounds, min, max);

				*context->anyVisible = *context->anyVisible || isVisible;
			}
		}
#endif
	}
}