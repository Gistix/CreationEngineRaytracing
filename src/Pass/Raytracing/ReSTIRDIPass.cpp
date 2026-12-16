#include "ReSTIRDIPass.h"
#include "Renderer.h"
#include "Scene.h"
#include "ShaderUtils.h"
#include "Util.h"
#include "Utils/Shader.h"

#include <Rtxdi/DI/ReSTIRDI.h>
#include <Rtxdi/RtxdiUtils.h>

#include "interop/ReSTIRDIData.hlsli"
#include "interop/DISurfaceData.hlsli"

namespace Pass::Raytracing
{
	namespace
	{
		bool UsesNRD(const Settings& settings)
		{
			return settings.GeneralSettings.Denoiser == Denoiser::NRD_Reblur ||
				settings.GeneralSettings.Denoiser == Denoiser::NRD_Relax;
		}
	}

	ReSTIRDIPass::ReSTIRDIPass(Renderer* renderer, SceneTLAS* sceneTLAS)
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

		m_ConstantBuffer = device->createBuffer(nvrhi::utils::CreateVolatileConstantBufferDesc(
			sizeof(ReSTIRDIData), "ReSTIR DI Data", Constants::MAX_CB_VERSIONS));

		const auto& settings = Scene::GetSingleton()->m_Settings;
		m_Defines = Util::Shader::GetReSTIRDIDefines(settings);
		m_Enabled = settings.ReSTIRDI.Enabled;

		m_SceneTLAS->GetTopLevelAS().AddListener(this);
	}

	void ReSTIRDIPass::CreateBuffers()
	{
		auto device = GetRenderer()->GetDevice();
		const uint2 resolution = GetRenderer()->GetResolution();

		const auto params = rtxdi::CalculateReservoirBufferParameters(resolution.x, resolution.y, rtxdi::CheckerboardMode::Off);

		nvrhi::BufferDesc desc;
		desc.canHaveUAVs = true;
		desc.keepInitialState = true;
		desc.initialState = nvrhi::ResourceStates::UnorderedAccess;

		desc.structStride = sizeof(RTXDI_PackedDIReservoir);
		desc.byteSize = 2ull * params.reservoirArrayPitch * desc.structStride;
		desc.debugName = "ReSTIR DI Reservoir Buffer";
		m_ReservoirBuffer = device->createBuffer(desc);

		desc.structStride = sizeof(DISurfaceData);
		desc.byteSize = 2ull * resolution.x * resolution.y * desc.structStride;
		desc.debugName = "ReSTIR DI Surface Data Buffer";
		m_SurfaceDataBuffer = device->createBuffer(desc);

		logger::info("ReSTIR DI buffers created ({}x{})", resolution.x, resolution.y);
	}

	void ReSTIRDIPass::CreateNeighborOffsets(nvrhi::ICommandList* commandList)
	{
		eastl::vector<uint8_t> offsets(Constants::RESTIR_DI_NEIGHBOR_OFFSETS * 2);
		rtxdi::FillNeighborOffsetBuffer(offsets.data(), Constants::RESTIR_DI_NEIGHBOR_OFFSETS);

		nvrhi::BufferDesc desc;
		desc.byteSize = offsets.size();
		desc.format = nvrhi::Format::RG8_SNORM;
		desc.canHaveTypedViews = true;
		desc.keepInitialState = true;
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.debugName = "ReSTIR DI Neighbor Offsets";
		m_NeighborOffsetBuffer = GetRenderer()->GetDevice()->createBuffer(desc);

		commandList->writeBuffer(m_NeighborOffsetBuffer, offsets.data(), offsets.size());
	}

	void ReSTIRDIPass::ReleaseBuffers()
	{
		m_ReservoirBuffer = nullptr;
		m_SurfaceDataBuffer = nullptr;
		m_BindingSets.fill(nullptr);
		m_BindingSetDirty.fill(true);
		ResetHistory();
	}

	nvrhi::IBuffer* ReSTIRDIPass::GetSurfaceDataBuffer()
	{
		if (!m_SurfaceDataBuffer)
			CreateBuffers();

		return m_SurfaceDataBuffer;
	}

	uint64_t ReSTIRDIPass::GetAllocatedMemory() const
	{
		uint64_t bytes = 0;
		for (const auto& buffer : { m_ReservoirBuffer, m_SurfaceDataBuffer, m_NeighborOffsetBuffer })
			if (buffer)
				bytes += buffer->getDesc().byteSize;
		return bytes;
	}

	void ReSTIRDIPass::CreateBindingLayout()
	{
		nvrhi::BindingLayoutDesc layoutDesc;
		layoutDesc.visibility = nvrhi::ShaderType::Compute;
		layoutDesc.bindings = {
			nvrhi::BindingLayoutItem::Sampler(0),
			nvrhi::BindingLayoutItem::Sampler(1),
			nvrhi::BindingLayoutItem::Sampler(2),
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(1),
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(2),
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(4),    // ReSTIR DI data
			nvrhi::BindingLayoutItem::RayTracingAccelStruct(0),
			nvrhi::BindingLayoutItem::Texture_SRV(1),
			nvrhi::BindingLayoutItem::Texture_SRV(2),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(3),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(4),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(5),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(6),      // Surfaces
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(7),      // Light remap
			nvrhi::BindingLayoutItem::TypedBuffer_SRV(8),           // Neighbor offsets
			nvrhi::BindingLayoutItem::Texture_SRV(9),               // Motion vectors
			nvrhi::BindingLayoutItem::Texture_SRV(13),              // Water displacement
			nvrhi::BindingLayoutItem::Texture_SRV(14),
			nvrhi::BindingLayoutItem::Texture_SRV(15),              // Projection noise
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(16),     // Transforms
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(17),     // Instance light list
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(18),     // Precomputed Sobol Buffer
			nvrhi::BindingLayoutItem::RawBuffer_SRV(19),            // MeshSlotRemap
			nvrhi::BindingLayoutItem::RawBuffer_SRV(20),            // PropertiesBuffer
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(23),     // Grass transforms
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0),      // Reservoirs
			nvrhi::BindingLayoutItem::Texture_UAV(1)                // Output
		};

		if (UsesNRD(Scene::GetSingleton()->m_Settings)) {
			layoutDesc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(10)); // Diffuse factor
			layoutDesc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(11)); // Specular factor
			layoutDesc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(2));  // Diffuse radiance
			layoutDesc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(3));  // Specular radiance
		}

		m_BindingLayout = GetRenderer()->GetDevice()->createBindingLayout(layoutDesc);
	}

	void ReSTIRDIPass::CreatePipeline()
	{
		m_Pipeline = nullptr;
		m_BindingSets.fill(nullptr);
		m_BindingSetDirty.fill(true);
		ResetHistory();

		CreateBindingLayout();

		auto device = GetRenderer()->GetDevice();

		auto defines = Util::Shader::GetDXCDefines(m_Defines);
		defines.emplace_back(L"USE_RAY_QUERY", L"1");

		winrt::com_ptr<IDxcBlob> blob;
		ShaderUtils::CompileShader(blob, L"data/shaders/raytracing/RTXDI/ReSTIRDI/DIResampleAndShade.hlsl", defines, ShaderStage::Compute);
		if (!blob) {
			logger::error("ReSTIRDIPass::CreatePipeline - Failed to compile shader.");
			return;
		}

		auto shader = device->createShader({ nvrhi::ShaderType::Compute, "ReSTIR DI", "Main" }, blob->GetBufferPointer(), blob->GetBufferSize());
		if (!shader) {
			logger::error("ReSTIRDIPass::CreatePipeline - Failed to create shader.");
			return;
		}

		auto* sceneGraph = Scene::GetSingleton()->GetSceneGraph();

		m_Pipeline = device->createComputePipeline(nvrhi::ComputePipelineDesc()
			.setComputeShader(shader)
			.addBindingLayout(m_BindingLayout)
			.addBindingLayout(sceneGraph->GetTriangleDescriptors()->m_Layout)
			.addBindingLayout(sceneGraph->GetVertexDescriptors()->m_Layout)
			.addBindingLayout(sceneGraph->GetMaterialDescriptors()->m_Layout)
			.addBindingLayout(sceneGraph->GetTextureDescriptors()->m_Layout)
			.addBindingLayout(sceneGraph->GetCubemapDescriptors()->m_Layout)
			.addBindingLayout(sceneGraph->GetDynamicVertexDescriptors()->m_Layout));

		if (!m_Pipeline)
			logger::error("ReSTIRDIPass::CreatePipeline - Failed to create pipeline.");
	}

	void ReSTIRDIPass::SettingsChanged(const Settings& settings)
	{
		m_Enabled = settings.ReSTIRDI.Enabled;

		auto defines = Util::Shader::GetReSTIRDIDefines(settings);
		if (defines != m_Defines) {
			m_Defines = defines;

			// Recreated by Initialize when next enabled
			if (m_Initialized && m_Enabled)
				CreatePipeline();
			else
				m_Initialized = false;
		}

		if (!m_Enabled)
			ReleaseBuffers();
	}

	void ReSTIRDIPass::ResolutionChanged([[maybe_unused]] uint2 resolution)
	{
		// Recreated at the new size on next use
		ReleaseBuffers();
	}

	void ReSTIRDIPass::ReloadShaders()
	{
		if (m_Initialized)
			CreatePipeline();
	}

	void ReSTIRDIPass::CheckBindings()
	{
		const uint32_t currentSlot = GetRenderer()->GetCurrentSlot();

		if (!m_BindingSetDirty[currentSlot] && m_BindingSets[currentSlot])
			return;

		auto* renderer = GetRenderer();
		auto* scene = Scene::GetSingleton();
		auto* sceneGraph = scene->GetSceneGraph();
		auto& textureManager = renderer->RenderTargetManager();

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
			nvrhi::BindingSetItem::StructuredBuffer_SRV(6, m_SurfaceDataBuffer),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(7, sceneGraph->GetLightRemapBuffer()),
			nvrhi::BindingSetItem::TypedBuffer_SRV(8, m_NeighborOffsetBuffer),
			nvrhi::BindingSetItem::Texture_SRV(9, textureManager.GetTexture(RenderTarget::MotionVectors3D)),
			nvrhi::BindingSetItem::Texture_SRV(13, renderer->GetWaterDisplacementTexture()),
			nvrhi::BindingSetItem::Texture_SRV(14, scene->GetSkinDetailNormalTexture()),
			nvrhi::BindingSetItem::Texture_SRV(15, scene->GetProjNoiseTexture()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(16, sceneGraph->GetTransformBuffer()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(17, sceneGraph->GetInstanceLightList()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(18, scene->GetSobolBuffer()),
			nvrhi::BindingSetItem::RawBuffer_SRV(19, sceneGraph->GetMeshSlotRemapBuffer()),
			nvrhi::BindingSetItem::RawBuffer_SRV(20, sceneGraph->GetPropertiesBuffer()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(23, sceneGraph->GetMeshManager()->GetInstanceTransformBuffer()),
			nvrhi::BindingSetItem::StructuredBuffer_UAV(0, m_ReservoirBuffer),
			nvrhi::BindingSetItem::Texture_UAV(1, renderer->GetMainTexture())
		};

		if (UsesNRD(scene->m_Settings)) {
			bindingSetDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(10, textureManager.GetTexture(RenderTarget::DiffuseFactor)));
			bindingSetDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(11, textureManager.GetTexture(RenderTarget::SpecularFactor)));
			bindingSetDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(2, textureManager.GetTexture(RenderTarget::DiffuseRadiance)));
			bindingSetDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(3, textureManager.GetTexture(RenderTarget::SpecularRadiance)));
		}

		m_BindingSets[currentSlot] = renderer->GetDevice()->createBindingSet(bindingSetDesc, m_BindingLayout);
		m_BindingSetDirty[currentSlot] = false;
	}

	void ReSTIRDIPass::Execute(nvrhi::ICommandList* commandList)
	{
		if (!m_Enabled || !m_Pipeline)
			return;

		auto* renderer = GetRenderer();
		auto* scene = Scene::GetSingleton();

		if (!m_ReservoirBuffer)
			CreateBuffers();

		if (!m_NeighborOffsetBuffer)
			CreateNeighborOffsets(commandList);

		const uint64_t frameIndex = renderer->GetFrameIndex();
		const uint2 resolution = renderer->GetDynamicResolution();
		const auto lightingRevision = scene->GetLightingRevision();

		const bool historyValid = m_LastFrameIndex != Constants::INVALID_FRAME_INDEX &&
			frameIndex == m_LastFrameIndex + 1 &&
			m_LastResolution == resolution &&
			m_LightingRevision == lightingRevision;

		if (!historyValid)
			commandList->clearBufferUInt(m_ReservoirBuffer, 0);

		m_LastFrameIndex = frameIndex;
		m_LastResolution = resolution;
		m_LightingRevision = lightingRevision;

		CheckBindings();

		const uint32_t currentSlot = renderer->GetCurrentSlot();
		if (!m_BindingSets[currentSlot])
			return;

		const auto& settings = scene->m_Settings.ReSTIRDI;
		const uint2 maxResolution = renderer->GetResolution();
		const uint32_t frameIndex32 = scene->GetCameraData()->FrameIndex;

		ReSTIRDIData data{};
		data.reservoirBufferParams = rtxdi::CalculateReservoirBufferParameters(maxResolution.x, maxResolution.y, rtxdi::CheckerboardMode::Off);
		data.runtimeParams.neighborOffsetMask = Constants::RESTIR_DI_NEIGHBOR_OFFSETS - 1;
		data.runtimeParams.frameIndex = frameIndex32;

		data.boilingFilterParams.enableBoilingFilter = settings.EnableBoilingFilter;
		data.boilingFilterParams.boilingFilterStrength = settings.BoilingFilterStrength;

		auto& params = data.resamplingParams;
		params = rtxdi::GetDefaultReSTIRDISpatioTemporalResamplingParams();
		params.depthThreshold = settings.DepthThreshold;
		params.normalThreshold = settings.NormalThreshold;
		params.maxHistoryLength = static_cast<uint32_t>(std::max(settings.MaxHistoryLength, 0));
		params.enablePermutationSampling = settings.EnablePermutationSampling;
		params.uniformRandomNumber = rtxdi::JenkinsHash(frameIndex32);
		// The first sample is the reprojected pixel
		params.numSamples = 1 + static_cast<uint32_t>(std::clamp(settings.SpatialNumSamples, 0, 31));
		params.numDisocclusionBoostSamples = static_cast<uint32_t>(std::clamp(settings.DisocclusionNumSamples, 1, 32));
		params.samplingRadius = settings.SpatialSamplingRadius;
		// RTXDI skips these samples but still counts them when normalizing
		params.discountNaiveSamples = false;

		// Same parity as DI_GetSurfaceIndex
		data.currReservoirIndex = frameIndex32 % 2;
		data.prevReservoirIndex = (frameIndex32 + 1) % 2;
		data.discardInvisibleSamples = settings.DiscardInvisibleSamples;

		commandList->writeBuffer(m_ConstantBuffer, &data, sizeof(data));

		auto* sceneGraph = scene->GetSceneGraph();

		nvrhi::ComputeState state;
		state.pipeline = m_Pipeline;
		state.bindings = {
			m_BindingSets[currentSlot],
			sceneGraph->GetTriangleDescriptors()->m_DescriptorTable->GetDescriptorTable(),
			sceneGraph->GetVertexDescriptors()->m_DescriptorTable->GetDescriptorTable(),
			sceneGraph->GetMaterialDescriptors()->m_DescriptorTable,
			sceneGraph->GetTextureDescriptors()->m_DescriptorTable->GetDescriptorTable(),
			sceneGraph->GetCubemapDescriptors()->m_DescriptorTable->GetDescriptorTable(),
			sceneGraph->GetDynamicVertexDescriptors()->m_DescriptorTable
		};
		commandList->setComputeState(state);

		const auto groups = Util::Math::GetDispatchCount(resolution, 8);
		commandList->dispatch(groups.x, groups.y);
	}
}
