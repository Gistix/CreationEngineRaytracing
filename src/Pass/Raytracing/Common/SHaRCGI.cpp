#include "SHaRCGI.h"
#include "Renderer.h"
#include "Scene.h"
#include "ShaderCache.h"

#include "Interop/SharcTypes.h"

namespace Pass::Raytracing::Common
{
	SHaRCGI::SHaRCGI(Renderer* renderer, SceneTLAS* sceneTLAS)
		: RenderPass(renderer), m_SceneTLAS(sceneTLAS)
	{
		auto device = renderer->GetDevice();

		m_LinearWrapSampler = device->createSampler(
			nvrhi::SamplerDesc()
			.setAllAddressModes(nvrhi::SamplerAddressMode::Wrap)
			.setAllFilters(true));

		m_LinearClampSampler = device->createSampler(
			nvrhi::SamplerDesc()
			.setAllAddressModes(nvrhi::SamplerAddressMode::Clamp)
			.setAllFilters(true));

		m_PointWrapSampler = device->createSampler(
			nvrhi::SamplerDesc()
			.setAllAddressModes(nvrhi::SamplerAddressMode::Wrap)
			.setAllFilters(false));

		m_SHaRCData = eastl::make_unique<SHaRCData>();

		m_SHaRCBuffer = device->createBuffer(nvrhi::utils::CreateVolatileConstantBufferDesc(
			sizeof(SHaRCData), "SHaRC Data", Constants::MAX_CB_VERSIONS));

		m_SceneTLAS->GetTopLevelAS().AddListener(this);

		SettingsChanged(Scene::GetSingleton()->m_Settings);
	}

	void SHaRCGI::Initialize()
	{
		SetupUpdate();
		SetupResolve();
	}

	void SHaRCGI::SettingsChanged(const Settings& settings)
	{
		const bool wasEnabled = m_Enabled;
		const float sceneScale = settings.SHaRCSettings.SceneScale / Util::Units::GAME_UNIT_TO_M;
		const uint accumFrameNum = static_cast<uint>(settings.SHaRCSettings.AccumFrameNum);
		const uint staleFrameNum = static_cast<uint>(settings.SHaRCSettings.StaleFrameNum);
		const float radianceScale = settings.SHaRCSettings.RadianceScale;

		const bool cacheSettingsChanged =
			m_SHaRCData->SceneScale != sceneScale ||
			m_SHaRCData->AccumFrameNum != accumFrameNum ||
			m_SHaRCData->StaleFrameNum != staleFrameNum ||
			m_SHaRCData->RadianceScale != radianceScale;

		m_Enabled = settings.SHaRCSettings.Enabled;
		m_SHaRCData->SceneScale = sceneScale;
		m_SHaRCData->AccumFrameNum = accumFrameNum;
		m_SHaRCData->StaleFrameNum = staleFrameNum;
		m_SHaRCData->RadianceScale = radianceScale;

		auto defines = Util::Shader::GetGlobalIlluminationDefines(settings, true, true);
		const bool definesChanged = defines != m_Defines;

		m_Defines = defines;
		m_UseRayQuery = GetRenderer()->UseRayQuery(settings);

		if (!m_Enabled) {
			m_UpdatePass.m_BindingSets.fill(nullptr);
			m_ResolvePass.m_BindingSets.fill(nullptr);
			m_ResolvePass.m_Initialized = false;
			m_HashEntriesBuffer = nullptr;
			m_LockBuffer = nullptr;
			m_AccumulationBuffer = nullptr;
			m_ResolveBuffer = nullptr;
			m_BindingSetDirty.fill(true);
			m_ResetCache = true;
			return;
		}

		if (!m_HashEntriesBuffer) {
			auto device = GetRenderer()->GetDevice();
			m_HashEntriesBuffer = Util::CreateStructuredBuffer<uint64_t>(device, MAX_CAPACITY, "SHaRC Hash Entries Buffer", true);
			m_LockBuffer = Util::CreateStructuredBuffer<uint>(device, MAX_CAPACITY, "SHaRC Lock Buffer", true);
			m_AccumulationBuffer = Util::CreateStructuredBuffer<SharcAccumulationData>(device, MAX_CAPACITY, "SHaRC Accumulation Buffer", true);
			m_ResolveBuffer = Util::CreateStructuredBuffer<SharcPackedData>(device, MAX_CAPACITY, "SHaRC Resolve Buffer", true);
		}

		if (m_Enabled && (!wasEnabled || definesChanged)) {
			SetupUpdate();
			SetupResolve();
			m_BindingSetDirty.fill(true);
		}

		if (m_Enabled && (!wasEnabled || cacheSettingsChanged || definesChanged))
			m_ResetCache = true;
	}

	void SHaRCGI::ResolutionChanged([[maybe_unused]] uint2 resolution)
	{
		m_BindingSetDirty.fill(true);
	}

	void SHaRCGI::SetupUpdate()
	{
		auto device = GetRenderer()->GetDevice();

		m_UpdatePass.m_ComputeShader = nullptr;
		m_UpdatePass.m_ComputePipeline = nullptr;
		m_UpdatePass.m_RayPipeline = nullptr;
		m_UpdatePass.m_ShaderTable = nullptr;

		nvrhi::BindingLayoutDesc globalBindingLayoutDesc;
		globalBindingLayoutDesc.visibility = m_UseRayQuery ? nvrhi::ShaderType::Compute : nvrhi::ShaderType::AllRayTracing;
		globalBindingLayoutDesc.bindings = {
			nvrhi::BindingLayoutItem::Sampler(0),
			nvrhi::BindingLayoutItem::Sampler(1),
			nvrhi::BindingLayoutItem::Sampler(2),
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(1),
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(2),
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(3),
			nvrhi::BindingLayoutItem::RayTracingAccelStruct(0),
			nvrhi::BindingLayoutItem::Texture_SRV(1),
			nvrhi::BindingLayoutItem::Texture_SRV(2),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(3),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(4),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(5),
			nvrhi::BindingLayoutItem::Texture_SRV(6),
			nvrhi::BindingLayoutItem::Texture_SRV(7),
			nvrhi::BindingLayoutItem::Texture_SRV(8),
			nvrhi::BindingLayoutItem::Texture_SRV(9),
			nvrhi::BindingLayoutItem::Texture_SRV(10),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(11),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(16), // Transforms
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(17), // Instance light list
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(18), // Precomputed Sobol Buffer
			nvrhi::BindingLayoutItem::RawBuffer_SRV(19),        // MeshSlotRemap
			nvrhi::BindingLayoutItem::RawBuffer_SRV(20),        // PropertiesBuffer
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(23), // InstanceTransforms
			nvrhi::BindingLayoutItem::Texture_SRV(13),
			nvrhi::BindingLayoutItem::Texture_SRV(14),
			nvrhi::BindingLayoutItem::Texture_SRV(15),          // Projection noise
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(1),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(2)
		};

		if (Scene::GetSingleton()->m_Settings.RaytracingSettings.WaterIndirectLighting) {
			globalBindingLayoutDesc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(21)); // Water normals (raster fill)
			globalBindingLayoutDesc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(22)); // Water depth (raster fill)
		}

#if defined(NVAPI)
		if (!GetRenderer()->IsVulkan() && !m_UseRayQuery)
			globalBindingLayoutDesc.bindings.push_back(nvrhi::BindingLayoutItem::TypedBuffer_UAV(127));
#endif

		m_UpdatePass.m_BindingLayout = device->createBindingLayout(globalBindingLayoutDesc);

		if (m_UseRayQuery)
			CreateUpdateComputePipeline();
		else
			CreateUpdateRayTracingPipeline();
	}

	void SHaRCGI::CreateUpdateComputePipeline()
	{
		auto device = GetRenderer()->GetDevice();
		auto* scene = Scene::GetSingleton();
		auto* sceneGraph = scene->GetSceneGraph();

		auto defines = Util::Shader::GetDXCDefines(m_Defines);
		defines.emplace_back(L"USE_RAY_QUERY", L"1");

		auto rayGenBlob = ShaderCache::GetShader(L"data/shaders/raytracing/GlobalIllumination/RayGeneration.hlsl", defines, ShaderStage::Compute);
		if (!rayGenBlob) {
			logger::error("SHaRCGI::CreateUpdateComputePipeline - Failed to compile update shader.");
			return;
		}

		m_UpdatePass.m_ComputeShader = device->createShader({ nvrhi::ShaderType::Compute, "SHaRC GI Update Shader", "Main" }, rayGenBlob->GetBufferPointer(), rayGenBlob->GetBufferSize());
		if (!m_UpdatePass.m_ComputeShader) {
			logger::error("SHaRCGI::CreateUpdateComputePipeline - Failed to create update shader.");
			return;
		}

		auto pipelineDesc = nvrhi::ComputePipelineDesc()
			.setComputeShader(m_UpdatePass.m_ComputeShader)
			.addBindingLayout(m_UpdatePass.m_BindingLayout)
			.addBindingLayout(sceneGraph->GetTriangleDescriptors()->m_Layout)
			.addBindingLayout(sceneGraph->GetVertexDescriptors()->m_Layout)
			.addBindingLayout(sceneGraph->GetMaterialDescriptors()->m_Layout)
			.addBindingLayout(sceneGraph->GetTextureDescriptors()->m_Layout)
			.addBindingLayout(sceneGraph->GetCubemapDescriptors()->m_Layout)
			.addBindingLayout(sceneGraph->GetDynamicVertexDescriptors()->m_Layout);

		m_UpdatePass.m_ComputePipeline = device->createComputePipeline(pipelineDesc);
		if (!m_UpdatePass.m_ComputePipeline) {
			logger::error("SHaRCGI::CreateUpdateComputePipeline - Failed to create update pipeline.");
			return;
		}
	}

	void SHaRCGI::CreateUpdateRayTracingPipeline()
	{
		auto defines = Util::Shader::GetDXCDefines(m_Defines);
		defines.emplace_back(L"USE_RAY_QUERY", L"0");
		eastl::vector<DxcDefine> commonDefines;

		auto device = GetRenderer()->GetDevice();

		auto rayGenLib = ShaderUtils::CompileShaderLibrary(device, L"data/shaders/raytracing/GlobalIllumination/RayGeneration.hlsl", defines);
		if (!rayGenLib) {
			logger::error("SHaRCGI::CreateUpdateRayTracingPipeline - Failed to compile ray gen library.");
			return;
		}

		auto missLib = ShaderUtils::CompileShaderLibrary(device, L"data/shaders/raytracing/Common/Miss.hlsl", commonDefines);
		auto hitLib = ShaderUtils::CompileShaderLibrary(device, L"data/shaders/raytracing/Common/ClosestHit.hlsl", commonDefines);
		auto anyHitLib = ShaderUtils::CompileShaderLibrary(device, L"data/shaders/raytracing/Common/AnyHit.hlsl", defines);
		auto shadowMissLib = ShaderUtils::CompileShaderLibrary(device, L"data/shaders/raytracing/Common/ShadowMiss.hlsl", commonDefines);
		auto shadowAnyHitLib = ShaderUtils::CompileShaderLibrary(device, L"data/shaders/raytracing/Common/ShadowAnyHit.hlsl", defines);

		nvrhi::rt::PipelineDesc pipelineDesc;

		pipelineDesc.shaders = {
			{ "RayGen", rayGenLib->getShader("Main", nvrhi::ShaderType::RayGeneration), nullptr },
			{ "Miss", missLib->getShader("Main", nvrhi::ShaderType::Miss), nullptr },
			{ "ShadowMiss", shadowMissLib->getShader("Main", nvrhi::ShaderType::Miss), nullptr }
		};

		pipelineDesc.hitGroups = {
			{
				"HitGroup",
				hitLib->getShader("Main", nvrhi::ShaderType::ClosestHit),
				anyHitLib->getShader("Main", nvrhi::ShaderType::AnyHit),
				nullptr,  // intersection
				nullptr,  // binding layout
				false     // isProceduralPrimitive
			},
			{
				"ShadowHitGroup",
				nullptr,
				shadowAnyHitLib->getShader("Main", nvrhi::ShaderType::AnyHit),
				nullptr, nullptr, false
			}
		};

		auto* sceneGraph = Scene::GetSingleton()->GetSceneGraph();

		pipelineDesc.globalBindingLayouts = {
			m_UpdatePass.m_BindingLayout,
			sceneGraph->GetTriangleDescriptors()->m_Layout,
			sceneGraph->GetVertexDescriptors()->m_Layout,
			sceneGraph->GetMaterialDescriptors()->m_Layout,
			sceneGraph->GetTextureDescriptors()->m_Layout,
			sceneGraph->GetCubemapDescriptors()->m_Layout,
			sceneGraph->GetDynamicVertexDescriptors()->m_Layout
		};

		pipelineDesc.maxPayloadSize = 20;
		pipelineDesc.allowOpacityMicromaps = GetRenderer()->SupportsFeature(nvrhi::Feature::RayTracingOpacityMicromap);

#if defined(NVAPI)
		pipelineDesc.hlslExtensionsUAV = 127;
#endif

		m_UpdatePass.m_RayPipeline = device->createRayTracingPipeline(pipelineDesc);
		if (!m_UpdatePass.m_RayPipeline) {
			logger::error("SHaRCGI::CreateUpdateRayTracingPipeline - Failed to create ray tracing pipeline.");
			return;
		}

		auto shaderTableDesc = nvrhi::rt::ShaderTableDesc()
			.enableCaching(5)
			.setDebugName("SHaRC GI Update Shader Table");

		m_UpdatePass.m_ShaderTable = m_UpdatePass.m_RayPipeline->createShaderTable(shaderTableDesc);
		if (!m_UpdatePass.m_ShaderTable) {
			logger::error("SHaRCGI::CreateUpdateRayTracingPipeline - Failed to create shader table.");
			return;
		}

		m_UpdatePass.m_ShaderTable->setRayGenerationShader("RayGen");
		m_UpdatePass.m_ShaderTable->addMissShader("Miss");
		m_UpdatePass.m_ShaderTable->addMissShader("ShadowMiss");
		m_UpdatePass.m_ShaderTable->addHitGroup("HitGroup");
		m_UpdatePass.m_ShaderTable->addHitGroup("ShadowHitGroup");
	}

	void SHaRCGI::SetupResolve()
	{
		if (m_ResolvePass.m_Initialized)
			return;

		auto device = GetRenderer()->GetDevice();

		nvrhi::BindingLayoutDesc globalBindingLayoutDesc;
		globalBindingLayoutDesc.visibility = nvrhi::ShaderType::All;
		globalBindingLayoutDesc.bindings = {
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(1),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(1),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(2)
		};

		m_ResolvePass.m_BindingLayout = device->createBindingLayout(globalBindingLayoutDesc);

		const auto linearBlockSizeWStr = std::to_wstring(RESOLVE_LINEAR_BLOCK_SIZE);

		eastl::vector<DxcDefine> defines = {
			{ L"LINEAR_BLOCK_SIZE", linearBlockSizeWStr.c_str() },
			{ L"SHARC", L"" },
			{ L"SHARC_UPDATE", L"0" },
			{ L"SHARC_RESOLVE", L"1" }
		};

		winrt::com_ptr<IDxcBlob> rayGenBlob;
		ShaderUtils::CompileShader(rayGenBlob, L"data/shaders/SharcResolve.hlsl", defines, ShaderStage::Compute);
		m_ResolvePass.m_ComputeShader = device->createShader({ nvrhi::ShaderType::Compute, "SHaRC Resolve Shader", "Main" }, rayGenBlob->GetBufferPointer(), rayGenBlob->GetBufferSize());

		auto pipelineDesc = nvrhi::ComputePipelineDesc()
			.setComputeShader(m_ResolvePass.m_ComputeShader)
			.addBindingLayout(m_ResolvePass.m_BindingLayout);

		m_ResolvePass.m_ComputePipeline = device->createComputePipeline(pipelineDesc);

		nvrhi::BindingSetDesc bindingSetDesc;
		bindingSetDesc.bindings = {
			nvrhi::BindingSetItem::ConstantBuffer(0, Scene::GetSingleton()->GetCameraBuffer()),
			nvrhi::BindingSetItem::ConstantBuffer(1, m_SHaRCBuffer),
			nvrhi::BindingSetItem::StructuredBuffer_UAV(0, m_HashEntriesBuffer),
			nvrhi::BindingSetItem::StructuredBuffer_UAV(1, m_AccumulationBuffer),
			nvrhi::BindingSetItem::StructuredBuffer_UAV(2, m_ResolveBuffer),
		};

		auto resolveBindingSet = device->createBindingSet(bindingSetDesc, m_ResolvePass.m_BindingLayout);
		for (uint32_t i = 0; i < Constants::MAX_FRAMES_IN_FLIGHT; i++)
			m_ResolvePass.m_BindingSets[i] = resolveBindingSet;

		m_ResolvePass.m_Initialized = true;
	}

	void SHaRCGI::CheckBindings()
	{
		uint32_t currentSlot = GetRenderer()->GetCurrentSlot();
		if (!m_BindingSetDirty[currentSlot] && m_UpdatePass.m_BindingSets[currentSlot])
			return;

		auto* scene = Scene::GetSingleton();

		auto* sceneGraph = scene->GetSceneGraph();

		auto* renderer = GetRenderer();

		auto* renderTargets = renderer->GetRenderTargets();

		auto& textureManager = renderer->RenderTargetManager();

		nvrhi::BindingSetDesc bindingSetDesc;
		bindingSetDesc.bindings = {
			nvrhi::BindingSetItem::Sampler(0, m_LinearWrapSampler),
			nvrhi::BindingSetItem::Sampler(1, m_LinearClampSampler),
			nvrhi::BindingSetItem::Sampler(2, m_PointWrapSampler),
			nvrhi::BindingSetItem::ConstantBuffer(0, scene->GetCameraBuffer()),
			nvrhi::BindingSetItem::ConstantBuffer(1, m_SceneTLAS->GetRaytracingBuffer()),
			nvrhi::BindingSetItem::ConstantBuffer(2, scene->GetFeatureBuffer()),
			nvrhi::BindingSetItem::ConstantBuffer(3, m_SHaRCBuffer),
			nvrhi::BindingSetItem::RayTracingAccelStruct(0, m_SceneTLAS->GetTopLevelAS().GetHandle()),
			nvrhi::BindingSetItem::Texture_SRV(1, scene->GetSkyHemiTexture()),
			nvrhi::BindingSetItem::Texture_SRV(2, scene->GetFlowMapTexture()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(3, sceneGraph->GetLightBuffer()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(4, sceneGraph->GetInstanceBuffer()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(5, sceneGraph->GetMeshBuffer()),
			nvrhi::BindingSetItem::Texture_SRV(6, renderer->GetDepthTexture()),
			nvrhi::BindingSetItem::Texture_SRV(7, renderTargets->albedo),
			nvrhi::BindingSetItem::Texture_SRV(8, renderTargets->normalRoughness),
			nvrhi::BindingSetItem::Texture_SRV(9, renderTargets->gnmao),
			nvrhi::BindingSetItem::Texture_SRV(10, textureManager.GetTexture(RenderTarget::FaceNormals)),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(11, m_ResolveBuffer),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(16, sceneGraph->GetTransformBuffer()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(17, sceneGraph->GetInstanceLightList()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(18, scene->GetSobolBuffer()),
			nvrhi::BindingSetItem::RawBuffer_SRV(19, sceneGraph->GetMeshSlotRemapBuffer()),
			nvrhi::BindingSetItem::RawBuffer_SRV(20, sceneGraph->GetPropertiesBuffer()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(23, sceneGraph->GetMeshManager()->GetInstanceTransformBuffer()),
			nvrhi::BindingSetItem::Texture_SRV(13, renderer->GetWaterDisplacementTexture()),
			nvrhi::BindingSetItem::Texture_SRV(14, scene->GetSkinDetailNormalTexture()),
			nvrhi::BindingSetItem::Texture_SRV(15, scene->GetProjNoiseTexture()),
			nvrhi::BindingSetItem::StructuredBuffer_UAV(0, m_HashEntriesBuffer),
			nvrhi::BindingSetItem::StructuredBuffer_UAV(1, m_LockBuffer),
			nvrhi::BindingSetItem::StructuredBuffer_UAV(2, m_AccumulationBuffer)
		};

		if (scene->m_Settings.RaytracingSettings.WaterIndirectLighting) {
			bindingSetDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(21, textureManager.GetTexture(RenderTarget::WaterNormal)));
			bindingSetDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(22, textureManager.GetTexture(RenderTarget::WaterDepth)));
		}

#if defined(NVAPI)
		if (!renderer->IsVulkan() && !m_UseRayQuery)
			bindingSetDesc.bindings.push_back(nvrhi::BindingSetItem::TypedBuffer_UAV(127, nullptr));
#endif

		m_UpdatePass.m_BindingSets[currentSlot] = GetRenderer()->GetDevice()->createBindingSet(bindingSetDesc, m_UpdatePass.m_BindingLayout);
		if (!m_UpdatePass.m_BindingSets[currentSlot]) {
			for (const auto& binding : bindingSetDesc.bindings) {
				logger::info("SHaRCGI::CheckBindings - {}, {}, 0x{:08X}", magic_enum::enum_name(binding.type), binding.slot, reinterpret_cast<uintptr_t>(binding.resourceHandle));
			}
		}

		m_BindingSetDirty[currentSlot] = false;
	}

	void SHaRCGI::ClearCache(nvrhi::ICommandList* commandList)
	{
		commandList->clearBufferUInt(m_HashEntriesBuffer, 0);
		commandList->clearBufferUInt(m_LockBuffer, 0);
		commandList->clearBufferUInt(m_AccumulationBuffer, 0);
		commandList->clearBufferUInt(m_ResolveBuffer, 0);
		m_FrameCounter = 0;
		m_ResetCache = false;
	}

	void SHaRCGI::Execute(nvrhi::ICommandList* commandList)
	{
		uint32_t currentSlot = GetRenderer()->GetCurrentSlot();

		if (!m_Enabled)
			return;

		const auto revision = Scene::GetSingleton()->GetLightingRevision();
		if (m_ResetCache || m_LightingRevision != revision) {
			ClearCache(commandList);
			m_LightingRevision = revision;
		}

		m_SHaRCData->FrameIndex = m_FrameCounter++;

		commandList->writeBuffer(m_SHaRCBuffer, m_SHaRCData.get(), sizeof(SHaRCData));

		// Update Pass
		{
			auto* sceneGraph = Scene::GetSingleton()->GetSceneGraph();

			if (!m_UpdatePass.m_ComputePipeline && !m_UpdatePass.m_RayPipeline)
				return;

			CheckBindings();

			nvrhi::BindingSetVector bindings = {
				m_UpdatePass.m_BindingSets[currentSlot],
				sceneGraph->GetTriangleDescriptors()->m_DescriptorTable->GetDescriptorTable(),
				sceneGraph->GetVertexDescriptors()->m_DescriptorTable->GetDescriptorTable(),
				sceneGraph->GetMaterialDescriptors()->m_DescriptorTable,
				sceneGraph->GetTextureDescriptors()->m_DescriptorTable->GetDescriptorTable(),
				sceneGraph->GetCubemapDescriptors()->m_DescriptorTable->GetDescriptorTable(),
				sceneGraph->GetDynamicVertexDescriptors()->m_DescriptorTable
			};

			uint2 resolution = Renderer::GetSingleton()->GetResolution();

			uint2 sharcRes = {
				Util::Math::DivideRoundUp(resolution.x, 5u),
				Util::Math::DivideRoundUp(resolution.y, 5u)
			};

			if (m_UpdatePass.m_RayPipeline)
			{
				nvrhi::rt::State state;
				state.shaderTable = m_UpdatePass.m_ShaderTable;
				state.bindings = bindings;
				commandList->setRayTracingState(state);

				nvrhi::rt::DispatchRaysArguments args;
				args.width = sharcRes.x;
				args.height = sharcRes.y;
				commandList->dispatchRays(args);
			}
			else if (m_UpdatePass.m_ComputePipeline)
			{
				nvrhi::ComputeState state;
				state.pipeline = m_UpdatePass.m_ComputePipeline;
				state.bindings = bindings;
				commandList->setComputeState(state);

				auto threadGroupSize = Util::Math::GetDispatchCount(sharcRes, Constants::GI_DISPATCH_THREADS);
				commandList->dispatch(threadGroupSize.x, threadGroupSize.y);
			}
		}

		// Resolve Pass
		{
			nvrhi::ComputeState state;
			state.pipeline = m_ResolvePass.m_ComputePipeline;

			if (!m_ResolvePass.m_BindingSets[currentSlot]) {
				nvrhi::BindingSetDesc bindingSetDesc;
				bindingSetDesc.bindings = {
					nvrhi::BindingSetItem::ConstantBuffer(0, Scene::GetSingleton()->GetCameraBuffer()),
					nvrhi::BindingSetItem::ConstantBuffer(1, m_SHaRCBuffer),
					nvrhi::BindingSetItem::StructuredBuffer_UAV(0, m_HashEntriesBuffer),
					nvrhi::BindingSetItem::StructuredBuffer_UAV(1, m_AccumulationBuffer),
					nvrhi::BindingSetItem::StructuredBuffer_UAV(2, m_ResolveBuffer),
				};
				m_ResolvePass.m_BindingSets[currentSlot] = GetRenderer()->GetDevice()->createBindingSet(bindingSetDesc, m_ResolvePass.m_BindingLayout);
			}

			state.bindings = { m_ResolvePass.m_BindingSets[currentSlot] };
			commandList->setComputeState(state);

			const auto threadGroupSize = Util::Math::DivideRoundUp(MAX_CAPACITY, RESOLVE_LINEAR_BLOCK_SIZE);

			commandList->dispatch(threadGroupSize);
		}
	}

	uint64_t SHaRCGI::GetAllocatedMemory() const
	{
		uint64_t total = 0;
		if (m_HashEntriesBuffer)
			total += m_HashEntriesBuffer->getDesc().byteSize;
		if (m_LockBuffer)
			total += m_LockBuffer->getDesc().byteSize;
		if (m_AccumulationBuffer)
			total += m_AccumulationBuffer->getDesc().byteSize;
		if (m_ResolveBuffer)
			total += m_ResolveBuffer->getDesc().byteSize;
		if (m_SHaRCBuffer)
			total += m_SHaRCBuffer->getDesc().byteSize;
		return total;
	}
}
