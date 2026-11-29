#include "Scene.h"
#include "Util.h"
#include "SceneGraph.h"

#include "Utils/Adapter.h"
#include "Utils/DXVKDetection.h"

#include "Hooks.h"

#include "framework/DescriptorTableManager.h"

#include "Renderer.h"

#include <chrono>

#include "Renderer/RenderNode.h"

#include "Pass/Raytracing/Common/Skinning.h"
#include "Pass/Raytracing/Common/VertexAnimation.h"
#include "Pass/Raytracing/Common/SceneTLAS.h"
#include "Pass/Raytracing/Common/LightTLAS.h"
#include "Pass/Raytracing/Common/SHaRC.h"
#include "Pass/Raytracing/Common/SHaRCGI.h"

#include "Pass/Utility/FaceNormals.h"
#include "Pass/Utility/PostProcess.h"
#include "Pass/Utility/SpecularHitDistanceFill.h"
#include "Pass/Raytracing/GlobalIllumination.h"
#include "Pass/Raytracing/GBuffer.h"
#include "Pass/Raytracing/PathTracing.h"
#include "Pass/Raytracing/ReSTIRGIPass.h"
#include "Pass/Raytracing/ReSTIRDIPass.h"
#include "Pass/Raytracing/Debug.h"
#include "Pass/Raster/GBuffer.h"
#include "Pass/Raster/WaterNormals.h"
#include "Pass/NRD/NRDIntegration.h"
#include "Pass/Raytracing/Common/Accumulation.h"
#include "Pass/Raytracing/Common/GIComposite.h"
#include "Pass/Raytracing/Common/LandLODOccluder.h"
#include "Pass/Raytracing/Common/TransformComposition.h"
#include "Pass/Raytracing/Common/InstanceLightCulling.h"
#include "Pass/Raytracing/Common/PTComposite.h"
#include "Pass/Raytracing/Volumetrics/VolumetricVisibility.h"
#include "Pass/Raytracing/Shadows/ShadowMask.h"

#include "Utils/DXVKInterop.h"

Scene::Scene()
{
	m_SceneGraph = eastl::make_unique<SceneGraph>();
}

void Scene::Load()
{
	Hooks::InstallEarly();

#if defined(SKYRIM)
	// Any d3d11.dll or dxgi.dll next to the game counts, on Fallout 4 that is usually ReShade or ENB
	m_IsDXVK = Util::DXVK::IsRunning();
	if (m_IsDXVK)
		logger::info("DXVK detected via d3d11.dll/dxgi.dll proxy - Switching to Vulkan mode.");
#endif
}

void Scene::PostPostLoad()
{
	Hooks::Install();
}

void Scene::DataLoaded()
{
	m_INISettings.Initialize();

#if defined(FALLOUT4)
	// Merge instancing transforms instances in the vertex shader; the BLAS would see them untransformed.
	// Not in PostPostLoad: on 1.10.163 F4SE sends it before the game creates its INI settings.
	if (auto* setting = RE::GetINISetting("bAllowMergeInstancing:Display"))
		setting->SetBinary(false);
#endif
}

void Scene::SetLogLevel(spdlog::level::level_enum a_level)
{
	logLevel = a_level;

	spdlog::set_level(logLevel);
	spdlog::flush_on(logLevel);

	logger::info("Log Level set to {} ({})", magic_enum::enum_name(logLevel), magic_enum::enum_integer(logLevel));
}

spdlog::level::level_enum Scene::GetLogLevel()
{
	return logLevel;
}

SceneGraph* Scene::GetSceneGraph() const
{
	return m_SceneGraph.get();
}

void Scene::UpdateMode(Mode mode)
{
	auto* renderGraph = Renderer::GetSingleton()->GetRenderGraph();
	renderGraph->ClearNodes();

	auto* renderer = Renderer::GetSingleton();

	if (mode == Mode::None) {
		if (!m_Settings.Enabled || !m_Settings.GeneralSettings.RaytracedShadows)
			return;

		// Standalone ray-traced shadow mask: only what the Early phase needs
		auto vertexAnimation = eastl::make_unique<Pass::VertexAnimation>(renderer);
		auto skinning = eastl::make_unique<Pass::Skinning>(renderer);
		auto landLod = eastl::make_unique<Pass::LandLODOccluder>(renderer);
		auto transformComp = eastl::make_unique<Pass::TransformComposition>(renderer);
		auto sceneTLAS = eastl::make_unique<Pass::SceneTLAS>(renderer);
		auto* tlasPtr = sceneTLAS.get();
		auto shadowMask = eastl::make_unique<Pass::Raytracing::ShadowMask>(renderer, tlasPtr);
		auto volumetricVisibility = eastl::make_unique<Pass::Raytracing::VolumetricVisibility>(renderer, tlasPtr);

		renderGraph->AddNode({ true, "Vertex Animation", eastl::move(vertexAnimation), RenderPhase::Early });
		renderGraph->AddNode({ true, "Skinning", eastl::move(skinning), RenderPhase::Early });
		renderGraph->AddNode({ true, "LandLOD Occluder", eastl::move(landLod), RenderPhase::Early });
		renderGraph->AddNode({ true, "Transform Composition", eastl::move(transformComp), RenderPhase::Early });
		renderGraph->AddNode({ true, "Scene TLAS", eastl::move(sceneTLAS), RenderPhase::Early });
		// Volumetrics get the ray-traced volume too: the sun's cascades are culled (Hooks.cpp)
		renderGraph->AddNode({ m_Settings.VolumetricSettings.Enabled, "Volumetric Visibility", eastl::move(volumetricVisibility), RenderPhase::Early });
		renderGraph->AddNode({ true, "Shadow Mask", eastl::move(shadowMask), RenderPhase::ShadowMask });
		return;
	}

	if (mode == Mode::GlobalIllumination) {
		auto skinning = eastl::make_unique<Pass::Skinning>(renderer);
		auto vertexAnimation = eastl::make_unique<Pass::VertexAnimation>(renderer);
		auto landLod = eastl::make_unique<Pass::LandLODOccluder>(renderer);
		auto transformComp = eastl::make_unique<Pass::TransformComposition>(renderer);

		auto sceneTLAS = eastl::make_unique<Pass::SceneTLAS>(renderer);
		auto* tlasPtr = sceneTLAS.get();

		auto instanceLightCulling = eastl::make_unique<Pass::InstanceLightCulling>(renderer);

		auto shadowMask = eastl::make_unique<Pass::Raytracing::ShadowMask>(renderer, tlasPtr);

		auto volumetricVisibility = eastl::make_unique<Pass::Raytracing::VolumetricVisibility>(renderer, tlasPtr);

		auto waterNormals = eastl::make_unique<Pass::Raster::WaterNormals>(renderer, tlasPtr);

		auto faceNormals = eastl::make_unique<Pass::Utility::FaceNormals>(renderer);

		auto sharc = eastl::make_unique<Pass::Raytracing::Common::SHaRCGI>(renderer, tlasPtr);

		auto giPass = eastl::make_unique<Pass::Raytracing::GlobalIllumination>(renderer, tlasPtr, sharc.get());
		auto postProcess = eastl::make_unique<Pass::Utility::PostProcess>(renderer, Mode::GlobalIllumination, tlasPtr);
		auto nrdReblurPass = eastl::make_unique<Pass::NRD::NRDIntegration>(renderer, nrd::Denoiser::REBLUR_DIFFUSE_SPECULAR, Mode::GlobalIllumination);
		auto nrdRelaxPass = eastl::make_unique<Pass::NRD::NRDIntegration>(renderer, nrd::Denoiser::RELAX_DIFFUSE_SPECULAR, Mode::GlobalIllumination);
		auto giComposite = eastl::make_unique<Pass::Common::GIComposite>(renderer, tlasPtr);

		// Early phase: after the game's shadow maps, so volumetric lighting sees this frame's volume
		renderGraph->AddNode({ true, "Vertex Animation", eastl::move(vertexAnimation), RenderPhase::Early });
		renderGraph->AddNode({ true, "Skinning", eastl::move(skinning), RenderPhase::Early });
		renderGraph->AddNode({ true, "LandLOD Occluder", eastl::move(landLod), RenderPhase::Early });
		renderGraph->AddNode({ true, "Transform Composition", eastl::move(transformComp), RenderPhase::Early });

		renderGraph->AddNode({ true, "Scene TLAS", eastl::move(sceneTLAS), RenderPhase::Early });
		renderGraph->AddNode({ true, "Instance Light Culling", eastl::move(instanceLightCulling), RenderPhase::Early });
		renderGraph->AddNode({ m_Settings.VolumetricSettings.Enabled, "Volumetric Visibility", eastl::move(volumetricVisibility), RenderPhase::Early });

		// ShadowMask phase: after the z-prepass, before opaque geometry samples the mask
		renderGraph->AddNode({ m_Settings.GeneralSettings.RaytracedShadows, "Shadow Mask", eastl::move(shadowMask), RenderPhase::ShadowMask });

		renderGraph->AddNode({ m_Settings.RaytracingSettings.WaterIndirectLighting, "Water Normals", eastl::move(waterNormals) });
		renderGraph->AddNode({ true, "Face Normals", eastl::move(faceNormals) });
		renderGraph->AddNode({ true, "SHaRC", eastl::move(sharc) });
		renderGraph->AddNode({ true, "Global Illumination", eastl::move(giPass) });
		renderGraph->AddNode({ true, "Post Process", eastl::move(postProcess) });
		renderGraph->AddNode({ true, "NRD Reblur Radiance", eastl::move(nrdReblurPass) });
		renderGraph->AddNode({ true, "NRD Relax Radiance", eastl::move(nrdRelaxPass) });
		renderGraph->AddNode({ true, "GI Composite", eastl::move(giComposite) });
	}
	else if (mode == Mode::PathTracing) {
		auto skinning = eastl::make_unique<Pass::Skinning>(renderer);
		auto vertexAnimation = eastl::make_unique<Pass::VertexAnimation>(renderer);
		auto landLod = eastl::make_unique<Pass::LandLODOccluder>(renderer);
		auto transformComp = eastl::make_unique<Pass::TransformComposition>(renderer);
		auto sceneTLAS = eastl::make_unique<Pass::SceneTLAS>(renderer);
		auto* tlasPtr = sceneTLAS.get();

		auto instanceLightCulling = eastl::make_unique<Pass::InstanceLightCulling>(renderer);

		auto volumetricVisibility = eastl::make_unique<Pass::Raytracing::VolumetricVisibility>(renderer, tlasPtr);

		auto sharc = eastl::make_unique<Pass::SHaRC>(renderer, tlasPtr);
		auto* sharcPtr = sharc.get();

		auto restirDI = eastl::make_unique<Pass::Raytracing::ReSTIRDIPass>(renderer, tlasPtr);
		auto restirGI = eastl::make_unique<Pass::Raytracing::ReSTIRGIPass>(renderer, tlasPtr);
		auto ptPass = eastl::make_unique<Pass::PathTracing>(renderer, tlasPtr, sharcPtr, restirDI.get(), restirGI.get());
		auto specularHitDistanceFill = eastl::make_unique<Pass::Utility::SpecularHitDistanceFill>(renderer);
		auto postProcess = eastl::make_unique<Pass::Utility::PostProcess>(renderer, Mode::PathTracing, tlasPtr);
		auto nrdReblurPass = eastl::make_unique<Pass::NRD::NRDIntegration>(renderer, nrd::Denoiser::REBLUR_DIFFUSE_SPECULAR, Mode::PathTracing);
		auto nrdRelaxPass = eastl::make_unique<Pass::NRD::NRDIntegration>(renderer, nrd::Denoiser::RELAX_DIFFUSE_SPECULAR, Mode::PathTracing);
		auto ptComposite = eastl::make_unique<Pass::Common::PTComposite>(renderer);
		auto accumulation = eastl::make_unique<Pass::Common::Accumulation>(renderer);

		renderGraph->AddNode({ true, "Vertex Animation", eastl::move(vertexAnimation) });
		renderGraph->AddNode({ true, "Skinning", eastl::move(skinning) });
		renderGraph->AddNode({ true, "LandLOD Occluder", eastl::move(landLod) });
		renderGraph->AddNode({ true, "Transform Composition", eastl::move(transformComp) });
		renderGraph->AddNode({ true, "Scene TLAS", eastl::move(sceneTLAS) });
		renderGraph->AddNode({ true, "Instance Light Culling", eastl::move(instanceLightCulling) });
		renderGraph->AddNode({ true, "SHaRC", eastl::move(sharc) });
		renderGraph->AddNode({ true, "PathTracing", eastl::move(ptPass) });
		// After PathTracing: depth culling uses this frame's PT depth (the game depth is a frame old here)
		renderGraph->AddNode({ m_Settings.VolumetricSettings.Enabled, "Volumetric Visibility", eastl::move(volumetricVisibility) });
		renderGraph->AddNode({ true, "ReSTIRDI", eastl::move(restirDI) });
		renderGraph->AddNode({ true, "ReSTIRGI", eastl::move(restirGI) });
		renderGraph->AddNode({ true, "Specular Hit Distance Fill", eastl::move(specularHitDistanceFill) });
		renderGraph->AddNode({ true, "Post Process", eastl::move(postProcess) });
		renderGraph->AddNode({ true, "NRD Reblur Radiance", eastl::move(nrdReblurPass) });
		renderGraph->AddNode({ true, "NRD Relax Radiance", eastl::move(nrdRelaxPass) });
		renderGraph->AddNode({ true, "PT Composite", eastl::move(ptComposite) });
		renderGraph->AddNode({ false, "Accumulation", eastl::move(accumulation) });
	}
	else if (mode == Mode::Debug) {
		auto skinning = eastl::make_unique<Pass::Skinning>(renderer);
		auto vertexAnimation = eastl::make_unique<Pass::VertexAnimation>(renderer);
		auto transformComp = eastl::make_unique<Pass::TransformComposition>(renderer);
		auto sceneTLAS = eastl::make_unique<Pass::SceneTLAS>(renderer);
		auto debugPass = eastl::make_unique<Pass::Debug>(renderer, sceneTLAS.get());

		renderGraph->AddNode({ true, "Vertex Animation", eastl::move(vertexAnimation) });
		renderGraph->AddNode({ true, "Skinning", eastl::move(skinning) });
		renderGraph->AddNode({ true, "Transform Composition", eastl::move(transformComp) });
		renderGraph->AddNode({ true, "Scene TLAS", eastl::move(sceneTLAS) });
		renderGraph->AddNode({ true, "Debug", eastl::move(debugPass) });
	}
}

void Scene::Initialize() 
{
	auto* renderer = Renderer::GetSingleton();

	// Initialize global descriptors (mesh and texture bindless arrays)
	m_SceneGraph->Initialize();

	renderer->InitDefaultTextures();

	// Camera Data
	m_CameraData = eastl::make_unique<CameraData>();
	m_CameraBuffer = renderer->GetDevice()->createBuffer(nvrhi::utils::CreateVolatileConstantBufferDesc(
		sizeof(CameraData), "Camera Data", Constants::MAX_CB_VERSIONS));

	// Feature Data
	m_FeatureData = eastl::make_unique<FeatureData>();
	m_FeatureBuffer = renderer->GetDevice()->createBuffer(nvrhi::utils::CreateVolatileConstantBufferDesc(
		sizeof(FeatureData), "Feature Data", Constants::MAX_CB_VERSIONS));

	CreateSobolBuffer();
}

void Scene::CreateSobolBuffer()
{
	static constexpr uint32_t directions[4][32] = {
		// Dimension 1
		{
			0x80000000u, 0xC0000000u, 0xA0000000u, 0xF0000000u,
			0x88000000u, 0xCC000000u, 0xAA000000u, 0xFF000000u,
			0x80800000u, 0xC0C00000u, 0xA0A00000u, 0xF0F00000u,
			0x88880000u, 0xCCCC0000u, 0xAAAA0000u, 0xFFFF0000u,
			0x80008000u, 0xC000C000u, 0xA000A000u, 0xF000F000u,
			0x88008800u, 0xCC00CC00u, 0xAA00AA00u, 0xFF00FF00u,
			0x80808080u, 0xC0C0C0C0u, 0xA0A0A0A0u, 0xF0F0F0F0u,
			0x88888888u, 0xCCCCCCCCu, 0xAAAAAAAAu, 0xFFFFFFFFu
		},
		// Dimension 2
		{
			0x80000000u, 0xC0000000u, 0x60000000u, 0x90000000u,
			0xE8000000u, 0x5C000000u, 0x8E000000u, 0xC5000000u,
			0x68800000u, 0x9CC00000u, 0xEE600000u, 0x55900000u,
			0x80680000u, 0xC09C0000u, 0x60EE0000u, 0x90550000u,
			0xE8808000u, 0x5CC0C000u, 0x8E606000u, 0xC5909000u,
			0x6868E800u, 0x9C9C5C00u, 0xEEEE8E00u, 0x5555C500u,
			0x8000E880u, 0xC0005CC0u, 0x60008E60u, 0x9000C590u,
			0xE8006868u, 0x5C009C9Cu, 0x8E00EEEEu, 0xC5005555u
		},
		// Dimension 3
		{
			0x80000000u, 0xC0000000u, 0x20000000u, 0x50000000u,
			0xF8000000u, 0x74000000u, 0xA2000000u, 0x93000000u,
			0xD8800000u, 0x25400000u, 0x59E00000u, 0xE6D00000u,
			0x78080000u, 0xB40C0000u, 0x82020000u, 0xC3050000u,
			0x208F8000u, 0x51474000u, 0xFBEA2000u, 0x75D93000u,
			0xA0858800u, 0x914E5400u, 0xDBE79E00u, 0x25DB6D00u,
			0x58800080u, 0xE54000C0u, 0x79E00020u, 0xB6D00050u,
			0x800800F8u, 0xC00C0074u, 0x200200A2u, 0x50050093u
		},
		// Dimension 4
		{
			0x80000000u, 0x40000000u, 0x20000000u, 0xB0000000u,
			0xF8000000u, 0xDC000000u, 0x7A000000u, 0x9D000000u,
			0x5A800000u, 0x2FC00000u, 0xA1600000u, 0xF0B00000u,
			0xDA880000u, 0x6FC40000u, 0x81620000u, 0x40BB0000u,
			0x22878000u, 0xB3C9C000u, 0xFB65A000u, 0xDDB2D000u,
			0x78022800u, 0x9C0B3C00u, 0x5A0FB600u, 0x2D0DDB00u,
			0xA2878080u, 0xF3C9C040u, 0xDB65A020u, 0x6DB2D0B0u,
			0x800228F8u, 0x400B3CDCu, 0x200FB67Au, 0xB00DDB9Du
		}
	};

	constexpr uint32_t numIndices = 65536;
	constexpr uint32_t numDims = 4;
	m_SobolData.resize(numIndices * numDims);

	for (uint32_t d = 0; d < numDims; d++) {
		for (uint32_t i = 0; i < numIndices; i++) {
			uint32_t val = 0;
			for (uint32_t bit = 0; bit < 32; bit++) {
				if ((i >> bit) & 1u)
					val ^= directions[d][bit];
			}
			m_SobolData[i + numIndices * d] = val;
		}
	}

	nvrhi::BufferDesc desc;
	desc.byteSize = numIndices * numDims * sizeof(uint32_t);
	desc.structStride = sizeof(uint32_t);
	desc.canHaveRawViews = false;
	desc.canHaveTypedViews = false;
	desc.canHaveUAVs = false;
	desc.initialState = nvrhi::ResourceStates::ShaderResource;
	desc.keepInitialState = true;
	desc.debugName = "Precomputed Sobol Buffer";

	m_SobolBuffer = Renderer::GetSingleton()->GetDevice()->createBuffer(desc);
	m_NeedsSobolUpload = true;
}

nvrhi::ICommandList* Scene::BeginExecution()
{
	auto* sceneGraph = GetSceneGraph();

	sceneGraph->UpdateCamera();

	auto* renderer = Renderer::GetSingleton();

	// The previous frame ran its Early phase but never its PostOpaque one: close it out first.
	if (renderer->IsExecutionOpen())
		FinishExecution(renderer->GetCommandList());

	auto* commandList = renderer->StartExecution();
	m_CameraData->RenderSize = renderer->GetDynamicResolution();

	if (m_NeedsSobolUpload) {
		commandList->beginTrackingBufferState(m_SobolBuffer, nvrhi::ResourceStates::Common);
		commandList->writeBuffer(m_SobolBuffer, m_SobolData.data(), m_SobolData.size() * sizeof(uint32_t));
		commandList->setPermanentBufferState(m_SobolBuffer, nvrhi::ResourceStates::ShaderResource);
		m_NeedsSobolUpload = false;
		m_SobolData.clear();
		m_SobolData.shrink_to_fit();
	}

	const auto currentSlot = renderer->GetCurrentSlot();

	m_FrameTimerActive = m_Settings.DebugSettings.Timings != TimingMode::Disabled;
	m_FrameCpuTime = 0.0f;

	if (m_FrameTimerActive) {
		m_FrameCpuStart = std::chrono::high_resolution_clock::now();

		if (!renderer->GetFrameTimerQuery(currentSlot))
			renderer->GetFrameTimerQuery(currentSlot) = renderer->GetDevice()->createTimerQuery();

		commandList->beginTimerQuery(renderer->GetFrameTimerQuery(currentSlot));
	}

	// Update all scene related data and their buffers
	sceneGraph->Update(commandList);

	commandList->writeBuffer(m_CameraBuffer, m_CameraData.get(), sizeof(CameraData));
	commandList->writeBuffer(m_FeatureBuffer, m_FeatureData.get(), sizeof(FeatureData));

	return commandList;
}

void Scene::PauseFrameCpuTimer()
{
	if (m_FrameTimerActive)
		m_FrameCpuTime += std::chrono::duration<float, std::milli>(std::chrono::high_resolution_clock::now() - m_FrameCpuStart).count();
}

void Scene::FinishExecution(nvrhi::ICommandList* commandList)
{
	auto* renderer = Renderer::GetSingleton();

	renderer->RenderTargetManager().CopySharedTextures(commandList);

	if (m_FrameTimerActive) {
		const auto currentSlot = renderer->GetCurrentSlot();

		commandList->endTimerQuery(renderer->GetFrameTimerQuery(currentSlot));

		PauseFrameCpuTimer();
		renderer->SetFrameCpuTime(currentSlot, m_FrameCpuTime);
		m_FrameTimerActive = false;
	}

	renderer->EndExecution();
}

bool Scene::IsEarlyFrameOpen() const
{
	auto* renderer = Renderer::GetSingleton();
	return renderer->IsExecutionOpen() && m_EarlyFrameIndex == renderer->GetFrameIndex();
}

nvrhi::ICommandList* Scene::ResumeFrame()
{
	auto* renderer = Renderer::GetSingleton();
	auto* commandList = renderer->GetCommandList();

	if (m_FrameTimerActive)
		m_FrameCpuStart = std::chrono::high_resolution_clock::now();

	// Volatile constant buffers only live within one command list
	commandList->writeBuffer(m_CameraBuffer, m_CameraData.get(), sizeof(CameraData));
	commandList->writeBuffer(m_FeatureBuffer, m_FeatureData.get(), sizeof(FeatureData));
	renderer->GetRenderGraph()->ResumeExecution(commandList, renderer->GetCurrentSlot());

	return commandList;
}

void Scene::EndPhase(nvrhi::ICommandList* commandList, bool laterWork)
{
	if (!laterWork) {
		FinishExecution(commandList);
		return;
	}

	// Submit now so the host can use the results; a later phase continues the frame.
	PauseFrameCpuTimer();
	Renderer::GetSingleton()->FlushExecution();
}

bool Scene::ExecuteEarly()
{
	if (!m_Settings.Enabled)
		return false;

	// Path tracing runs everything from its own early Execute
	if (m_Settings.GeneralSettings.Mode != Mode::GlobalIllumination && !IsRaytracedShadowsActive())
		return false;

	auto* renderer = Renderer::GetSingleton();
	auto* renderGraph = renderer->GetRenderGraph();

	if (!renderGraph->HasActiveNodes(RenderPhase::Early))
		return false;

	auto* commandList = BeginExecution();

	renderGraph->Execute(commandList, RenderPhase::Early);

	m_EarlyFrameIndex = renderer->GetFrameIndex();

	const bool laterWork = renderGraph->HasActiveNodes(RenderPhase::ShadowMask) ||
		(m_Settings.GeneralSettings.Mode != Mode::None && renderGraph->HasActiveNodes(RenderPhase::PostOpaque));

	EndPhase(commandList, laterWork);

	return true;
}

bool Scene::ExecuteShadowMask()
{
	if (!IsRaytracedShadowsActive())
		return false;

	auto* renderer = Renderer::GetSingleton();
	auto* renderGraph = renderer->GetRenderGraph();

	if (!renderGraph->HasActiveNodes(RenderPhase::ShadowMask))
		return false;

	// The host skipped ExecuteEarly this frame: run it now
	if (!IsEarlyFrameOpen() && !ExecuteEarly())
		return false;

	if (!IsEarlyFrameOpen())
		return false;

	auto* commandList = ResumeFrame();

	renderGraph->Execute(commandList, RenderPhase::ShadowMask);

	const bool laterWork = m_Settings.GeneralSettings.Mode != Mode::None && renderGraph->HasActiveNodes(RenderPhase::PostOpaque);

	EndPhase(commandList, laterWork);

	return Pass::Raytracing::ShadowMask::IsValid();
}

void Scene::Execute()
{
	if (!m_Settings.Enabled || m_Settings.GeneralSettings.Mode == Mode::None)
		return;

	auto* renderer = Renderer::GetSingleton();
	auto* renderGraph = renderer->GetRenderGraph();

	// Earlier phases already updated the scene and recorded their passes for this frame
	if (IsEarlyFrameOpen()) {
		auto* commandList = ResumeFrame();

		renderGraph->Execute(commandList, RenderPhase::PostOpaque);

		FinishExecution(commandList);
		return;
	}

	auto* commandList = BeginExecution();

	// Executes attached render nodes
	renderGraph->Execute(commandList);

	FinishExecution(commandList);
}

void Scene::UpdateCameraData() const
{
#if defined(FALLOUT4)
	m_PrevCameraRuntimeData = m_CameraRuntimeData;
#endif
	m_CameraRuntimeData = Util::Adapter::GetCameraRuntimeData();

	if (auto* renderer = Renderer::GetSingleton(); renderer->HasRenderExtent()) {
		// The engine's jitter is sized for its own pixels
		const float2 jitter = renderer->GetJitter();
		const uint2 extent = renderer->GetDynamicResolution();
		m_CameraRuntimeData.projMat = m_CameraRuntimeData.viewMat.Invert() * m_CameraRuntimeData.viewProjMatrixUnjittered *
			float4x4::CreateTranslation(-2.0f * jitter.x / extent.x, 2.0f * jitter.y / extent.y, 0.0f);
	}

	m_CameraData->PrevViewInverse = m_CameraData->ViewInverse;

	m_CameraData->ViewInverse = m_CameraRuntimeData.viewMat.Invert();
	m_CameraData->ProjInverse = m_CameraRuntimeData.projMat.Invert();

	m_CameraData->CameraData = Util::Game::GetClippingData();

	float2 ndcToViewMult = float2(2.0f / m_CameraRuntimeData.projMat(0, 0), -2.0f / m_CameraRuntimeData.projMat(1, 1));
	float2 ndcToViewAdd = float2(-1.0f / m_CameraRuntimeData.projMat(0, 0), 1.0f / m_CameraRuntimeData.projMat(1, 1));

	m_CameraData->NDCToView = float4(ndcToViewMult.x, ndcToViewMult.y, ndcToViewAdd.x, ndcToViewAdd.y);

	m_CameraData->Position = m_CameraRuntimeData.posAdjust;

#if defined(FALLOUT4)
	// Fallout 4 does not maintain previousViewProj/previousPosAdjust reliably
	m_CameraData->PositionPrev = m_PrevCameraRuntimeData.posAdjust;
	m_CameraData->PrevViewProj = m_PrevCameraRuntimeData.viewProjMatrixUnjittered;
#else
	m_CameraData->PositionPrev = m_CameraRuntimeData.previousPosAdjust;
	m_CameraData->PrevViewProj = m_CameraRuntimeData.previousViewProjMatrixUnjittered;
#endif

	auto* renderer = Renderer::GetSingleton();

	m_CameraData->FrameIndex = renderer->GetFrameIndex() % UINT_MAX;
	m_CameraData->ScreenSize = renderer->GetResolution();
	m_CameraData->RenderSize = renderer->GetDynamicResolution();

#if defined(SKYRIM)
	// Used by water FlowMap
	if (g_Time)
		m_CameraData->Time = *g_Time;
#elif defined(FALLOUT4)
	const auto& shaderState = Util::Adapter::GetShaderManagerState();
	m_CameraData->Time = shaderState.GetTimerValue();
#endif

	// Used by raster gbuffer
	m_CameraData->ViewProj = m_CameraRuntimeData.viewProjMatrixUnjittered;

	m_CameraData->Jitter = renderer->GetJitter();

#if defined(SKYRIM)
	// Actually "cameraUnderwater"?
	m_CameraData->IsUnderwater = RE::TESWaterSystem::GetSingleton()->playerUnderwater;

	m_CameraData->UnderwaterColor = float3(1.0f, 1.0f, 1.0f);
	if (m_CameraData->IsUnderwater) {
		auto* waterSystem = RE::TESWaterSystem::GetSingleton();
		if (waterSystem && waterSystem->currentWaterType) {
			m_CameraData->UnderwaterColor = Util::Math::Float3(waterSystem->currentWaterType->data.shallowWaterColor) / 255.0f;
		}
	}

	// Populate per-cell water data (5x5 grid centered on camera)
	{
		auto* tes = RE::TES::GetSingleton();
		auto* sky = RE::Sky::GetSingleton();
		auto eyePos = m_CameraRuntimeData.posAdjust;

		for (int ky = -2; ky <= 2; ky++) {
			for (int kx = -2; kx <= 2; kx++) {
				int waterTile = (kx + 2) + ((ky + 2) * 5);

				float4 data = float4(1.0f, 1.0f, 1.0f, -FLT_MAX);

				RE::NiPoint3 samplePos;
				samplePos.x = eyePos.x + static_cast<float>(kx) * 4096.0f;
				samplePos.y = eyePos.y + static_cast<float>(ky) * 4096.0f;
				samplePos.z = eyePos.z;

				if (tes) {
					if (auto* cell = tes->GetCell(samplePos)) {
						auto* extraWater = cell->extraList.GetByType<RE::ExtraCellWaterType>();
						RE::TESWaterForm* water = extraWater ? extraWater->water : nullptr;
						if (!water) {
							if (auto* worldSpace = tes->GetRuntimeData2().worldSpace) {
								water = worldSpace->worldWater;
							}
						}
						if (water) {
							data.x = (static_cast<float>(water->data.deepWaterColor.red) + static_cast<float>(water->data.shallowWaterColor.red)) / 255.0f * 0.5f;
							data.y = (static_cast<float>(water->data.deepWaterColor.green) + static_cast<float>(water->data.shallowWaterColor.green)) / 255.0f * 0.5f;
							data.z = (static_cast<float>(water->data.deepWaterColor.blue) + static_cast<float>(water->data.shallowWaterColor.blue)) / 255.0f * 0.5f;
						}

						if (sky) {
							const auto& wMul = sky->skyColor[RE::TESWeather::ColorTypes::kWaterMultiplier];
							data.x *= wMul.red;
							data.y *= wMul.green;
							data.z *= wMul.blue;
						}

						data.w = cell->GetExteriorWaterHeight() - eyePos.z;
					}
				}

				m_CameraData->WaterData[waterTile] = data;
			}
		}
	}
#elif defined(FALLOUT4)
	m_CameraData->IsUnderwater = false; // TODO: Fetch from FO4 water system
	m_CameraData->UnderwaterColor = float3(1.0f, 1.0f, 1.0f);
#endif
}

void Scene::UpdateFeatureData(void* data, uint32_t size)
{
	if (!data || size != sizeof(FeatureData)) {
		logger::error("Feature data incoming and actual struct size mismatch: received {}, expected {}.", size, sizeof(FeatureData));
		return;
	}

	FeatureData incoming;
	std::memcpy(&incoming, data, sizeof(incoming));
	const auto& previous = m_FeatureData->LinearLighting;
	const auto& current = incoming.LinearLighting;
	if (current.resetHistory ||
		current.enableLinearLighting != previous.enableLinearLighting ||
		current.enableACEScg != previous.enableACEScg ||
		current.isMainOrLoadingMenu != previous.isMainOrLoadingMenu ||
		std::memcmp(&current.vanillaDiffuseColorMult, &previous.vanillaDiffuseColorMult,
			offsetof(LinearLightingSettings, directionalLightColor) - offsetof(LinearLightingSettings, vanillaDiffuseColorMult)) != 0)
		++m_LightingRevision;

	if (std::memcmp(m_FeatureData.get(), data, sizeof(FeatureData)) == 0)
		return;

	*m_FeatureData = incoming;
	m_DirtyFeatureData = true;
}

void Scene::SetSkyHemisphere(void* skyHemi)
{
	if (skyHemi == m_SkyHemisphereResource)
		return;

	m_SkyHemisphereResource = skyHemi;

	m_SkyHemisphereTexture = Renderer::WrapNativeTexture(skyHemi, "NVRHI Sky Hemisphere Texture");
}

nvrhi::ITexture* Scene::GetSkinDetailNormalTexture() const
{
	if (m_SkinDetailNormalTexture)
		return m_SkinDetailNormalTexture;

	return Renderer::GetSingleton()->GetNormalTexture();
}

nvrhi::ITexture* Scene::GetProjNoiseTexture() const
{
	if (m_ProjNoiseTexture)
		return m_ProjNoiseTexture;

	auto* projNoiseMap = Util::Adapter::GetDefaultTextureProjNoiseMap();
	if (!projNoiseMap)
		return nullptr;

	m_ProjNoiseTexture = Renderer::GetSingleton()->ShareTexture(Util::Adapter::GetTextureResource(projNoiseMap), "Projection Noise Map");

	return m_ProjNoiseTexture;
}

void Scene::SetSkinDetailNormal(void* skinDetailNormal)
{
	if (skinDetailNormal == m_SkinDetailNormalResource)
		return;

	auto texture = skinDetailNormal ? Renderer::WrapNativeTexture(skinDetailNormal, "NVRHI Skin Detail Normal Texture") : nullptr;
	if (skinDetailNormal && !texture)
		return;

	auto* renderer = Renderer::GetSingleton();
	if (m_SkinDetailNormalTexture && !renderer->GetDevice()->waitForIdle())
		return;

	m_SkinDetailNormalTexture = texture;
	m_SkinDetailNormalOwner.copy_from(static_cast<IUnknown*>(skinDetailNormal));
	m_SkinDetailNormalResource = skinDetailNormal;

	for (auto& node : renderer->GetRenderGraph()->GetNodes()) {
		if (node.m_RenderPass)
			node.m_RenderPass->SceneTexturesChanged();
	}
}

void Scene::SetWaterFlowMap(void* waterFlowMap)
{
	if (waterFlowMap == m_WaterFlowMapResource)
		return;

	m_WaterFlowMapResource = waterFlowMap;

	m_WaterFlowMapTexture = Renderer::WrapNativeTexture(waterFlowMap, "NVRHI Water FlowMap Texture");
}

void Scene::UpdateSettings(Settings settings)
{
	auto previousMode = m_Settings.GeneralSettings.Mode;
	const bool previousEnabled = m_Settings.Enabled;
	const bool previousShadows = m_Settings.GeneralSettings.RaytracedShadows;

	m_Settings = settings;

	auto currentMode = settings.GeneralSettings.Mode;

	auto* renderGraph = Renderer::GetSingleton()->GetRenderGraph();

	// The standalone shadow mask graph depends on these
	const bool shadowGraphChanged = currentMode == Mode::None &&
		(settings.GeneralSettings.RaytracedShadows != previousShadows || settings.Enabled != previousEnabled);

	if (currentMode != previousMode || renderGraph->GetNodes().empty() || shadowGraphChanged)
		UpdateMode(currentMode);

	const bool nrd = (settings.GeneralSettings.Denoiser == Denoiser::NRD_Reblur ||
		settings.GeneralSettings.Denoiser == Denoiser::NRD_Relax);

	if (currentMode == Mode::GlobalIllumination) {
		renderGraph->SetEnabled<Pass::Raster::WaterNormals>(settings.RaytracingSettings.WaterIndirectLighting);
		renderGraph->SetEnabled<Pass::Raytracing::ShadowMask>(settings.GeneralSettings.RaytracedShadows);
	}
	else if (currentMode == Mode::PathTracing) {
		// Accumulation only works in PathTracing mode (PT writes directly to MainTexture)
		const bool accumulation = settings.GeneralSettings.Denoiser == Denoiser::Accumulation;
		renderGraph->SetEnabled<Pass::Common::Accumulation>(accumulation);
		renderGraph->SetEnabled<Pass::Common::PTComposite>(nrd);
	}

	// Also the standalone shadow mask graph (Mode::None)
	renderGraph->SetEnabled<Pass::Raytracing::VolumetricVisibility>(settings.VolumetricSettings.Enabled);

	Renderer::GetSingleton()->SettingsChanged(settings);
}

float Scene::GetResolutionScale() const
{
	if (m_Settings.GeneralSettings.Mode != Mode::GlobalIllumination)
		return 1.0f;

	if (m_Settings.GeneralSettings.Denoiser != Denoiser::NRD_Reblur &&
		m_Settings.GeneralSettings.Denoiser != Denoiser::NRD_Relax)
		return 1.0f;

	return m_Settings.RaytracingSettings.ResolutionScale;
}

void Scene::ReloadShaders()
{
	auto* renderGraph = Renderer::GetSingleton()->GetRenderGraph();

	for (auto& node: renderGraph->GetNodes())
	{
		auto* renderPass = node.GetPass<RenderPass>();
		if (!renderPass)
			continue;

		renderPass->ReloadShaders();
	}
}

#if defined(FALLOUT4)
void Scene::TryShareBuffer(REX::W32::ID3D11Buffer* a_buffer)
{
	// No D3D12 device to share into until a consumer initializes the renderer
	if (!Renderer::GetNativeD3D12Device())
		return;

	auto buffer = reinterpret_cast<ID3D11Buffer*>(a_buffer);

	std::scoped_lock mutex(m_BufferMutex);
	auto [it, emplaced] = m_Buffers.try_emplace(buffer, nullptr);

	// Already shared and in the map
	if (!emplaced)
		return;

	Util::CreateSharedBuffer(buffer, it->second.put());
}

ID3D12Resource* Scene::GetSharedBuffer(REX::W32::ID3D11Buffer* a_buffer)
{
	auto buffer = reinterpret_cast<ID3D11Buffer*>(a_buffer);

	std::scoped_lock mutex(m_BufferMutex);

	auto it = m_Buffers.find(buffer);
	if (it == m_Buffers.end()) {
		logger::error("Scene::GetSharedBuffer - Buffer {} not found.", fmt::ptr(buffer));
		return nullptr;
	}

	return it->second.get();
}

void Scene::TryReleaseBuffer(REX::W32::ID3D11Buffer* a_buffer)
{
	std::scoped_lock mutex(m_BufferMutex);
	m_Buffers.erase(reinterpret_cast<ID3D11Buffer*>(a_buffer));
}
#endif
