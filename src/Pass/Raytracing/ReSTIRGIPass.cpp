#include "ReSTIRGIPass.h"
#include "Renderer.h"
#include "Scene.h"
#include "ShaderUtils.h"
#include "Util.h"
#include "Utils/Shader.h"

#include <Rtxdi/RtxdiUtils.h>

#include "interop/ReSTIRGIData.hlsli"
#include "interop/PackedSurfaceData.hlsli"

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

	ReSTIRGIPass::ReSTIRGIPass(Renderer* renderer, SceneTLAS* sceneTLAS)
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
			sizeof(ReSTIRGIData), "ReSTIR GI Data", Constants::MAX_CB_VERSIONS));

		const auto& settings = Scene::GetSingleton()->m_Settings;
		m_Defines = Util::Shader::GetReSTIRDefines(settings);
		m_Enabled = settings.ReSTIRGI.Enabled;

		CreateContext();

		m_SceneTLAS->GetTopLevelAS().AddListener(this);
	}

	void ReSTIRGIPass::CreateContext()
	{
		const uint2 resolution = GetRenderer()->GetResolution();

		rtxdi::ReSTIRGIStaticParameters staticParams;
		staticParams.RenderWidth = resolution.x;
		staticParams.RenderHeight = resolution.y;
		staticParams.CheckerboardSamplingMode = rtxdi::CheckerboardMode::Off;

		m_Context = eastl::make_unique<rtxdi::ReSTIRGIContext>(staticParams);

		ApplySettings(Scene::GetSingleton()->m_Settings);
	}

	void ReSTIRGIPass::ApplySettings(const Settings& settings)
	{
		const auto& restirGI = settings.ReSTIRGI;

		const auto mode = static_cast<rtxdi::ReSTIRGI_ResamplingMode>(restirGI.ResamplingMode);
		if (mode != m_Context->GetResamplingMode()) {
			// Each mode keeps its history in a different reservoir array
			ResetHistory();
			m_Context->SetResamplingMode(mode);
		}

		const bool temporal = mode != rtxdi::ReSTIRGI_ResamplingMode::None && mode != rtxdi::ReSTIRGI_ResamplingMode::Spatial;
		const auto maxHistoryLength = static_cast<uint32_t>(std::max(restirGI.MaxHistoryLength, 0));
		const auto maxReservoirAge = static_cast<uint32_t>(std::clamp(restirGI.MaxReservoirAge, 0, 255));
		const auto numSpatialSamples = static_cast<uint32_t>(std::clamp(restirGI.SpatialNumSamples, 0, 26));

		auto temporalParams = rtxdi::GetDefaultReSTIRGITemporalResamplingParams();
		temporalParams.depthThreshold = restirGI.TemporalDepthThreshold;
		temporalParams.normalThreshold = restirGI.TemporalNormalThreshold;
		temporalParams.maxHistoryLength = maxHistoryLength;
		// The temporal pass also creates the initial reservoirs, an age of zero rejects all history
		temporalParams.maxReservoirAge = temporal ? maxReservoirAge : 0;
		temporalParams.enablePermutationSampling = restirGI.EnablePermutationSampling;
		temporalParams.enableFallbackSampling = restirGI.EnableFallbackSampling;
		temporalParams.biasCorrectionMode = static_cast<RTXDI_GIBiasCorrectionMode>(restirGI.TemporalBiasCorrection);
		m_Context->SetTemporalResamplingParameters(temporalParams);

		auto spatialParams = rtxdi::GetDefaultReSTIRGISpatialResamplingParams();
		spatialParams.depthThreshold = restirGI.SpatialDepthThreshold;
		spatialParams.normalThreshold = restirGI.SpatialNormalThreshold;
		spatialParams.numSamples = numSpatialSamples;
		spatialParams.samplingRadius = restirGI.SpatialSamplingRadius;
		spatialParams.biasCorrectionMode = static_cast<RTXDI_GIBiasCorrectionMode>(restirGI.SpatialBiasCorrection);
		m_Context->SetSpatialResamplingParameters(spatialParams);

		auto fusedParams = rtxdi::GetDefaultReSTIRGISpatioTemporalResamplingParams();
		fusedParams.depthThreshold = restirGI.TemporalDepthThreshold;
		fusedParams.normalThreshold = restirGI.TemporalNormalThreshold;
		fusedParams.maxHistoryLength = maxHistoryLength;
		fusedParams.maxReservoirAge = maxReservoirAge;
		fusedParams.enablePermutationSampling = restirGI.EnablePermutationSampling;
		fusedParams.enableFallbackSampling = restirGI.EnableFallbackSampling;
		fusedParams.biasCorrectionMode = static_cast<RTXDI_GIBiasCorrectionMode>(restirGI.TemporalBiasCorrection);
		fusedParams.numSamples = numSpatialSamples;
		fusedParams.samplingRadius = restirGI.SpatialSamplingRadius;
		m_Context->SetSpatioTemporalResamplingParameters(fusedParams);

		auto boilingParams = rtxdi::GetDefaultReSTIRGIBoilingFilterParams();
		boilingParams.enableBoilingFilter = restirGI.EnableBoilingFilter;
		boilingParams.boilingFilterStrength = restirGI.BoilingFilterStrength;
		m_Context->SetBoilingFilterParameters(boilingParams);

		auto finalParams = rtxdi::GetDefaultReSTIRGIFinalShadingParams();
		finalParams.enableFinalVisibility = restirGI.EnableFinalVisibility;
		finalParams.enableFinalMIS = restirGI.EnableFinalMIS;
		m_Context->SetFinalShadingParameters(finalParams);
	}

	void ReSTIRGIPass::CreateBuffers()
	{
		auto device = GetRenderer()->GetDevice();
		const uint2 resolution = GetRenderer()->GetResolution();

		nvrhi::BufferDesc bufferDesc;
		bufferDesc.canHaveUAVs = true;
		bufferDesc.keepInitialState = true;
		bufferDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;

		bufferDesc.structStride = sizeof(RTXDI_PackedGIReservoir);
		bufferDesc.byteSize = 2ull * m_Context->GetReservoirBufferParameters().reservoirArrayPitch * bufferDesc.structStride;
		bufferDesc.debugName = "ReSTIR GI Reservoir Buffer";
		m_ReservoirBuffer = device->createBuffer(bufferDesc);

		bufferDesc.structStride = sizeof(PackedSurfaceData);
		bufferDesc.byteSize = 2ull * resolution.x * resolution.y * bufferDesc.structStride;
		bufferDesc.debugName = "ReSTIR GI Surface Data Buffer";
		m_SurfaceDataBuffer = device->createBuffer(bufferDesc);

		nvrhi::TextureDesc textureDesc;
		textureDesc.width = resolution.x;
		textureDesc.height = resolution.y;
		textureDesc.isUAV = true;
		textureDesc.keepInitialState = true;
		textureDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;

		textureDesc.format = nvrhi::Format::RGBA32_FLOAT;
		textureDesc.debugName = "ReSTIR GI Secondary Position/Normal";
		m_SecondaryPositionNormal = device->createTexture(textureDesc);

		textureDesc.debugName = "ReSTIR GI Secondary Radiance";
		m_SecondaryRadiance = device->createTexture(textureDesc);

		textureDesc.format = nvrhi::Format::RGBA16_FLOAT;
		textureDesc.debugName = "ReSTIR GI Throughput";
		m_Throughput = device->createTexture(textureDesc);

		logger::info("ReSTIR GI buffers created ({}x{})", resolution.x, resolution.y);
	}

	void ReSTIRGIPass::CreateNeighborOffsets(nvrhi::ICommandList* commandList)
	{
		eastl::vector<uint8_t> offsets(Constants::RESTIR_NEIGHBOR_OFFSETS * 2);
		rtxdi::FillNeighborOffsetBuffer(offsets.data(), Constants::RESTIR_NEIGHBOR_OFFSETS);

		nvrhi::BufferDesc desc;
		desc.byteSize = offsets.size();
		desc.format = nvrhi::Format::RG8_SNORM;
		desc.canHaveTypedViews = true;
		desc.keepInitialState = true;
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.debugName = "ReSTIR GI Neighbor Offsets";
		m_NeighborOffsetBuffer = GetRenderer()->GetDevice()->createBuffer(desc);

		commandList->writeBuffer(m_NeighborOffsetBuffer, offsets.data(), offsets.size());
	}

	void ReSTIRGIPass::ReleaseBuffers()
	{
		m_ReservoirBuffer = nullptr;
		m_SurfaceDataBuffer = nullptr;
		m_SecondaryPositionNormal = nullptr;
		m_SecondaryRadiance = nullptr;
		m_Throughput = nullptr;
		m_BindingSets.fill(nullptr);
		m_BindingSetDirty.fill(true);
		ResetHistory();
	}

	uint64_t ReSTIRGIPass::GetAllocatedMemory() const
	{
		uint64_t bytes = 0;
		for (const auto& buffer : { m_ReservoirBuffer, m_SurfaceDataBuffer, m_NeighborOffsetBuffer })
			if (buffer)
				bytes += buffer->getDesc().byteSize;
		for (const auto& texture : { m_SecondaryPositionNormal, m_SecondaryRadiance, m_Throughput })
			if (texture)
				bytes += GetRenderer()->GetDevice()->getTextureMemoryRequirements(texture).size;
		return bytes;
	}

	void ReSTIRGIPass::AddPathTracerBindings(nvrhi::BindingLayoutDesc& layoutDesc)
	{
		layoutDesc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(13));          // Secondary position/normal
		layoutDesc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(14));          // Secondary radiance
		layoutDesc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(15));          // Throughput
		layoutDesc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(17)); // Surfaces
	}

	void ReSTIRGIPass::AddPathTracerBindings(nvrhi::BindingSetDesc& bindingSetDesc)
	{
		if (!m_ReservoirBuffer)
			CreateBuffers();

		bindingSetDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(13, m_SecondaryPositionNormal));
		bindingSetDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(14, m_SecondaryRadiance));
		bindingSetDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(15, m_Throughput));
		bindingSetDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(17, m_SurfaceDataBuffer));
	}

	void ReSTIRGIPass::CreateBindingLayout()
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
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(4),    // ReSTIR GI data
			nvrhi::BindingLayoutItem::RayTracingAccelStruct(0),
			nvrhi::BindingLayoutItem::Texture_SRV(1),
			nvrhi::BindingLayoutItem::Texture_SRV(2),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(3),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(4),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(5),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(6),      // Surfaces
			nvrhi::BindingLayoutItem::Texture_SRV(7),               // Secondary position/normal
			nvrhi::BindingLayoutItem::TypedBuffer_SRV(8),           // Neighbor offsets
			nvrhi::BindingLayoutItem::Texture_SRV(9),               // Motion vectors
			nvrhi::BindingLayoutItem::Texture_SRV(12),              // Secondary radiance
			nvrhi::BindingLayoutItem::Texture_SRV(13),              // Water displacement
			nvrhi::BindingLayoutItem::Texture_SRV(14),
			nvrhi::BindingLayoutItem::Texture_SRV(15),              // Projection noise
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(16),     // Transforms
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(17),     // Instance light list
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(18),     // Precomputed Sobol Buffer
			nvrhi::BindingLayoutItem::RawBuffer_SRV(19),            // MeshSlotRemap
			nvrhi::BindingLayoutItem::RawBuffer_SRV(20),            // PropertiesBuffer
			nvrhi::BindingLayoutItem::Texture_SRV(21),              // Throughput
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

	void ReSTIRGIPass::CreatePipeline()
	{
		m_BindingSets.fill(nullptr);
		m_BindingSetDirty.fill(true);
		ResetHistory();

		CreateBindingLayout();

		auto device = GetRenderer()->GetDevice();
		auto* sceneGraph = Scene::GetSingleton()->GetSceneGraph();

		auto defines = Util::Shader::GetDXCDefines(m_Defines);
		defines.emplace_back(L"USE_RAY_QUERY", L"1");

		auto createPipeline = [&](const wchar_t* shaderPath, const char* name) -> nvrhi::ComputePipelineHandle {
			winrt::com_ptr<IDxcBlob> blob;
			ShaderUtils::CompileShader(blob, shaderPath, defines, ShaderStage::Compute);
			if (!blob) {
				logger::error("ReSTIRGIPass::CreatePipeline - Failed to compile {} shader.", name);
				return nullptr;
			}

			auto shader = device->createShader({ nvrhi::ShaderType::Compute, name, "Main" }, blob->GetBufferPointer(), blob->GetBufferSize());
			if (!shader) {
				logger::error("ReSTIRGIPass::CreatePipeline - Failed to create {} shader.", name);
				return nullptr;
			}

			auto pipeline = device->createComputePipeline(nvrhi::ComputePipelineDesc()
				.setComputeShader(shader)
				.addBindingLayout(m_BindingLayout)
				.addBindingLayout(sceneGraph->GetTriangleDescriptors()->m_Layout)
				.addBindingLayout(sceneGraph->GetVertexDescriptors()->m_Layout)
				.addBindingLayout(sceneGraph->GetMaterialDescriptors()->m_Layout)
				.addBindingLayout(sceneGraph->GetTextureDescriptors()->m_Layout)
				.addBindingLayout(sceneGraph->GetCubemapDescriptors()->m_Layout)
				.addBindingLayout(sceneGraph->GetDynamicVertexDescriptors()->m_Layout));
			if (!pipeline)
				logger::error("ReSTIRGIPass::CreatePipeline - Failed to create {} pipeline.", name);

			return pipeline;
		};

		m_TemporalPipeline = createPipeline(L"data/shaders/raytracing/RTXDI/ReSTIRGI/GITemporalResampling.hlsl", "ReSTIR GI Temporal");
		m_SpatialPipeline = createPipeline(L"data/shaders/raytracing/RTXDI/ReSTIRGI/GISpatialResampling.hlsl", "ReSTIR GI Spatial");
		m_FusedPipeline = createPipeline(L"data/shaders/raytracing/RTXDI/ReSTIRGI/GIFusedResampling.hlsl", "ReSTIR GI Fused");
		m_FinalShadingPipeline = createPipeline(L"data/shaders/raytracing/RTXDI/ReSTIRGI/GIFinalShading.hlsl", "ReSTIR GI Final Shading");
	}

	void ReSTIRGIPass::SettingsChanged(const Settings& settings)
	{
		m_Enabled = settings.ReSTIRGI.Enabled;

		ApplySettings(settings);

		auto defines = Util::Shader::GetReSTIRDefines(settings);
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

	void ReSTIRGIPass::ResolutionChanged([[maybe_unused]] uint2 resolution)
	{
		// Recreated at the new size on next use
		ReleaseBuffers();
		CreateContext();
	}

	void ReSTIRGIPass::ReloadShaders()
	{
		if (m_Initialized)
			CreatePipeline();
	}

	void ReSTIRGIPass::CheckBindings()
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
			nvrhi::BindingSetItem::Texture_SRV(7, m_SecondaryPositionNormal),
			nvrhi::BindingSetItem::TypedBuffer_SRV(8, m_NeighborOffsetBuffer),
			nvrhi::BindingSetItem::Texture_SRV(9, textureManager.GetTexture(RenderTarget::MotionVectors3D)),
			nvrhi::BindingSetItem::Texture_SRV(12, m_SecondaryRadiance),
			nvrhi::BindingSetItem::Texture_SRV(13, renderer->GetWaterDisplacementTexture()),
			nvrhi::BindingSetItem::Texture_SRV(14, scene->GetSkinDetailNormalTexture()),
			nvrhi::BindingSetItem::Texture_SRV(15, scene->GetProjNoiseTexture()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(16, sceneGraph->GetTransformBuffer()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(17, sceneGraph->GetInstanceLightList()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(18, scene->GetSobolBuffer()),
			nvrhi::BindingSetItem::RawBuffer_SRV(19, sceneGraph->GetMeshSlotRemapBuffer()),
			nvrhi::BindingSetItem::RawBuffer_SRV(20, sceneGraph->GetPropertiesBuffer()),
			nvrhi::BindingSetItem::Texture_SRV(21, m_Throughput),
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

	void ReSTIRGIPass::FillConstantBuffer(nvrhi::ICommandList* commandList)
	{
		const uint32_t frameIndex = Scene::GetSingleton()->GetCameraData()->FrameIndex;
		m_Context->SetFrameIndex(frameIndex);

		ReSTIRGIData data{};
		auto& params = data.giParams;
		params.reservoirBufferParams = m_Context->GetReservoirBufferParameters();
		params.bufferIndices = m_Context->GetBufferIndices();
		params.temporalResamplingParams = m_Context->GetTemporalResamplingParameters();
		params.boilingFilterParams = m_Context->GetBoilingFilterParameters();
		params.spatialResamplingParams = m_Context->GetSpatialResamplingParameters();
		params.spatioTemporalResamplingParams = m_Context->GetSpatioTemporalResamplingParameters();
		params.finalShadingParams = m_Context->GetFinalShadingParameters();

		// The context only sets this for the temporal parameters
		params.spatioTemporalResamplingParams.uniformRandomNumber = params.temporalResamplingParams.uniformRandomNumber;

		const auto mode = m_Context->GetResamplingMode();
		if (mode == rtxdi::ReSTIRGI_ResamplingMode::None || mode == rtxdi::ReSTIRGI_ResamplingMode::Spatial) {
			// The context leaves these at the previous mode's values. The temporal pass still runs to
			// create the initial reservoirs, where the next pass reads them.
			params.bufferIndices.temporalResamplingInputBufferIndex = 1;
			params.bufferIndices.temporalResamplingOutputBufferIndex = 0;
		}

		data.runtimeParams.neighborOffsetMask = Constants::RESTIR_NEIGHBOR_OFFSETS - 1;
		data.runtimeParams.frameIndex = frameIndex;

		commandList->writeBuffer(m_ConstantBuffer, &data, sizeof(data));
	}

	void ReSTIRGIPass::Execute(nvrhi::ICommandList* commandList)
	{
		if (!m_Enabled || !m_TemporalPipeline || !m_SpatialPipeline || !m_FusedPipeline || !m_FinalShadingPipeline)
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

		FillConstantBuffer(commandList);

		auto* sceneGraph = scene->GetSceneGraph();

		nvrhi::ComputeState state;
		state.bindings = {
			m_BindingSets[currentSlot],
			sceneGraph->GetTriangleDescriptors()->m_DescriptorTable->GetDescriptorTable(),
			sceneGraph->GetVertexDescriptors()->m_DescriptorTable->GetDescriptorTable(),
			sceneGraph->GetMaterialDescriptors()->m_DescriptorTable,
			sceneGraph->GetTextureDescriptors()->m_DescriptorTable->GetDescriptorTable(),
			sceneGraph->GetCubemapDescriptors()->m_DescriptorTable->GetDescriptorTable(),
			sceneGraph->GetDynamicVertexDescriptors()->m_DescriptorTable
		};

		const auto groups = Util::Math::GetDispatchCount(resolution, 8);

		auto dispatch = [&](nvrhi::IComputePipeline* pipeline) {
			// Not placed automatically: nvrhi skips the bindings when only the pipeline changes
			nvrhi::utils::BufferUavBarrier(commandList, m_ReservoirBuffer);

			state.pipeline = pipeline;
			commandList->setComputeState(state);
			commandList->dispatch(groups.x, groups.y);
		};

		const auto mode = m_Context->GetResamplingMode();
		if (mode == rtxdi::ReSTIRGI_ResamplingMode::FusedSpatiotemporal) {
			dispatch(m_FusedPipeline);
		} else {
			dispatch(m_TemporalPipeline);

			if (mode == rtxdi::ReSTIRGI_ResamplingMode::Spatial || mode == rtxdi::ReSTIRGI_ResamplingMode::TemporalAndSpatial)
				dispatch(m_SpatialPipeline);
		}

		dispatch(m_FinalShadingPipeline);
	}
}
