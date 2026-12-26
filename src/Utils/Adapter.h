#pragma once

#include "PCH.h"
#include "Types/RE/RE.h"
#include "Types/GeometryRuntimeData.h"
#include "Types/LightRuntimeData.h"
#include "Types/PointLightRuntimeData.h"
#include "Types/CameraRuntimeData.h"
#include "Types/MenuState.h"

namespace RE
{
	namespace BSGraphics
	{
	#if defined(FALLOUT4)
		class TriShape;
	#else
		struct TriShape;
	#endif
		class Texture;
	}

	class BSTriShape;
	class BSDynamicTriShape;
	class BSMultiStreamInstanceTriShape;
	class TESObjectLIGH;
}

class DynamicMesh;

namespace Util
{
	namespace Adapter
	{
		GeometryRuntimeData GetGeometryRuntimeData(RE::BSGeometry* a_geometry);
		LightRuntimeData GetLightRuntimeData(RE::NiLight* a_light);
		PointLightRuntimeData GetPointLightRuntimeData(RE::NiLight* a_light);

		const char* GetName(RE::TESForm* a_form);

		RE::BIPOBJECT* GetBipedObjects(RE::BipedAnim* a_bipedAnim);
		RE::TESForm* GetBipedObjectItem(const RE::BIPOBJECT& a_bipObject);
		RE::TESBoundObject* GetBaseObject(RE::TESObjectREFR* a_refr);

		inline RE::BSGeometry* AsGeometry(RE::NiAVObject* a_object)
		{
#if defined(SKYRIM)
			return a_object->AsGeometry();
#elif defined(FALLOUT4)
			return a_object->IsGeometry();
#endif
		}

		inline RE::BSTriShape* AsTriShape(RE::NiAVObject* a_object)
		{
#if defined(SKYRIM)
			return a_object->AsTriShape();
#elif defined(FALLOUT4)
			return a_object->IsTriShape();
#endif
		}

		inline RE::NiNode* AsNode(RE::NiAVObject* a_object)
		{
#if defined(SKYRIM)
			return a_object->AsNode();
#elif defined(FALLOUT4)
			return a_object->IsNode();
#endif
		}

		inline RE::BSFadeNode* AsFadeNode(RE::NiAVObject* a_object)
		{
#if defined(SKYRIM)
			return a_object->AsFadeNode();
#elif defined(FALLOUT4)
			return a_object->IsFadeNode();
#endif
		}

		inline RE::BSSubIndexTriShape* AsSubIndexTriShape(RE::BSGeometry* a_geometry)
		{
#if defined(SKYRIM)
			return a_geometry->AsSubIndexTriShape();
#elif defined(FALLOUT4)
			return a_geometry->IsSubIndexTriShape();
#endif
		}

		RE::BSMultiStreamInstanceTriShape* AsMultiStreamInstanceTriShape(RE::BSGeometry* a_geometry);

		inline RE::BSDynamicTriShape* AsDynamicTriShape(RE::BSTriShape* a_geometry)
		{
#if defined(SKYRIM)
			return a_geometry->AsDynamicTriShape();
#elif defined(FALLOUT4)
			return a_geometry->IsDynamicTriShape();
#endif
		}

#if defined(FALLOUT4)
		// Segment data of the shapes that carry it (BSSubIndexTriShape and BSDynamicTriShape::GetSegmentData).
		inline RE::BSGeometrySegmentData* GetSegmentData(RE::BSTriShape* a_geometry)
		{
			if (auto* subIndexShape = a_geometry->IsSubIndexTriShape())
				return subIndexShape->segmentData;
			if (auto* dynamicShape = a_geometry->IsDynamicTriShape())
				return dynamicShape->segmentData;
			return nullptr;
		}

		// Index buffer the engine draws a BSSubIndexTriShape with instead of its renderer data's, or null. Dismemberment sets it
		// to the cut compute shader's output: the kept triangles, at the original index count.
		inline RE::BSGraphics::IndexBuffer* GetCustomIndexBuffer(RE::BSTriShape* a_geometry)
		{
			if (auto* subIndexShape = a_geometry->IsSubIndexTriShape())
				return subIndexShape->customIndexBuffer;
			return nullptr;
		}
#endif

		// This version mimics direct pointer retrieval rather than CommonLib's implementation, which iterates up the parent hierarchy to find a valid owner
		inline RE::TESObjectREFR* GetOwner(RE::NiAVObject* a_object)
		{
#if defined(SKYRIM)
			return a_object->userData;
#elif defined(FALLOUT4)
			return reinterpret_cast<RE::TESObjectREFR*>(a_object->userData);
#endif
		}

		inline RE::BSShaderProperty* GetShaderProperty(const RE::BSGeometry* a_geometry)
		{
#if defined(SKYRIM)
			return a_geometry->shaderProperty.get();
#elif defined(FALLOUT4)
			return reinterpret_cast<RE::BSShaderProperty*>(a_geometry->properties[1].get());
#endif
		}

		inline RE::NiAlphaProperty* GetAlphaProperty(const RE::BSGeometry* a_geometry)
		{
#if defined(SKYRIM)
			return a_geometry->alphaProperty.get();
#elif defined(FALLOUT4)
			return reinterpret_cast<RE::NiAlphaProperty*>(a_geometry->properties[0].get());
#endif
		}

		// Returns the first-person skeleton root (RE::PlayerCharacter::firstPerson3D), or nullptr
		RE::NiNode* GetFirstPerson3D(RE::PlayerCharacter* a_player);
		RE::NiPoint3 GetZeroNiPoint3();
		RE::NiTexture* GetDefaultTextureProjNoiseMap();
		ID3D11Texture2D* GetTextureResource(RE::NiTexture* a_texture);

		RE::NiPoint3 GetCameraEyePosition();
		bool IsInFirstPerson(RE::PlayerCharacter* a_player, RE::PlayerCamera* a_camera);
		// Location the first-person geometry is rendered from: PlayerCamera::GetFirstPersonNodePosition (Skyrim),
		// PlayerCamera::Get1stPersonCameraPosition (Fallout 4)
		RE::NiPoint3 GetFirstPersonNodePosition(RE::PlayerCamera* a_camera);
		// Fields of view (degrees) the game draws the world and the first-person geometry with
		float GetWorldFOV(RE::PlayerCamera* a_camera);
		float GetFirstPersonFOV(RE::PlayerCamera* a_camera);

		inline RE::NiTObjectArray<RE::NiPointer<RE::NiAVObject>>& GetChildren(RE::NiNode* a_node)
		{
#if defined(SKYRIM)
			return a_node->children;
#elif defined(FALLOUT4)
			return a_node->children;
#endif
		}

		inline RE::NiAVObject* GetChildAt(RE::NiNode* a_node, uint16_t a_index)
		{
#if defined(SKYRIM)
			auto& children = a_node->children;
			if (a_index < children.size()) {
				return children[a_index].get();
			}
#elif defined(FALLOUT4)
			auto& children = a_node->children;
			if (a_index < children.size()) {
				return children.data()[a_index].get();
			}
#endif
			return nullptr;
		}

		uint8_t* GetVertexData(RE::BSGraphics::TriShape* rendererData);
		uint16_t* GetIndexData(RE::BSGraphics::TriShape* rendererData);
		void DeallocateTriShapeData(RE::BSGraphics::TriShape* rendererData);

		ID3D12Resource* GetVertexBufferDX12(RE::BSGraphics::TriShape* a_triShape);
		ID3D12Resource* GetIndexBufferDX12(RE::BSGraphics::TriShape* a_triShape);
		ID3D11Buffer* GetD3D11VertexBuffer(RE::BSGraphics::TriShape* a_triShape);
		ID3D11Buffer* GetD3D11IndexBuffer(RE::BSGraphics::TriShape* a_triShape);

		struct SkinData
		{
			bool hasSkin;
			uint32_t numBones;
			const RE::NiTransform** boneWorldTransforms;
			uint32_t frameID;
			// Fallout 4 per-bone scales (xyz, 16-byte stride), null when the skin has none.
			const float* boneScales = nullptr;
		};

		SkinData GetSkinData(RE::BSGeometry* geometry);
		const RE::NiTransform* GetSkinToBoneTransform(RE::BSGeometry* geometry, uint32_t a_boneIndex);

		struct ShaderPropertyRuntimeData
		{
			uint64_t flags = 0;
			float alpha = 1.0f;
			uint32_t materialType = 0;
			RE::BSShaderMaterial* material = nullptr;
			float3 emissiveColor{};
			float emissiveScale = 0.0f;
			float4 projectedUVParams{};
			float4 projectedUVColor{};
		};

		RE::BSGraphics::Texture* GetRendererTexture(RE::NiTexture* a_texture);
		std::pair<uint32_t, uint32_t> GetTextureDimensions(RE::BSGraphics::Texture* a_texture);

		RE::BSMultiBound* GetMultiBound(RE::BSMultiBoundNode* a_node);
		RE::BSMultiBoundAABB* GetMultiBoundAABB(RE::BSMultiBound* a_multiBound);

		float GetNiBoundRadius(const RE::NiBound& a_bound);
		void SetNiBoundRadius(RE::NiBound& a_bound, float a_radius);

		struct TrishapeRuntimeData
		{
			uint32_t vertexCount;
			uint32_t triangleCount;
		};

		float4 GetShaderManagerLoadedRange();

		// Axis-aligned world space ellipsoid that LOD land, objects and water are clipped against while a
		// LODClipVolume reference is attached (Fallout 4 only, e.g. Diamond City)
		struct LODClipVolume
		{
			float3 center{};
			float3 radii{};
			bool active = false;
		};

		LODClipVolume GetShaderManagerLODClipVolume();

		bool IsSkinned(const GeometryRuntimeData& geometryData);
		TrishapeRuntimeData GetTrishapeRuntimeData(RE::BSTriShape* a_triShape);
		RE::BSGraphics::TriShape* GetRendererData(const GeometryRuntimeData& geometryData);
		bool GetAlphaBlending(RE::NiAlphaProperty* a_property);
		
		uint32_t GetDynamicDataSize(RE::BSDynamicTriShape* a_dynamicTriShape);
		void* LockDynamicData(RE::BSDynamicTriShape* a_dynamicTriShape);
		void UnlockDynamicData(RE::BSDynamicTriShape* a_dynamicTriShape);

		void UpdateDynamicData(DynamicMesh* dynamicMesh, RE::BSDynamicTriShape* bsDynamicTriShape);
		void GetAlwaysRenderChildren(RE::NiNode* shadowSceneNode, eastl::vector<RE::NiAVObject*>& outChildren);
		bool IsValidTriShape(RE::BSGeometry* a_geometry, bool allowInstancedTriShape);

		RE::TESObjectREFR* AsReference(RE::TESForm* a_object);
		RE::ExtraDataList* GetExtraDataList(RE::TESObjectREFR* a_refr);

		RE::BSShaderManager::State& GetShaderManagerState();

		bool IsExteriorCell(RE::TESObjectCELL* a_cell);

		RE::EXTERIOR_DATA* GetCellExteriorData(RE::TESObjectCELL* a_cell);

		inline const RE::NiPoint3& GetNiPoint3Zero()
		{
#if defined(SKYRIM)
			return RE::NiPoint3::Zero();
#elif defined(FALLOUT4)
			static const RE::NiPoint3 zero{ 0.0f, 0.0f, 0.0f };
			return zero;
#endif
		}

		ID3D11Texture2D* GetMainDepthStencilTexture();

		float2 GetDynamicResolutionRatios();

		const RE::BSGraphics::ViewData GetCameraEyeViewData();
		CameraRuntimeData GetCameraRuntimeData();

		RE::SceneGraph* GetWorldRootNode();

		inline bool IsNiAVObjectHidden(const RE::NiAVObject* a_object)
		{
#if defined(SKYRIM)
			return a_object->flags.all(RE::NiAVObject::Flag::kHidden);
#elif defined(FALLOUT4)
			return (a_object->GetFlags() & 1) != 0;
#endif
		}

		bool IsMultiBoundNodeAllFail(const RE::BSMultiBoundNode* a_node);

		RE::BSGraphics::State& GetGraphicsState();
		uint32_t GetGraphicsFrameCount();

		CESEAdapter::REX::EnumSet<MenuState> GetMenuState();

		RE::NiSwitchNode* AsSwitchNode(RE::NiNode* node);

		RE::BSPortalGraph* GetPortalGraph(RE::NiNode* node);
		RE::ShadowSceneNode* GetShadowSceneNode(uint32_t index = 0);

		RE::NiIntegersExtraData* GetIntegersExtraData(RE::BSTriShape* a_triShape, const char* a_name);
		RE::NiBinaryExtraData* GetBinaryExtraData(RE::BSTriShape* a_triShape, const char* a_name);

		RE::TESObjectREFR* GetUserData(RE::NiAVObject* object);
		bool IsSpotLight(const RE::TESObjectLIGH* a_light);
		RE::BSMultiBoundNode* AsMultiBoundNode(RE::NiNode* a_node);

		// True when the shape uses vanilla TREE_ANIM and its vertex layout carries the normal (shift direction)
		// and vertex color (alpha = shift weight). Always false outside Skyrim.
		bool IsTreeAnim(RE::BSShaderProperty* a_shaderProperty, const RE::BSGraphics::VertexDesc& a_vertexDesc);

#if defined(SKYRIM)
		// Vanilla TREE_ANIM vertex shader inputs, packed as BSLightingShader does (REL::ID 100585 / SE):
		// TreeParams = (0, windMagnitude, amplitude, frequency), WindTimers.x = timer.
		struct TreeAnimParams
		{
			float windMagnitude;
			float amplitude;  // distance-dampened
			float frequency;
			float timer;      // already scaled by 6
		};

		TreeAnimParams GetTreeAnimParams(RE::BSShaderProperty* a_shaderProperty);

		// Vanilla grass wind inputs, as BSGrassShader::SetupGeometry computes them (REL::ID 99996 / SE), from
		// global game state only: a_strength = WindVector.z, a_timerScale = WindTimer / wavePeriod (a group's
		// wavePeriod comes from GetGrassWavePeriod at creation).
		void GetGrassWindParams(float& a_strength, float& a_timerScale);
		float GetGrassWavePeriod(RE::BSShaderProperty* a_grassShaderProperty);
#elif defined(FALLOUT4)
		// Grass wind inputs, as BSDFPrePassShader::SetupGeometry sets them: angle = WindVector.x, speedMin, speedMax and
		// frequency = WindVectorEx.xyz, timerScale = WindVector.w / wavePeriod.
		struct GrassWindParams
		{
			float speedMin;
			float speedMax;
			float frequency;
			float angle;
			float timerScale;
		};

		GrassWindParams GetGrassWindParams();
		float GetGrassWavePeriod(RE::BSShaderProperty* a_grassShaderProperty);
#endif
	}
}
