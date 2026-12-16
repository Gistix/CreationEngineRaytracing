#include "SceneGraph.h"

#include "Scene.h"

#include "Renderer.h"
#include "Util.h"
#include "ShaderUtils.h"

#include "Types/RE/RE.h"
#if defined(SKYRIM)
#include "Types/CommunityShaders/LightLimitFix.h"
#include "Types/CommunityShaders/ISLCommon.h"
#include "Types/WaterFlags.h"
#endif

#include "Pass/Raytracing/Common/Skinning.h"

#include "Core/Mesh/SkinnedMesh.h"
#include "Core/Mesh/DynamicMesh.h"
#include "Core/Mesh/SubIndexMesh.h"
#include "Core/Mesh/SubIndexSegmentMesh.h"
#include "Core/Mesh/InstancedMesh.h"
#include "Core/Mesh/MultiStreamInstanceMesh.h"
#include "Core/Mesh/MergedInstanceMesh.h"
#include "Core/BLASInstanceCluster.h"
#include "Core/ParallelTriShapeWalker.h"
#include "Core/MaterialTexture.h"

#include <cassert>
#include <chrono>
#include <numbers>

void SceneGraph::Initialize()
{
	// One worker per hardware thread, minus the calling thread
	const auto numWorkerThreads = std::max(1u, std::thread::hardware_concurrency() - 1u);

	m_ThreadPool = eastl::make_unique<ThreadPool>(numWorkerThreads);

	auto device = Renderer::GetSingleton()->GetDevice();

	// Mesh slot remap buffer: one uint2 per mesh (ByteAddress), ring-buffered
	{
		auto remapDesc = nvrhi::BufferDesc()
			.setByteSize(Constants::NUM_MESHES_MAX * 4)
			.setCanHaveRawViews(true)
			.enableAutomaticStateTracking(nvrhi::ResourceStates::ShaderResource)
			.setDebugName("Mesh Slot Remap Buffer");
		m_MeshSlotRemapBuffer = RingBuffer(device, remapDesc, "Mesh Slot Remap Buffer");
	}


	m_InstanceBuffer = Util::CreateStructuredRingBuffer<InstanceData>(device, Constants::NUM_INSTANCES_MAX, "Instance Buffer", true);
	m_InstanceBoundBuffer = Util::CreateStructuredRingBuffer<float4>(device, Constants::NUM_INSTANCES_MAX, "Instance Bound Buffer");
	m_InstanceLightList = Util::CreateStructuredRingBuffer<uint32_t>(device, Constants::INSTANCE_LIGHT_LIST_MAX, "Instance Light List", true);
	m_InstanceLightCounter = Util::CreateStructuredRingBuffer<uint32_t>(device, 1, "Instance Light Counter", true);
	m_LightBuffer = Util::CreateStructuredRingBuffer<LightData>(device, Constants::LIGHTS_MAX, "Light Buffer");
	m_LightRemapBuffer = Util::CreateStructuredRingBuffer<uint2>(device, Constants::LIGHTS_MAX, "Light Remap Buffer");

	m_MeshManager = eastl::make_unique<MeshManager>();
	m_BLASManager = eastl::make_unique<BLASManager>(device);
	m_OmmManager = eastl::make_unique<OmmManager>();

	m_MaterialManager = eastl::make_shared<MaterialManager>();

	// Triangle bindless descriptor table
	{
		nvrhi::BindlessLayoutDesc bindlessLayoutDesc;
		bindlessLayoutDesc.visibility = nvrhi::ShaderType::All;
		bindlessLayoutDesc.firstSlot = 0;
		bindlessLayoutDesc.maxCapacity = Constants::NUM_MESHES_MAX;
		bindlessLayoutDesc.registerSpaces = {
			nvrhi::BindingLayoutItem::RawBuffer_SRV(1).setSize(UINT_MAX)
		};

		m_TriangleDescriptors = eastl::make_unique<BindlessTableManager>(device, bindlessLayoutDesc, true);
		m_IndexPools = eastl::make_unique<IndexPools>();
	}

	// Vertex bindless descriptor table
	{
		nvrhi::BindlessLayoutDesc bindlessLayoutDesc;
		bindlessLayoutDesc.visibility = nvrhi::ShaderType::All;
		bindlessLayoutDesc.firstSlot = 0;
		bindlessLayoutDesc.maxCapacity = Constants::NUM_MESHES_MAX;
		bindlessLayoutDesc.registerSpaces = {
			nvrhi::BindingLayoutItem::RawBuffer_SRV(2).setSize(UINT_MAX)
		};

		m_VertexDescriptors = eastl::make_unique<BindlessTableManager>(device, bindlessLayoutDesc, true);
	}

	// Dynamic Vertex bindless descriptor table
	{
		nvrhi::BindlessLayoutDesc bindlessLayoutDesc;
		bindlessLayoutDesc.visibility = nvrhi::ShaderType::All;
		bindlessLayoutDesc.firstSlot = 0;
		bindlessLayoutDesc.maxCapacity = Constants::NUM_MESHES_MAX;
		bindlessLayoutDesc.registerSpaces = {
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1).setSize(UINT_MAX)
		};

		m_DynamicVertexReadDescriptors = eastl::make_unique<BindlessTableManager>(device, bindlessLayoutDesc, true);
	}

	// Skinning descriptor table
	{
		nvrhi::BindlessLayoutDesc bindlessLayoutDesc;
		bindlessLayoutDesc.visibility = nvrhi::ShaderType::All;
		bindlessLayoutDesc.firstSlot = 0;
		bindlessLayoutDesc.maxCapacity = Constants::NUM_MESHES_MAX;
		bindlessLayoutDesc.registerSpaces = {
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(3).setSize(UINT_MAX)
		};

		m_SkinningDescriptors = eastl::make_unique<BindlessTable>(device, bindlessLayoutDesc, true);
	}

	// Vertex copy descriptor table (original/rest-pose vertices in native packed format; raw views)
	{
		nvrhi::BindlessLayoutDesc bindlessLayoutDesc;
		bindlessLayoutDesc.visibility = nvrhi::ShaderType::All;
		bindlessLayoutDesc.firstSlot = 0;
		bindlessLayoutDesc.maxCapacity = Constants::NUM_MESHES_MAX;
		bindlessLayoutDesc.registerSpaces = {
			nvrhi::BindingLayoutItem::RawBuffer_SRV(2).setSize(UINT_MAX)
		};

		m_VertexCopyDescriptors = eastl::make_unique<BindlessTable>(device, bindlessLayoutDesc, true);
	}

	// Vertex write descriptor table (live vertices in native packed format; raw UAV)
	{
		nvrhi::BindlessLayoutDesc bindlessLayoutDesc;
		bindlessLayoutDesc.visibility = nvrhi::ShaderType::All;
		bindlessLayoutDesc.firstSlot = 0;
		bindlessLayoutDesc.maxCapacity = Constants::NUM_MESHES_MAX;
		bindlessLayoutDesc.registerSpaces = {
			nvrhi::BindingLayoutItem::RawBuffer_UAV(0).setSize(UINT_MAX)
		};

		m_VertexWriteDescriptors = eastl::make_unique<BindlessTable>(device, bindlessLayoutDesc, true);
	}

	// Dynamic vertex write descriptor table (skinned dynamic float4 positions; UAV)
	{
		nvrhi::BindlessLayoutDesc bindlessLayoutDesc;
		bindlessLayoutDesc.visibility = nvrhi::ShaderType::All;
		bindlessLayoutDesc.firstSlot = 0;
		bindlessLayoutDesc.maxCapacity = Constants::NUM_MESHES_MAX;
		bindlessLayoutDesc.registerSpaces = {
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(2).setSize(UINT_MAX)
		};

		m_DynamicVertexDescriptors = eastl::make_unique<BindlessTable>(device, bindlessLayoutDesc, true);
	}

	// Dynamic vertex live SRV descriptor table (skinned dynamic float4 positions; SRV read by RT shading)
	{
		nvrhi::BindlessLayoutDesc bindlessLayoutDesc;
		bindlessLayoutDesc.visibility = nvrhi::ShaderType::All;
		bindlessLayoutDesc.firstSlot = 0;
		bindlessLayoutDesc.maxCapacity = Constants::NUM_MESHES_MAX;
		bindlessLayoutDesc.registerSpaces = {
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(8).setSize(UINT_MAX)
		};

		m_DynamicVertexLiveDescriptors = eastl::make_unique<BindlessTable>(device, bindlessLayoutDesc, true);
	}

	// Previous position SRV descriptor table (for reading prev positions in RT shaders)
	{
		nvrhi::BindlessLayoutDesc bindlessLayoutDesc;
		bindlessLayoutDesc.visibility = nvrhi::ShaderType::All;
		bindlessLayoutDesc.firstSlot = 0;
		bindlessLayoutDesc.maxCapacity = Constants::NUM_MESHES_MAX;
		bindlessLayoutDesc.registerSpaces = {
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(6).setSize(UINT_MAX)
		};

		m_PrevPositionDescriptors = eastl::make_unique<BindlessTable>(device, bindlessLayoutDesc, true);
	}

	// Previous position UAV descriptor table (for writing prev positions in skinning shader)
	{
		nvrhi::BindlessLayoutDesc bindlessLayoutDesc;
		bindlessLayoutDesc.visibility = nvrhi::ShaderType::All;
		bindlessLayoutDesc.firstSlot = 0;
		bindlessLayoutDesc.maxCapacity = Constants::NUM_MESHES_MAX;
		bindlessLayoutDesc.registerSpaces = {
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(1).setSize(UINT_MAX)
		};

		m_PrevPositionWriteDescriptors = eastl::make_unique<BindlessTable>(device, bindlessLayoutDesc, true);
	}

	// Animated position SRV descriptor table (pre-skin float4 positions written by vertex animation; skinning input)
	{
		nvrhi::BindlessLayoutDesc bindlessLayoutDesc;
		bindlessLayoutDesc.visibility = nvrhi::ShaderType::All;
		bindlessLayoutDesc.firstSlot = 0;
		bindlessLayoutDesc.maxCapacity = Constants::NUM_MESHES_MAX;
		bindlessLayoutDesc.registerSpaces = {
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(10).setSize(UINT_MAX)
		};

		m_AnimatedPositionDescriptors = eastl::make_unique<BindlessTable>(device, bindlessLayoutDesc, true);
	}

	// Animated position UAV descriptor table (pre-skin float4 positions; vertex animation output)
	{
		nvrhi::BindlessLayoutDesc bindlessLayoutDesc;
		bindlessLayoutDesc.visibility = nvrhi::ShaderType::All;
		bindlessLayoutDesc.firstSlot = 0;
		bindlessLayoutDesc.maxCapacity = Constants::NUM_MESHES_MAX;
		bindlessLayoutDesc.registerSpaces = {
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(3).setSize(UINT_MAX)
		};

		m_AnimatedPositionWriteDescriptors = eastl::make_unique<BindlessTable>(device, bindlessLayoutDesc, true);
	}

	m_TextureManager = eastl::make_unique<TextureManager>();
}

void SceneGraph::UpdateCamera()
{
	auto* playerCharacter = RE::PlayerCharacter::GetSingleton();
	auto* playerCamera = RE::PlayerCamera::GetSingleton();

	// Mimics the logic of Main::Draw (kind of)
	m_DrawFirstPerson = Util::Adapter::IsInFirstPerson(playerCharacter, playerCamera)
		&& Scene::GetSingleton()->GetMenuState().none(MenuState::MainMenu);



	const auto* tesCamera = playerCamera->currentState->camera;
	m_Camera = tesCamera ? Util::Game::FindNiCamera(tesCamera->cameraRoot.get()) : nullptr;

	// Places first person geometry so it covers the screen like the game's first person FOV:
	// p' = eye + A * (p - firstPersonCamera), A = k * I + (1 - k) * d * d^T, done in first person space for precision
	DirectX::XMStoreFloat3x3(&m_FirstPersonFOVCorrection, DirectX::XMMatrixIdentity());
	m_FirstPersonEye = Util::Adapter::GetNiPoint3Zero();
	m_FirstPersonCamera = Util::Adapter::GetNiPoint3Zero();

	if (m_DrawFirstPerson) {
		m_FirstPersonEye = Util::Adapter::GetCameraEyePosition();
		m_FirstPersonCamera = Util::Adapter::GetFirstPersonNodePosition(playerCamera);

		const float worldFOV = Util::Adapter::GetWorldFOV(playerCamera);
		const float firstPersonFOV = Util::Adapter::GetFirstPersonFOV(playerCamera);

		if (worldFOV > 0.0f && worldFOV < 180.0f && firstPersonFOV > 0.0f && firstPersonFOV < 180.0f) {
			constexpr float halfDegToRad = std::numbers::pi_v<float> / 360.0f;
			const float k = std::tanf(worldFOV * halfDegToRad) / std::tanf(firstPersonFOV * halfDegToRad);

			// View axis from the same view matrix the primary rays are built from, so the stretch stays aligned
			// with the rendered view instead of a camera node that may update at a different point of the frame
			float3 d = float3::TransformNormal(float3(0.0f, 0.0f, 1.0f), Scene::GetSingleton()->GetCameraData()->ViewInverse);
			const float length = d.Length();

			if (std::fabsf(k - 1.0f) > 1e-4f && length > 0.0f) {
				d = float3(d.x / length, d.y / length, d.z / length);

				const float s = 1.0f - k;

				m_FirstPersonFOVCorrection = DirectX::XMFLOAT3X3(
					k + s * d.x * d.x, s * d.x * d.y, s * d.x * d.z,
					s * d.y * d.x, k + s * d.y * d.y, s * d.y * d.z,
					s * d.z * d.x, s * d.z * d.y, k + s * d.z * d.z);
			}
		}
	}
}

float3x4 SceneGraph::GetFirstPersonTransform(const RE::NiTransform& transform) const
{
	const auto& A = m_FirstPersonFOVCorrection.m;

	const float3 col[3] = { Util::Math::GetMatrixColumn(transform.rotate, 0), Util::Math::GetMatrixColumn(transform.rotate, 1), Util::Math::GetMatrixColumn(transform.rotate, 2) };
	const float rotate[3][3] = {
		{ col[0].x, col[1].x, col[2].x },
		{ col[0].y, col[1].y, col[2].y },
		{ col[0].z, col[1].z, col[2].z }
	};

	// Relative to the first person camera, so everything stays small until the eye is added
	const float local[3] = { transform.translate.x - m_FirstPersonCamera.x, transform.translate.y - m_FirstPersonCamera.y, transform.translate.z - m_FirstPersonCamera.z };
	const float eye[3] = { m_FirstPersonEye.x, m_FirstPersonEye.y, m_FirstPersonEye.z };

	// Rows of the linear part followed by the translation, as stored by XMStoreFloat3x4
	float3x4 result;
	float* out = &result._11;

	for (int i = 0; i < 3; i++) {
		for (int j = 0; j < 3; j++)
			out[i * 4 + j] = (A[i][0] * rotate[0][j] + A[i][1] * rotate[1][j] + A[i][2] * rotate[2][j]) * transform.scale;

		out[i * 4 + 3] = (A[i][0] * local[0] + A[i][1] * local[1] + A[i][2] * local[2]) + eye[i];
	}

	return result;
}

void SceneGraph::UpdateLights(nvrhi::ICommandList* commandList)
{
	auto* shadowSceneNode = Util::Adapter::GetShadowSceneNode(0);

#if defined(SKYRIM)
	auto& mainSSNRuntimeData = shadowSceneNode->GetRuntimeData();
	auto& activeLights = mainSSNRuntimeData.activeLights;
	auto& activeShadowLights = mainSSNRuntimeData.activeShadowLights;
#elif defined(FALLOUT4)
	auto& activeLights = shadowSceneNode->nonShadowLights;
	auto& activeShadowLights = shadowSceneNode->shadowLights;
#endif

	// Update Light Vector
	{
		m_TempActiveLights.clear();
		m_TempActiveLights.reserve(activeLights.size() + activeShadowLights.size());

		auto collectLights = [&](const auto& lights) {
			for (const auto& activeLight : lights)
			{
				auto* ptr = activeLight.get();
				if (!ptr)
					continue;

				m_TempActiveLights.insert(ptr);
				m_Lights.try_emplace(ptr, ptr);
			}
		};

		collectLights(activeLights);
		collectLights(activeShadowLights);

		for (auto it = m_Lights.begin(); it != m_Lights.end(); )
		{
			if (!m_TempActiveLights.contains(it->first))
				it = m_Lights.erase(it);
			else
				++it;
		}
	}

	const auto& lightingSettings = Scene::GetSingleton()->m_Settings.LightingSettings;

	uint numLights = 0;

	m_LightUpdate++;
	m_LightRemapData.fill(uint2{ UINT32_MAX, UINT32_MAX });

	for (auto& [bsLight, light] : m_Lights)
	{
		const uint32_t prevIndex = light.m_Index;

		light.m_Active = true;
		light.m_Index = static_cast<uint16_t>(numLights);

		auto niLight = bsLight->light.get();
		if (!niLight)
			continue;

		if (light.m_IndexUpdate != 0 && light.m_IndexUpdate + 1 == m_LightUpdate) {
			m_LightRemapData[prevIndex].x = numLights;
			m_LightRemapData[numLights].y = prevIndex;
		}
		light.m_IndexUpdate = m_LightUpdate;

		bool isSpotLight = false;
		RE::TESObjectLIGH* ligh = nullptr;

		const auto refr = Util::Adapter::GetUserData(niLight);
		if (refr) {
			if (refr->IsDisabled())
				light.m_Active = false;

			if (auto* objRef = refr->GetObjectReference()) {
				if (objRef->GetFormType() == CESEAdapter::RE::FormType::Light) {
					ligh = objRef->As<RE::TESObjectLIGH>();

					if (ligh)
						isSpotLight = Util::Adapter::IsSpotLight(ligh);
				}
			}
		}

#if defined(FALLOUT4)
		isSpotLight = bsLight->shape == static_cast<std::uint32_t>(RE::BSLight::Shape::kCone);
#endif


		if (Util::Adapter::IsNiAVObjectHidden(niLight))
			light.m_Active = false;

#if defined(SKYRIM)
		if (bsLight->IsShadowLight())
		{
			auto* shadowLight = reinterpret_cast<RE::BSShadowLight*>(bsLight);

			if (shadowLight->GetRuntimeData().maskIndex == 255)
				light.m_Active = false;
		}
#endif

		auto runtimeData = Util::Adapter::GetLightRuntimeData(niLight);

#if defined(SKYRIM)
		// Community Shaders keeps its flags in the ambient colour, on its own that is a plain float
		auto flags = Scene::GetSingleton()->m_HasCommunityShaders ? std::bit_cast<LightLimitFix::LightFlags>(runtimeData.ambient.red) : LightLimitFix::LightFlags{};

		if (flags & (LightLimitFix::LightFlags::Disabled | LightLimitFix::LightFlags::EditorDisabled))
			light.m_Active = false;
#endif

		// Update Light Data
		{
			auto& lightData = m_LightData[numLights];

#if defined(FALLOUT4)
			lightData.Color = Util::Math::Pow(Util::Math::Float3(runtimeData.diffuse), 2.2f);
#else
			lightData.Color = Util::Math::Float3(runtimeData.diffuse);
#endif

			lightData.Radius = runtimeData.radius;

			if ((lightData.Color.x + lightData.Color.y + lightData.Color.z) <= 1e-4 || lightData.Radius <= 1e-4 || runtimeData.fade <= 0.0f)
				light.m_Active = false;

			// Clear instances
			light.m_Instances.clear();

			if (light.m_Active)
				light.UpdateInstances();

			lightData.Position = Util::Math::Float3(niLight->world.translate);

			lightData.InvRadius = 1.0f / runtimeData.radius;

			lightData.Fade = runtimeData.fade;

			if (lightingSettings.LodDimmer)
#if defined(SKYRIM)
				lightData.Fade *= bsLight->lodDimmer;
#elif defined(FALLOUT4)
				lightData.Fade *= bsLight->currentFade;
#endif

			if (isSpotLight) {
				lightData.Type = LightType::Spot;
				lightData.Direction = Util::Math::Normalize(Util::Math::GetMatrixColumn(niLight->world.rotate, 0));
#if defined(FALLOUT4)
				lightData.CosOuterAngle = bsLight->cone.cosineCutoff;
#else
				lightData.CosOuterAngle = std::cosf(ligh->data.fov * std::numbers::pi_v<float> / 180.0f);
#endif
				lightData.CosInnerAngle = 1.0f;
			} else {
				lightData.Type = LightType::Point;
				lightData.Direction = float3(0.0f, 0.0f, 0.0f);
				lightData.CosOuterAngle = -1.0f;
				lightData.CosInnerAngle = -1.0f;
			}

			lightData.Flags = 0;

#if defined(SKYRIM)
			if (flags & LightLimitFix::LightFlags::InverseSquare) {
				lightData.Flags |= LightFlags::ISL;

				auto* extData = ISLCommon::RuntimeLightDataExt::Get(niLight);

				lightData.Fade *= 4.0f;
				lightData.FadeZone = 1.f / (lightData.Radius * std::clamp(ISLCommon::FadeZoneBase * lightData.InvRadius, 0.f, 1.f));
				lightData.SizeBias = ISLCommon::ScaledUnitsSq * extData->size * extData->size * 0.5f;
			}

			if (flags & LightLimitFix::LightFlags::Linear)
				lightData.Flags |= LightFlags::LinearLight;
#endif

			if (light.m_Active)
				lightData.Flags |= LightFlags::Active;
		}

		numLights++;

		if (numLights >= Constants::LIGHTS_MAX) {
			logger::error("SceneGraph::UpdateLights - Number of lights {} exceeds the maximum of {}", numLights, Constants::LIGHTS_MAX);
			break;
		}
	}

	commandList->writeBuffer(GetLightBuffer(), m_LightData.data(), numLights * sizeof(LightData));

	if (Scene::GetSingleton()->m_Settings.ReSTIRDI.Enabled)
		commandList->writeBuffer(GetLightRemapBuffer(), m_LightRemapData.data(), sizeof(m_LightRemapData));
}

void SceneGraph::OnDestroy(RE::BSTriShape* bsTriShape)
{
	{
		std::scoped_lock lock(m_GrassMutex);
		m_GrassShapes.erase(bsTriShape);
	}
	std::scoped_lock lock(m_MeshDestroyMutex);
	m_DestroyedMeshes.push_back(bsTriShape);
}

void SceneGraph::AddNewCluster(BLASCluster* cluster)
{
	std::scoped_lock lock(m_ClusterListMutex);
	m_NewClusters.push_back(cluster);
}

void SceneGraph::QueueCluster(BLASCluster* cluster)
{
	if (!cluster->TryQueue())
		return;

	std::scoped_lock lock(m_ClusterListMutex);
	m_QueuedClusters.push_back(cluster);
}

void SceneGraph::RegisterClusters()
{
	for (auto* cluster : m_NewClusters) {
		cluster->m_WorkIndex = static_cast<uint32_t>(m_AllClusters.size());
		m_AllClusters.push_back(cluster);
		m_ClusterWork.push_back({});
	}
	m_NewClusters.clear();
}

void SceneGraph::UnregisterCluster(BLASCluster* cluster)
{
	const uint32_t index = cluster->m_WorkIndex;

	// The last one fills the gap
	m_AllClusters[index] = m_AllClusters.back();
	m_AllClusters[index]->m_WorkIndex = index;
	m_AllClusters.pop_back();

	m_ClusterWork[index] = m_ClusterWork.back();
	m_ClusterWork.pop_back();

	m_ClusterLayoutChanged = true;
}

void SceneGraph::HideMesh(BaseMesh* mesh)
{
	mesh->SetHidden(true);

	if (auto* cluster = mesh->GetCluster()) {
		cluster->RemoveMember(mesh);
	} else if (auto* subIndexMesh = mesh->AsSubIndexMesh()) {
		// The owner may be deleted while the shape lives on; empty segment clusters are dropped in Phase F.
		subIndexMesh->DetachSegments();
	}

	mesh->CommitDirtyFlags();
}

void SceneGraph::AddOffScreenMesh(BaseMesh* mesh, uint32_t lastVisitedFrame)
{
	// The scene can list a shape twice
	if (mesh->GetOffScreenIndex() != UINT32_MAX)
		return;

	mesh->SetOffScreenIndex(static_cast<uint32_t>(m_OffScreenMeshes.size()));
	m_OffScreenMeshes.push_back({ mesh->GetClusterBound(), lastVisitedFrame + Constants::OffScreenRevisitInterval, mesh });
}

uint32_t SceneGraph::UpdateOffScreenMeshes(bool skipOffScreen)
{
	const auto* scene = Scene::GetSingleton();

	m_ThreadPool->ParallelFor(m_OffScreenMeshes.size(), 256, [&](size_t taskIdx, size_t i) {
		const auto& entry = m_OffScreenMeshes[i];

		// A visit this frame moved the expiry a whole interval ahead
		const uint32_t framesLeft = entry.expireFrame - m_WalkFrame;
		const bool visited = framesLeft == Constants::OffScreenRevisitInterval;

		if (!entry.mesh || (!visited && (!skipOffScreen || framesLeft == 0 || scene->IsVisibleToRaster(entry.bound))))
			m_WorkerSlots[taskIdx + 1].offScreenRemovals.push_back(static_cast<uint32_t>(i));
	});

	m_OffScreenRemovals.clear();
	for (auto& slot : m_WorkerSlots) {
		m_OffScreenRemovals.insert(m_OffScreenRemovals.end(), slot.offScreenRemovals.begin(), slot.offScreenRemovals.end());
		slot.offScreenRemovals.clear();
	}

	// From the back, so that the entry moved into a gap is never one to remove
	std::sort(m_OffScreenRemovals.begin(), m_OffScreenRemovals.end(), std::greater<uint32_t>());

	uint32_t numHidden = 0;
	for (const uint32_t index : m_OffScreenRemovals) {
		if (auto* mesh = m_OffScreenMeshes[index].mesh) {
			mesh->SetOffScreenIndex(UINT32_MAX);
			HideMesh(mesh);
			numHidden++;
		}

		const auto last = m_OffScreenMeshes.back();
		m_OffScreenMeshes.pop_back();
		if (index < m_OffScreenMeshes.size()) {
			m_OffScreenMeshes[index] = last;
			last.mesh->SetOffScreenIndex(index);
		}
	}

	return numHidden;
}

void SceneGraph::RetireMesh(decltype(m_Meshes)::iterator it, uint64_t fence)
{
	auto* mesh = it->second.get();
	mesh->OnDestroy();

	if (const uint32_t index = mesh->GetOffScreenIndex(); index != UINT32_MAX) {
		m_OffScreenMeshes[index].mesh = nullptr;
		mesh->SetOffScreenIndex(UINT32_MAX);
	}

	if (auto* cluster = mesh->GetCluster()) {
		cluster->RemoveMember(mesh);
	}

	std::unique_lock lock(m_MeshMapMutex);
	m_PendingMeshDestroy.push_back({ eastl::move(it->second), fence });
	m_Meshes.erase(it);
}

void SceneGraph::UpdateDynamicData(RE::BSDynamicTriShape* bsDynamicTriShape)
{
	// Write hooks, any thread; the shared lock keeps the mesh alive
	std::shared_lock lock(m_MeshMapMutex);

	auto it = m_Meshes.find(bsDynamicTriShape);
	if (it == m_Meshes.end())
		return;

	if (auto dynamicMesh = it->second->AsDynamicMesh()) {
		// The data lock is held by the hook or taken by the adapter
		Util::Adapter::UpdateDynamicData(dynamicMesh, bsDynamicTriShape);
	}
}

void SceneGraph::Update(nvrhi::ICommandList* commandList)
{
	const auto& settings = Scene::GetSingleton()->m_Settings;
	const auto updateStart = std::chrono::high_resolution_clock::now();
	auto phaseStart = updateStart;

	m_LODClipVolume = Util::Adapter::GetShaderManagerLODClipVolume();

	// Raster only runs no SceneTLAS, so nothing calls BuildClusters. Clusters skipped their BLAS work meanwhile: mark
	// them all for a rebuild once a traced mode comes back.
	{
		const bool buildsAccelStructs = settings.GeneralSettings.Mode != Mode::None;
		if (buildsAccelStructs && !m_BuildsAccelStructs) {
			auto markDirty = [](auto& clusters) {
				for (auto& [_, cluster] : clusters)
					cluster->UpdateDirtyFlags(DirtyFlags::Mesh);
			};
			markDirty(m_OwnerClusters);
			markDirty(m_OrphanClusters);
			markDirty(m_SubIndexSegmentClusters);
			markDirty(m_GrassGroupClusters);
		}
		m_BuildsAccelStructs = buildsAccelStructs;
	}

	UpdateLights(commandList);

	const auto timings = settings.DebugSettings.Timings == TimingMode::Extended;
	if (timings) {
		m_UpdateTimings.clear();

		const auto nowTp = std::chrono::high_resolution_clock::now();
		m_UpdateTimings.push_back({"SG::UpdateLights", 0.0f, std::chrono::duration<float, std::milli>(nowTp - phaseStart).count()});
		phaseStart = nowTp;
	}

	{
		std::scoped_lock lock(m_MeshDestroyMutex);
		m_DestroyedMeshesSwap.swap(m_DestroyedMeshes);
	}

	const uint64_t fence = Renderer::GetSingleton()->GetLastSubmittedFence();

	// Defer release until the owning slot's GPU work completes; ProcessPendingMeshDestroys
	// is called from StartExecution() after the per-slot fence resolves.
	for (auto destroyedMesh: m_DestroyedMeshesSwap)
	{
		auto it = m_Meshes.find(destroyedMesh);
		if (it != m_Meshes.end())
			RetireMesh(it, fence);

		m_InstancedData.erase(destroyedMesh);
		{
			std::scoped_lock lock(m_GrassMutex);
			m_GrassShapes.erase(destroyedMesh);
		}
	}

	m_DestroyedMeshesSwap.clear();

	if (timings) {
		const auto nowTp = std::chrono::high_resolution_clock::now();
		m_UpdateTimings.push_back({"SG::DestroyMeshes", 0.0f, std::chrono::duration<float, std::milli>(nowTp - phaseStart).count()});
		phaseStart = nowTp;
	}

	m_CurrentVisible.clear();
	m_CurrentVisible.reserve(m_Meshes.size());

	m_UpdateList.clear();
	m_UpdateList.reserve(m_Meshes.size());

	m_CreateList.clear();
	m_CreateCandidates.clear();

	const auto frameIndex = Renderer::GetSingleton()->GetFrameIndex();

	// Without rays, only the meshes a raster view can draw have to be current. Off screen meshes still cast shadows,
	// so this tests the shadow views too.
	const bool skipUndrawn = !m_BuildsAccelStructs && Scene::GetSingleton()->ApplyRasterCull();
	m_WalkFrame++;

	// Phase A: parallel traversal, collect into update/create lists, skip heavy processing.
	//
	//   1. Open: the main thread opens the top of the tree, breadth first, into ParallelTraversalSeeds branches.
	//   2. Descent: workers walk those branches down to the wide NiNodes (children.size() >=
	//      Constants::ParallelTraversalFanoutThreshold). A wide node isn't walked, its children are listed in
	//      blocks in the worker's slot.
	//   3. Subtrees: workers claim the blocks and walk every child (ProcessSubtree).
	//   4. Serial concat of the slots into the final flat lists.
	//
	// Wide nodes are split because they hold most of the scene (about 12,600 children in an FO4 exterior, with one
	// or two leaves each). Claiming their children in blocks from a few coarse tasks balances the load without
	// swamping the pool's mutexes.
	//
	// The descent used to run on the main thread: 1.35 ms of a 2.1 ms phase on FO4, with every worker idle.
	// Overlapping it with the workers (a queue they consume while it runs) was tried and lost, since it ran ~1.5x
	// slower beside 23 busy workers.
	//
	// Slot ownership: slot 0 belongs to the main thread; ParallelFor tasks use slots taskIdx + 1 (1..numWorkers).
	// One slot == one writer for the whole phase. Slots are padded (see WorkerSlot) so that writers do not share
	// cache lines.
	//
	// Safety: Phase A only reads the scene tree and m_Meshes (m_Meshes.find() concurrent-read; the map
	// is mutated before A by DestroyMeshes and after A by Phase C). No SceneGraph registry is mutated
	// during the phase, and the scene tree / ShadowSceneNode portalGraph are stable while Update() runs.
	// The visitor passes child.get() raw pointers (no NiPointer<> copies, so no atomic refcount churn).
	// All per-worker output vectors have a single writer.
	//
	// Raster only: the walk stops at the placed objects (BSFadeNode) no raster view can see, except for the few
	// revisited this frame. Their meshes are kept in m_OffScreenMeshes meanwhile.
	{
		const size_t numWorkers = std::max<size_t>(1, m_ThreadPool->GetThreadCount());
		// Slots 1..numWorkers for the workers plus slot 0 for the main thread.
		const size_t numSlots = numWorkers + 1;

		if (m_WorkerSlots.size() != numSlots) {
			m_WorkerSlots.resize(numSlots);
			for (auto& slot : m_WorkerSlots) {
				slot.updateList.reserve(256);
				slot.createList.reserve(64);
				slot.currentVisible.reserve(256);
			}
		}

		auto worldRootNode = Util::Adapter::GetWorldRootNode();

		// First person view
		// Why? The first person node is always hidden, except during first person view rendering where it is unhid for culling + rendering
		RE::NiAVObject* firstPersonRoot = m_DrawFirstPerson ? Util::Adapter::GetFirstPerson3D(RE::PlayerCharacter::GetSingleton()) : nullptr;

		// Steps of the phase (extended timings)
		auto stepStart = std::chrono::high_resolution_clock::now();
		auto addStep = [&](const char* name) {
			if (!timings)
				return;

			const auto nowTp = std::chrono::high_resolution_clock::now();
			m_UpdateTimings.push_back({ name, 0.0f, std::chrono::duration<float, std::milli>(nowTp - stepStart).count() });
			stepStart = nowTp;
		};

		ParallelTriShapeWalker walker{ this, firstPersonRoot, skipUndrawn, m_WalkFrame };
		const size_t firstBranch = walker.Open(worldRootNode, m_TraversalBranches);
		addStep("SG::A.Open");

		m_ThreadPool->ParallelFor(m_TraversalBranches.size() - firstBranch, 1, [&](size_t taskIdx, size_t i) {
			walker.Descend(m_TraversalBranches[firstBranch + i], taskIdx + 1);
		});

		m_TraversalBlocks.clear();
		for (auto& slot : m_WorkerSlots) {
			m_TraversalBlocks.insert(m_TraversalBlocks.end(), slot.blocks.begin(), slot.blocks.end());
			slot.blocks.clear();
		}
		addStep("SG::A.Descent");

		m_ThreadPool->ParallelFor(m_TraversalBlocks.size(), 1, [&](size_t taskIdx, size_t i) {
			walker.ProcessBlock(m_TraversalBlocks[i], taskIdx + 1);
		});
		addStep("SG::A.Subtrees");

		// Serial concat into the final flat lists, preserving within-worker DFS order. Phase B/D/G are all
		// order-independent so worker concatenation order does not affect correctness.
		for (auto& slot : m_WorkerSlots) {
			m_UpdateList.insert(m_UpdateList.end(), slot.updateList.begin(), slot.updateList.end());
			m_CreateList.insert(m_CreateList.end(), slot.createList.begin(), slot.createList.end());
			slot.updateList.clear();
			slot.createList.clear();
		}
		addStep("SG::A.Merge");
	}

	if (timings) {
		const auto nowTp = std::chrono::high_resolution_clock::now();
		m_UpdateTimings.push_back({"SG::PhaseA-Traversal", 0.0f, std::chrono::duration<float, std::milli>(nowTp - phaseStart).count()});
		phaseStart = nowTp;
	}

	// The walk reached the mesh through its owner, so its clusters can read the owner this frame
	auto markVisited = [&](BaseMesh* mesh, WorkerSlot& slot) {
		if (auto* cluster = mesh->GetCluster()) {
			cluster->MarkVisited(frameIndex);
			if (cluster->TryQueue())
				slot.queuedClusters.push_back(cluster);
		} else if (auto* subIndexMesh = mesh->AsSubIndexMesh()) {
			subIndexMesh->MarkSegmentsVisited(frameIndex, slot.queuedClusters);
		}
	};

	// Phase B (parallel): update known meshes AND filter new meshes via thread pool (the former C1
	// candidate filtering is folded into this phase)
	{
		const size_t numWorkers = std::max<size_t>(1, m_ThreadPool->GetThreadCount());
		const size_t totalWork = m_UpdateList.size();
		const size_t totalCreate = m_CreateList.size();

		// Skinned mesh updates, summed over the workers (extended timings)
		const bool timeSkins = settings.DebugSettings.Timings == TimingMode::Extended;
		std::atomic<uint64_t> skinNanoseconds{ 0 };
		std::atomic<uint32_t> skinCount{ 0 };

		auto doUpdate = [&](auto& entry, size_t taskIdx) {
			auto& [mesh, refr] = entry;
			mesh->SetLastVisitedFrame(frameIndex);

			if (!mesh->AsSubIndexMesh() && !mesh->AsMultiStreamInstanceMesh()) {
				const bool ownerChanged = mesh->SetOwner(refr);
				auto cluster = mesh->GetCluster();

				if (ownerChanged || !cluster) {
					if (cluster) {
						cluster->RemoveMember(mesh);
					}

					cluster = GetOrCreateCluster(refr, mesh->GetTriShape());
					cluster->AddMember(mesh);
				}
			} else if (auto* subIndexMesh = mesh->AsSubIndexMesh()) {
				// Segment clusters capture the owner at creation; recreate the segments on owner change
				// (Update below rebuilds them), otherwise re-add any detached by Phase D.
				if (subIndexMesh->SetOwner(refr))
					subIndexMesh->DestroyAllSegments();
				else
					subIndexMesh->AttachSegments();
			}

			const bool skipUpdate = skipUndrawn && mesh->CanSkipUpdate();
			if (skipUndrawn)
				mesh->SetClusterBound(mesh->GetLiveClusterBound());

			// Each mesh is visited by one task, which has its list entry to itself
			auto& slot = m_WorkerSlots[taskIdx + 1];
			const uint32_t offScreenIndex = mesh->GetOffScreenIndex();
			if (!skipUpdate) {
				slot.currentVisible.push_back(mesh);
				if (offScreenIndex != UINT32_MAX) {
					m_OffScreenMeshes[offScreenIndex].mesh = nullptr;
					mesh->SetOffScreenIndex(UINT32_MAX);
				}
			} else if (offScreenIndex != UINT32_MAX) {
				auto& offScreen = m_OffScreenMeshes[offScreenIndex];
				offScreen.bound = mesh->GetClusterBound();
				offScreen.expireFrame = m_WalkFrame + Constants::OffScreenRevisitInterval;
			} else {
				slot.offScreen.push_back(mesh);
			}

			if (auto* cluster = mesh->GetCluster()) {
				if (skipUpdate)
					cluster->NotifySkippedMember(mesh->GetClusterBound(), frameIndex);
				else
					cluster->RequestUpdate(frameIndex);
			}

			if (skipUpdate) {
				mesh->SkipUpdate();
				slot.skippedUpdates++;
			} else if (timeSkins && mesh->AsSkinnedMesh()) {
				const auto skinStart = std::chrono::high_resolution_clock::now();
				mesh->Update(commandList);
				skinNanoseconds.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::high_resolution_clock::now() - skinStart).count(), std::memory_order_relaxed);
				skinCount.fetch_add(1, std::memory_order_relaxed);
			} else {
				mesh->Update(commandList);
			}

			// After Update, which can create segments
			markVisited(mesh, slot);

			mesh->SetHidden(false);
			mesh->CommitDirtyFlags();
		};

		const bool renderTreeLOD = settings.ExperimentalSettings.RenderTreeLOD;
		const bool allowInstancedTriShape = renderTreeLOD || settings.ExperimentalSettings.RenderGrass;

		auto doFilter = [&](size_t start, size_t end, eastl::vector<MeshCreateCandidate>& out) {
			for (size_t i = start; i < end; ++i) {
				auto& [bsTriShape, refr] = m_CreateList[i];

				if (!bsTriShape)
					continue;

				if (!Util::Adapter::IsValidTriShape(bsTriShape, allowInstancedTriShape))
					continue;

				const auto& geometryData = Util::Adapter::GetGeometryRuntimeData(bsTriShape);
				auto* shaderProperty = geometryData.shaderProperty;
				if (!shaderProperty)
					continue;

				const auto materialType = static_cast<RE::BSShaderMaterial::Type>(shaderProperty->GetMaterialType());

				const bool isBase = (materialType == RE::BSShaderMaterial::Type::kBase);
				const bool isLightingShader = (materialType == RE::BSShaderMaterial::Type::kLighting);
				const bool isEffectShader = (materialType == RE::BSShaderMaterial::Type::kEffect);
				const bool isWaterShader = (materialType == RE::BSShaderMaterial::Type::kWater);

				// Skip alpha blended effects (particles and effects)
				auto* alphaProperty = geometryData.alphaProperty;
				const bool isAlphaBlend = alphaProperty && Util::Adapter::GetAlphaBlending(alphaProperty);
				bool validEffect = isEffectShader && !isAlphaBlend;

#if defined(FALLOUT4)
				// Glass
				validEffect |= isEffectShader && shaderProperty->flags.all(RE::BSShaderProperty::EShaderPropertyFlag::kEnvMap);
#endif

				// Exclude procedural and displacement water
				if (isWaterShader) {
					auto waterShaderProperty = reinterpret_cast<RE::BSWaterShaderProperty*>(shaderProperty);
#if defined(SKYRIM)
					const auto waterFlags = waterShaderProperty->waterFlags.underlying();

					if (waterFlags & WaterFlags::kProcedural || waterFlags & WaterFlags::kDisplacement)
						continue;
#elif defined(FALLOUT4)
					constexpr std::uint32_t kDisplacement = 0x1;

					if (waterShaderProperty->waterFlags & kDisplacement)
						continue;
#endif
				}

				// Let base pass, we'll filter below
				if (!isBase && !isLightingShader && !validEffect && !isWaterShader)
					continue;

				if (isBase) {
					// We're only interested in Tree LOD and Grass
					const auto shaderPropertyRTTI = shaderProperty->GetRTTI();
					const bool isDistantTree = renderTreeLOD && (shaderPropertyRTTI == Constants::rtti::BSDistantTreeShaderProperty.get());
					const bool isGrass = settings.ExperimentalSettings.RenderGrass && (shaderPropertyRTTI == Constants::rtti::BSGrassShaderProperty.get());

					if (!isDistantTree && !isGrass)
						continue;
				}

				if (Util::Geometry::IsBlocklisted(bsTriShape->name.c_str()))
					continue;

				const bool skinned = Util::Adapter::IsSkinned(geometryData);
				if (!skinned) {
					const auto& trishapeData = Util::Adapter::GetTrishapeRuntimeData(bsTriShape);
					if (trishapeData.vertexCount == 0 || trishapeData.triangleCount == 0)
						continue;
				}

				const auto rendererData = Util::Adapter::GetRendererData(geometryData);
				if (!rendererData)
					continue;

				out.push_back({ bsTriShape, refr });
			}
		};

		m_PerWorkerCreateCandidates.resize(numWorkers);
		for (auto& candidates : m_PerWorkerCreateCandidates)
			candidates.clear();

		if (totalWork > 0) {
			// Mesh work is roughly uniform per item, so a moderate grain is fine.
			m_ThreadPool->ParallelFor(totalWork, 32, [&](size_t taskIdx, size_t i) {
				doUpdate(m_UpdateList[i], taskIdx);
			});
		}

		uint32_t skippedUpdates = 0;
		uint32_t skippedBranches = 0;
		for (auto& slot : m_WorkerSlots) {
			skippedUpdates += slot.skippedUpdates;
			skippedBranches += slot.skippedBranches;
			slot.skippedUpdates = 0;
			slot.skippedBranches = 0;

			m_CurrentVisible.insert(m_CurrentVisible.end(), slot.currentVisible.begin(), slot.currentVisible.end());
			slot.currentVisible.clear();

			for (auto* mesh : slot.offScreen)
				AddOffScreenMesh(mesh, m_WalkFrame);
			slot.offScreen.clear();
		}

		if (timeSkins) {
			logger::info("SG::Walk: {} off screen objects skipped, {} off screen meshes kept, {} new shapes", skippedBranches, m_OffScreenMeshes.size(), totalCreate);
			logger::info("SG::Meshes: {} visited, {} not updated (no raster view can draw them)", totalWork, skippedUpdates);

			m_UpdateTimings.push_back({ "SG::SkinnedMeshes (sum of threads)", 0.0f, static_cast<float>(skinNanoseconds.load()) * 1e-6f });

			if (auto* skinning = Renderer::GetSingleton()->GetRenderGraph()->GetPass<Pass::Skinning>())
				logger::info("SG::SkinnedMeshes: {} updated, {} queued for skinning", skinCount.load(), skinning->GetQueueSize());
		}

		if (totalCreate > 0) {
			// Each task owns one candidate slot (single writer per slot); taskIdx is a scratch-slot
			// index, not a range of inputs.
			m_ThreadPool->ParallelFor(totalCreate, 32, [&](size_t taskIdx, size_t i) {
				doFilter(i, i + 1, m_PerWorkerCreateCandidates[taskIdx]);
			});
		}

		m_CreateCandidates.reserve(m_CreateList.size());
		for (auto& wc : m_PerWorkerCreateCandidates)
			m_CreateCandidates.insert(m_CreateCandidates.end(), wc.begin(), wc.end());
	}

	if (timings) {
		const auto nowTp = std::chrono::high_resolution_clock::now();
		m_UpdateTimings.push_back({"SG::PhaseB-Parallel", 0.0f, std::chrono::duration<float, std::milli>(nowTp - phaseStart).count()});
		phaseStart = nowTp;
	}

#if defined(FALLOUT4)
	// The walk sends shapes whose buffers changed to the create list while their old mesh is still in m_Meshes.
	for (auto& [bsTriShape, refr] : m_CreateList) {
		if (auto it = m_Meshes.find(bsTriShape); it != m_Meshes.end())
			RetireMesh(it, fence);
	}
#endif

	// Phase C (serial): GPU resource creation for validated candidates
	for (auto& [bsTriShape, refr] : m_CreateCandidates) {
		if (auto created = BaseMesh::Create(bsTriShape, commandList)) {
			created->SetOwner(refr);
			auto* createdMesh = created.get();
			bool inserted;
			{
				std::unique_lock lock(m_MeshMapMutex);
				inserted = m_Meshes.emplace(bsTriShape, eastl::move(created)).second;
			}
			if (inserted) {
				auto mesh = createdMesh;

				// Catch a write between the constructor's copy and the insert
				if (auto* dynamicMesh = mesh->AsDynamicMesh())
					Util::Adapter::UpdateDynamicData(dynamicMesh, static_cast<RE::BSDynamicTriShape*>(bsTriShape));

				// SubIndexMesh: not a member of any cluster itself; the K SubIndexSegmentMesh
				// children will be added to their own clusters by SubIndexMesh::Update.
				// MultiStreamInstanceMesh: the per-group children carry the BLASes.
				if (!mesh->AsSubIndexMesh() && !mesh->AsMultiStreamInstanceMesh()) {
					auto* cluster = GetOrCreateCluster(refr, bsTriShape);
					cluster->AddMember(mesh);
				}

				mesh->SetLastVisitedFrame(frameIndex);
				if (skipUndrawn)
					mesh->SetClusterBound(mesh->GetLiveClusterBound());
				mesh->Update(commandList);
				markVisited(mesh, m_WorkerSlots[0]);
				mesh->CommitDirtyFlags();
				m_CurrentVisible.push_back(mesh);
			}
		}
	}

	// Baked per-group grass meshes (not part of the traversal).
	if (settings.ExperimentalSettings.RenderGrass)
		UpdateGrassMeshes(commandList);

	if (timings) {
		const auto nowTp = std::chrono::high_resolution_clock::now();
		m_UpdateTimings.push_back({"SG::PhaseC-Create", 0.0f, std::chrono::duration<float, std::milli>(nowTp - phaseStart).count()});
		phaseStart = nowTp;
	}

	// Phase D: Hide meshes whose trishapes were not visited by the traversal this frame, unless the walk skipped them
	// for being off screen. Nothing here may read the owner or the shape of a mesh that wasn't visited.
	{
		uint32_t numHidden = UpdateOffScreenMeshes(skipUndrawn);

		for (auto& mesh : m_PreviousVisible) {
			if (mesh->GetLastVisitedFrame() == frameIndex)
				continue;

			// Retired since
			if (!mesh->GetTriShape())
				continue;

			if (skipUndrawn && mesh->CanStayOffScreen() && !Scene::GetSingleton()->IsVisibleToRaster(mesh->GetClusterBound())) {
				mesh->Suspend();
				AddOffScreenMesh(mesh, m_WalkFrame - 1);
			} else {
				HideMesh(mesh);
				numHidden++;
			}
		}

		if (timings && numHidden > 0)
			logger::info("SG::Hide: {} meshes hidden", numHidden);
	}

	m_PreviousVisible.swap(m_CurrentVisible);

	if (timings) {
		const auto nowTp = std::chrono::high_resolution_clock::now();
		m_UpdateTimings.push_back({"SG::PhaseD-Hide", 0.0f, std::chrono::duration<float, std::milli>(nowTp - phaseStart).count()});
		phaseStart = nowTp;
	}

	// Phase E: Material flush
	m_MaterialManager->Flush(commandList);

	if (timings) {
		const auto nowTp = std::chrono::high_resolution_clock::now();
		m_UpdateTimings.push_back({"SG::PhaseE-MaterialFlush", 0.0f, std::chrono::duration<float, std::milli>(nowTp - phaseStart).count()});
		phaseStart = nowTp;
	}

	// Phase F: Drop clusters whose meshes were all removed (BLASCluster::RemoveMember reports them).
	// Every other cluster stays in m_AllClusters from one frame to the next.
	for (auto& slot : m_WorkerSlots) {
		m_QueuedClusters.insert(m_QueuedClusters.end(), slot.queuedClusters.begin(), slot.queuedClusters.end());
		slot.queuedClusters.clear();
	}

	RegisterClusters();

	auto removeEmptyClusters = [this](auto& clusters) {
		for (auto it = clusters.begin(); it != clusters.end(); ) {
			if (it->second->Empty()) {
				UnregisterCluster(it->second.get());
				it = clusters.erase(it);
			} else {
				++it;
			}
		}
	};
	if (m_HasEmptyClusters.exchange(false, std::memory_order_relaxed)) {
		m_QueuedClusters.erase(
			eastl::remove_if(m_QueuedClusters.begin(), m_QueuedClusters.end(), [](const BLASCluster* cluster) { return cluster->Empty(); }),
			m_QueuedClusters.end());

		for (auto& cluster : m_RemovedClusters)
			UnregisterCluster(cluster.get());
		m_RemovedClusters.clear();

		removeEmptyClusters(m_OwnerClusters);
		removeEmptyClusters(m_OrphanClusters);
		removeEmptyClusters(m_SubIndexSegmentClusters);
		removeEmptyClusters(m_GrassGroupClusters);
	}

	if (timings) {
		const auto nowTp = std::chrono::high_resolution_clock::now();
		m_UpdateTimings.push_back({"SG::PhaseF-DropClusters", 0.0f, std::chrono::duration<float, std::milli>(nowTp - phaseStart).count()});
		phaseStart = nowTp;
	}

	// Phase G (parallel): per-cluster counts, a serial prefix-sum to assign offsets, then a parallel
	// fill of the remap/instance data. No global lock is needed: offsets are assigned on the main
	// thread between two lock-free parallel passes.
	{
		// Steps of the phase (extended timings)
		auto stepStart = std::chrono::high_resolution_clock::now();
		auto addStep = [&](const char* name) {
			if (!timings)
				return;

			const auto nowTp = std::chrono::high_resolution_clock::now();
			m_UpdateTimings.push_back({ name, 0.0f, std::chrono::duration<float, std::milli>(nowTp - stepStart).count() });
			stepStart = nowTp;
		};

		// Grass isn't part of the walk
		if (skipUndrawn) {
			for (auto& [_, cluster] : m_GrassGroupClusters) {
				cluster->MarkVisited(frameIndex);
				cluster->RequestUpdate(frameIndex);
				if (cluster->TryQueue())
					m_QueuedClusters.push_back(cluster.get());
			}
		}

		const size_t totalClusters = m_AllClusters.size();
		const auto& clustersToUpdate = skipUndrawn ? m_QueuedClusters : m_AllClusters;
		addStep("SG::G.List");

		{
			// Pass 1 (parallel): each cluster computes its counts (transform/light data, desc counts).
			// cluster->Update() runs concurrently for distinct clusters; it may only touch cluster-local
			// state and thread-safe managers (see the contract on BLASCluster::Update()).
			m_ThreadPool->ParallelFor(clustersToUpdate.size(), 32, [&](size_t taskIdx, size_t i) {
				auto* cluster = clustersToUpdate[i];
				auto& slot = m_WorkerSlots[taskIdx + 1];

				const bool visited = !skipUndrawn || cluster->WasVisited(frameIndex);
				if (skipUndrawn && (visited ? cluster->CanSkipUpdate(frameIndex) : !cluster->IsDirty())) {
					slot.skippedUpdates++;
					return;
				}

				const uint32_t meshCount = visited ? cluster->Update() : cluster->UpdateUnvisited();
				const uint32_t instanceCount = meshCount ? cluster->GetInstanceCount() : 0;

				auto& work = m_ClusterWork[cluster->m_WorkIndex];
				if (work.meshCount != meshCount || work.instanceCount != instanceCount) {
					work.meshCount = meshCount;
					work.instanceCount = instanceCount;
					work.changed = true;
					slot.clusterLayoutChanged = true;
				} else if (cluster->HasInstanceChanged()) {
					work.changed = true;
				}

				if (work.changed)
					slot.clusterWrites.push_back(cluster->m_WorkIndex);
			});
			addStep("SG::G.Update");

			m_ClusterWrites.clear();
			uint32_t skippedUpdates = 0;
			for (auto& slot : m_WorkerSlots) {
				skippedUpdates += slot.skippedUpdates;
				slot.skippedUpdates = 0;

				m_ClusterLayoutChanged |= slot.clusterLayoutChanged;
				slot.clusterLayoutChanged = false;

				m_ClusterWrites.insert(m_ClusterWrites.end(), slot.clusterWrites.begin(), slot.clusterWrites.end());
				slot.clusterWrites.clear();
			}
			const size_t numUpdated = clustersToUpdate.size() - skippedUpdates;

			for (auto* cluster : m_QueuedClusters)
				cluster->m_Queued.store(false, std::memory_order_relaxed);
			m_QueuedClusters.clear();

			// Pass 2 (serial): prefix-sum assigns each valid cluster its mesh/instance base offsets. They stay the same
			// for as long as the clusters and their counts do.
			const bool assignOffsets = m_ClusterLayoutChanged;
			if (assignOffsets) {
				m_ClusterLayoutChanged = false;
				m_ClusterWrites.clear();
				m_NumMeshes = 0;
				m_NumInstances = 0;
				bool reportedMeshLimit = false;
				bool reportedInstanceLimit = false;

				for (size_t i = 0; i < totalClusters; ++i) {
					auto& work = m_ClusterWork[i];
					const uint32_t meshCount = work.meshCount;
					const uint32_t instCount = work.instanceCount;

					if (meshCount == 0 || instCount == 0) {
						work.firstMesh = UINT32_MAX;
						work.firstInstance = UINT32_MAX;
						continue;
					}

					const bool meshLimit = m_NumMeshes + meshCount > Constants::NUM_MESHES_MAX;
					const bool instanceLimit = !meshLimit && m_NumInstances + instCount > Constants::NUM_INSTANCES_MAX;
					if (meshLimit || instanceLimit) {
						m_AllClusters[i]->SetValid(false);
						work.firstMesh = UINT32_MAX;
						work.firstInstance = UINT32_MAX;

						// Try again next frame
						m_ClusterLayoutChanged = true;

						if (meshLimit && !reportedMeshLimit) {
							logger::critical("SceneGraph::Update - Mesh capacity ({}) reached; omitting a cluster with {} mesh entries.", Constants::NUM_MESHES_MAX, meshCount);
							reportedMeshLimit = true;
						}
						if (instanceLimit && !reportedInstanceLimit) {
							logger::critical("SceneGraph::Update - Instance capacity ({}) reached; omitting a cluster with {} instances.", Constants::NUM_INSTANCES_MAX, instCount);
							reportedInstanceLimit = true;
						}
						continue;
					}

					if (work.changed || work.firstMesh != m_NumMeshes || work.firstInstance != m_NumInstances)
						m_ClusterWrites.push_back(static_cast<uint32_t>(i));

					work.firstMesh = m_NumMeshes;
					work.firstInstance = m_NumInstances;
					m_NumMeshes += meshCount;
					m_NumInstances += instCount;
				}
			}

#if !defined(NDEBUG)
			// Debug: assigned ranges must be contiguous, non-overlapping, and cover the totals exactly.
			// This is the invariant that replaced the reservation mutex, so make it easy to diagnose.
			{
				uint32_t meshCursor = 0;
				uint32_t instCursor = 0;
				for (const auto& w : m_ClusterWork) {
					if (w.firstMesh == UINT32_MAX)
						continue;
					assert(w.firstMesh == meshCursor);
					assert(w.firstInstance == instCursor);
					meshCursor += w.meshCount;
					instCursor += w.instanceCount;
				}
				assert(meshCursor == m_NumMeshes);
				assert(instCursor == m_NumInstances);
			}
#endif

			addStep("SG::G.Assign");

			// Pass 3 (parallel): write remap entries and instance data into the disjoint assigned ranges, for the
			// clusters whose data isn't already there from last frame.
			m_ThreadPool->ParallelFor(m_ClusterWrites.size(), 32, [&](size_t, size_t writeIndex) {
				const uint32_t i = m_ClusterWrites[writeIndex];
				auto& work = m_ClusterWork[i];
				work.changed = false;

				// Nothing to draw
				if (work.firstMesh == UINT32_MAX)
					return;

				auto* cluster = m_AllClusters[i];
				const uint32_t meshCount = work.meshCount;
				const uint32_t instanceIndex = work.firstInstance;

				// Write remap entries: packed (instanceID << 16) | geometrySlot into the ByteAddress remap buffer
				const auto& geometrySlots = cluster->GetGeometrySlots();
				for (uint32_t j = 0; j < meshCount; j++) {
					const uint32_t remapIdx = work.firstMesh + j;
					m_MeshSlotRemapData[remapIdx] = static_cast<uint32_t>(geometrySlots[j]) | (instanceIndex << 16);
				}

				cluster->SetInstanceIndex(instanceIndex);
				cluster->WriteInstanceData(work.firstMesh, meshCount, &m_InstanceData[instanceIndex], &m_InstanceBounds[instanceIndex]);
			});
			addStep("SG::G.Write");

			if (settings.DebugSettings.Timings == TimingMode::Extended)
				logger::info("SG::Clusters: {} total, {} updated, {} rewritten{}", totalClusters, numUpdated, m_ClusterWrites.size(), assignOffsets ? ", offsets assigned" : "");
		}
	}

	if (timings) {
		const auto nowTp = std::chrono::high_resolution_clock::now();
		m_UpdateTimings.push_back({"SG::PhaseG-ClusterUpdate", 0.0f, std::chrono::duration<float, std::milli>(nowTp - phaseStart).count()});
		phaseStart = nowTp;
	}

	if (m_NumMeshes > 0) {
		// Write remap data: contiguous uint2 entries at the start of the remap buffer
		commandList->writeBuffer(m_MeshSlotRemapBuffer.current(), m_MeshSlotRemapData.data(), m_NumMeshes * 4ull, 0);
	}

	if (m_NumInstances > 0) {
		commandList->writeBuffer(GetInstanceBuffer(), m_InstanceData.data(), m_NumInstances * sizeof(InstanceData));
		commandList->writeBuffer(GetInstanceBoundBuffer(), m_InstanceBounds.data(), m_NumInstances * sizeof(float4));
	}

	m_MeshManager->Flush(commandList);

	if (timings) {
		const auto nowTp = std::chrono::high_resolution_clock::now();
		m_UpdateTimings.push_back({"SG::BufferWrites", 0.0f, std::chrono::duration<float, std::milli>(nowTp - phaseStart).count()});

		const auto totalEnd = std::chrono::high_resolution_clock::now();
		m_UpdateTimings.push_back({"SG::Total", 0.0f, std::chrono::duration<float, std::milli>(totalEnd - updateStart).count()});
	}
}

bool SceneGraph::HasVisibleMesh(RE::BSGeometry* geometry) const
{
	// Key only, never dereferenced as a tri shape
	const auto it = m_Meshes.find(reinterpret_cast<RE::BSTriShape*>(geometry));
	return it != m_Meshes.end() && it->second && !it->second->IsHidden();
}

bool SceneGraph::TryMaintenanceRebuild(uint64_t frameIndex)
{
	if (frameIndex != m_LastMaintenanceFrame) {
		m_LastMaintenanceFrame = frameIndex;
		m_MaintenanceRebuildsThisFrame = 0;
	}

	if (m_MaintenanceRebuildsThisFrame < Constants::MAX_BLAS_MAINTENANCE_REBUILDS_PER_FRAME) {
		m_MaintenanceRebuildsThisFrame++;
		return true;
	}

	return false;
}

template <typename Key, typename Map>
BLASCluster* SceneGraph::GetOrCreateClusterImpl(Map& a_map, std::shared_mutex& a_mutex, Key a_key, RE::TESObjectREFR* a_owner)
{
	{
		std::shared_lock lock(a_mutex);

		auto it = a_map.find(a_key);

		if (it != a_map.end())
			return it->second.get();
	}

	BLASCluster* result = nullptr;
	{
		std::unique_lock lock(a_mutex);

		auto [it, inserted] = a_map.try_emplace(a_key, nullptr);

		if (inserted) {
			if constexpr (std::is_same_v<Key, RE::BSTriShape*>) {
				if (Util::Adapter::AsMultiStreamInstanceTriShape(a_key))
					it->second = eastl::make_unique<BLASInstanceCluster>(a_owner);
				else
					it->second = eastl::make_unique<BLASCluster>(a_owner);
			} else
				it->second = eastl::make_unique<BLASCluster>(a_owner);
		}

		result = it->second.get();
		if (inserted)
			AddNewCluster(result);
	}

	return result;
}

BLASCluster* SceneGraph::GetOrCreateCluster(RE::TESObjectREFR* owner, RE::BSTriShape* bsTriShape)
{
	return owner
		? GetOrCreateClusterImpl(m_OwnerClusters, m_OwnerClusterMutex, owner, owner)
		: GetOrCreateClusterImpl(m_OrphanClusters, m_OrphanClusterMutex, bsTriShape, nullptr);
}

BLASCluster* SceneGraph::GetOrCreateSegmentCluster(SubIndexSegmentMesh* segment, RE::TESObjectREFR* owner)
{
	{
		std::shared_lock lock(m_SegmentClusterMutex);

		auto it = m_SubIndexSegmentClusters.find(segment);
		if (it != m_SubIndexSegmentClusters.end())
			return it->second.get();
	}

	BLASCluster* result = nullptr;
	{
		std::unique_lock lock(m_SegmentClusterMutex);

		auto [it, inserted] = m_SubIndexSegmentClusters.try_emplace(segment, nullptr);
		if (inserted)
			it->second = eastl::make_unique<BLASCluster>(owner);

		result = it->second.get();
		if (inserted)
			AddNewCluster(result);
	}

	return result;
}

void SceneGraph::RemoveSegmentCluster(SubIndexSegmentMesh* segment)
{
	std::unique_lock lock(m_SegmentClusterMutex);

	auto it = m_SubIndexSegmentClusters.find(segment);
	if (it == m_SubIndexSegmentClusters.end())
		return;

	// Gone from the map at once, since a new segment can get the same address
	{
		std::scoped_lock listLock(m_ClusterListMutex);
		m_RemovedClusters.push_back(eastl::move(it->second));
	}
	m_SubIndexSegmentClusters.erase(it);
	MarkEmptyClusters();
}

void SceneGraph::BuildClusters(nvrhi::ICommandList* commandList)
{
	// Visit every cluster with pending dirty flags. Flags are set on membership changes (Mesh) and
	// mesh flag commits, and only cleared inside BuildUpdate - so non-None always means a build is
	// needed. m_AllClusters was rebuilt in Phase G after empty clusters were dropped. The scan runs
	// on the render thread after Phase WaitAll, so flags are not being written.
	for (auto* cluster : m_AllClusters)
		if (cluster->m_DirtyFlags != DirtyFlags::None)
			cluster->BuildUpdate(this);

	// BuildUpdate only queues builds; record them as one batch before the TLAS build reads them.
	m_BLASManager->SubmitBuilds(commandList);
}

void SceneGraph::ReleaseTexture(RE::BSGraphics::Texture* texture)
{
	// Created in Initialize, which can run after the renderer is up
	if (!m_TextureManager)
		return;

	m_TextureManager->ReleaseTexture(texture);
}

void SceneGraph::ReleaseTexture(ID3D11Resource* d3d11Resource)
{
	if (!m_TextureManager)
		return;

	m_TextureManager->ReleaseTexture(d3d11Resource);

#if defined(FALLOUT4)
	MaterialTexture::OnResourceReleased(static_cast<ID3D11Texture2D*>(d3d11Resource));
#endif
}

void SceneGraph::OnMaterialTexturesLoaded(RE::BSShaderMaterial* shaderMaterial)
{
	if (m_MaterialManager)
		m_MaterialManager->OnTexturesLoaded(shaderMaterial);
}

void SceneGraph::ProcessPendingMeshDestroys(uint64_t completedFence)
{
	m_PendingMeshDestroy.erase(
		eastl::remove_if(m_PendingMeshDestroy.begin(), m_PendingMeshDestroy.end(),
			[completedFence](const PendingDestroy& p) { return p.fenceValue <= completedFence; }),
		m_PendingMeshDestroy.end());

	m_BLASManager->ProcessPendingReleases(completedFence, Renderer::GetSingleton()->GetFrameIndex());
}

void SceneGraph::GetPendingMeshMemoryStats(uint32_t& outPendingCount, uint64_t& outPendingBytes) const
{
	outPendingCount = static_cast<uint32_t>(m_PendingMeshDestroy.size());
	outPendingBytes = 0;
	BaseMesh::OwnedBufferStats stats{};
	for (const auto& p : m_PendingMeshDestroy) {
		if (p.mesh) {
			p.mesh->CollectOwnedBuffers(stats);
		}
	}
	outPendingBytes = stats.skinnedLiveVertexBytes + stats.skinnedPrevPositionBytes +
	                  stats.dynamicLiveBytes + stats.dynamicOriginalBytes +
	                  stats.landLODLiveVertexBytes +
	                  stats.treeAnimLiveVertexBytes + stats.treeAnimPrevPositionBytes +
	                  stats.animatedPositionBytes + stats.grassWindPositionBytes;
}

uint32_t SceneGraph::AllocateMeshIndex()
{
	return m_MeshManager->AllocateMeshIndex();
}

uint32_t SceneGraph::AllocateGeometryIndex()
{
	return m_MeshManager->AllocateGeometryIndex();
}

void SceneGraph::WriteTransformData(uint32_t index, const float3x4& transform, const float3x4& prevTransform)
{
	m_MeshManager->WriteTransformData(index, transform, prevTransform);
}

InstancedData* SceneGraph::GetOrCreateInstancedData(RE::BSTriShape* a_geometry)
{
	auto& entry = m_InstancedData[a_geometry];
	if (!entry)
		entry = eastl::make_unique<InstancedData>();
	return entry.get();
}

#if defined(SKYRIM)
void SceneGraph::UpdateInstancedData(RE::BSMultiStreamInstanceTriShape* a_geometry, uint32_t a_count, const void* a_data, uint32_t a_strideBytes)
{
	auto* data = GetOrCreateInstancedData(a_geometry);

	eastl::vector<InstancedData::Instance> parsed;
	if (a_data && a_count > 0 && a_strideBytes > 0)
	{
		parsed.reserve(a_count);

		for (uint32_t i = 0; i < a_count; ++i)
		{
			const auto* instance = static_cast<const uint8_t*>(a_data) + static_cast<size_t>(i) * a_strideBytes;

			half3 position;
			std::memcpy(&position, instance + 0, sizeof(half3));

			half scale;
			std::memcpy(&scale, instance + 6, sizeof(half));

			half cosZ;
			std::memcpy(&cosZ, instance + 8, sizeof(half));

			half sinZ;
			std::memcpy(&sinZ, instance + 10, sizeof(half));

			half alpha;
			std::memcpy(&alpha, instance + 12, sizeof(half));

			parsed.push_back({
				float3(static_cast<float>(position.x), static_cast<float>(position.y), static_cast<float>(position.z)),
				static_cast<float>(scale),
				static_cast<float>(cosZ),
				static_cast<float>(sinZ),
				static_cast<float>(alpha)
			});
		}
	}

	if (parsed != data->instances)
	{
		data->instances = eastl::move(parsed);
		data->changed = true;
	}
}

void SceneGraph::ClearInstancedData(RE::BSMultiStreamInstanceTriShape* a_geometry)
{
	auto it = m_InstancedData.find(a_geometry);
	if (it == m_InstancedData.end())
		return;

	// Keep the entry allocated: the owning InstancedMesh holds a raw pointer to it. Clearing the
	// vector and flagging the change lets the mesh rebuild to empty on its next Update.
	it->second->instances.clear();
	it->second->changed = true;
}

void SceneGraph::AddGrassGroup(RE::BSMultiStreamInstanceTriShape* a_geometry, RE::BSMultiStreamInstanceTriShape::InstanceGroup* a_instanceGroup)
{
	if (!a_geometry || !a_instanceGroup || !a_instanceGroup->vertexBuffer)
		return;

	const void* records = a_instanceGroup->vertexBuffer->m_data;
	const uint32_t count = a_instanceGroup->instanceCount;
	// CommonLibSSE-NG declares BSGraphics::VertexBuffer::byteWidth as size_t, but the engine's
	// CreateVertexBuffer (SE 75502, AE 77293) only writes a 32-bit uint32_t at offset +0x10,
	// leaving the upper 32 bits at +0x14 as uninitialized heap bytes.
	const uint32_t byteWidth = static_cast<uint32_t>(a_instanceGroup->vertexBuffer->byteWidth);
	if (!records || count == 0 || byteWidth == 0)
		return;

	const uint32_t recordSize = byteWidth / count;
	if (recordSize == 0)
		return;

	std::scoped_lock lock(m_GrassMutex);

	auto& state = m_GrassShapes[a_geometry];
	auto& group = state.groups[state.nextGroupKey++];

	group.instanceGroup = a_instanceGroup;
	group.count = count;
	group.recordSize = static_cast<uint16_t>(recordSize);
	group.serial = m_NextGrassGroupSerial++;
	group.records.resize(static_cast<size_t>(count) * recordSize);
	std::memcpy(group.records.data(), records, group.records.size());

	++state.version;
}

void SceneGraph::RemoveGrassGroup(RE::BSMultiStreamInstanceTriShape* a_geometry, RE::BSMultiStreamInstanceTriShape::InstanceGroup* a_instanceGroup)
{
	if (!a_geometry || !a_instanceGroup)
		return;

	std::scoped_lock lock(m_GrassMutex);

	auto it = m_GrassShapes.find(a_geometry);
	if (it == m_GrassShapes.end())
		return;

	bool removed = false;
	for (auto groupIt = it->second.groups.begin(); groupIt != it->second.groups.end(); ) {
		if (groupIt->second.instanceGroup == a_instanceGroup) {
			groupIt = it->second.groups.erase(groupIt);
			removed = true;
		}
		else {
			++groupIt;
		}
	}

	if (removed) {
		++it->second.version;
	}
}
#endif

BLASCluster* SceneGraph::GetOrCreateGrassCluster(uint64_t a_serial)
{
	auto [it, inserted] = m_GrassGroupClusters.try_emplace(a_serial, nullptr);
	if (inserted) {
		it->second = eastl::make_unique<BLASCluster>(nullptr);
		AddNewCluster(it->second.get());
	}

	return it->second.get();
}

void SceneGraph::UpdateGrassMeshes(nvrhi::ICommandList* commandList)
{
	struct PendingBuild
	{
		uint64_t serial;
		RE::BSTriShape* shape;
		GrassGroup group;
	};

	eastl::vector<PendingBuild> toBuild;
	eastl::unordered_set<uint64_t> live;

	// Snapshot under the capture mutex; meshes/groups are otherwise render-thread only.
	// Groups are only baked for shapes whose MultiStreamInstanceMesh parent was created by the traversal.
	{
		std::scoped_lock lock(m_GrassMutex);

		for (auto& [shape, state] : m_GrassShapes) {
			const auto parentIt = m_Meshes.find(shape);
			const bool hasVisibleParent = (parentIt != m_Meshes.end()) && parentIt->second->AsMultiStreamInstanceMesh() && !parentIt->second->IsHidden();

			for (auto& [key, group] : state.groups) {
				if (!hasVisibleParent)
					continue;

				live.insert(group.serial);

				if (!m_GrassGroupMeshes.contains(group.serial))
					toBuild.push_back({ group.serial, shape, group });
			}
		}
	}

	// Destroy meshes whose source group no longer exists. Phase F drops their clusters.
	for (auto it = m_GrassGroupMeshes.begin(); it != m_GrassGroupMeshes.end(); ) {
		if (!live.contains(it->first)) {
			if (auto* cluster = it->second->GetCluster())
				cluster->RemoveMember(it->second.get());

			it->second->OnDestroy();
			m_PendingMeshDestroy.push_back({ eastl::move(it->second), Renderer::GetSingleton()->GetLastSubmittedFence() });
			it = m_GrassGroupMeshes.erase(it);
		}
		else {
			++it;
		}
	}

	// Bake newly captured groups into world-space meshes.
	for (auto& build : toBuild)
	{
		if (!build.shape)
			continue;

		// Only the 32-byte generated layout is decoded for now.
		if (build.group.recordSize != sizeof(RE::GrassInstanceData)) {
			continue;
		}

		const auto* records = reinterpret_cast<const RE::GrassInstanceData*>(build.group.records.data());
		eastl::vector<RE::GrassInstanceData> instances(records, records + build.group.count);

		const auto& geometryData = Util::Adapter::GetGeometryRuntimeData(build.shape);
		auto* shaderProperty = geometryData.shaderProperty;
		const bool uniformScale = shaderProperty && shaderProperty->flags.all(RE::BSShaderProperty::EShaderPropertyFlag::kUniformScale);

		auto mesh = eastl::make_unique<MergedInstanceMesh>(build.shape, instances, uniformScale, commandList);
		if (!mesh->IsReady() || mesh->GetGeometryEntries().empty()) {
			logger::warn("[Grass] MergedInstanceMesh empty or not ready for shape={:p}", fmt::ptr(build.shape));
			continue;
		}

		auto* rawMesh = mesh.get();
		auto* cluster = GetOrCreateGrassCluster(build.serial);
		cluster->AddMember(rawMesh);

		rawMesh->Update(commandList);
		rawMesh->CommitDirtyFlags();

		m_GrassGroupMeshes.emplace(build.serial, eastl::move(mesh));
	}

	// Grass wind animates the live groups each frame (VertexAnimation + BLAS refit).
	const auto windFrame = MergedInstanceMesh::GetWindFrame();
	for (auto& [serial, groupMesh] : m_GrassGroupMeshes) {
		static_cast<MergedInstanceMesh*>(groupMesh.get())->UpdateWind(windFrame);
		groupMesh->CommitDirtyFlags();
	}
}
