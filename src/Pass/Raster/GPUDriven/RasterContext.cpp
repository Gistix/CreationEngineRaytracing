#include "RasterContext.h"
#include "Hooks.h"
#include "Renderer.h"
#include "Scene.h"
#include "Pass/Raytracing/Common/SceneTLAS.h"
#include "Utils/Math.h"

namespace Pass::Raster::GPUDriven
{
	namespace
	{
		constexpr uint32_t kDrawGranularity = 4096;
		constexpr uint32_t kOccludedBitsSize = ((Constants::NUM_MESHES_MAX + 31) / 32) * 4;

		struct DrawPushConstants
		{
			uint32_t drawIndex;  // overwritten per draw by the indirect command signature
			uint32_t viewIndex;
		};

		struct ResolvePushConstants
		{
			uint2 offset;
			uint2 size;
			uint32_t slice;
		};

		struct HiZPushConstants
		{
			uint2 srcSize;
			uint2 dstSize;
		};

		// As the game: only two sided materials draw their back faces
		nvrhi::RasterCullMode GetCullMode(uint32_t drawClass)
		{
			return drawClass == RasterDrawClass::TwoSided || drawClass == RasterDrawClass::AlphaTestTwoSided ? nvrhi::RasterCullMode::None : nvrhi::RasterCullMode::Back;
		}

		nvrhi::ShaderHandle Compile(nvrhi::IDevice* device, const wchar_t* path, const eastl::vector<DxcDefine>& defines, ShaderStage stage, nvrhi::ShaderType type, const wchar_t* entryPoint, const char* name)
		{
			winrt::com_ptr<IDxcBlob> blob;
			ShaderUtils::CompileShader(blob, path, defines, stage, entryPoint);
			if (!blob)
				return nullptr;

			return device->createShader({ type, "", name }, blob->GetBufferPointer(), blob->GetBufferSize());
		}
	}

	Context::Context(Renderer* renderer) :
		m_Renderer(renderer)
	{
		auto* device = renderer->GetDevice();

		m_RaytracingData = eastl::make_unique<RaytracingData>();
		m_RaytracingBuffer = device->createBuffer(nvrhi::utils::CreateVolatileConstantBufferDesc(
			sizeof(RaytracingData), "Raster Raytracing Data", Constants::MAX_CB_VERSIONS));

		m_CullConstants = device->createBuffer(nvrhi::utils::CreateVolatileConstantBufferDesc(
			sizeof(RasterCullConstants), "Raster Cull Constants", Constants::MAX_CB_VERSIONS));

		m_ViewBuffer = device->createBuffer(nvrhi::BufferDesc()
			.setByteSize(kMaxViews * sizeof(RasterView))
			.setStructStride(sizeof(RasterView))
			.setDebugName("Raster Views")
			.enableAutomaticStateTracking(nvrhi::ResourceStates::ShaderResource));

		m_OccludedBits = device->createBuffer(nvrhi::BufferDesc()
			.setByteSize(kOccludedBitsSize)
			.setCanHaveRawViews(true)
			.setCanHaveUAVs(true)
			.setDebugName("Raster Occluded Bits")
			.enableAutomaticStateTracking(nvrhi::ResourceStates::UnorderedAccess));

		m_DrawCountBuffer = device->createBuffer(nvrhi::BufferDesc()
			.setByteSize((kMaxViews + 1) * RasterDrawLists::Count * sizeof(uint32_t))
			.setCanHaveRawViews(true)
			.setCanHaveUAVs(true)
			.setIsDrawIndirectArgs(true)
			.setDebugName("Raster Draw Counts")
			.enableAutomaticStateTracking(nvrhi::ResourceStates::IndirectArgument));

		// Materials, filtered as the game does
		float maxAnisotropy = 1.0f;
#if defined(FALLOUT4)
		if (auto* setting = RE::GetINISetting("iMaxAnisotropy:Display"))
			maxAnisotropy = static_cast<float>(std::clamp(setting->GetInt(), 1, 16));
#endif
		m_LinearWrapSampler = device->createSampler(nvrhi::SamplerDesc().setAllAddressModes(nvrhi::SamplerAddressMode::Wrap).setAllFilters(true).setMaxAnisotropy(maxAnisotropy));
		m_LinearClampSampler = device->createSampler(nvrhi::SamplerDesc().setAllAddressModes(nvrhi::SamplerAddressMode::Clamp).setAllFilters(true));
		m_PointWrapSampler = device->createSampler(nvrhi::SamplerDesc().setAllAddressModes(nvrhi::SamplerAddressMode::Wrap).setAllFilters(false));
	}

	void Context::SetTargets(const RasterTargets& targets)
	{
		m_Targets = targets;

		void* gbuffer[] = { targets.albedo, targets.normal, targets.material, targets.auxA, targets.specTint, targets.motionVectors };
		const char* names[] = { "Raster Albedo", "Raster Normal", "Raster Material", "Raster AuxA", "Raster SpecTint", "Raster Motion Vectors" };

		// Common: D3D11 reads them after the shared fence, so every command list hands them back in COMMON
		constexpr auto kShared = nvrhi::ResourceStates::Common;

		for (size_t i = 0; i < std::size(gbuffer); i++)
			m_GBufferTargets[i] = gbuffer[i] ? Renderer::WrapNativeTexture(gbuffer[i], names[i], kShared) : nullptr;

		m_SharedDepth = targets.depth ? Renderer::WrapNativeTexture(targets.depth, "Raster Depth", kShared) : nullptr;
		m_SharedShadowDepth = targets.shadowDepth ? Renderer::WrapNativeTexture(targets.shadowDepth, "Raster Shadow Depth", kShared) : nullptr;

		m_GBufferFramebuffer = nullptr;
		ResetPipelines(false);

		// The shadow depth array follows the caller's size
		m_ShadowDepth = nullptr;
		m_ShadowFramebuffers.clear();
	}

	void Context::ResolutionChanged()
	{
		m_MainDepth = nullptr;
		m_MainDepthFramebuffer = nullptr;
		m_HiZ = nullptr;
		m_HiZBindingSets.clear();
		m_GBufferFramebuffer = nullptr;

		ResetPipelines(true);
	}

	void Context::ResetPipelines(bool depth)
	{
		if (depth) {
			for (auto& classes : m_DepthPipelines)
				for (auto& variants : classes)
					for (auto& pipeline : variants)
						pipeline = nullptr;
		}

		for (auto& variants : m_GBufferPipelines)
			for (auto& pipeline : variants)
				pipeline = nullptr;
	}

	void Context::CreatePipelines()
	{
		auto* device = m_Renderer->GetDevice();

		// Culling
		{
			m_CullBindingLayout = device->createBindingLayout(nvrhi::BindingLayoutDesc()
				.setVisibility(nvrhi::ShaderType::Compute)
				.addItem(nvrhi::BindingLayoutItem::VolatileConstantBuffer(0))
				.addItem(nvrhi::BindingLayoutItem::VolatileConstantBuffer(1))
				.addItem(nvrhi::BindingLayoutItem::RawBuffer_SRV(0))         // MeshSlotRemap
				.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1))  // Meshes
				.addItem(nvrhi::BindingLayoutItem::RawBuffer_SRV(2))         // Properties
				.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(3))  // InstanceBounds
				.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(4))  // Views
				.addItem(nvrhi::BindingLayoutItem::Texture_SRV(5))           // HiZ
				.addItem(nvrhi::BindingLayoutItem::RawBuffer_SRV(6))         // Materials
				.addItem(nvrhi::BindingLayoutItem::RawBuffer_SRV(7))         // IndexPoolTable
				.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(8))  // Instances
				.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(9))  // Transforms
				.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(10)) // MeshBounds
				.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0))  // Args
				.addItem(nvrhi::BindingLayoutItem::RawBuffer_UAV(1))         // OccludedBits
				.addItem(nvrhi::BindingLayoutItem::RawBuffer_UAV(2))         // DrawCounts
				.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(3)));  // IndexedArgs

			m_CullShader = Compile(device, L"data/shaders/GPUDriven/Cull.hlsl", {}, ShaderStage::Compute, nvrhi::ShaderType::Compute, L"Main", "Main");
			if (m_CullShader)
				m_CullPipeline = device->createComputePipeline(nvrhi::ComputePipelineDesc().setComputeShader(m_CullShader).addBindingLayout(m_CullBindingLayout));

			m_CullBindingSetDirty.fill(true);
		}

		// HiZ
		{
			m_HiZBindingLayout = device->createBindingLayout(nvrhi::BindingLayoutDesc()
				.setVisibility(nvrhi::ShaderType::Compute)
				.addItem(nvrhi::BindingLayoutItem::PushConstants(0, sizeof(HiZPushConstants)))
				.addItem(nvrhi::BindingLayoutItem::Texture_SRV(0))
				.addItem(nvrhi::BindingLayoutItem::Texture_UAV(0)));

			m_HiZShader = Compile(device, L"data/shaders/GPUDriven/HiZ.hlsl", {}, ShaderStage::Compute, nvrhi::ShaderType::Compute, L"Main", "Main");
			if (m_HiZShader)
				m_HiZPipeline = device->createComputePipeline(nvrhi::ComputePipelineDesc().setComputeShader(m_HiZShader).addBindingLayout(m_HiZBindingLayout));

			m_HiZBindingSets.clear();
		}

		// Depth resolve
		{
			m_ResolveBindingLayout = device->createBindingLayout(nvrhi::BindingLayoutDesc()
				.setVisibility(nvrhi::ShaderType::Compute)
				.addItem(nvrhi::BindingLayoutItem::PushConstants(0, sizeof(ResolvePushConstants)))
				.addItem(nvrhi::BindingLayoutItem::Texture_SRV(0))
				.addItem(nvrhi::BindingLayoutItem::Texture_UAV(0)));

			m_ResolveShader = Compile(device, L"data/shaders/GPUDriven/DepthResolve.hlsl", {}, ShaderStage::Compute, nvrhi::ShaderType::Compute, L"Main", "Main");
			if (m_ResolveShader)
				m_ResolvePipeline = device->createComputePipeline(nvrhi::ComputePipelineDesc().setComputeShader(m_ResolveShader).addBindingLayout(m_ResolveBindingLayout));
		}

		// Raster
		{
			nvrhi::BindingLayoutDesc layoutDesc;
			layoutDesc.visibility = nvrhi::ShaderType::All;
			layoutDesc.bindings = {
				nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
				nvrhi::BindingLayoutItem::VolatileConstantBuffer(1),
				nvrhi::BindingLayoutItem::VolatileConstantBuffer(2),
				nvrhi::BindingLayoutItem::PushConstants(3, sizeof(DrawPushConstants)),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV(2),
				nvrhi::BindingLayoutItem::RawBuffer_SRV(3),
				nvrhi::BindingLayoutItem::RawBuffer_SRV(4),
				nvrhi::BindingLayoutItem::Texture_SRV(5),
				nvrhi::BindingLayoutItem::Texture_SRV(6),
				nvrhi::BindingLayoutItem::Texture_SRV(7),
				nvrhi::BindingLayoutItem::Texture_SRV(8),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV(9),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV(10),
				nvrhi::BindingLayoutItem::Sampler(0),
				nvrhi::BindingLayoutItem::Sampler(1),
				nvrhi::BindingLayoutItem::Sampler(2)
			};
			m_GraphicsBindingLayout = device->createBindingLayout(layoutDesc);

			const wchar_t* depthPath = L"data/shaders/GPUDriven/Depth.hlsl";
			m_DepthVS[0] = Compile(device, depthPath, {}, ShaderStage::Vertex, nvrhi::ShaderType::Vertex, L"MainVS", "MainVS");
			m_DepthVS[1] = Compile(device, depthPath, { { L"RASTER_INDEXED", L"" } }, ShaderStage::Vertex, nvrhi::ShaderType::Vertex, L"MainVS", "MainVS Indexed");
			m_AlphaTestVS[0] = Compile(device, depthPath, { { L"ALPHA_TEST", L"" } }, ShaderStage::Vertex, nvrhi::ShaderType::Vertex, L"MainVS", "MainVS");
			m_AlphaTestVS[1] = Compile(device, depthPath, { { L"ALPHA_TEST", L"" }, { L"RASTER_INDEXED", L"" } }, ShaderStage::Vertex, nvrhi::ShaderType::Vertex, L"MainVS", "MainVS Indexed");
			m_AlphaTestPS = Compile(device, depthPath, { { L"ALPHA_TEST", L"" } }, ShaderStage::Pixel, nvrhi::ShaderType::Pixel, L"AlphaTestPS", "AlphaTestPS");

			const wchar_t* gbufferPath = L"data/shaders/GPUDriven/DeferredGBuffer.hlsl";
			m_GBufferVS[0] = Compile(device, gbufferPath, { { L"RASTER", L"" } }, ShaderStage::Vertex, nvrhi::ShaderType::Vertex, L"MainVS", "MainVS");
			m_GBufferVS[1] = Compile(device, gbufferPath, { { L"RASTER", L"" }, { L"RASTER_INDEXED", L"" } }, ShaderStage::Vertex, nvrhi::ShaderType::Vertex, L"MainVS", "MainVS Indexed");
			m_GBufferPS = Compile(device, gbufferPath, { { L"RASTER", L"" } }, ShaderStage::Pixel, nvrhi::ShaderType::Pixel, L"MainPS", "MainPS");

			m_GraphicsBindingSetDirty.fill(true);

			ResetPipelines(true);
		}
	}

	void Context::EnsureBuffers(uint32_t numDraws)
	{
		const uint32_t maxDraws = Util::Math::DivideRoundUp(eastl::max(numDraws, 1u), kDrawGranularity) * kDrawGranularity;
		if (m_ArgsBuffer && maxDraws <= m_MaxDraws)
			return;

		m_MaxDraws = maxDraws;

		// kMaxViews views plus the main view's recovery lists
		const uint64_t records = uint64_t(kMaxViews + 1) * m_MaxDraws;

		m_ArgsBuffer = m_Renderer->GetDevice()->createBuffer(nvrhi::BufferDesc()
			.setByteSize(records * sizeof(DrawIndirectCommand))
			.setStructStride(sizeof(DrawIndirectCommand))
			.setCanHaveUAVs(true)
			.setIsDrawIndirectArgs(true)
			.setDebugName("Raster Indirect Args")
			.enableAutomaticStateTracking(nvrhi::ResourceStates::IndirectArgument));

		m_IndexedArgsBuffer = m_Renderer->GetDevice()->createBuffer(nvrhi::BufferDesc()
			.setByteSize(records * sizeof(DrawIndexedIndirectCommand))
			.setStructStride(sizeof(DrawIndexedIndirectCommand))
			.setCanHaveUAVs(true)
			.setIsDrawIndirectArgs(true)
			.setDebugName("Raster Indexed Indirect Args")
			.enableAutomaticStateTracking(nvrhi::ResourceStates::IndirectArgument));

		m_CullBindingSetDirty.fill(true);

		logger::info("Raster: indirect args sized for {} draws ({} MiB)", m_MaxDraws, (records * (sizeof(DrawIndirectCommand) + sizeof(DrawIndexedIndirectCommand))) >> 20);
	}

	void Context::EnsureDepthTargets()
	{
		auto* device = m_Renderer->GetDevice();

		if (!m_MainDepth) {
			const uint2 resolution = m_Renderer->GetResolution();

			m_MainDepth = device->createTexture(nvrhi::TextureDesc()
				.setWidth(resolution.x)
				.setHeight(resolution.y)
				.setFormat(nvrhi::Format::D32)
				.setIsRenderTarget(true)
				.setInitialState(nvrhi::ResourceStates::DepthWrite)
				.setKeepInitialState(true)
				.setClearValue(nvrhi::Color(1.0f))
				.setDebugName("Raster Main Depth"));

			m_HiZSize = { eastl::max((resolution.x + 1) / 2, 1u), eastl::max((resolution.y + 1) / 2, 1u) };
			m_HiZMipCount = static_cast<uint32_t>(std::floor(std::log2(static_cast<float>(eastl::max(m_HiZSize.x, m_HiZSize.y))))) + 1;

			m_HiZ = device->createTexture(nvrhi::TextureDesc()
				.setWidth(m_HiZSize.x)
				.setHeight(m_HiZSize.y)
				.setMipLevels(m_HiZMipCount)
				.setFormat(nvrhi::Format::R32_FLOAT)
				.setIsUAV(true)
				.setInitialState(nvrhi::ResourceStates::ShaderResource)
				.setKeepInitialState(true)
				.setDebugName("Raster HiZ"));

			m_HiZNeedsClear = true;
			m_HiZBindingSets.clear();
			m_CullBindingSetDirty.fill(true);
		}

		if (!m_ShadowDepth && m_SharedShadowDepth) {
			const auto& shared = m_SharedShadowDepth->getDesc();

			m_ShadowDepth = device->createTexture(nvrhi::TextureDesc()
				.setDimension(nvrhi::TextureDimension::Texture2DArray)
				.setWidth(shared.width)
				.setHeight(shared.height)
				.setArraySize(shared.arraySize)
				.setFormat(nvrhi::Format::D32)
				.setIsRenderTarget(true)
				.setInitialState(nvrhi::ResourceStates::DepthWrite)
				.setKeepInitialState(true)
				.setClearValue(nvrhi::Color(1.0f))
				.setDebugName("Raster Shadow Depth"));

			m_ShadowFramebuffers.clear();
			m_ShadowFramebuffers.resize(shared.arraySize);
		}

		if (m_HiZBindingSets.empty() && m_HiZPipeline) {
			for (uint32_t mip = 0; mip < m_HiZMipCount; mip++) {
				nvrhi::BindingSetDesc desc;
				desc.bindings = {
					nvrhi::BindingSetItem::PushConstants(0, sizeof(HiZPushConstants)),
					mip == 0 ?
						nvrhi::BindingSetItem::Texture_SRV(0, m_MainDepth) :
						nvrhi::BindingSetItem::Texture_SRV(0, m_HiZ, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet(mip - 1, 1, 0, 1)),
					nvrhi::BindingSetItem::Texture_UAV(0, m_HiZ, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet(mip, 1, 0, 1))
				};
				m_HiZBindingSets.push_back(device->createBindingSet(desc, m_HiZBindingLayout));
			}
		}
	}

	nvrhi::IFramebuffer* Context::GetMainDepthFramebuffer()
	{
		if (!m_MainDepthFramebuffer)
			m_MainDepthFramebuffer = m_Renderer->GetDevice()->createFramebuffer(nvrhi::FramebufferDesc().setDepthAttachment(m_MainDepth));

		return m_MainDepthFramebuffer;
	}

	void Context::UpdateSunShadowDepth()
	{
#if defined(FALLOUT4)
		ID3D11Texture2D* texture = nullptr;
		if (!m_SunShadowsCleared && !m_Renderer->IsVulkan()) {
			auto* shadowSceneNode = Util::Adapter::GetShadowSceneNode(0);
			auto* sun = shadowSceneNode ? static_cast<RE::BSShadowLight*>(shadowSceneNode->directionalShadowLight) : nullptr;
			// No sun: nothing to draw, keep what there is
			if (!sun || !sun->shadowMapData || !sun->shadowMapCount)
				return;
			texture = Util::Adapter::GetDepthStencilTexture(sun->shadowMapData[0].depthStencilTarget);
		}

		if (texture == m_EngineShadowTexture.get())
			return;

		m_EngineShadowTexture.copy_from(texture);
		m_SunShadowDepth = nullptr;
		m_EngineShadowDepth = texture ? m_Renderer->ShareTexture(texture, "Engine Shadow Depth") : nullptr;

		// The views need a depth format without stencil
		if (m_EngineShadowDepth) {
			const auto& desc = m_EngineShadowDepth->getDesc();
			if (desc.format == nvrhi::Format::D16 || desc.format == nvrhi::Format::D32) {
				m_SunShadowDepth = m_Renderer->GetDevice()->createTexture(nvrhi::TextureDesc()
					.setDimension(nvrhi::TextureDimension::Texture2DArray)
					.setWidth(desc.width)
					.setHeight(desc.height)
					.setArraySize(desc.arraySize)
					.setFormat(desc.format)
					.setIsRenderTarget(true)
					.setInitialState(nvrhi::ResourceStates::DepthWrite)
					.setKeepInitialState(true)
					.setClearValue(nvrhi::Color(1.0f))
					.setDebugName("Raster Sun Shadow Depth"));
			} else
				m_EngineShadowDepth = nullptr;
		}

		m_SunShadowFramebuffers.clear();
		m_SunShadowFramebuffers.resize(m_SunShadowDepth ? m_SunShadowDepth->getDesc().arraySize : 0);

		// Created against the other array's format
		for (auto type : { DepthPipeline::SunShadow, DepthPipeline::DirectShadow, DepthPipeline::DirectShadowMirrored })
			for (auto& variants : m_DepthPipelines[static_cast<uint32_t>(type)])
				for (auto& pipeline : variants)
					pipeline = nullptr;

		if (m_SunShadowDepth) {
			const auto& desc = m_SunShadowDepth->getDesc();
			logger::info("Raster: sun cascades copied into the engine's shadow maps ({}x{}x{})", desc.width, desc.height, desc.arraySize);
		} else
			logger::warn("Raster: the engine's shadow maps could not be shared, the caller copies the sun cascades");
#endif
	}

	uint32_t Context::TakeSunShadowSlices()
	{
		if (!m_FrameActive)
			return 0;

		return eastl::exchange(m_ViewSet.sunSliceMask, 0u);
	}

	uint32_t Context::TakeLocalShadowSlices(const void* light)
	{
		if (!m_FrameActive)
			return 0;

		const uint32_t slices = eastl::exchange(m_ViewSet.directLightSliceMask, 0u);
		return light == m_ViewSet.directLight ? slices : 0;
	}

	void Context::OnSunShadowsCleared()
	{
		if (!eastl::exchange(m_SunShadowsCleared, true))
			logger::warn("Raster: the game cleared the shadows copied into its shadow maps, the caller copies them from now on");
	}

	nvrhi::IFramebuffer* Context::GetShadowFramebuffer(uint32_t viewIndex)
	{
		const auto& view = m_ViewSet.views[viewIndex];
		const bool direct = m_ViewSet.direct[viewIndex];
		auto& framebuffers = direct ? m_SunShadowFramebuffers : m_ShadowFramebuffers;
		if (view.Slice >= framebuffers.size())
			return nullptr;

		auto& framebuffer = framebuffers[view.Slice];
		if (!framebuffer) {
			framebuffer = m_Renderer->GetDevice()->createFramebuffer(nvrhi::FramebufferDesc()
				.setDepthAttachment(nvrhi::FramebufferAttachment().setTexture(direct ? m_SunShadowDepth : m_ShadowDepth).setArraySlice(view.Slice)));
		}

		return framebuffer;
	}

	void Context::UpdateViews()
	{
		m_FrameActive = false;
		m_ViewSet.views.clear();

		if (!m_CullPipeline || !m_HiZPipeline || !m_DepthVS[0] || !HasTargets())
			return;

		EnsureDepthTargets();

		// Without a shadow target the game renders its own shadow maps
		const bool shadows = m_SharedShadowDepth != nullptr;
		if (shadows) {
			UpdateSunShadowDepth();

#if defined(FALLOUT4)
			// The shadow cameras the shadow views are built from must be this frame's
			Hooks::UpdateShadowCamerasEarly();
#endif
		}

		const auto& camera = *Scene::GetSingleton()->GetCameraData();

		// Both arrays have the size of the sun's target
		ShadowTargets shadowTargets;
		if (auto* texture = m_SunShadowDepth ? m_SunShadowDepth.Get() : m_ShadowDepth.Get())
			shadowTargets.size = uint2(texture->getDesc().width, texture->getDesc().height);
		shadowTargets.slices = m_ShadowDepth ? m_ShadowDepth->getDesc().arraySize : 0;
		shadowTargets.sunSlices = shadows && m_SunShadowDepth ? m_SunShadowDepth->getDesc().arraySize : 0;

		GatherViews(camera, m_Settings, m_Renderer->GetDynamicResolution(), shadowTargets, m_ViewSet);
		m_ViewOrigin = camera.Position;
	}

	bool Context::IsVisible(const float3& center, float radius) const
	{
		if (m_ViewSet.views.empty())
			return true;

		const float3 p(center.x - m_ViewOrigin.x, center.y - m_ViewOrigin.y, center.z - m_ViewOrigin.z);

		// A unit of slack, so rounding never drops a sphere the GPU keeps
		const float limit = -(radius + 1.0f);
		const auto isOutside = [&](const float4& plane) { return plane.x * p.x + plane.y * p.y + plane.z * p.z + plane.w < limit; };

		for (const auto& view : m_ViewSet.views) {
			if (eastl::any_of(std::begin(view.FrustumPlanes), std::end(view.FrustumPlanes), isOutside))
				continue;

			if (view.Flags & RasterViewFlags::ReceiverCull) {
				const auto& light = view.LightDirection;
				const bool missesReceivers = eastl::any_of(std::begin(view.ReceiverPlanes), std::end(view.ReceiverPlanes), [&](const float4& plane) {
					return isOutside(plane) && plane.x * light.x + plane.y * light.y + plane.z * light.z <= 0.0f;
				});
				if (missesReceivers)
					continue;
			}

			return true;
		}

		return false;
	}

	bool Context::BeginFrame(nvrhi::ICommandList* commandList)
	{
		// UpdateViews found nothing to render with
		if (m_ViewSet.views.empty())
			return false;

		auto* scene = Scene::GetSingleton();
		auto* sceneGraph = scene->GetSceneGraph();

		m_NumDraws = sceneGraph->GetNumMeshesFrame();
		if (m_NumDraws == 0)
			return false;

		EnsureBuffers(m_NumDraws);

		for (uint32_t i = 0; i < m_ViewSet.views.size(); i++)
			m_ViewSet.views[i].ArgsBase = ViewArgsBase(i);

		commandList->writeBuffer(m_ViewBuffer, m_ViewSet.views.data(), m_ViewSet.views.size() * sizeof(RasterView));
		commandList->clearBufferUInt(m_OccludedBits, 0);
		commandList->clearBufferUInt(m_DrawCountBuffer, 0);

		m_IndexedReady = m_DepthVS[1] && m_AlphaTestVS[1] && m_GBufferVS[1];
		const auto& meshManager = sceneGraph->GetMeshManager();
		sceneGraph->GetIndexPools()->Update(commandList, sceneGraph->GetMeshSlotRemapData(), m_NumDraws, meshManager->GetMeshData(), meshManager->GetPropertiesData(), m_IndexedReady);

		if (m_HiZNeedsClear) {
			// Far everywhere: nothing is occluded until the first pyramid exists
			commandList->clearTextureFloat(m_HiZ, nvrhi::AllSubresources, nvrhi::Color(1.0f));
			m_HiZNeedsClear = false;
		}

		{
			auto& settings = scene->m_Settings;

			m_RaytracingData->Roughness = settings.MaterialSettings.Roughness;
			m_RaytracingData->Metalness = settings.MaterialSettings.Metalness;
			m_RaytracingData->Emissive = settings.LightingSettings.Emissive;
			m_RaytracingData->Effect = settings.LightingSettings.Effect;
			m_RaytracingData->Sky = settings.LightingSettings.Sky;
			m_RaytracingData->WaterAbsorptionScale = settings.WaterSettings.AbsorptionScale;

#if defined(FALLOUT4)
			SceneTLAS::UpdateMenuScreen(*m_RaytracingData);
#endif

			// LOD land and objects are clipped against it in the vertex shaders, as the engine's CLIP_VOLUME techniques do
			const auto& clipVolume = scene->GetSceneGraph()->GetLODClipVolume();
			m_RaytracingData->LODClipVolumeCenter = clipVolume.center;
			m_RaytracingData->LODClipVolumeRadii = clipVolume.radii;
			m_RaytracingData->LODClipVolumeActive = clipVolume.active ? 1u : 0u;

			commandList->writeBuffer(m_RaytracingBuffer, m_RaytracingData.get(), sizeof(RaytracingData));
		}

		CheckGraphicsBindings();

		m_FrameActive = true;
		return true;
	}

	void Context::Cull(nvrhi::ICommandList* commandList, uint32_t phase)
	{
		const uint32_t currentSlot = m_Renderer->GetCurrentSlot();
		auto* scene = Scene::GetSingleton();
		auto* sceneGraph = scene->GetSceneGraph();

		if (m_CullBindingSetDirty[currentSlot] || !m_CullBindingSets[currentSlot]) {
			nvrhi::BindingSetDesc desc;
			desc.bindings = {
				nvrhi::BindingSetItem::ConstantBuffer(0, scene->GetCameraBuffer()),
				nvrhi::BindingSetItem::ConstantBuffer(1, m_CullConstants),
				nvrhi::BindingSetItem::RawBuffer_SRV(0, sceneGraph->GetMeshSlotRemapBuffer()),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(1, sceneGraph->GetMeshBuffer()),
				nvrhi::BindingSetItem::RawBuffer_SRV(2, sceneGraph->GetPropertiesBuffer()),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(3, sceneGraph->GetInstanceBoundBuffer()),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(4, m_ViewBuffer),
				nvrhi::BindingSetItem::Texture_SRV(5, m_HiZ),
				nvrhi::BindingSetItem::RawBuffer_SRV(6, sceneGraph->GetMaterialBuffer()),
				nvrhi::BindingSetItem::RawBuffer_SRV(7, sceneGraph->GetIndexPools()->GetTable()),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(8, sceneGraph->GetInstanceBuffer()),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(9, sceneGraph->GetTransformBuffer()),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(10, sceneGraph->GetMeshManager()->GetMeshBoundBuffer()),
				nvrhi::BindingSetItem::StructuredBuffer_UAV(0, m_ArgsBuffer),
				nvrhi::BindingSetItem::RawBuffer_UAV(1, m_OccludedBits),
				nvrhi::BindingSetItem::RawBuffer_UAV(2, m_DrawCountBuffer),
				nvrhi::BindingSetItem::StructuredBuffer_UAV(3, m_IndexedArgsBuffer)
			};
			m_CullBindingSets[currentSlot] = m_Renderer->GetDevice()->createBindingSet(desc, m_CullBindingLayout);
			m_CullBindingSetDirty[currentSlot] = false;
		}

		RasterCullConstants constants{};
		constants.NumDraws = m_NumDraws;
		constants.NumViews = static_cast<uint32_t>(m_ViewSet.views.size());
		constants.Phase = phase;
		constants.MaxDraws = m_MaxDraws;
		constants.HiZSize = m_HiZSize;
		constants.HiZMipCount = m_HiZMipCount;
		constants.RecoveryArgsBase = RecoveryArgsBase();
		constants.Indexed = m_IndexedReady ? 1u : 0u;
		for (uint32_t list = 0; list < RasterDrawLists::Count; list++) {
			const auto& section = sceneGraph->GetIndexPools()->GetSection(list);
			constants.Lists[list] = uint4(section.first, section.count, 0, 0);
		}
		commandList->writeBuffer(m_CullConstants, &constants, sizeof(constants));

		nvrhi::ComputeState state;
		state.pipeline = m_CullPipeline;
		state.bindings = { m_CullBindingSets[currentSlot] };
		commandList->setComputeState(state);

		commandList->dispatch(Util::Math::DivideRoundUp(m_NumDraws, 64u), phase == 0 ? constants.NumViews : 1u, 1);
	}

	void Context::BuildHiZ(nvrhi::ICommandList* commandList)
	{
		const uint2 depthSize = m_Renderer->GetResolution();

		for (uint32_t mip = 0; mip < m_HiZMipCount; mip++) {
			HiZPushConstants constants{};
			constants.srcSize = mip == 0 ? depthSize : uint2(eastl::max(m_HiZSize.x >> (mip - 1), 1u), eastl::max(m_HiZSize.y >> (mip - 1), 1u));
			constants.dstSize = uint2(eastl::max(m_HiZSize.x >> mip, 1u), eastl::max(m_HiZSize.y >> mip, 1u));

			nvrhi::ComputeState state;
			state.pipeline = m_HiZPipeline;
			state.bindings = { m_HiZBindingSets[mip] };
			commandList->setComputeState(state);
			commandList->setPushConstants(&constants, sizeof(constants));

			commandList->dispatch(Util::Math::DivideRoundUp(constants.dstSize.x, 8u), Util::Math::DivideRoundUp(constants.dstSize.y, 8u), 1);
		}
	}

	void Context::ResolveDepth(nvrhi::ICommandList* commandList, nvrhi::ITexture* source, nvrhi::ITexture* destination, std::span<const DepthRegion> regions)
	{
		if (!source || !destination || !m_ResolvePipeline)
			return;

		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings = {
			nvrhi::BindingSetItem::PushConstants(0, sizeof(ResolvePushConstants)),
			nvrhi::BindingSetItem::Texture_SRV(0, source).setDimension(nvrhi::TextureDimension::Texture2DArray),
			nvrhi::BindingSetItem::Texture_UAV(0, destination).setDimension(nvrhi::TextureDimension::Texture2DArray)
		};

		// TODO: cache per (source, destination); they only change with the resolution or the caller's targets
		auto bindingSet = m_Renderer->GetDevice()->createBindingSet(setDesc, m_ResolveBindingLayout);

		nvrhi::ComputeState state;
		state.pipeline = m_ResolvePipeline;
		state.bindings = { bindingSet };
		commandList->setComputeState(state);

		for (const auto& region : regions) {
			const ResolvePushConstants constants{ region.offset, region.size, region.slice };
			commandList->setPushConstants(&constants, sizeof(constants));
			commandList->dispatch(Util::Math::DivideRoundUp(region.size.x, 8u), Util::Math::DivideRoundUp(region.size.y, 8u), 1);
		}
	}

	eastl::vector<nvrhi::IBindingLayout*> Context::GetGraphicsLayouts() const
	{
		auto* sceneGraph = Scene::GetSingleton()->GetSceneGraph();

		return {
			m_GraphicsBindingLayout,
			sceneGraph->GetTriangleDescriptors()->m_Layout,
			sceneGraph->GetVertexDescriptors()->m_Layout,
			sceneGraph->GetMaterialDescriptors()->m_Layout,
			sceneGraph->GetTextureDescriptors()->m_Layout,
			sceneGraph->GetPrevPositionDescriptors()->m_Layout,
			sceneGraph->GetCubemapDescriptors()->m_Layout,
			sceneGraph->GetDynamicVertexDescriptors()->m_Layout
		};
	}

	nvrhi::BindingSetVector Context::GetGraphicsBindings() const
	{
		auto* sceneGraph = Scene::GetSingleton()->GetSceneGraph();

		return {
			m_GraphicsBindingSets[m_Renderer->GetCurrentSlot()],
			sceneGraph->GetTriangleDescriptors()->m_DescriptorTable->GetDescriptorTable(),
			sceneGraph->GetVertexDescriptors()->m_DescriptorTable->GetDescriptorTable(),
			sceneGraph->GetMaterialDescriptors()->m_DescriptorTable,
			sceneGraph->GetTextureDescriptors()->m_DescriptorTable->GetDescriptorTable(),
			sceneGraph->GetPrevPositionDescriptors()->m_DescriptorTable,
			sceneGraph->GetCubemapDescriptors()->m_DescriptorTable->GetDescriptorTable(),
			sceneGraph->GetDynamicVertexDescriptors()->m_DescriptorTable
		};
	}

	void Context::CheckGraphicsBindings()
	{
		const uint32_t currentSlot = m_Renderer->GetCurrentSlot();
		if (!m_GraphicsBindingSetDirty[currentSlot] && m_GraphicsBindingSets[currentSlot])
			return;

		auto* scene = Scene::GetSingleton();
		auto* sceneGraph = scene->GetSceneGraph();

		nvrhi::BindingSetDesc desc;
		desc.bindings = {
			nvrhi::BindingSetItem::ConstantBuffer(0, scene->GetCameraBuffer()),
			nvrhi::BindingSetItem::ConstantBuffer(1, m_RaytracingBuffer),
			nvrhi::BindingSetItem::ConstantBuffer(2, scene->GetFeatureBuffer()),
			nvrhi::BindingSetItem::PushConstants(3, sizeof(DrawPushConstants)),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(0, sceneGraph->GetInstanceBuffer()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(1, sceneGraph->GetMeshBuffer()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(2, sceneGraph->GetTransformBuffer()),
			nvrhi::BindingSetItem::RawBuffer_SRV(3, sceneGraph->GetPropertiesBuffer()),
			nvrhi::BindingSetItem::RawBuffer_SRV(4, sceneGraph->GetMeshSlotRemapBuffer()),
			nvrhi::BindingSetItem::Texture_SRV(5, scene->GetFlowMapTexture()),
			nvrhi::BindingSetItem::Texture_SRV(6, m_Renderer->GetWaterDisplacementTexture()),
			nvrhi::BindingSetItem::Texture_SRV(7, scene->GetProjNoiseTexture()),
			nvrhi::BindingSetItem::Texture_SRV(8, scene->GetSkinDetailNormalTexture()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(9, sceneGraph->GetMeshManager()->GetInstanceTransformBuffer()),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(10, m_ViewBuffer),
			nvrhi::BindingSetItem::Sampler(0, m_LinearWrapSampler),
			nvrhi::BindingSetItem::Sampler(1, m_LinearClampSampler),
			nvrhi::BindingSetItem::Sampler(2, m_PointWrapSampler)
		};

		m_GraphicsBindingSets[currentSlot] = m_Renderer->GetDevice()->createBindingSet(desc, m_GraphicsBindingLayout);
		m_GraphicsBindingSetDirty[currentSlot] = false;
	}

	nvrhi::IGraphicsPipeline* Context::GetDepthPipeline(DepthPipeline pipeline, uint32_t drawClass, bool indexed, nvrhi::IFramebuffer* framebuffer)
	{
		auto& handle = m_DepthPipelines[static_cast<uint32_t>(pipeline)][drawClass][indexed];
		if (handle)
			return handle;

		const bool alphaTest = drawClass == RasterDrawClass::AlphaTest || drawClass == RasterDrawClass::AlphaTestTwoSided;

		nvrhi::GraphicsPipelineDesc desc;
		desc.VS = alphaTest ? m_AlphaTestVS[indexed] : m_DepthVS[indexed];
		if (!desc.VS)
			return nullptr;
		desc.PS = alphaTest ? m_AlphaTestPS : nullptr;
		desc.primType = nvrhi::PrimitiveType::TriangleList;
		for (auto* layout : GetGraphicsLayouts())
			desc.bindingLayouts.push_back(layout);

		desc.renderState.depthStencilState.depthTestEnable = true;
		desc.renderState.depthStencilState.depthWriteEnable = true;
		desc.renderState.depthStencilState.depthFunc = nvrhi::ComparisonFunc::LessOrEqual;

		desc.renderState.rasterState.frontCounterClockwise = pipeline != DepthPipeline::LocalShadowMirrored && pipeline != DepthPipeline::DirectShadowMirrored;
		desc.renderState.rasterState.setCullMode(GetCullMode(drawClass));
		desc.renderState.rasterState.depthClipEnable = pipeline != DepthPipeline::SunShadow;

		// TODO: match the engine's shadow bias (BSShadowLight::shadowDepthBias and the shadow rasterizer states)
		if (pipeline != DepthPipeline::Main) {
			desc.renderState.rasterState.depthBias = 0;
			desc.renderState.rasterState.slopeScaledDepthBias = 2.0f;
			desc.renderState.rasterState.depthBiasClamp = 0.01f;
		}

		desc.setUseIndirectPushConstant(true);

		handle = m_Renderer->GetDevice()->createGraphicsPipeline(desc, framebuffer->getFramebufferInfo());
		return handle;
	}

	nvrhi::IGraphicsPipeline* Context::GetGBufferPipeline(uint32_t drawClass, bool indexed)
	{
		if (!m_GBufferFramebuffer) {
			nvrhi::FramebufferDesc desc;
			for (auto& target : m_GBufferTargets)
				desc.addColorAttachment(target);

			// Read only: the prepass depth is final, the G-buffer only tests EQUAL against it
			desc.setDepthAttachment(nvrhi::FramebufferAttachment().setTexture(m_MainDepth).setReadOnly(true));

			m_GBufferFramebuffer = m_Renderer->GetDevice()->createFramebuffer(desc);
		}

		auto& handle = m_GBufferPipelines[drawClass][indexed];
		if (handle)
			return handle;

		nvrhi::GraphicsPipelineDesc desc;
		desc.VS = m_GBufferVS[indexed];
		if (!desc.VS)
			return nullptr;
		desc.PS = m_GBufferPS;
		desc.primType = nvrhi::PrimitiveType::TriangleList;
		for (auto* layout : GetGraphicsLayouts())
			desc.bindingLayouts.push_back(layout);

		desc.renderState.depthStencilState.depthTestEnable = true;
		desc.renderState.depthStencilState.depthWriteEnable = false;
		desc.renderState.depthStencilState.depthFunc = nvrhi::ComparisonFunc::Equal;

		desc.renderState.rasterState.frontCounterClockwise = true;
		desc.renderState.rasterState.setCullMode(GetCullMode(drawClass));
		desc.renderState.rasterState.depthClipEnable = true;

		desc.setUseIndirectPushConstant(true);

		handle = m_Renderer->GetDevice()->createGraphicsPipeline(desc, m_GBufferFramebuffer->getFramebufferInfo());
		return handle;
	}

	void Context::DrawLists(nvrhi::ICommandList* commandList, nvrhi::GraphicsState& state, const ClassPipelines& pipelines, uint32_t argsBase, uint32_t viewIndex)
	{
		state.setIndirectCountBuffer(m_DrawCountBuffer);
		state.bindings = GetGraphicsBindings();

		const DrawPushConstants constants{ 0, viewIndex };
		const auto* indexPools = Scene::GetSingleton()->GetSceneGraph()->GetIndexPools();

		const uint32_t viewFlags = m_ViewSet.views[viewIndex].Flags;
		const uint32_t firstCount = argsBase / m_MaxDraws * RasterDrawLists::Count;

		for (uint32_t list = 0; list < RasterDrawLists::Count; list++) {
			const auto& section = indexPools->GetSection(list);
			const uint32_t maxDraws = !(viewFlags & RasterViewFlags::Shadow) ? section.count :
			                          (viewFlags & RasterViewFlags::SunShadow) ? section.sunCasters : section.localCasters;

			const uint32_t pool = list / RasterDrawClass::Count;
			const bool indexed = pool != 0;
			auto* pipeline = pipelines[list % RasterDrawClass::Count][indexed];
			if (maxDraws == 0 || !pipeline)
				continue;

			state.pipeline = pipeline;
			state.setIndirectParams(indexed ? m_IndexedArgsBuffer : m_ArgsBuffer);
			state.indexBuffer = indexed ? nvrhi::IndexBufferBinding().setBuffer(indexPools->GetBuffer(pool)).setFormat(nvrhi::Format::R16_UINT).setOffset(0) : nvrhi::IndexBufferBinding();
			commandList->setGraphicsState(state);
			commandList->setPushConstants(&constants, sizeof(constants));

			const uint32_t record = argsBase + section.first;
			const uint32_t countOffset = (firstCount + list) * sizeof(uint32_t);
			if (indexed)
				commandList->drawIndexedIndirectCount(record * sizeof(DrawIndexedIndirectCommand), countOffset, maxDraws);
			else
				commandList->drawIndirectCount(record * sizeof(DrawIndirectCommand), countOffset, maxDraws);
		}
	}

	void Context::DrawDepth(nvrhi::ICommandList* commandList, nvrhi::IFramebuffer* framebuffer, DepthPipeline pipeline, uint32_t viewIndex, bool recovery)
	{
		if (!framebuffer || viewIndex >= m_ViewSet.views.size())
			return;

		const auto& view = m_ViewSet.views[viewIndex];

		ClassPipelines pipelines;
		for (uint32_t drawClass = 0; drawClass < RasterDrawClass::Count; drawClass++)
			for (uint32_t indexed = 0; indexed < 2; indexed++)
				pipelines[drawClass][indexed] = GetDepthPipeline(pipeline, drawClass, indexed != 0, framebuffer);

		nvrhi::GraphicsState state;
		state.framebuffer = framebuffer;

		nvrhi::Viewport viewport(view.ViewportRect.x, view.ViewportRect.x + view.ViewportRect.z, view.ViewportRect.y, view.ViewportRect.y + view.ViewportRect.w, 0.0f, 1.0f);
		state.viewport.addViewport(viewport);
		const auto& scissor = m_ViewSet.scissors[viewIndex];
		state.viewport.addScissorRect(scissor ? *scissor : nvrhi::Rect(viewport));

		DrawLists(commandList, state, pipelines, recovery ? RecoveryArgsBase() : view.ArgsBase, recovery ? 0u : viewIndex);
	}

	void Context::DrawGBuffer(nvrhi::ICommandList* commandList, bool recovery)
	{
		ClassPipelines pipelines;
		for (uint32_t drawClass = 0; drawClass < RasterDrawClass::Count; drawClass++)
			for (uint32_t indexed = 0; indexed < 2; indexed++)
				pipelines[drawClass][indexed] = GetGBufferPipeline(drawClass, indexed != 0);

		const auto& view = m_ViewSet.views[0];

		nvrhi::GraphicsState state;
		state.framebuffer = m_GBufferFramebuffer;

		nvrhi::Viewport viewport(view.ViewportRect.x, view.ViewportRect.x + view.ViewportRect.z, view.ViewportRect.y, view.ViewportRect.y + view.ViewportRect.w, 0.0f, 1.0f);
		state.viewport.addViewportAndScissorRect(viewport);

		DrawLists(commandList, state, pipelines, recovery ? RecoveryArgsBase() : view.ArgsBase, 0u);
	}
}
