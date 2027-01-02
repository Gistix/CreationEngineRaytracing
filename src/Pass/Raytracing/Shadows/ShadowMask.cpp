#include "ShadowMask.h"
#include "Renderer.h"
#include "Scene.h"
#include "ShaderCache.h"
#include "Util.h"

namespace Pass::Raytracing
{
	namespace
	{
		constexpr float kSunRayLength = 32768.0f;  // Game units
		constexpr float kOpaqueDistance = 8192.0f;  // Beyond this distance shadow rays treat alpha-tested geometry as opaque
		constexpr float kLightRayBias = 8.0f;
		constexpr float kNormalBias = 0.002f;       // Per unit of view distance
	}

	ShadowMask::ShadowMask(Renderer* renderer, SceneTLAS* sceneTLAS)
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

		m_Data = eastl::make_unique<ShadowMaskData>();

		m_ConstantBuffer = device->createBuffer(nvrhi::utils::CreateVolatileConstantBufferDesc(
			sizeof(ShadowMaskData), "Shadow Mask Data", Constants::MAX_CB_VERSIONS));

		m_Defines = Util::Shader::GetShadowMaskDefines(Scene::GetSingleton()->m_Settings);

		m_SceneTLAS->GetTopLevelAS().AddListener(this);

		s_Instance = this;
	}

	ShadowMask::~ShadowMask()
	{
		if (s_Instance == this)
			s_Instance = nullptr;
	}

	bool ShadowMask::IsValid()
	{
		auto* pass = s_Instance;
		if (!pass || pass->m_LastFrameIndex == Constants::INVALID_FRAME_INDEX)
			return false;

		return pass->m_LastFrameIndex == Renderer::GetSingleton()->GetFrameIndex();
	}

	bool ShadowMask::IsRunning()
	{
		auto* pass = s_Instance;
		if (!pass || pass->m_LastFrameIndex == Constants::INVALID_FRAME_INDEX)
			return false;

		return Renderer::GetSingleton()->GetFrameIndex() <= pass->m_LastFrameIndex + 1;
	}

	void ShadowMask::MarkBindingsDirty()
	{
		m_BindingSetDirty.fill(true);
	}

	void ShadowMask::CreatePipeline()
	{
		auto device = GetRenderer()->GetDevice();

		nvrhi::BindingLayoutDesc layoutDesc;
		layoutDesc.visibility = nvrhi::ShaderType::Compute;
		layoutDesc.bindings = {
			nvrhi::BindingLayoutItem::Sampler(0),
			nvrhi::BindingLayoutItem::Sampler(1),
			nvrhi::BindingLayoutItem::Sampler(2),
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(1),
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(2),
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(4),    // Shadow mask data
			nvrhi::BindingLayoutItem::RayTracingAccelStruct(0),
			nvrhi::BindingLayoutItem::Texture_SRV(1),
			nvrhi::BindingLayoutItem::Texture_SRV(2),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(3),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(4),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(5),
			nvrhi::BindingLayoutItem::Texture_SRV(6),
			nvrhi::BindingLayoutItem::Texture_SRV(13),              // Water displacement
			nvrhi::BindingLayoutItem::Texture_SRV(14),
			nvrhi::BindingLayoutItem::Texture_SRV(15),              // Projection noise
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(16),     // Transforms
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(17),     // Instance light list
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(18),     // Precomputed Sobol Buffer
			nvrhi::BindingLayoutItem::RawBuffer_SRV(19),            // MeshSlotRemap
			nvrhi::BindingLayoutItem::RawBuffer_SRV(20),            // PropertiesBuffer
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(23),     // Grass transforms
			nvrhi::BindingLayoutItem::Texture_UAV(0)                // Shadow mask output
		};

		m_BindingLayout = device->createBindingLayout(layoutDesc);

		auto defines = Util::Shader::GetDXCDefines(m_Defines);
		defines.emplace_back(L"USE_RAY_QUERY", L"1");

		auto* sceneGraph = Scene::GetSingleton()->GetSceneGraph();

		m_Pipeline = nullptr;

		auto blob = ShaderCache::GetShader(L"data/shaders/raytracing/Shadows/ShadowMask.hlsl", defines, ShaderStage::Compute, L"Main");
		if (blob) {
			auto shader = device->createShader({ nvrhi::ShaderType::Compute, "Shadow Mask", "Main" }, blob->GetBufferPointer(), blob->GetBufferSize());

			if (shader) {
				auto pipelineDesc = nvrhi::ComputePipelineDesc()
					.setComputeShader(shader)
					.addBindingLayout(m_BindingLayout)
					.addBindingLayout(sceneGraph->GetTriangleDescriptors()->m_Layout)
					.addBindingLayout(sceneGraph->GetVertexDescriptors()->m_Layout)
					.addBindingLayout(sceneGraph->GetMaterialDescriptors()->m_Layout)
					.addBindingLayout(sceneGraph->GetTextureDescriptors()->m_Layout)
					.addBindingLayout(sceneGraph->GetCubemapDescriptors()->m_Layout)
					.addBindingLayout(sceneGraph->GetDynamicVertexDescriptors()->m_Layout);

				m_Pipeline = device->createComputePipeline(pipelineDesc);
			}
		}

		m_BindingSets.fill(nullptr);
		MarkBindingsDirty();
	}

	void ShadowMask::SettingsChanged(const Settings& settings)
	{
		auto defines = Util::Shader::GetShadowMaskDefines(settings);

		if (defines != m_Defines) {
			m_Defines = defines;
			if (m_Initialized)
				CreatePipeline();
		}
	}

	void ShadowMask::ResolutionChanged([[maybe_unused]] uint2 resolution)
	{
		MarkBindingsDirty();
	}

	void ShadowMask::ReloadShaders()
	{
		if (m_Initialized)
			CreatePipeline();
	}

	void ShadowMask::CheckBindings()
	{
		const uint32_t currentSlot = GetRenderer()->GetCurrentSlot();

		if (!m_BindingSetDirty[currentSlot] && m_BindingSets[currentSlot])
			return;

		auto* renderer = GetRenderer();
		auto* scene = Scene::GetSingleton();
		auto* sceneGraph = scene->GetSceneGraph();

		nvrhi::BindingSetDesc bindingSetDesc;
		bindingSetDesc.bindings = {
			nvrhi::BindingSetItem::Sampler(0, m_LinearWrapSampler),
			nvrhi::BindingSetItem::Sampler(1, m_LinearClampSampler),
			nvrhi::BindingSetItem::Sampler(2, m_PointWrapSampler),
			nvrhi::BindingSetItem::ConstantBuffer(0, scene->GetCameraBuffer()),
			nvrhi::BindingSetItem::ConstantBuffer(1, m_SceneTLAS->GetRaytracingBuffer()),
			nvrhi::BindingSetItem::ConstantBuffer(2, scene->GetFeatureBuffer()),
			nvrhi::BindingSetItem::ConstantBuffer(4, m_ConstantBuffer),
			nvrhi::BindingSetItem::RayTracingAccelStruct(0, m_SceneTLAS->GetTopLevelAS().GetHandle()),
			nvrhi::BindingSetItem::Texture_SRV(1, scene->GetSkyHemiTexture()),
			nvrhi::BindingSetItem::Texture_SRV(2, scene->GetFlowMapTexture()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(3, sceneGraph->GetLightBuffer()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(4, sceneGraph->GetInstanceBuffer()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(5, sceneGraph->GetMeshBuffer()),
			nvrhi::BindingSetItem::Texture_SRV(6, renderer->GetDepthTexture()),
			nvrhi::BindingSetItem::Texture_SRV(13, renderer->GetWaterDisplacementTexture()),
			nvrhi::BindingSetItem::Texture_SRV(14, scene->GetSkinDetailNormalTexture()),
			nvrhi::BindingSetItem::Texture_SRV(15, scene->GetProjNoiseTexture()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(16, sceneGraph->GetTransformBuffer()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(17, sceneGraph->GetInstanceLightList()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(18, scene->GetSobolBuffer()),
			nvrhi::BindingSetItem::RawBuffer_SRV(19, sceneGraph->GetMeshSlotRemapBuffer()),
			nvrhi::BindingSetItem::RawBuffer_SRV(20, sceneGraph->GetPropertiesBuffer()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(23, sceneGraph->GetMeshManager()->GetInstanceTransformBuffer()),
			nvrhi::BindingSetItem::Texture_UAV(0, renderer->GetShadowMaskTexture())
		};

		m_BindingSets[currentSlot] = renderer->GetDevice()->createBindingSet(bindingSetDesc, m_BindingLayout);
		m_BindingSetDirty[currentSlot] = false;
	}

	void ShadowMask::Execute(nvrhi::ICommandList* commandList)
	{
		auto* renderer = GetRenderer();
		auto* scene = Scene::GetSingleton();

		auto* output = renderer->GetShadowMaskTexture();
		if (!m_Pipeline || !output)
			return;

		if (output != m_BoundOutput) {
			m_BoundOutput = output;
			MarkBindingsDirty();
		}

		auto* sceneGraph = scene->GetSceneGraph();

		// Same dynamic resolution region the engine renders into
		const auto& outputDesc = output->getDesc();
		const float2 dynamicRatio = float2(
			static_cast<float>(renderer->GetDynamicResolution().x) / std::max(renderer->GetResolution().x, 1u),
			static_cast<float>(renderer->GetDynamicResolution().y) / std::max(renderer->GetResolution().y, 1u));
		const uint2 outputSize = {
			std::clamp(static_cast<uint32_t>(std::ceil(outputDesc.width * dynamicRatio.x)), 1u, outputDesc.width),
			std::clamp(static_cast<uint32_t>(std::ceil(outputDesc.height * dynamicRatio.y)), 1u, outputDesc.height)
		};

		const auto& channels = sceneGraph->GetShadowMaskChannels();
		m_Data->Channels = uint4{ channels[0], channels[1], channels[2], channels[3] };
		m_Data->OutputSize = outputSize;
		m_Data->SunRayLength = kSunRayLength;
		m_Data->OpaqueDistance = kOpaqueDistance;
		m_Data->LightRayBias = kLightRayBias;
		m_Data->NormalBias = kNormalBias;

		commandList->writeBuffer(m_ConstantBuffer, m_Data.get(), sizeof(ShadowMaskData));

		CheckBindings();

		nvrhi::ComputeState state;
		state.pipeline = m_Pipeline;
		state.bindings = {
			m_BindingSets[renderer->GetCurrentSlot()],
			sceneGraph->GetTriangleDescriptors()->m_DescriptorTable->GetDescriptorTable(),
			sceneGraph->GetVertexDescriptors()->m_DescriptorTable->GetDescriptorTable(),
			sceneGraph->GetMaterialDescriptors()->m_DescriptorTable,
			sceneGraph->GetTextureDescriptors()->m_DescriptorTable->GetDescriptorTable(),
			sceneGraph->GetCubemapDescriptors()->m_DescriptorTable->GetDescriptorTable(),
			sceneGraph->GetDynamicVertexDescriptors()->m_DescriptorTable
		};
		commandList->setComputeState(state);

		commandList->dispatch(Util::Math::DivideRoundUp(outputSize.x, 8u), Util::Math::DivideRoundUp(outputSize.y, 8u), 1);

#if defined(FALLOUT4)
		renderer->RenderTargetManager().CopySharedTexture(commandList, RenderTarget::ShadowMask);
#endif

		m_LastFrameIndex = renderer->GetFrameIndex();
	}
}
