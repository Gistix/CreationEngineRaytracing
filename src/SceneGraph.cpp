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
	auto* sunShadowLight = reinterpret_cast<RE::BSShadowLight*>(mainSSNRuntimeData.sunShadowDirLight);
#elif defined(FALLOUT4)
	auto& activeLights = shadowSceneNode->nonShadowLights;
	auto& activeShadowLights = shadowSceneNode->shadowLights;
#endif

	m_ShadowMaskChannels.fill(ShadowMaskChannel::Unused);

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

			const auto maskIndex = shadowLight->GetRuntimeData().maskIndex;

			if (maskIndex == 255)
				light.m_Active = false;
			else if (maskIndex < ShadowMaskChannel::Count)
				m_ShadowMaskChannels[maskIndex] = shadowLight == sunShadowLight ? ShadowMaskChannel::Directional : numLights;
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
				lightData.ConeExponent = bsLight->cone.exponent;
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

#if defined(SKYRIM)
	// The sun's shadow light may not be tracked as an active light; its mask channel is still the sun's.
	if (sunShadowLight) {
		const auto maskIndex = sunShadowLight->GetRuntimeData().maskIndex;
		if (maskIndex < ShadowMaskChannel::Count)
			m_ShadowMaskChannels[maskIndex] = ShadowMaskChannel::Directional;
	}
#elif defined(FALLOUT4)
	// Only the sun: local lights keep their shadow maps, which the game applies light by light
	m_ShadowMaskChannels[0] = ShadowMaskChannel::Directional;
#endif

	commandList->writeBuffer(GetLightBuffer(), m_LightData.data(), numLights * sizeof(LightData));

	if (Scene::GetSingleton()->m_Settings.ReSTIRDI.Enabled)
		commandList->writeBuffer(GetLightRemapBuffer(), m_LightRemapData.data(), sizeof(m_LightRemapData));
}

void SceneGraph::OnDestroy(RE::BSTriShape* bsTriShape)
{
	{
		std::scoped_lock lock(m_GrassMutex);
		m_GrassShapes.erase(bsTriShape);
#if defined(FALLOUT4)
		m_FarGrassShapes.erase(bsTriShape);
#endif
	}
	std::scoped_lock lock(m_MeshDestroyMutex);
	m_DestroyedMeshes.push_back(bsTriShape);
}

void SceneGraph::RetireMesh(decltype(m_Meshes)::iterator it, uint64_t fence)
{
	auto* mesh = it->second.get();
	mesh->OnDestroy();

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

	m_NumMeshes = 0;
	m_NumInstances = 0;

	m_CurrentVisible.clear();
	m_CurrentVisible.reserve(m_Meshes.size());

	m_UpdateList.clear();
	m_UpdateList.reserve(m_Meshes.size());

	m_CreateList.clear();
	m_CreateCandidates.clear();

	const auto frameIndex = Renderer::GetSingleton()->GetFrameIndex();

	// Phase A: Parallel recursive traversal — collect into update/create lists, skip heavy processing.
	//
	// Replaces the previous serial walk + the (now-removed) Phase 0 FadeNode collection. Strategy:
	//
	//   1. Serial descent (ParallelTriShapeWalker::walk) walks the tree top-down. Below any wide NiNode
	//      (children.size() >= Constants::ParallelTraversalFanoutThreshold) we do NOT recurse into its
	//      children; instead each child (with its propagated parentRefr) is appended to a flat
	//      `forkedChildren` accumulator. We continue descending through other sub-threshold subtrees to
	//      discover more wide fan-outs.
	//      - Leaves reached during this serial descent are routed directly into per-worker slot 0 (no
	//        concurrent writers since the worker tasks haven't been dispatched yet).
	//   2. After walk returns, ParallelFor claims the accumulated subtrees in blocks (dynamic load
	//      balancing) and calls ProcessSubtree on each, pushing results into the task's own slot.
	//   3. WaitAll (inside ParallelFor), then serial concat into the final flat lists.
	//
	// Why not per-child fork: the wide NiNode in a typical Skyrim frame has ~1,254 BSFadeNode children;
	// each child subtree contains ~2 leaves (the typical fade-pair). Forking 1,254 tasks swamps the pool
	// with mutex-protected Enqueue/TryPop churn and net regresses vs serial. Claiming subtrees in blocks
	// from a few coarse tasks preserves load balance without that churn, and each task owns its output
	// slot, so there is no push_back race.
	//
	// Slot ownership: slot 0 is permanently owned by the serial descent above; ParallelFor tasks use
	// slots taskIdx + 1 (1..numWorkers). One slot == one writer for the whole phase. Slots are padded
	// (see WorkerSlot) so that writers do not share cache lines.
	//
	// Overlapping the descent with the workers (a queue they consume while the walk runs) was tried on
	// FO4 and lost: the descent ran ~1.5x slower beside 23 busy workers and Phase A got slower overall.
	//
	// Safety: Phase A only reads the scene tree and m_Meshes (m_Meshes.find() concurrent-read; the map
	// is mutated before A by DestroyMeshes and after A by Phase C). No SceneGraph registry is mutated
	// during the phase, and the scene tree / ShadowSceneNode portalGraph are stable while Update() runs.
	// The visitor passes child.get() raw pointers (no NiPointer<> copies, so no atomic refcount churn).
	// All per-worker output vectors have a single writer.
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

		// Flat accumulator of wide-NiNode children to be chunked across workers post-descent.
		// Each entry is a (child object, propagated parentRefr) ready to be handed to ProcessSubtree.
		m_ForkedChildren.clear();

		ParallelTriShapeWalker walker{ this, &m_ForkedChildren, firstPersonRoot };
		walker.Walk(worldRootNode);

		// Traversal cost per subtree varies, so use a small grain. Output slot = taskIdx + 1 (slot 0
		// reserved for the serial walk above).
		const size_t totalForked = m_ForkedChildren.size();
		m_ThreadPool->ParallelFor(totalForked, 16, [&](size_t taskIdx, size_t i) {
			auto& [child, refr] = m_ForkedChildren[i];
			walker.ProcessSubtree(child, refr, taskIdx + 1);
		});

		// Serial concat into the final flat lists, preserving within-worker DFS order. Phase B/D/G are all
		// order-independent so worker concatenation order does not affect correctness.
		for (auto& slot : m_WorkerSlots) {
			m_UpdateList.insert(m_UpdateList.end(), slot.updateList.begin(), slot.updateList.end());
			m_CreateList.insert(m_CreateList.end(), slot.createList.begin(), slot.createList.end());
			m_CurrentVisible.insert(m_CurrentVisible.end(), slot.currentVisible.begin(), slot.currentVisible.end());
			slot.updateList.clear();
			slot.createList.clear();
			slot.currentVisible.clear();
		}
	}

	if (timings) {
		const auto nowTp = std::chrono::high_resolution_clock::now();
		m_UpdateTimings.push_back({"SG::PhaseA-Traversal", 0.0f, std::chrono::duration<float, std::milli>(nowTp - phaseStart).count()});
		phaseStart = nowTp;
	}

	// Phase B (parallel): update known meshes AND filter new meshes via thread pool (the former C1
	// candidate filtering is folded into this phase)
	{
		const size_t numWorkers = std::max<size_t>(1, m_ThreadPool->GetThreadCount());
		const size_t totalWork = m_UpdateList.size();
		const size_t totalCreate = m_CreateList.size();

		auto doUpdate = [&](auto& entry) {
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

			mesh->Update(commandList);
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

#if defined(FALLOUT4)
				// Grass uses a lighting material here, so it isn't covered by the base check below
				if (Util::Adapter::AsMultiStreamInstanceTriShape(bsTriShape)) {
					const bool isGrass = shaderProperty->GetRTTI() == Constants::rtti::BSGrassShaderProperty.get();
					if (!isGrass || !settings.ExperimentalSettings.RenderGrass)
						continue;
				}
#endif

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
			m_ThreadPool->ParallelFor(totalWork, 32, [&](size_t, size_t i) {
				doUpdate(m_UpdateList[i]);
			});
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
		if (auto it = m_Meshes.find(bsTriShape); it != m_Meshes.end()) {
			// The groups' merged meshes read the shape's buffers too, a new serial rebuilds them
			if (it->second->AsMultiStreamInstanceMesh()) {
				std::scoped_lock lock(m_GrassMutex);
				if (auto grassIt = m_GrassShapes.find(bsTriShape); grassIt != m_GrassShapes.end()) {
					for (auto& [key, group] : grassIt->second.groups)
						group.serial = m_NextGrassGroupSerial++;
				}
			}

			RetireMesh(it, fence);
		}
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
				mesh->Update(commandList);
				mesh->CommitDirtyFlags();
				m_CurrentVisible.push_back(mesh);
			}
		}
	}

	// Baked per-group grass meshes (not part of the traversal).
	// Also runs once after grass is turned off, to remove them.
	if (settings.ExperimentalSettings.RenderGrass || !m_GrassGroupMeshes.empty())
		UpdateGrassMeshes(commandList);

	if (timings) {
		const auto nowTp = std::chrono::high_resolution_clock::now();
		m_UpdateTimings.push_back({"SG::PhaseC-Create", 0.0f, std::chrono::duration<float, std::milli>(nowTp - phaseStart).count()});
		phaseStart = nowTp;
	}

	// Phase D: Hide meshes whose trishapes were not visited by the traversal this frame
	for (auto& mesh : m_PreviousVisible) {
		if (mesh->GetLastVisitedFrame() != frameIndex) {
			mesh->SetHidden(true);

			if (auto* cluster = mesh->GetCluster()) {
				cluster->RemoveMember(mesh);
			} else if (auto* subIndexMesh = mesh->AsSubIndexMesh()) {
				// The owner may be deleted while the shape lives on; empty segment clusters are dropped in Phase F.
				subIndexMesh->DetachSegments();
			}

			mesh->CommitDirtyFlags();
		}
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

	// Phase F: Drop clusters whose meshes were all destroyed this frame.
	auto removeEmptyClusters = [this](auto& clusters) {
		for (auto it = clusters.begin(); it != clusters.end(); ) {
			if (it->second->Empty()) {
				it = clusters.erase(it);
			} else {
				++it;
			}
		}
	};
	removeEmptyClusters(m_OwnerClusters);
	removeEmptyClusters(m_OrphanClusters);
	removeEmptyClusters(m_SubIndexSegmentClusters);
	removeEmptyClusters(m_GrassGroupClusters);

	if (timings) {
		const auto nowTp = std::chrono::high_resolution_clock::now();
		m_UpdateTimings.push_back({"SG::PhaseF-DropClusters", 0.0f, std::chrono::duration<float, std::milli>(nowTp - phaseStart).count()});
		phaseStart = nowTp;
	}

	// Phase G (parallel): per-cluster counts, a serial prefix-sum to assign offsets, then a parallel
	// fill of the remap/instance data. No global lock is needed: offsets are assigned on the main
	// thread between two lock-free parallel passes.
	{
		m_AllClusters.clear();
		m_AllClusters.reserve(
			m_OwnerClusters.size() +
			m_OrphanClusters.size() +
			m_SubIndexSegmentClusters.size() +
			m_GrassGroupClusters.size());

		for (auto& [_, cluster] : m_OwnerClusters)
			m_AllClusters.push_back(cluster.get());

		for (auto& [_, cluster] : m_OrphanClusters)
			m_AllClusters.push_back(cluster.get());

		for (auto& [_, cluster] : m_SubIndexSegmentClusters)
			m_AllClusters.push_back(cluster.get());

		for (auto& [_, cluster] : m_GrassGroupClusters)
			m_AllClusters.push_back(cluster.get());

		const size_t totalWork = m_AllClusters.size();
		m_ClusterWork.resize(totalWork);

		if (totalWork > 0) {
			// Pass 1 (parallel): each cluster computes its counts (transform/light data, desc counts).
			// cluster->Update() runs concurrently for distinct clusters; it may only touch cluster-local
			// state and thread-safe managers (see the contract on BLASCluster::Update()).
			m_ThreadPool->ParallelFor(totalWork, 32, [&](size_t, size_t i) {
				auto* cluster = m_AllClusters[i];
				auto& work = m_ClusterWork[i];
				work.meshCount = cluster->Update();
				work.instanceCount = work.meshCount ? cluster->GetInstanceCount() : 0;
			});

			// Pass 2 (serial): prefix-sum assigns each valid cluster its mesh/instance base offsets.
			m_NumMeshes = 0;
			m_NumInstances = 0;
			bool reportedMeshLimit = false;
			bool reportedInstanceLimit = false;

			for (size_t i = 0; i < totalWork; ++i) {
				auto* cluster = m_AllClusters[i];
				auto& work = m_ClusterWork[i];
				const uint32_t meshCount = work.meshCount;
				const uint32_t instCount = work.instanceCount;

				if (meshCount == 0 || instCount == 0) {
					work.firstMesh = UINT32_MAX;
					work.firstInstance = UINT32_MAX;
					continue;
				}

				if (m_NumMeshes + meshCount > Constants::NUM_MESHES_MAX) {
					cluster->SetValid(false);
					if (!reportedMeshLimit) {
						logger::critical("SceneGraph::Update - Mesh capacity ({}) reached; omitting a cluster with {} mesh entries.", Constants::NUM_MESHES_MAX, meshCount);
						reportedMeshLimit = true;
					}
					work.firstMesh = UINT32_MAX;
					work.firstInstance = UINT32_MAX;
					continue;
				}

				if (m_NumInstances + instCount > Constants::NUM_INSTANCES_MAX) {
					cluster->SetValid(false);
					if (!reportedInstanceLimit) {
						logger::critical("SceneGraph::Update - Instance capacity ({}) reached; omitting a cluster with {} instances.", Constants::NUM_INSTANCES_MAX, instCount);
						reportedInstanceLimit = true;
					}
					work.firstMesh = UINT32_MAX;
					work.firstInstance = UINT32_MAX;
					continue;
				}

				work.firstMesh = m_NumMeshes;
				work.firstInstance = m_NumInstances;
				m_NumMeshes += meshCount;
				m_NumInstances += instCount;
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

			// Pass 3 (parallel): write remap entries and instance data into the disjoint assigned ranges.
			m_ThreadPool->ParallelFor(totalWork, 32, [&](size_t, size_t i) {
				auto& work = m_ClusterWork[i];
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
	}

	return result;
}

void SceneGraph::RemoveSegmentCluster(SubIndexSegmentMesh* segment)
{
	std::unique_lock lock(m_SegmentClusterMutex);
	m_SubIndexSegmentClusters.erase(segment);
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
#endif

void SceneGraph::AddGrassGroup(RE::BSMultiStreamInstanceTriShape* a_geometry, RE::BSMultiStreamInstanceTriShape::InstanceGroup* a_instanceGroup)
{
	if (!a_geometry || !a_instanceGroup || !a_instanceGroup->vertexBuffer)
		return;

	const uint32_t count = a_instanceGroup->instanceCount;
#if defined(SKYRIM)
	const void* records = a_instanceGroup->vertexBuffer->m_data;
	// CommonLibSSE-NG declares BSGraphics::VertexBuffer::byteWidth as size_t, but the engine's
	// CreateVertexBuffer (SE 75502, AE 77293) only writes a 32-bit uint32_t at offset +0x10,
	// leaving the upper 32 bits at +0x14 as uninitialized heap bytes.
	const uint32_t byteWidth = static_cast<uint32_t>(a_instanceGroup->vertexBuffer->byteWidth);
#elif defined(FALLOUT4)
	const void* records = a_instanceGroup->vertexBuffer->data;
	const uint32_t byteWidth = a_instanceGroup->vertexBuffer->dataSize;
#endif
	if (!records || count == 0 || byteWidth == 0)
		return;

	const uint32_t recordSize = byteWidth / count;
	if (recordSize == 0)
		return;

	std::scoped_lock lock(m_GrassMutex);

#if defined(FALLOUT4)
	if (m_FarGrassShapes.contains(a_geometry))
		return;
#endif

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

#if defined(FALLOUT4)
void SceneGraph::OnGrassTypeLoaded(RE::BSMultiStreamInstanceTriShape* a_geometry, uint32_t a_grassID)
{
	if (!a_geometry)
		return;

	// The ID is the grass form's ID. Runtime-created forms (index FF) are never grass: Community Shaders' Better Grass
	// uses that index for the grass it places past the loaded cells, millions of instances that also overlap the
	// engine's own grass (hidden) in loaded cells.
	const bool isFarGrass = (a_grassID >> 24) == 0xFF;

	std::scoped_lock lock(m_GrassMutex);

	// The address may have belonged to another shape
	if (isFarGrass)
		m_FarGrassShapes.insert(a_geometry);
	else
		m_FarGrassShapes.erase(a_geometry);
}
#endif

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

BLASCluster* SceneGraph::GetOrCreateGrassCluster(uint64_t a_serial)
{
	auto [it, inserted] = m_GrassGroupClusters.try_emplace(a_serial, nullptr);
	if (inserted)
		it->second = eastl::make_unique<BLASCluster>(nullptr);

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
	uint32_t skippedGroups = 0;
	uint32_t skippedInstances = 0;

	const bool renderGrass = Scene::GetSingleton()->m_Settings.ExperimentalSettings.RenderGrass;

	// Snapshot under the capture mutex; meshes/groups are otherwise render-thread only.
	// Groups are only baked for shapes whose MultiStreamInstanceMesh parent was created by the traversal.
	{
		std::scoped_lock lock(m_GrassMutex);

		for (auto& [shape, state] : m_GrassShapes) {
			const auto parentIt = m_Meshes.find(shape);
			const bool hasVisibleParent = renderGrass && (parentIt != m_Meshes.end()) && parentIt->second->AsMultiStreamInstanceMesh() && !parentIt->second->IsHidden();

			for (auto& [key, group] : state.groups) {
				if (!hasVisibleParent)
					continue;

				live.insert(group.serial);

				if (m_GrassGroupMeshes.contains(group.serial))
					continue;

				// Retried every frame, so don't copy the records or create buffers until the group fits
				if (!m_MeshManager->CanAllocateInstanceTransforms(group.count)) {
					++skippedGroups;
					skippedInstances += group.count;
				}
				else
					toBuild.push_back({ group.serial, shape, group });
			}
		}
	}

	// Destroy meshes whose source group no longer exists.
	for (auto it = m_GrassGroupMeshes.begin(); it != m_GrassGroupMeshes.end(); ) {
		if (!live.contains(it->first)) {
			if (auto* cluster = it->second->GetCluster())
				cluster->RemoveMember(it->second.get());

			it->second->OnDestroy();
			m_PendingMeshDestroy.push_back({ eastl::move(it->second), Renderer::GetSingleton()->GetLastSubmittedFence() });
			m_GrassGroupClusters.erase(it->first);
			it = m_GrassGroupMeshes.erase(it);
		}
		else {
			++it;
		}
	}

	if (skippedGroups > 0 && !m_InstanceTransformPoolFull)
		logger::warn("[Grass] Instance transform pool is full, {} groups ({} instances) are not traced", skippedGroups, skippedInstances);
	m_InstanceTransformPoolFull = skippedGroups > 0;

	// Bake newly captured groups into world-space meshes.
	for (auto& build : toBuild)
	{
		if (!build.shape)
			continue;

		// Only the 32-byte generated layout is decoded for now.
		if (build.group.recordSize != sizeof(RE::GrassInstanceData)) {
			continue;
		}

		// Earlier builds in this loop may have filled the pool
		if (!m_MeshManager->CanAllocateInstanceTransforms(build.group.count))
			continue;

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
		// Groups aren't traversed, so nothing else picks up textures loaded or swapped after they were built.
		// Every group left here has a visible parent, its shape is alive.
		auto* grassMesh = static_cast<MergedInstanceMesh*>(groupMesh.get());
		grassMesh->UpdateMaterial();
		grassMesh->UpdateWind(windFrame);
		groupMesh->CommitDirtyFlags();
	}
}
