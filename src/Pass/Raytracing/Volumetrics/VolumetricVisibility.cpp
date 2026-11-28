#include "VolumetricVisibility.h"
#include "Renderer.h"
#include "Scene.h"
#include "ShaderCache.h"
#include "Util.h"
#include "Utils/DXVKInterop.h"

namespace Pass::Raytracing
{
	namespace
	{
		constexpr uint3 kClusterDivisor = { 8, 8, 4 };
		constexpr uint64_t kMaxVolumeVoxels = 16ull * 1024ull * 1024ull;

		// Kept alive until the GPU can no longer reference a replaced volume.
		constexpr uint64_t kRetireFrames = Constants::MAX_FRAMES_IN_FLIGHT + 1;

		constexpr float kFallbackFogDistance = 8192.0f;
		constexpr float kLightRayBias = 8.0f;
	}

	VolumetricVisibility::VolumetricVisibility(Renderer* renderer, SceneTLAS* sceneTLAS)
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

		m_Data = eastl::make_unique<VolumetricData>();

		m_ConstantBuffer = device->createBuffer(nvrhi::utils::CreateVolatileConstantBufferDesc(
			sizeof(VolumetricData), "Volumetric Data", Constants::MAX_CB_VERSIONS));

		m_Defines = Util::Shader::GetVolumetricDefines(Scene::GetSingleton()->m_Settings);

		m_SceneTLAS->GetTopLevelAS().AddListener(this);

		s_Instance = this;
	}

	VolumetricVisibility::~VolumetricVisibility()
	{
		if (s_Instance == this)
			s_Instance = nullptr;

		// The volumes are DXVK images: make sure no submitted work still references them.
		if (m_Volumes[0].handle || m_Volumes[1].handle || !m_RetiredVolumes.empty())
			GetRenderer()->GetDevice()->waitForIdle();
	}

	bool VolumetricVisibility::GetOutput(::VolumetricVisibility& output)
	{
		output = {};

		auto* pass = s_Instance;
		if (!pass || !pass->m_Output.valid)
			return false;

		// Stale when the pass was disabled or skipped
		const uint64_t frameIndex = Renderer::GetSingleton()->GetFrameIndex();
		if (pass->m_LastFrameIndex == Constants::INVALID_FRAME_INDEX || frameIndex > pass->m_LastFrameIndex + 1)
			return false;

		output = pass->m_Output;
		return true;
	}

	void VolumetricVisibility::MarkBindingsDirty()
	{
		for (auto& slot : m_BindingSetDirty)
			slot.fill(true);
	}

	void VolumetricVisibility::Initialize()
	{
		CreatePipeline();
	}

	void VolumetricVisibility::CreatePipeline()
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
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(4),    // Volumetric data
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
			nvrhi::BindingLayoutItem::Texture_SRV(24),              // Volume history
			nvrhi::BindingLayoutItem::Texture_UAV(0),               // Volume output
			nvrhi::BindingLayoutItem::Texture_UAV(1),               // Tile max depth
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(2),      // Cluster light indices
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(3)       // Cluster light counts
		};

		m_BindingLayout = device->createBindingLayout(layoutDesc);

		auto defines = Util::Shader::GetDXCDefines(m_Defines);
		defines.emplace_back(L"USE_RAY_QUERY", L"1");

		auto* sceneGraph = Scene::GetSingleton()->GetSceneGraph();

		auto createPipeline = [&](const wchar_t* entryPoint, const char* entryName, const char* name) -> nvrhi::ComputePipelineHandle {
			auto blob = ShaderCache::GetShader(L"data/shaders/raytracing/Volumetrics/VolumetricVisibility.hlsl", defines, ShaderStage::Compute, entryPoint);
			if (!blob)
				return nullptr;

			auto shader = device->createShader({ nvrhi::ShaderType::Compute, name, entryName }, blob->GetBufferPointer(), blob->GetBufferSize());
			if (!shader)
				return nullptr;

			auto pipelineDesc = nvrhi::ComputePipelineDesc()
				.setComputeShader(shader)
				.addBindingLayout(m_BindingLayout)
				.addBindingLayout(sceneGraph->GetTriangleDescriptors()->m_Layout)
				.addBindingLayout(sceneGraph->GetVertexDescriptors()->m_Layout)
				.addBindingLayout(sceneGraph->GetMaterialDescriptors()->m_Layout)
				.addBindingLayout(sceneGraph->GetTextureDescriptors()->m_Layout)
				.addBindingLayout(sceneGraph->GetCubemapDescriptors()->m_Layout)
				.addBindingLayout(sceneGraph->GetDynamicVertexDescriptors()->m_Layout);

			return device->createComputePipeline(pipelineDesc);
		};

		m_TileDepthPipeline = createPipeline(L"TileDepthMain", "TileDepthMain", "Volumetric Tile Depth");
		m_LightCullingPipeline = createPipeline(L"LightCullingMain", "LightCullingMain", "Volumetric Light Culling");
		m_VisibilityPipeline = createPipeline(L"Main", "Main", "Volumetric Visibility");

		for (auto& slot : m_BindingSets)
			slot.fill(nullptr);
		MarkBindingsDirty();
	}

	void VolumetricVisibility::SettingsChanged(const Settings& settings)
	{
		auto defines = Util::Shader::GetVolumetricDefines(settings);

		if (defines != m_Defines) {
			m_Defines = defines;
			if (m_Initialized)
				CreatePipeline();
		}

		m_HistoryValid = false;
	}

	void VolumetricVisibility::ResolutionChanged([[maybe_unused]] uint2 resolution)
	{
		MarkBindingsDirty();
		m_HistoryValid = false;
	}

	void VolumetricVisibility::ReloadShaders()
	{
		if (m_Initialized)
			CreatePipeline();
		m_HistoryValid = false;
	}

	bool VolumetricVisibility::UpdateGrid()
	{
		auto* scene = Scene::GetSingleton();
		const auto& fog = scene->m_FeatureData->ExponentialHeightFog;
		const auto* camera = scene->GetCameraData();

		// Same sizing as CS's exponential height fog volumetric grid, so the volume maps 1:1 onto it.
		uint32_t pixelSize = std::clamp(fog.volumetricGridPixelSize ? fog.volumetricGridPixelSize : 8u, 4u, 64u);
		const uint32_t gridZ = std::clamp(fog.volumetricGridSizeZ ? fog.volumetricGridSizeZ : 64u, 16u, 160u);
		const uint2 renderSize = GetRenderer()->GetDynamicResolution();

		auto getGridSize = [&](uint32_t size) {
			return uint3{
				std::max(1u, Util::Math::DivideRoundUp(renderSize.x, size)),
				std::max(1u, Util::Math::DivideRoundUp(renderSize.y, size)),
				gridZ
			};
		};

		uint3 gridSize = getGridSize(pixelSize);
		while (pixelSize < 64u && static_cast<uint64_t>(gridSize.x) * gridSize.y * gridSize.z > kMaxVolumeVoxels) {
			pixelSize++;
			gridSize = getGridSize(pixelSize);
		}

		const double startDistance = std::max(fog.volumetricFogStartDistance, 0.0f);
		const double fogDistance = fog.volumetricFogDistance > startDistance + 1.0 ? fog.volumetricFogDistance : kFallbackFogDistance;
		const double nearPlane = std::max(static_cast<double>(camera->CameraData.y), startDistance);
		const double farPlane = std::max(nearPlane + 1.0, std::max(fogDistance, startDistance + 1.0));
		const double nearWithOffset = nearPlane + 0.095 * 100.0;
		const double depthDistributionScale = std::max(static_cast<double>(fog.volumetricDepthDistributionScale), static_cast<double>(gridZ) / 120.0);
		const double farExp = std::exp2(std::min(static_cast<double>(gridZ) / depthDistributionScale, 120.0));
		const double gridZOffset = (farPlane - nearWithOffset * farExp) / (farPlane - nearWithOffset);
		const double gridZScale = (1.0 - gridZOffset) / nearWithOffset;

		const bool resized = gridSize.x != m_Data->GridSize.x || gridSize.y != m_Data->GridSize.y || gridSize.z != m_Data->GridSize.z;

		m_Data->GridSize = gridSize;
		m_Data->InvGridSize = float3(1.0f / gridSize.x, 1.0f / gridSize.y, 1.0f / gridSize.z);
		m_Data->GridZParams = float3(static_cast<float>(gridZScale), static_cast<float>(gridZOffset), static_cast<float>(depthDistributionScale));
		m_Data->PixelSize = pixelSize;
		m_Data->ClusterDivisor = kClusterDivisor;
		m_Data->ClusterSize = uint3{
			Util::Math::DivideRoundUp(gridSize.x, kClusterDivisor.x),
			Util::Math::DivideRoundUp(gridSize.y, kClusterDivisor.y),
			Util::Math::DivideRoundUp(gridSize.z, kClusterDivisor.z)
		};
		m_Data->MaxLightsPerCluster = kMaxLightsPerCluster;
		m_Data->ScatteringAnisotropy = std::clamp(fog.volumetricFogScatteringDistribution, -0.99f, 0.99f);

		return resized;
	}

	bool VolumetricVisibility::CreateVolume(Volume& volume, uint32_t index)
	{
		auto* nativeDevice = Renderer::GetNativeD3D11Device();
		if (!nativeDevice)
			return false;

		D3D11_TEXTURE3D_DESC desc11{};
		desc11.Width = m_Data->GridSize.x;
		desc11.Height = m_Data->GridSize.y;
		desc11.Depth = m_Data->GridSize.z;
		desc11.MipLevels = 1;
		desc11.Format = DXGI_FORMAT_R16G16_FLOAT;
		desc11.Usage = D3D11_USAGE_DEFAULT;
		desc11.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

		HRESULT hr = nativeDevice->CreateTexture3D(&desc11, nullptr, volume.d3d11Texture.put());
		if (FAILED(hr)) {
			logger::error("VolumetricVisibility - CreateTexture3D failed (0x{:08X})", static_cast<uint32_t>(hr));
			return false;
		}

		winrt::com_ptr<IDXGIVkInteropSurface> interopSurface;
		hr = volume.d3d11Texture->QueryInterface(__uuidof(IDXGIVkInteropSurface), interopSurface.put_void());
		if (FAILED(hr)) {
			logger::error("VolumetricVisibility - QueryInterface IDXGIVkInteropSurface failed (0x{:08X})", static_cast<uint32_t>(hr));
			volume = {};
			return false;
		}

		VkImage vkImage = VK_NULL_HANDLE;
		VkImageLayout vkLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		VkImageCreateInfo createInfo{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };

		hr = interopSurface->GetVulkanImageInfo(&vkImage, &vkLayout, &createInfo);
		if (FAILED(hr) || !vkImage) {
			logger::error("VolumetricVisibility - GetVulkanImageInfo failed (0x{:08X})", static_cast<uint32_t>(hr));
			volume = {};
			return false;
		}

		const std::string debugName = std::format("Volumetric Visibility {}", index);

		nvrhi::TextureDesc desc{};
		desc.dimension = nvrhi::TextureDimension::Texture3D;
		desc.width = m_Data->GridSize.x;
		desc.height = m_Data->GridSize.y;
		desc.depth = m_Data->GridSize.z;
		desc.mipLevels = 1;
		desc.format = Renderer::GetFormat(createInfo.format);
		desc.isUAV = true;
		desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
		desc.keepInitialState = true;
		desc.debugName = debugName.c_str();

		volume.handle = GetRenderer()->GetDevice()->createHandleForNativeTexture(nvrhi::ObjectTypes::VK_Image, vkImage, desc);
		if (!volume.handle) {
			logger::error("VolumetricVisibility - Failed to wrap {}", debugName);
			volume = {};
			return false;
		}

		return true;
	}

	void VolumetricVisibility::RetireResources()
	{
		const uint64_t frameIndex = GetRenderer()->GetFrameIndex();

		for (auto& volume : m_Volumes) {
			if (volume.handle)
				m_RetiredVolumes.push_back({ eastl::move(volume), frameIndex });
			volume = {};
		}

		m_TileMaxDepth = nullptr;
		m_ClusterLightIndices = nullptr;
		m_ClusterLightCounts = nullptr;

		for (auto& slot : m_BindingSets)
			slot.fill(nullptr);
		MarkBindingsDirty();

		m_HistoryValid = false;
		m_Output = {};
	}

	void VolumetricVisibility::ReleaseRetiredVolumes()
	{
		const uint64_t frameIndex = GetRenderer()->GetFrameIndex();

		m_RetiredVolumes.erase(
			eastl::remove_if(m_RetiredVolumes.begin(), m_RetiredVolumes.end(), [&](const RetiredVolume& retired) {
				return frameIndex >= retired.frameIndex + kRetireFrames;
			}),
			m_RetiredVolumes.end());
	}

	bool VolumetricVisibility::EnsureResources()
	{
		if (m_Volumes[0].handle && m_Volumes[1].handle && m_TileMaxDepth && m_ClusterLightIndices && m_ClusterLightCounts)
			return true;

		auto device = GetRenderer()->GetDevice();

		for (uint32_t i = 0; i < 2; i++) {
			if (!m_Volumes[i].handle && !CreateVolume(m_Volumes[i], i))
				return false;
		}

		nvrhi::TextureDesc tileDesc{};
		tileDesc.width = m_Data->GridSize.x;
		tileDesc.height = m_Data->GridSize.y;
		tileDesc.format = nvrhi::Format::R32_FLOAT;
		tileDesc.isUAV = true;
		tileDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
		tileDesc.keepInitialState = true;
		tileDesc.debugName = "Volumetric Tile Max Depth";
		m_TileMaxDepth = device->createTexture(tileDesc);

		const uint32_t numClusters = m_Data->ClusterSize.x * m_Data->ClusterSize.y * m_Data->ClusterSize.z;

		nvrhi::BufferDesc bufferDesc{};
		bufferDesc.structStride = sizeof(uint32_t);
		bufferDesc.canHaveUAVs = true;
		bufferDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
		bufferDesc.keepInitialState = true;

		bufferDesc.byteSize = static_cast<uint64_t>(numClusters) * kMaxLightsPerCluster * sizeof(uint32_t);
		bufferDesc.debugName = "Volumetric Cluster Light Indices";
		m_ClusterLightIndices = device->createBuffer(bufferDesc);

		bufferDesc.byteSize = static_cast<uint64_t>(numClusters) * sizeof(uint32_t);
		bufferDesc.debugName = "Volumetric Cluster Light Counts";
		m_ClusterLightCounts = device->createBuffer(bufferDesc);

		MarkBindingsDirty();

		return m_TileMaxDepth && m_ClusterLightIndices && m_ClusterLightCounts;
	}

	void VolumetricVisibility::CheckBindings()
	{
		const uint32_t currentSlot = GetRenderer()->GetCurrentSlot();
		const uint32_t writeIndex = m_WriteIndex;

		if (!m_BindingSetDirty[currentSlot][writeIndex] && m_BindingSets[currentSlot][writeIndex])
			return;

		auto* renderer = GetRenderer();
		auto* scene = Scene::GetSingleton();
		auto* sceneGraph = scene->GetSceneGraph();

		// Path tracing runs before the game renders the world, so its game depth is a frame old; use PT's own depth
		nvrhi::ITexture* depth = scene->IsPathTracingActive() ?
			renderer->RenderTargetManager().GetTexture(RenderTarget::ClipDepth) :
			renderer->GetDepthTexture();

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
			nvrhi::BindingSetItem::Texture_SRV(6, depth),
			nvrhi::BindingSetItem::Texture_SRV(13, renderer->GetWaterDisplacementTexture()),
			nvrhi::BindingSetItem::Texture_SRV(14, scene->GetSkinDetailNormalTexture()),
			nvrhi::BindingSetItem::Texture_SRV(15, scene->GetProjNoiseTexture()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(16, sceneGraph->GetTransformBuffer()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(17, sceneGraph->GetInstanceLightList()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(18, scene->GetSobolBuffer()),
			nvrhi::BindingSetItem::RawBuffer_SRV(19, sceneGraph->GetMeshSlotRemapBuffer()),
			nvrhi::BindingSetItem::RawBuffer_SRV(20, sceneGraph->GetPropertiesBuffer()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(23, sceneGraph->GetMeshManager()->GetInstanceTransformBuffer()),
			nvrhi::BindingSetItem::Texture_SRV(24, m_Volumes[writeIndex ^ 1].handle),
			nvrhi::BindingSetItem::Texture_UAV(0, m_Volumes[writeIndex].handle),
			nvrhi::BindingSetItem::Texture_UAV(1, m_TileMaxDepth),
			nvrhi::BindingSetItem::StructuredBuffer_UAV(2, m_ClusterLightIndices),
			nvrhi::BindingSetItem::StructuredBuffer_UAV(3, m_ClusterLightCounts)
		};

		m_BindingSets[currentSlot][writeIndex] = renderer->GetDevice()->createBindingSet(bindingSetDesc, m_BindingLayout);
		m_BindingSetDirty[currentSlot][writeIndex] = false;
	}

	void VolumetricVisibility::Execute(nvrhi::ICommandList* commandList)
	{
		auto* renderer = GetRenderer();
		auto* scene = Scene::GetSingleton();
		const auto& settings = scene->m_Settings.VolumetricSettings;

		ReleaseRetiredVolumes();

		if (!settings.Enabled) {
			m_Output = {};
			m_HistoryValid = false;
			return;
		}

		// The volume is shared as a DXVK image; native D3D12 has no zero-copy path for 3D textures.
		if (!renderer->IsVulkan()) {
			if (!m_LoggedUnsupported) {
				logger::info("VolumetricVisibility - Requires the Vulkan (DXVK) backend, disabled");
				m_LoggedUnsupported = true;
			}
			m_Output = {};
			return;
		}

		if (!m_TileDepthPipeline || !m_LightCullingPipeline || !m_VisibilityPipeline)
			return;

		if (UpdateGrid())
			RetireResources();

		if (!EnsureResources()) {
			m_Output = {};
			return;
		}

		const uint64_t frameIndex = renderer->GetFrameIndex();
		const bool historyValid = m_HistoryValid && m_LastFrameIndex != Constants::INVALID_FRAME_INDEX && frameIndex == m_LastFrameIndex + 1;

		auto* sceneGraph = scene->GetSceneGraph();
		const auto* cameraData = scene->GetCameraData();

		uint32_t flags = 0;
		if (historyValid)
			flags |= VolumetricFlags::HistoryValid;
		if (settings.SunShadows)
			flags |= VolumetricFlags::Sun;
		if (settings.LocalLightShadows)
			flags |= VolumetricFlags::LocalLights;
		if (settings.DepthCulling)
			flags |= VolumetricFlags::DepthCulling;
		if (settings.HalfRate)
			flags |= VolumetricFlags::HalfRate;

		m_Data->Flags = flags;
		m_Data->HistoryWeight = std::clamp(settings.HistoryWeight, 0.0f, 0.99f);
		m_Data->NumLights = std::min(static_cast<uint32_t>(sceneGraph->GetLights().size()), Constants::LIGHTS_MAX);
		m_Data->SunRayLength = std::max(settings.SunRayLength, 1.0f);
		m_Data->OpaqueDistance = std::max(settings.OpaqueDistance, 0.0f);
		m_Data->LightRayBias = kLightRayBias;

		commandList->writeBuffer(m_ConstantBuffer, m_Data.get(), sizeof(VolumetricData));

		CheckBindings();

		const uint32_t currentSlot = renderer->GetCurrentSlot();

		nvrhi::BindingSetVector bindings = {
			m_BindingSets[currentSlot][m_WriteIndex],
			sceneGraph->GetTriangleDescriptors()->m_DescriptorTable->GetDescriptorTable(),
			sceneGraph->GetVertexDescriptors()->m_DescriptorTable->GetDescriptorTable(),
			sceneGraph->GetMaterialDescriptors()->m_DescriptorTable,
			sceneGraph->GetTextureDescriptors()->m_DescriptorTable->GetDescriptorTable(),
			sceneGraph->GetCubemapDescriptors()->m_DescriptorTable->GetDescriptorTable(),
			sceneGraph->GetDynamicVertexDescriptors()->m_DescriptorTable
		};

		auto dispatch = [&](nvrhi::IComputePipeline* pipeline, uint3 threads, uint3 groupSize) {
			nvrhi::ComputeState state;
			state.pipeline = pipeline;
			state.bindings = bindings;
			commandList->setComputeState(state);
			commandList->dispatch(
				Util::Math::DivideRoundUp(threads.x, groupSize.x),
				Util::Math::DivideRoundUp(threads.y, groupSize.y),
				Util::Math::DivideRoundUp(threads.z, groupSize.z));
		};

		// All dispatches share one binding set, so NVRHI places no barriers between them on its own.
		auto uavBarrier = [&]() {
			commandList->setTextureState(m_TileMaxDepth, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
			commandList->setBufferState(m_ClusterLightIndices, nvrhi::ResourceStates::UnorderedAccess);
			commandList->setBufferState(m_ClusterLightCounts, nvrhi::ResourceStates::UnorderedAccess);
			commandList->commitBarriers();
		};

		if (settings.DepthCulling) {
			dispatch(m_TileDepthPipeline, uint3{ m_Data->GridSize.x, m_Data->GridSize.y, 1 }, uint3{ 8, 8, 1 });
			uavBarrier();
		}

		if (settings.LocalLightShadows) {
			dispatch(m_LightCullingPipeline, m_Data->ClusterSize, uint3{ 4, 4, 4 });
			uavBarrier();
		}

		dispatch(m_VisibilityPipeline, m_Data->GridSize, uint3{ 8, 8, 2 });

		// Publish the volume just written; CS samples it from the next frame on (same queue, ordered).
		m_Output = {};
		m_Output.texture = m_Volumes[m_WriteIndex].d3d11Texture.get();
		std::memcpy(m_Output.viewProj, &cameraData->ViewProj, sizeof(m_Output.viewProj));
		std::memcpy(m_Output.cameraData, &cameraData->CameraData, sizeof(m_Output.cameraData));
		std::memcpy(m_Output.cameraPosition, &cameraData->Position, sizeof(m_Output.cameraPosition));
		m_Output.frameIndex = static_cast<uint32_t>(frameIndex);
		m_Output.gridSize[0] = m_Data->GridSize.x;
		m_Output.gridSize[1] = m_Data->GridSize.y;
		m_Output.gridSize[2] = m_Data->GridSize.z;
		m_Output.gridZParams[0] = m_Data->GridZParams.x;
		m_Output.gridZParams[1] = m_Data->GridZParams.y;
		m_Output.gridZParams[2] = m_Data->GridZParams.z;
		m_Output.valid = 1;

		m_WriteIndex ^= 1;
		m_HistoryValid = true;
		m_LastFrameIndex = frameIndex;
	}
}
