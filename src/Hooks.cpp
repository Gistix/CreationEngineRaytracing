#include "Hooks.h"
#include "Renderer.h"
#include "Util.h"

namespace Hooks
{
	struct ID3D11Device_CreateBuffer
	{
		static HRESULT thunk(ID3D11Device* a_device, const D3D11_BUFFER_DESC* pDesc, const D3D11_SUBRESOURCE_DATA* pInitialData, ID3D11Buffer** ppBuffer)
		{
			if (!pDesc)
				return func(a_device, pDesc, pInitialData, ppBuffer);

			if (pDesc->ByteWidth == 0)
				return func(a_device, pDesc, pInitialData, ppBuffer);

			D3D11_BUFFER_DESC desc = *pDesc;

			bool shareBuffer = (desc.Usage == D3D11_USAGE_DEFAULT && desc.CPUAccessFlags == 0);

			shareBuffer &= (desc.BindFlags & D3D11_BIND_VERTEX_BUFFER) || (desc.BindFlags & D3D11_BIND_INDEX_BUFFER);

#if defined(SKYRIM)
			// Byte address buffers must be aligned to 4 bytes
			if (shareBuffer && (desc.BindFlags & D3D11_BIND_INDEX_BUFFER))
				desc.ByteWidth = (desc.ByteWidth + 3u) & ~3u;
#endif

			if (shareBuffer)
				desc.MiscFlags |= D3D11_RESOURCE_MISC_SHARED;

			auto hr = func(a_device, &desc, pInitialData, ppBuffer);

			if (FAILED(hr)) {
				logger::error("ID3D11Device::CreateBuffer - Failed with HR: 0x{:08X}", static_cast<UINT>(hr));
				hr = func(a_device, pDesc, pInitialData, ppBuffer);
			}

			return hr;
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct ID3D11Device_CreateTexture2D
	{
		static HRESULT thunk(ID3D11Device* a_device, const D3D11_TEXTURE2D_DESC* pDesc, const D3D11_SUBRESOURCE_DATA* pInitialData, ID3D11Texture2D** ppTexture2D)
		{
			if (!pDesc)
				return func(a_device, pDesc, pInitialData, ppTexture2D);

			D3D11_TEXTURE2D_DESC desc = *pDesc;

			if (desc.Usage == D3D11_USAGE_DEFAULT && desc.CPUAccessFlags == 0)
				desc.MiscFlags |= D3D11_RESOURCE_MISC_SHARED;

			auto hr = func(a_device, &desc, pInitialData, ppTexture2D);

			if (FAILED(hr)) {
				logger::error("ID3D11Device::CreateTexture2D - Failed with HR: 0x{:08X}", static_cast<UINT>(hr));
				hr = func(a_device, pDesc, pInitialData, ppTexture2D);
			}

			return hr;
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};

#if defined(SKYRIM)
	struct BGSTerrainBlock_Load
	{
		static RE::BGSTerrainBlock* thunk(RE::BGSTerrainBlock* a_block, RE::BGSTerrainManager* a_terrainManager, /* RE::BSStream */ void* a_stream, int32_t a4, int32_t a5)
		{
			auto result = func(a_block, a_terrainManager, a_stream, a4, a5);

			if (result && result->node && result->land) {
				auto lodLevel = static_cast<std::int32_t>(result->node->GetLODLevel());
				auto key = RE::BSFixedString(Constants::ExtraData::LandLOD);
				auto extra = RE::NiIntegersExtraData::Create(key, { lodLevel });
				result->land->AddExtraData(extra);
			}

			return result;
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};
#elif defined(FALLOUT4)
	struct BGSTerrainChunk_Ctor
	{
		static RE::BGSTerrainChunk* thunk(RE::BGSTerrainChunk* a_chunk, RE::BGSTerrainNode* a_node, /* RE::BSStream */ void* a_stream, int32_t a4, int32_t a5)
		{
			auto result = func(a_chunk, a_node, a_stream, a4, a5);

			if (result && result->node && result->land) {
				const std::int32_t lodLevel = static_cast<std::int32_t>(result->node->GetLODLevel());
				auto key = RE::BSFixedString(Constants::ExtraData::LandLOD);
				const std::int32_t levels[1] = { lodLevel };
				auto* extra = new RE::NiIntegersExtraData(key, levels);
				result->land->AddExtraData(extra);
			}

			return result;
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};
#endif

#if defined(SKYRIM)
	template <typename = decltype([] {}) >
	struct MemoryManager_AllocateTriShape
	{
		static RE::BSGraphics::TriShapeDX12* thunk(RE::MemoryManager* a_memoryManager, [[ maybe_unused ]] size_t size, int32_t a_alignment, bool a_alignmentRequired)
		{
			if (Renderer::GetSingleton()->IsVulkan())
				return func(a_memoryManager, size, a_alignment, a_alignmentRequired);

			// Also before the renderer is initialized, TriShape_Dtor reads these from every shape once it is
			auto* triShape = func(a_memoryManager, sizeof(RE::BSGraphics::TriShapeDX12), a_alignment, a_alignmentRequired);

			if (triShape) {
				triShape->vertexBufferDX12 = nullptr;
				triShape->indexBufferDX12 = nullptr;
				triShape->ownsDX12Buffers = true;
			}

			return triShape;
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSGraphics_CreateTriShape
	{
		static RE::BSGraphics::TriShapeDX12* thunk(
			RE::BSGraphics::Renderer* a_renderer,
			RE::BSStream* a_bsStream,
			RE::BSGraphics::VertexDesc a_vertexDesc,
			uint16_t a_vertexCount, 
			uint32_t a_indexCount)
		{
			auto triShape = func(a_renderer, a_bsStream, a_vertexDesc, a_vertexCount, a_indexCount);

			const auto& renderer = Renderer::GetSingleton();
			if (renderer->IsVulkan() || !renderer->IsInitialized())
				return triShape;

			// Share vertex buffer
			Util::CreateSharedBuffer(triShape->vertexBuffer, &triShape->vertexBufferDX12);
	
			// Share index buffer
			Util::CreateSharedBuffer(triShape->indexBuffer, &triShape->indexBufferDX12);

			return triShape;
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSGraphics_CreateTriShapeParticles
	{
		static RE::BSGraphics::TriShapeDX12* thunk(
			RE::BSGraphics::Renderer* a_renderer,
			uint8_t* vertexData, 
			uint32_t vertexDataSize,
			RE::BSGraphics::VertexDesc vertexDesc,
			uint16_t* indexData, 
			uint32_t numIndices)
		{
			auto triShape = func(a_renderer, vertexData, vertexDataSize, vertexDesc, indexData, numIndices);

			const auto& renderer = Renderer::GetSingleton();
			if (renderer->IsVulkan() || !renderer->IsInitialized())
				return triShape;

			// Share vertex buffer
			Util::CreateSharedBuffer(triShape->vertexBuffer, &triShape->vertexBufferDX12);

			// Share index buffer
			Util::CreateSharedBuffer(triShape->indexBuffer, &triShape->indexBufferDX12);

			return triShape;
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSGraphics_CreateTriShapeVertex
	{
		struct IndexRenderData
		{
			ID3D11Buffer* indexBuffer;
			int32_t refCount;
		};

		static RE::BSGraphics::TriShapeDX12* thunk(
			RE::BSGraphics::Renderer* a_renderer,
			uint8_t* a_vertexData,
			uint32_t a_vertexDataSize,
			RE::BSGraphics::VertexDesc a_vertexDesc,
			IndexRenderData* a_indexRenderData)
		{
			auto triShape = func(a_renderer, a_vertexData, a_vertexDataSize, a_vertexDesc, a_indexRenderData);

			const auto& renderer = Renderer::GetSingleton();
			if (renderer->IsVulkan() || !renderer->IsInitialized())
				return triShape;

			// Share vertex buffer
			Util::CreateSharedBuffer(triShape->vertexBuffer, &triShape->vertexBufferDX12);

			// The original code does 'triShape->indexBuffer = a_indexRenderData->indexBuffer' and calls 'AddRef'
			// We have no way of copying the original indexBufferDX12 here, so we just share it again
			Util::CreateSharedBuffer(triShape->indexBuffer, &triShape->indexBufferDX12);

			return triShape;
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSGraphics_CreateTriShapeIndex
	{
		struct VertexRenderData
		{
			ID3D11Buffer* vertexBuffer;				// 00
			ID3D11Buffer* indexBuffer;				// 08
			RE::BSGraphics::VertexDesc vertexDesc;  // 10
		};

		static RE::BSGraphics::TriShapeDX12* thunk(
			RE::BSGraphics::Renderer* a_renderer,
			VertexRenderData* a_vertexRenderData,
			RE::BSGraphics::VertexDesc vertexDesc,
			uint16_t* a_indexData,
			uint32_t a_numIndices)
		{
			auto triShape = func(a_renderer, a_vertexRenderData, vertexDesc, a_indexData, a_numIndices);

			const auto& renderer = Renderer::GetSingleton();
			if (renderer->IsVulkan() || !renderer->IsInitialized())
				return triShape;

			// Share vertex buffer
			// The original function utilizes 'BSGraphics::CopyTriShapeVertices' to copy from 'VertexRenderData' into 'RE::BSGraphics::TriShape'
			// TODO: Find all sites where 'VertexRenderData' is created and extend it with DX12 buffers as well
			Util::CreateSharedBuffer(triShape->vertexBuffer, &triShape->vertexBufferDX12);

			// Share index buffer
			Util::CreateSharedBuffer(triShape->indexBuffer, &triShape->indexBufferDX12);

			return triShape;
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};

	// Releases dst vertexBuffer, copies src vertexBuffer pointer and calls 'AddRef'
	// Frees dst rawVertexData, then allocates memory for src rawVertexData
	struct BSGraphics_CopyTriShapeVertices
	{
		static int32_t thunk(
			RE::BSGraphics::Renderer* a_renderer,
			BSGraphics_CreateTriShapeIndex::VertexRenderData* a_dstTriShape,
			BSGraphics_CreateTriShapeIndex::VertexRenderData* a_srcTriShape)
		{
			return func(a_renderer, a_dstTriShape, a_srcTriShape);
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};

	// Re-shares the D3D11 vertex buffer of a TriShapeDX12 to D3D12 after the engine replaced it.
	void ReShareVertexBuffer(RE::BSGraphics::TriShape* triShape)
	{
		if (!triShape)
			return;

		auto triShapeDX12 = reinterpret_cast<RE::BSGraphics::TriShapeDX12*>(triShape);

		if (triShapeDX12->vertexBufferDX12) {
			triShapeDX12->vertexBufferDX12->Release();
			triShapeDX12->vertexBufferDX12 = nullptr;
		}

		Util::CreateSharedBuffer(triShapeDX12->vertexBuffer, &triShapeDX12->vertexBufferDX12);
	}

	// Blends vertex data between two non-skinned BSTriShapes (body morphs).
	// Calls CopyTriShapeVertices internally, which replaces src's vertexBuffer.
	// We must re-share the new D3D11 vertex buffer to D3D12 after the blend.
	struct BSTriShape_ApplyBodyMorph
	{
		static bool thunk(RE::BSTriShape* src, RE::BSTriShape* tgt, double weight)
		{
			auto result = func(src, tgt, weight);

			const auto& renderer = Renderer::GetSingleton();
			if (renderer->IsVulkan() || !renderer->IsInitialized())
				return result;

			if (src) {
				auto geomData = Util::Adapter::GetGeometryRuntimeData(src);
				if (geomData.rendererData)
					ReShareVertexBuffer(geomData.rendererData);
			}

			return result;
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};

	// Blends vertex data between two skinned BSTriShapes (body morphs) by replacing the
	// vertex buffer of every skin partition with the same new D3D11 buffer.
	// We must re-share the new D3D11 vertex buffer to D3D12 after the blend, so meshes
	// created afterwards wrap the morphed data.
	struct BSTriShape_ApplyBodyMorphSkinned
	{
		// a_partitionMask (r9d): bitmask of skin partitions to blend; the engine always passes 0xFFFFFFFF.
		static bool thunk(RE::BSTriShape* src, RE::BSTriShape* tgt, float weight, uint32_t partitionMask)
		{
			auto result = func(src, tgt, weight, partitionMask);

			const auto& renderer = Renderer::GetSingleton();
			if (renderer->IsVulkan() || !renderer->IsInitialized())
				return result;

			if (src) {
				auto geomData = Util::Adapter::GetGeometryRuntimeData(src);
				if (auto* skinInstance = geomData.skinInstance) {
					const auto& skinPartition = skinInstance->skinPartition;
					if (skinPartition && skinPartition->numPartitions > 0) {
						// The renderer wraps only the first partition's buffer; all partitions
						// share the same new D3D11 buffer after the blend.
						ReShareVertexBuffer(skinPartition->partitions[0].buffData);
					}
				}
			}

			return result;
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::derived_from<RE::BSTriShape> T>
	struct BSTriShape_Dtor
	{
		static void thunk(T* a_bsTriShape, uint8_t a_release)
		{
			Scene::GetSingleton()->GetSceneGraph()->OnDestroy(a_bsTriShape);

			func(a_bsTriShape, a_release);
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};

	// Copies new float3* dynamic data to the dynamic trishape's float4* dynamic data
	struct BSDynamicTriShape_UpdateDynamicData
	{
		static void thunk(RE::BSDynamicTriShape* a_bsDynamicTriShape, float3* a_dynamicData, bool a_recalculateBounds)
		{
			func(a_bsDynamicTriShape, a_dynamicData, a_recalculateBounds);

			// Dynamic data is ready as float4* after the original function ran
			Scene::GetSingleton()->GetSceneGraph()->UpdateDynamicData(a_bsDynamicTriShape);
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct TriShape_Dtor
	{
		static void thunk([[ maybe_unused ]] void* a1, RE::BSGraphics::TriShape* a_triShape)
		{
			const auto& renderer = Renderer::GetSingleton();
			if (renderer->IsVulkan() || !renderer->IsInitialized()) {
				func(a1, a_triShape);
				return;
			}

			if (a_triShape && _InterlockedExchangeAdd(&a_triShape->refCount, 0xFFFFFFFF) == 1)
			{
				auto indexBuffer = reinterpret_cast<ID3D11Buffer*>(a_triShape->indexBuffer);
				if (indexBuffer)
					indexBuffer->Release();

				auto vertexBuffer = reinterpret_cast<ID3D11Buffer*>(a_triShape->vertexBuffer);
				if (vertexBuffer)
					vertexBuffer->Release();

				Util::Adapter::DeallocateTriShapeData(a_triShape);

				if (static_cast<RE::BSGraphics::TriShapeDX12*>(a_triShape)->ownsDX12Buffers) {
					auto* triShapeDX12 = static_cast<RE::BSGraphics::TriShapeDX12*>(a_triShape);

					if (triShapeDX12->indexBufferDX12)
						triShapeDX12->indexBufferDX12->Release();

					if (triShapeDX12->vertexBufferDX12)
						triShapeDX12->vertexBufferDX12->Release();
				}

				auto* mm = RE::MemoryManager::GetSingleton();
				mm->Deallocate(a_triShape, false);
			}
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSTextureSet_SetTexture
	{
		static void thunk(RE::BSTextureSet* a_bsTextureSet, RE::BSTextureSet::Texture a_texture, RE::NiSourceTexturePtr& a_srcTexture)
		{
			func(a_bsTextureSet, a_texture, a_srcTexture);
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};

	void NiSourceTexture_Destructor::thunk(RE::NiSourceTexture* oThis)
	{
		if (!Renderer::GetSingleton()->IsInitialized()) {
			func(oThis);
			return;
		}

		if (oThis && oThis->rendererTexture) {
			auto scene = Scene::GetSingleton();
			auto sceneGraph = scene->GetSceneGraph();
			sceneGraph->ReleaseTexture(oThis->rendererTexture);
		}

		func(oThis);
	}



	template <std::derived_from<RE::NiCullingProcess> T>
	struct NiCullingProcess_AppendVirtual
	{
		static void thunk(T* cullingProcess, RE::BSGeometry* geometry, uint32_t a_arg2)
		{
			if (geometry) {
				if (Scene::GetSingleton()->ApplyPathTracingCull() && Util::Culling::ShouldCull(geometry))
					return;
			}

			func(cullingProcess, geometry, a_arg2);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	void BSBatchRenderer_RenderPassImmediately::thunk(RE::BSRenderPass* pass, uint32_t technique, bool alphaTest, uint32_t renderFlags)
	{
		if (!pass->shader) {
			func(pass, technique, alphaTest, renderFlags);
			return;
		}

		const auto shaderType = pass->shader->shaderType.get();
		auto* scene = Scene::GetSingleton();

		const bool pathTracingActive = scene->IsPathTracingActive();

		// Water rendering toggle during path tracing
		if (pathTracingActive && shaderType == RE::BSShader::Type::Water)
			return;

		auto* shaderProperty = pass->shaderProperty;
		if (!shaderProperty || !shaderProperty->material) {
			func(pass, technique, alphaTest, renderFlags);
			return;
		}

		if (pathTracingActive) {
			// Cull non-effect refractive geometry during path tracing
			if (shaderType != RE::BSShader::Type::Effect && shaderProperty->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kRefraction))
				return;

			auto feature = shaderProperty->material->GetFeature();

			// Cull eyes since they are transparent and draw after PT is composited
			switch (feature) {
			case RE::BSShaderMaterial::Feature::kEnvironmentMap: // Some mods use this flag for eyes,
			case RE::BSShaderMaterial::Feature::kEye:
				return;
			}
		}

		// Path tracing occlusion-based culling
		if (scene->ApplyPathTracingCull() && pass->shader && pass->geometry)
		{
			switch (shaderType) {
			case RE::BSShader::Type::Sky:
			case RE::BSShader::Type::Water:
			case RE::BSShader::Type::Effect:
			case RE::BSShader::Type::Particle:
				break;
			default:
				// Utility, Lighting, DistantTree, BloodSplatter, etc.
				return;
			}
		}

		func(pass, technique, alphaTest, renderFlags);
	}

	void* DrawWorld_BuildSceneLists::thunk()
	{
		if (Scene::GetSingleton()->ApplyFullPathTracingCull())
			return nullptr;

		return func();
	}

	struct BGSTerrainBlock_Dtor
	{
		static void thunk(RE::BGSTerrainBlock* a_block)
		{
			func(a_block);
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BGSObjectBlock_Load
	{
		static RE::BGSObjectBlock* thunk(RE::BGSObjectBlock* a_block, RE::BGSTerrainNode* a_terrainNode, RE::BSStream* a_stream)
		{
			auto result = func(a_block, a_terrainNode, a_stream);
			return result;
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BGSObjectBlock_Dtor
	{
		static void thunk(RE::BGSObjectBlock* a_block)
		{
			return func(a_block);
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSMultiStreamInstanceTriShape_AddGroup
	{
		static int64_t thunk(RE::BSMultiStreamInstanceTriShape* a_geometry, uint32_t a_instanceCount, const uint16_t* a_instanceData, int a_strideBytes, float a_boundsPadding)
		{
			Scene::GetSingleton()->GetSceneGraph()->UpdateInstancedData(
				a_geometry, a_instanceCount, a_instanceData, 2u * static_cast<uint32_t>(a_strideBytes));

			return func(a_geometry, a_instanceCount, a_instanceData, a_strideBytes, a_boundsPadding);
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSMultiStreamInstanceTriShape_RemoveGroup
	{
		static int64_t thunk(RE::BSMultiStreamInstanceTriShape* a_geometry, uint32_t a_index)
		{
			if (a_geometry) {
				auto& runtimeData = a_geometry->GetMultiStreamTrishapeRuntimeData();
				if (a_index < runtimeData.instanceGroups.size()) {
					Scene::GetSingleton()->GetSceneGraph()->RemoveGrassGroup(a_geometry, runtimeData.instanceGroups[a_index]);
				}
				Scene::GetSingleton()->GetSceneGraph()->ClearInstancedData(a_geometry);
			}

			return func(a_geometry, a_index);
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};

	// SE sub_140D470B0 (REL 74603), AE sub_140E1E6C0 (REL 76335).
	// Drains the global BSTArray<BSMultiStreamInstanceTriShape::GroupAttachTask> queue (SE 524607, AE 411247)
	// on the main thread inside GrassManager::AttachGrass.
	struct BSMultiStreamInstanceTriShape_AttachQueuedGroups
	{
		static int64_t thunk()
		{
			static REL::Relocation<RE::BSTArray<RE::BSMultiStreamInstanceTriShape::GroupAttachTask>*> s_groupAttachTasks{ REL::RelocationID(524607, 411247) };

			auto* sceneGraph = Scene::GetSingleton()->GetSceneGraph();
			if (auto* tasks = s_groupAttachTasks.get()) {
				for (const auto& task : *tasks) {
					if (task.trishape && task.instanceGroup) {
						sceneGraph->AddGrassGroup(task.trishape, task.instanceGroup);
					}
				}
			}

			return func();
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};

#elif defined(FALLOUT4)
	struct BSD3DResourceCreator_PoolBucket_Dtor
	{
		static void thunk(void* a_bucket)
		{
			if (a_bucket) {
				auto buffer = *reinterpret_cast<REX::W32::ID3D11Buffer**>(reinterpret_cast<uintptr_t>(a_bucket) + 288);
				if (buffer) {
					Scene::GetSingleton()->TryReleaseBuffer(buffer);
				}
			}

			func(a_bucket);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSD3DResourceCreator_CreateBufferRequested
	{
		enum class BufferType : uint32_t
		{
			Vertex = 0,
			Index = 1,
			Constant = 2,
			Byte = 3,
			Structured = 4
		};

		struct Request
		{
			RE::BSGraphics::Buffer* buffer;
			BufferType type;
			uint32_t size;
			bool isDynamic;
		};

		static void thunk(void* a_this, Request* a_request)
		{
			func(a_this, a_request);

			if (!a_request) {
				logger::info("BSD3DResourceCreator::CreateBufferRequested - Request is nullptr");
				return;
			}

			if (a_request->type != BufferType::Vertex && a_request->type != BufferType::Index)
				return;

			if (!a_request->buffer) {
				logger::info("BSD3DResourceCreator::CreateBufferRequested - Buffer is nullptr");
				return;
			}

			// isDynamic requests are shared too: the flag is the thread's BSGraphics::EnableBypassHeap state, so the buffer
			// skips the pool and gets its own D3D11 buffer (still USAGE_DEFAULT, so shareable). Dismemberment cut geometry
			// (BSDismember::DismemberCSData) is created this way.
			Scene::GetSingleton()->TryShareBuffer(a_request->buffer->buffer);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// Pooled buffers (heapAllocated) are dropped from the shared map when their bucket dies (PoolBucket_Dtor);
	// bypass-heap buffers own their D3D11 buffer and release it here, so a reused address can't map to a stale resource.
	struct BSD3DResourceCreator_ReleaseBufferRequested
	{
		static void thunk(void* a_this, RE::BSGraphics::Buffer* a_buffer)
		{
			if (a_buffer && !a_buffer->heapAllocated && a_buffer->buffer)
				Scene::GetSingleton()->TryReleaseBuffer(a_buffer->buffer);

			func(a_this, a_buffer);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// Drops meshes of destroyed shapes so a reused address doesn't match a stale mesh. I keeps one func per vtable.
	template <std::size_t I>
	struct BSTriShape_Dtor
	{
		static RE::BSTriShape* thunk(RE::BSTriShape* a_bsTriShape, uint8_t a_release)
		{
			Scene::GetSingleton()->GetSceneGraph()->OnDestroy(a_bsTriShape);

			return func(a_bsTriShape, a_release);
		}
		static inline REL::Relocation<decltype(thunk)> func;

		static void Install(auto a_vtable)
		{
			REL::Relocation<std::uintptr_t> vtbl{ a_vtable };
			func = vtbl.write_vfunc(0x0, thunk);
		}
	};

	// Releases destroyed textures from TextureManager so a reused D3D11 address doesn't match a stale descriptor.
	struct NiTexture_Dtor
	{
		static RE::NiTexture* thunk(RE::NiTexture* a_texture, uint8_t a_release)
		{
			if (a_texture && a_texture->rendererTexture && Renderer::GetSingleton()->IsInitialized())
				Scene::GetSingleton()->GetSceneGraph()->ReleaseTexture(a_texture->rendererTexture);

			return func(a_texture, a_release);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

#if defined(FALLOUT4)
	// Copy dynamic vertex data right after the game writes it, as on Skyrim. FaceGen writes through
	// UpdateDynamicPositions(EyeData); cloth and new shapes between LockDynamicData and UnlockDynamicData.
	inline void OnDynamicDataWritten(RE::BSDynamicTriShape* a_shape)
	{
		if (auto* sceneGraph = Scene::GetSingleton()->GetSceneGraph(); sceneGraph && a_shape)
			sceneGraph->UpdateDynamicData(a_shape);
	}

	// Write-locked shapes on this thread, copied at the outermost unlock
	inline thread_local RE::BSDynamicTriShape* t_DynamicWriteLocks[4]{};
	inline thread_local uint32_t t_DynamicWriteLockCount = 0;

	struct BSDynamicTriShape_UpdateDynamicPositions
	{
		static void thunk(RE::BSDynamicTriShape* a_shape, RE::NiPoint3* a_positions, bool a_updateBound)
		{
			func(a_shape, a_positions, a_updateBound);
			OnDynamicDataWritten(a_shape);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSDynamicTriShape_UpdateDynamicPositionsEyeData
	{
		static void thunk(RE::BSDynamicTriShape* a_shape, RE::NiPoint3* a_positions, float* a_eyeData, bool a_updateBound)
		{
			func(a_shape, a_positions, a_eyeData, a_updateBound);
			OnDynamicDataWritten(a_shape);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// All write-lock callers unlock through UnlockDynamicData
	struct BSDynamicTriShape_LockDynamicData
	{
		static void* thunk(RE::BSDynamicTriShape* a_shape)
		{
			void* data = func(a_shape);
			if (t_DynamicWriteLockCount < std::size(t_DynamicWriteLocks))
				t_DynamicWriteLocks[t_DynamicWriteLockCount++] = a_shape;
			return data;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// Copies before the outermost unlock; read unlocks return on the empty stack
	struct BSDynamicTriShape_UnlockDynamicData
	{
		static void thunk(RE::BSDynamicTriShape* a_shape)
		{
			if (t_DynamicWriteLockCount > 0 && t_DynamicWriteLocks[t_DynamicWriteLockCount - 1] == a_shape) {
				// BSSpinLock::_lockCount (private), after the owner thread id
				const auto lockCount = *reinterpret_cast<const volatile uint32_t*>(reinterpret_cast<const std::byte*>(&a_shape->dataLock) + 4);
				if (lockCount == 1) {
					t_DynamicWriteLockCount--;
					OnDynamicDataWritten(a_shape);
				}
			}

			func(a_shape);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// The game loaded new textures into a material
	inline void OnMaterialTexturesLoaded(RE::BSShaderMaterial* a_material)
	{
		if (auto* sceneGraph = Scene::GetSingleton()->GetSceneGraph(); sceneGraph && a_material)
			sceneGraph->OnMaterialTexturesLoaded(a_material);
	}

	// All lighting material texture set loads
	struct BSLightingShaderMaterialBase_LoadTextureSet
	{
		static void thunk(RE::BSLightingShaderMaterialBase* a_material, const char* a_name, RE::BSTextureSet* a_textureSet, bool a_arg)
		{
			func(a_material, a_name, a_textureSet, a_arg);
			OnMaterialTexturesLoaded(a_material);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSEffectShaderMaterial_LoadTextures
	{
		static void thunk(RE::BSEffectShaderMaterial* a_material, bool a_arg)
		{
			func(a_material, a_arg);
			OnMaterialTexturesLoaded(a_material);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// Sets landscape slots directly, not through LoadTextureSet
	struct BSLightingShaderProperty_SetLandscapeTextureSet
	{
		static void thunk(RE::BSLightingShaderProperty* a_property, std::uint32_t a_index, RE::BSTextureSet* a_textureSet, void* a_shaderData)
		{
			func(a_property, a_index, a_textureSet, a_shaderData);
			OnMaterialTexturesLoaded(a_property->material);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// Runs right before the game releases a D3D11 texture: a destroyed texture, or the old one after a texture
	// streaming swap (BSD3DResourceCreator::ProcessDeferredTextureCopies keeps the BSGraphics::Texture and
	// NiTexture, so NiTexture_Dtor never sees it). The release is fenced, so frames in flight keep sampling the
	// old texture. Materials that read it are marked dirty.
	struct BSGraphics_RemoveTextureMemory
	{
		static uint64_t thunk(ID3D11Texture2D* a_texture)
		{
			if (a_texture && Renderer::GetSingleton()->IsInitialized())
				Scene::GetSingleton()->GetSceneGraph()->ReleaseTexture(a_texture);

			return func(a_texture);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
#endif

	// Sets up the pass technique, then renders it. Returning false also skips the
	// passes chained to it, which share the same shader and technique.
	struct BSBatchRenderer_RenderPassImmediately
	{
		static bool thunk(RE::BSRenderPass* pass, uint32_t technique, bool alphaTest)
		{
			if (Util::Culling::ShouldCullTechnique(pass))
				return false;

			return func(pass, technique, alphaTest);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// Per pass draws (_Standard, _Skinned, _Custom), reached from both RenderPassImmediately and
	// RenderPassImmediatelySameTechnique (the latter is also called directly by the command buffer batch paths).
	// ID keeps a separate func per hooked function, since _Standard and _Skinned share a signature.
	template <std::size_t I, class... Args>
	struct BSBatchRenderer_RenderPassImmediately_Draw
	{
		static void thunk(RE::BSRenderPass* pass, Args... args)
		{
			if (Util::Culling::ShouldCullPass(pass))
				return;

			func(pass, args...);
		}
		static inline REL::Relocation<decltype(thunk)> func;

		static void Install(REL::VariantID a_id) { stl::detour_thunk<BSBatchRenderer_RenderPassImmediately_Draw>(a_id); }
	};

	// Fallout 4 culling jobs register geometry straight into the shader accumulator, NiCullingProcess::AppendVirtual
	// isn't used for the main scene. Batches are also replayed from cached command buffers, so culling has to happen
	// before passes are created rather than at draw time.
	struct BSShaderAccumulator_RegisterObject
	{
		static bool thunk(RE::BSShaderAccumulator* accumulator, RE::BSGeometry* geometry)
		{
			if (Util::Culling::ShouldCullRegistration(accumulator, geometry))
				return true;

			return func(accumulator, geometry);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// Precomputed visibility walks, see Util::Culling::Previs
	namespace Previs
	{
		using Util::Culling::Previs::CullMode;
		using Util::Culling::Previs::Walk;
		using FadeGeometryContext = RE::BSPrecomputedVisibility::FadeGeometryContext;

		// BSPrecomputedVisibility::MultiCellVisibilityData::DoQuery. Only SunAccumulate reads the sun's shadow casters,
		// so they aren't searched for when it is skipped.
		struct DoQuery
		{
			using ObjectIDs = RE::BSTArray<std::uint32_t>;

			static bool thunk(void* data, RE::NiCamera* camera, ObjectIDs& ids, void* objects,
				bool sunShadows, const RE::NiPoint3& sunDirection, float sunShadowDistance, ObjectIDs& sunShadowIDs, void* sunShadowObjects,
				bool rainOcclusion, const RE::NiPoint3& rainDirection, float rainDistance, ObjectIDs& rainIDs, void* rainObjects)
			{
				return func(data, camera, ids, objects,
					sunShadows && !Util::Culling::ShouldSkipSunShadowCasters(), sunDirection, sunShadowDistance, sunShadowIDs, sunShadowObjects,
					rainOcclusion, rainDirection, rainDistance, rainIDs, rainObjects);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// Recursive object walk
		template <Walk W>
		struct WalkObject
		{
			static std::uint8_t thunk(const RE::NiCamera* camera, RE::NiAVObject* object, void* occlusion, std::uint8_t onVisible, RE::BSPrecomputedVisibility::VisibleObjects* visible, RE::BSPrecomputedVisibility::VisibleBounds* bounds)
			{
				if (const auto isVisible = Util::Culling::Previs::TestCulledObject(W, object, occlusion, bounds))
					return *isVisible;

				return func(camera, object, occlusion, onVisible, visible, bounds);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// NG/AE: loops over the entries
		template <Walk W>
		struct FadeGeometry
		{
			static void thunk(RE::BSFadeNode* node, FadeGeometryContext* context)
			{
				const auto mode = Util::Culling::Previs::GetCullMode(W, *context->bounds != nullptr);
				if (mode == CullMode::kNone) {
					func(node, context);
					return;
				}

				for (auto& entry : node->geomArray)
					Util::Culling::Previs::TestFadeGeometry(W, mode, context, entry);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// OG: called per entry
		template <Walk W>
		struct FadeGeometryEntry
		{
			static bool thunk(FadeGeometryContext* context, const RE::BSFadeNode::FlattenedGeometryData* entry)
			{
				const auto mode = Util::Culling::Previs::GetCullMode(W, *context->bounds != nullptr);
				if (mode == CullMode::kNone)
					return func(context, entry);

				Util::Culling::Previs::TestFadeGeometry(W, mode, context, *entry);
				return true;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};
	}

	// Skips whole shadow caster walks: culling registrations still pays for the walk, see ShouldSkipShadowCasters
	namespace ShadowCasters
	{
		// The sun's caster walk for all cascades (BSShadowDirectionalLight::Accumulate is empty)
		struct SunAccumulate
		{
			static void thunk(RE::BSShadowLight* a_light, void* a_cullingGroup)
			{
				if (!Util::Culling::ShouldSkipShadowCasters(a_light))
					return func(a_light, a_cullingGroup);

				// BSGeometryListCullingProcess::ClearCollectedGeometry (AE only ID), which the walk starts with
				auto* cullingProcess = *reinterpret_cast<std::uint8_t**>(reinterpret_cast<std::uint8_t*>(a_light) + 0x2C8);
				if (!cullingProcess)
					return;

				for (std::uint32_t i = 0; i < 5; i++) {
					auto* array = cullingProcess + 0x1A0 + i * 0x18;
					if (*reinterpret_cast<void**>(array))
						*reinterpret_cast<std::uint32_t*>(array + 0x10) = 0;
				}
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// BSShadowDirectionalLight::UpdateCameras (vtable slot 14): fits the cascades to the main camera, once per frame
		// (it also advances the cascade blend by the frame time). With bCullingBatch off the game calls it in
		// DeferredLightsImpl right before Render, after the raster built its shadow views from the cascade cameras.
		struct SunUpdateCameras
		{
			static bool thunk(RE::BSShadowLight* a_light, void* a_camera)
			{
				// Only the world sun is fitted early
				auto* shadowSceneNode = Util::Adapter::GetShadowSceneNode(0);
				if (!shadowSceneNode || a_light != static_cast<RE::BSShadowLight*>(shadowSceneNode->directionalShadowLight))
					return func(a_light, a_camera);

				lastCamera = a_camera;

				if (std::exchange(skipNext, false))
					return lastResult;

				lastResult = func(a_light, a_camera);
				return lastResult;
			}
			static inline REL::Relocation<decltype(thunk)> func;

			static inline void* lastCamera = nullptr;
			static inline bool lastResult = false;
			static inline bool skipNext = false;
		};

		// World lights fitted early this frame, the game's own call takes the result
		struct LocalFits
		{
			struct Fit
			{
				RE::BSShadowLight* light;
				bool visible;
			};

			static inline void* lastCamera = nullptr;
			static inline eastl::vector<Fit> fits;
		};

		// UpdateCamerasI (vtable slot 14) of the spot and omni lights: places the shadow camera, sizes the map by the
		// distance to the main camera and tests the light's visibility. DeferredLightsImpl calls it right before rendering
		// the light, after the raster drew the map.
		template <class Light>
		struct LocalUpdateCameras : LocalFits
		{
			static bool thunk(RE::BSShadowLight* a_light, void* a_camera)
			{
				for (auto& fit : fits) {
					if (fit.light == a_light) {
						fit.light = nullptr;
						return fit.visible;
					}
				}

				// Other scenes have cameras of their own
				if (auto* shadowSceneNode = Util::Adapter::GetShadowSceneNode(0)) {
					for (auto& light : shadowSceneNode->shadowLights) {
						if (light.get() == a_light) {
							lastCamera = a_camera;
							break;
						}
					}
				}

				return func(a_light, a_camera);
			}
			static inline REL::Relocation<decltype(thunk)> func;

			static void Install()
			{
				REL::Relocation<std::uintptr_t> vtbl{ Light::VTABLE[0] };
				func = vtbl.write_vfunc(RE::BSShadowLight::UPDATE_CAMERAS_I_SLOT, thunk);
			}

			static void Fit(RE::BSShadowLight* a_light)
			{
				if (func.address())
					fits.push_back({ a_light, func(a_light, lastCamera) });
			}
		};

		// BSShadowDirectionalLight::Render. The raster already put the world sun's cascades into these shadow maps: the
		// game still runs its render (it builds the matrices the lighting reads) but must not clear them.
		struct SunRender
		{
			static void thunk(RE::BSShadowDirectionalLight* a_light, std::uint32_t a_mask)
			{
				auto* scene = Scene::GetSingleton();
				auto* shadowSceneNode = Util::Adapter::GetShadowSceneNode(0);
				if (shadowSceneNode && a_light == shadowSceneNode->directionalShadowLight)
					keepSlices = scene->TakeRasterSunShadowSlices() & a_mask;  // cascade i is slice i

				func(a_light, a_mask);

				if (std::exchange(keepSlices, 0u))
					scene->OnRasterSunShadowsCleared();
			}
			static inline REL::Relocation<decltype(thunk)> func;

			// Array slices still to come, the render must not clear them
			static inline uint32_t keepSlices = 0;
		};

		// The spot and omni lights' Render: without a sun, the raster puts the first one's maps there the same way
		template <class Light>
		struct LocalRender
		{
			static void thunk(RE::BSShadowLight* a_light, std::uint32_t a_mask)
			{
				auto* scene = Scene::GetSingleton();
				SunRender::keepSlices = scene->TakeRasterLocalShadowSlices(a_light);

				func(a_light, a_mask);

				if (std::exchange(SunRender::keepSlices, 0u))
					scene->OnRasterSunShadowsCleared();
			}
			static inline REL::Relocation<decltype(thunk)> func;

			static void Install()
			{
				REL::Relocation<std::uintptr_t> vtbl{ Light::VTABLE[0] };
				func = vtbl.write_vfunc(RE::BSShadowLight::RENDER_SLOT, thunk);
			}
		};

		// RenderTargetManager::SetCurrentViewportForceToRenderTargetDimensions. BSShadowLight::RenderShadowMap calls it
		// between setting the shadow map to be cleared and the state flush that clears it.
		struct ShadowMapViewport
		{
			static void thunk(RE::BSGraphics::RenderTargetManager* a_manager)
			{
				func(a_manager);

				if (!SunRender::keepSlices)
					return;

				auto* context = RE::BSGraphics::GetGlobalContext();
				if (!context)
					return;

				auto& state = context->shadowState;
				if (state.currentDepthStencilTargetIndex != static_cast<std::int32_t>(RE::BSGraphics::RenderTargetManager::QShadowMapArrayDepthStencil()))
					return;
				if (state.depthStencilSlice < 0 || state.depthStencilSlice >= 32)
					return;

				const uint32_t bit = 1u << state.depthStencilSlice;
				if (SunRender::keepSlices & bit) {
					state.setDepthStencilMode = RE::BSGraphics::SetRenderTargetMode::kNoClear;
					SunRender::keepSlices &= ~bit;
				}
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// CullingJob::QBatchEnabled (bCullingBatch:General): when set, DrawWorld::MainRenderSetup fits the sun's
		// cascades before the deferred prepass; otherwise DeferredLightsImpl does, after it. Not in CommonLibF4.
		static bool IsCullingBatchEnabled()
		{
			using func_t = bool (*)();
			static REL::Relocation<func_t> func{ REL::VariantID{ 891082, 2275902 } };
			return func();
		}

		// BSShadowLight::Accumulate of the spot and omni lights
		template <std::size_t I>
		struct LocalAccumulate
		{
			static void thunk(RE::BSShadowLight* a_light, void* a_cullingGroup)
			{
				if (Util::Culling::ShouldSkipShadowCasters(a_light))
					return;

				func(a_light, a_cullingGroup);
			}
			static inline REL::Relocation<decltype(thunk)> func;

			static void Install(REL::ID a_vtable)
			{
				REL::Relocation<std::uintptr_t> vtbl{ a_vtable };
				func = vtbl.write_vfunc(0x9, thunk);
			}
		};
	}

	static void UpdateLocalShadowCamerasEarly()
	{
		using namespace ShadowCasters;

		LocalFits::fits.clear();

		auto* shadowSceneNode = Util::Adapter::GetShadowSceneNode(0);
		if (!shadowSceneNode || !LocalFits::lastCamera)
			return;

		for (auto& light : shadowSceneNode->shadowLights) {
			const auto ready = [](const RE::BSShadowLight* a_light) { return a_light->light && a_light->shadowMapData && a_light->shadowMapData->camera; };

			if (auto* spot = RE::fallout_cast<RE::BSShadowFrustumLight*>(light.get())) {
				if (ready(spot) && spot->spotConeGeometry)
					LocalUpdateCameras<RE::BSShadowFrustumLight>::Fit(spot);
			} else if (auto* omni = RE::fallout_cast<RE::BSShadowParabolicLight*>(light.get())) {
				if (ready(omni))
					LocalUpdateCameras<RE::BSShadowParabolicLight>::Fit(omni);
			}
		}
	}

	static void UpdateSunShadowCamerasEarly()
	{
		using Hook = ShadowCasters::SunUpdateCameras;

		// A skip the game never consumed last frame (no sun shadow render) must not eat this frame's fit
		Hook::skipNext = false;

		// The batched path has already fit them this frame
		if (ShadowCasters::IsCullingBatchEnabled() || !Hook::func.address() || !Hook::lastCamera || !Util::Adapter::HasSunShadows())
			return;

		auto* shadowSceneNode = Util::Adapter::GetShadowSceneNode(0);
		auto* sun = shadowSceneNode ? static_cast<RE::BSShadowLight*>(shadowSceneNode->directionalShadowLight) : nullptr;
		if (!sun)
			return;

		Hook::lastResult = Hook::func(sun, Hook::lastCamera);
		Hook::skipNext = true;
	}

	void UpdateShadowCamerasEarly()
	{
		UpdateSunShadowCamerasEarly();
		UpdateLocalShadowCamerasEarly();
	}
#endif

	void InstallEarly()
	{

	}

	void Install()
	{
#if defined(SKYRIM)
		stl::write_vfunc<0x0, NiSourceTexture_Destructor>(RE::VTABLE_NiSourceTexture[0]);
		const auto createTriShapeA = REL::RelocationID(75473, 77259);
		const auto createTriShapeB = REL::RelocationID(75474, 77260);
		const auto createTriShapeC = REL::RelocationID(75475, 77261);
		const auto createTriShapeD = REL::RelocationID(75476, 77262);

		stl::write_thunk_call<MemoryManager_AllocateTriShape<>>(createTriShapeA.address() + 0x9f);
		stl::write_thunk_call<MemoryManager_AllocateTriShape<>>(createTriShapeB.address() + 0x87);
		stl::write_thunk_call<MemoryManager_AllocateTriShape<>>(createTriShapeC.address() + 0x82);
		stl::write_thunk_call<MemoryManager_AllocateTriShape<>>(createTriShapeD.address() + REL::Relocate(0x85, 0x87));

		stl::detour_thunk<BSGraphics_CreateTriShape>(createTriShapeA);
		stl::detour_thunk<BSGraphics_CreateTriShapeParticles>(createTriShapeB);
		stl::detour_thunk<BSGraphics_CreateTriShapeVertex>(createTriShapeC); // Landscape
		stl::detour_thunk<BSGraphics_CreateTriShapeIndex>(createTriShapeD);  // NiSkinPartition::Partition::buffData

		// This function is inlined in some places on AE
		//stl::detour_thunk<BSGraphics_CopyTriShapeVertices>(REL::RelocationID(74735, 76477));

		stl::detour_thunk<BSTriShape_ApplyBodyMorph>(REL::RelocationID(74720, 76460));
		stl::detour_thunk<BSTriShape_ApplyBodyMorphSkinned>(REL::RelocationID(74721, 76462));

		stl::write_vfunc<0x0, BSTriShape_Dtor<RE::BSTriShape>>(RE::VTABLE_BSTriShape[0]);
		stl::write_vfunc<0x0, BSTriShape_Dtor<RE::BSDynamicTriShape>>(RE::VTABLE_BSDynamicTriShape[0]);
		stl::write_vfunc<0x0, BSTriShape_Dtor<RE::BSSubIndexTriShape>>(RE::VTABLE_BSSubIndexTriShape[0]);
		stl::write_vfunc<0x0, BSTriShape_Dtor<RE::BSInstanceTriShape>>(RE::VTABLE_BSInstanceTriShape[0]);
		stl::write_vfunc<0x0, BSTriShape_Dtor<RE::BSMultiStreamInstanceTriShape>>(RE::VTABLE_BSMultiStreamInstanceTriShape[0]);
		stl::write_vfunc<0x0, BSTriShape_Dtor<RE::BSMultiIndexTriShape>>(RE::VTABLE_BSMultiIndexTriShape[0]);
		stl::write_vfunc<0x0, BSTriShape_Dtor<RE::BSSkinnedDecalTriShape>>(RE::VTABLE_BSSkinnedDecalTriShape[0]);
		stl::write_vfunc<0x0, BSTriShape_Dtor<RE::BSLODTriShape>>(RE::VTABLE_BSLODTriShape[0]);
		stl::write_vfunc<0x0, BSTriShape_Dtor<RE::BSSegmentedTriShape>>(RE::VTABLE_BSSegmentedTriShape[0]);
		stl::write_vfunc<0x0, BSTriShape_Dtor<RE::BSMeshLODTriShape>>(RE::VTABLE_BSMeshLODTriShape[0]);
		stl::write_vfunc<0x0, BSTriShape_Dtor<RE::BSLODMultiIndexTriShape>>(RE::VTABLE_BSLODMultiIndexTriShape[0]);
		stl::write_vfunc<0x0, BSTriShape_Dtor<RE::BSSubIndexLandTriShape>>(RE::VTABLE_BSSubIndexLandTriShape[0]);

		// Use a hook to update dynamic data, else we risk trying accessing dynamic data while the engine has already released it
		stl::detour_thunk<BSDynamicTriShape_UpdateDynamicData>(REL::RelocationID(69570, 70954));

		stl::detour_thunk<TriShape_Dtor>(REL::RelocationID(75480, 77267));

		stl::detour_thunk<BSTextureSet_SetTexture>(REL::RelocationID(20907, 0));

		// Terrain LOD
		stl::detour_thunk<BGSTerrainBlock_Load>(REL::RelocationID(30932, 31735));
		//stl::detour_thunk<BGSTerrainBlock_Dtor>(REL::RelocationID(30933, 31736));

		// Object LOD
		//stl::detour_thunk<BGSObjectBlock_Load>(REL::RelocationID(30737, 31575));

		// Two completely different functions for SE and AE, however the end hook address for both is NiMemFree
		//stl::write_thunk_call<BGSObjectBlock_Dtor>(REL::RelocationID(30730, 31634).address() + REL::Relocate(0x6D, 0x11A));

		// Tree LOD & Grass instanced geometry
		stl::detour_thunk<BSMultiStreamInstanceTriShape_AddGroup>(REL::RelocationID(74595, 76323));
		stl::detour_thunk<BSMultiStreamInstanceTriShape_RemoveGroup>(REL::RelocationID(74600, 76328));
		stl::detour_thunk<BSMultiStreamInstanceTriShape_AttachQueuedGroups>(REL::RelocationID(74603, 76335));

		// Landscape
		//stl::detour_thunk<TESObjectLAND_Attach3D>(REL::RelocationID(18334, 18750));
		//stl::detour_thunk<TESObjectLAND_Detach3D>(REL::RelocationID(18335, 18751));

		// Water
		//stl::detour_thunk<TESWaterSystem_AddWater>(REL::RelocationID(31388, 32179));
		//stl::detour_thunk<TESWaterSystem_RemoveWater>(REL::RelocationID(31391, 32182));

		/*stl::detour_thunk<NiCullingProcess_AppendVirtual>(REL::RelocationID(26533, 27130));
		stl::detour_thunk<BSCullingProcess_AppendVirtual>(REL::RelocationID(74807, 76556));*/

		stl::write_vfunc<0x18, NiCullingProcess_AppendVirtual<RE::NiCullingProcess>>(RE::VTABLE_NiCullingProcess[0]);
		stl::write_vfunc<0x18, NiCullingProcess_AppendVirtual<RE::BSFadeNodeCuller>>(RE::VTABLE_BSFadeNodeCuller[0]);
		stl::write_vfunc<0x18, NiCullingProcess_AppendVirtual<RE::BSCullingProcess>>(RE::VTABLE_BSCullingProcess[0]);

		stl::detour_thunk<BSBatchRenderer_RenderPassImmediately>(REL::RelocationID(100854, 107644));

		stl::detour_thunk<DrawWorld_BuildSceneLists>(REL::RelocationID(35630, 36643));

		auto* scene = Scene::GetSingleton();
		scene->g_FlowMapSize = reinterpret_cast<int32_t*>(REL::RelocationID(527644, 414596).address());
		scene->g_DisplacementCellTexCoordOffset = reinterpret_cast<float4*>(REL::RelocationID(528184, 415129).address());
		scene->g_DisplacementMeshFlowCellOffset = reinterpret_cast<RE::NiPoint2*>(REL::RelocationID(528164, 415109).address());
		scene->g_DisplacementMeshPos = reinterpret_cast<RE::NiPoint2*>(REL::RelocationID(516235, 402400).address());

		REL::Relocation<float*> g_Time{ REL::RelocationID(513213, 390953) };
		scene->g_Time = g_Time.get();

		scene->g_TreeLODAtlasTex = reinterpret_cast<RE::NiPointer<RE::NiSourceTexture>*>(REL::RelocationID(528222, 415172).address());

		REL::Relocation<bool*> g_BypassSubIndexVisibility{ REL::RelocationID(524687, 411302) };
		scene->g_BypassSubIndexVisibility = g_BypassSubIndexVisibility.get();

#elif defined(FALLOUT4)
		stl::detour_thunk<BSD3DResourceCreator_CreateBufferRequested>(RE::ID::BSD3DResourceCreator::CreateBufferRequested);
		stl::detour_thunk<BSD3DResourceCreator_PoolBucket_Dtor>(RE::ID::BSD3DResourceCreator::D3DBufferHeap_Dtor);
		stl::detour_thunk<BSD3DResourceCreator_ReleaseBufferRequested>(RE::ID::BSD3DResourceCreator::ReleaseBufferRequested);

		stl::detour_thunk<BGSTerrainChunk_Ctor>(RE::ID::BGSTerrainChunk::Ctor);

		// Shape types accepted by Util::Adapter::IsValidTriShape (kTriShape, kDynamicTriShape, kSubIndexTriShape, kMeshLODTriShape)
		BSTriShape_Dtor<0>::Install(RE::VTABLE::BSTriShape[0]);
		BSTriShape_Dtor<1>::Install(RE::VTABLE::BSDynamicTriShape[0]);
		BSTriShape_Dtor<2>::Install(RE::VTABLE::BSSubIndexTriShape[0]);
		BSTriShape_Dtor<3>::Install(RE::VTABLE::BSMeshLODTriShape[0]);
		BSTriShape_Dtor<4>::Install(RE::VTABLE::BSMergeInstancedTriShape[0]);
		BSTriShape_Dtor<5>::Install(RE::VTABLE::BSSegmentedTriShape[0]);

		{
			REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE::NiTexture[0] };
			NiTexture_Dtor::func = vtbl.write_vfunc(0x0, NiTexture_Dtor::thunk);
		}

		stl::detour_thunk<BSGraphics_RemoveTextureMemory>(RE::ID::BSGraphics::UnregisterD3DTexture);

		// Material texture loads
		stl::detour_thunk<BSLightingShaderMaterialBase_LoadTextureSet>(RE::ID::BSLightingShaderMaterialBase::LoadTextureSet);
		stl::detour_thunk<BSEffectShaderMaterial_LoadTextures>(RE::ID::BSEffectShaderMaterial::LoadTextures);
		stl::detour_thunk<BSLightingShaderProperty_SetLandscapeTextureSet>(RE::ID::BSLightingShaderProperty::SetLandscapeTextureSet);

		// Dynamic vertex data writes
		stl::detour_thunk<BSDynamicTriShape_UpdateDynamicPositions>(RE::ID::BSDynamicTriShape::UpdateDynamicPositions);
		stl::detour_thunk<BSDynamicTriShape_UpdateDynamicPositionsEyeData>(RE::ID::BSDynamicTriShape::UpdateDynamicPositionsEyeData);
		stl::detour_thunk<BSDynamicTriShape_LockDynamicData>(RE::ID::BSDynamicTriShape::LockDynamicData);
		stl::detour_thunk<BSDynamicTriShape_UnlockDynamicData>(RE::ID::BSDynamicTriShape::UnlockDynamicData);

		// Path tracing culling
		{
			// BSShaderAccumulator::RegisterObject
			REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE::BSShaderAccumulator[0] };
			BSShaderAccumulator_RegisterObject::func = vtbl.write_vfunc(0x2D, BSShaderAccumulator_RegisterObject::thunk);
		}

		// Precomputed visibility walks of the dynamic object query jobs
		stl::detour_thunk<Previs::WalkObject<Previs::Walk::kMain>>(RE::ID::BSPrecomputedVisibility::TestDynamicObject);
		stl::detour_thunk<Previs::WalkObject<Previs::Walk::kShadowCaster>>(RE::ID::BSPrecomputedVisibility::TestDynamicShadowCaster);
		if (REX::FModule::IsRuntimeOG()) {
			stl::detour_thunk<Previs::FadeGeometryEntry<Previs::Walk::kMain>>(RE::ID::BSPrecomputedVisibility::TestFadeNodeGeometry);
			stl::detour_thunk<Previs::FadeGeometryEntry<Previs::Walk::kShadowCaster>>(RE::ID::BSPrecomputedVisibility::TestFadeNodeShadowCasterGeometry);
		} else {
			stl::detour_thunk<Previs::FadeGeometry<Previs::Walk::kMain>>(RE::ID::BSPrecomputedVisibility::TestFadeNodeGeometry);
			stl::detour_thunk<Previs::FadeGeometry<Previs::Walk::kShadowCaster>>(RE::ID::BSPrecomputedVisibility::TestFadeNodeShadowCasterGeometry);
		}
		stl::detour_thunk<Previs::DoQuery>(RE::ID::BSPrecomputedVisibility::MultiCellVisibilityData::DoQuery);

		// Shadow caster walks
		stl::detour_thunk<ShadowCasters::SunAccumulate>(RE::ID::BSShadowDirectionalLight::AccumulateCascades);
		{
			REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE::BSShadowDirectionalLight[0] };
			ShadowCasters::SunUpdateCameras::func = vtbl.write_vfunc(0xE, ShadowCasters::SunUpdateCameras::thunk);
		}
		ShadowCasters::LocalUpdateCameras<RE::BSShadowFrustumLight>::Install();
		ShadowCasters::LocalUpdateCameras<RE::BSShadowParabolicLight>::Install();
		stl::detour_thunk<ShadowCasters::SunRender>(RE::ID::BSShadowDirectionalLight::Render);
		ShadowCasters::LocalRender<RE::BSShadowFrustumLight>::Install();
		ShadowCasters::LocalRender<RE::BSShadowParabolicLight>::Install();
		stl::detour_thunk<ShadowCasters::ShadowMapViewport>(RE::ID::BSGraphics::RenderTargetManager::SetCurrentViewportForceToRenderTargetDimensions);
		ShadowCasters::LocalAccumulate<0>::Install(RE::VTABLE::BSShadowFrustumLight[0]);
		ShadowCasters::LocalAccumulate<1>::Install(RE::VTABLE::BSShadowParabolicLight[0]);

		stl::detour_thunk<BSBatchRenderer_RenderPassImmediately>(RE::ID::BSBatchRenderer::RenderPassImmediately);
		BSBatchRenderer_RenderPassImmediately_Draw<0, bool>::Install(RE::ID::BSBatchRenderer::RenderPassImmediately_Standard);
		BSBatchRenderer_RenderPassImmediately_Draw<1, bool>::Install(RE::ID::BSBatchRenderer::RenderPassImmediately_Skinned);
		BSBatchRenderer_RenderPassImmediately_Draw<2>::Install(RE::ID::BSBatchRenderer::RenderPassImmediately_Custom);

#endif

		logger::info("[Raytracing] Installed hooks");
	}

	void InstallD3D11(ID3D11Device* a_device)
	{
		// The standalone host installs them before it knows whether it initializes the renderer
		static bool installed = false;
		if (std::exchange(installed, true))
			return;

		stl::detour_vfunc<3, ID3D11Device_CreateBuffer>(a_device);
		stl::detour_vfunc<5, ID3D11Device_CreateTexture2D>(a_device);
	}
}
