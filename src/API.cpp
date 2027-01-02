#include "API.h"
#include "Scene.h"
#include "Renderer.h"
#include "Pass/Raytracing/Common/Accumulation.h"
#include "Pass/Raytracing/Volumetrics/VolumetricVisibility.h"
#include "Utils/VRAMTracker.h"

bool InitializeRenderer(RendererSettings* rendererSettings, ID3D11Device5* d3d11Device, ID3D12Device5* d3d12Device, ID3D12CommandQueue* commandQueue, ID3D12CommandQueue* computeCommandQueue, ID3D12CommandQueue* copyCommandQueue)
{
	return Renderer::GetSingleton()->Initialize(rendererSettings, d3d11Device, d3d12Device, commandQueue, computeCommandQueue, copyCommandQueue);
}

bool InitializeVulkanRenderer(RendererSettings* rendererSettings, void* instance, void* physicalDevice, void* device, void* graphicsQueue, int graphicsQueueIndex, void* transferQueue, int transferQueueIndex, void* computeQueue, int computeQueueIndex)
{
	return Renderer::GetSingleton()->Initialize(
		rendererSettings,
		reinterpret_cast<VkInstance>(instance),
		reinterpret_cast<VkPhysicalDevice>(physicalDevice), reinterpret_cast<VkDevice>(device),
		reinterpret_cast<VkQueue>(graphicsQueue), graphicsQueueIndex,
		reinterpret_cast<VkQueue>(transferQueue), transferQueueIndex,
		reinterpret_cast<VkQueue>(computeQueue), computeQueueIndex);
}

void Initialize(Settings settings)
{
	auto* scene = Scene::GetSingleton();

	scene->Initialize();
	scene->UpdateSettings(settings);
}

void UpdateCamera()
{
	Scene::GetSingleton()->UpdateCameraData();
}

// Call after the game's shadow maps, before volumetric lighting (Global Illumination, or ray-traced
// shadows without a mode). Updates the scene and builds the volumetric visibility volume.
bool ExecuteEarly()
{
	return Scene::GetSingleton()->ExecuteEarly();
}

// Call after the game's z-prepass, in place of the engine shadow mask render. On Fallout 4 call it before the
// deferred lights and read the result through GetShadowMask. Returns false when the
// ray-traced shadow mask is inactive or failed, in which case the engine shadow mask should be rendered.
bool ExecuteShadowMask()
{
	return Scene::GetSingleton()->ExecuteShadowMask();
}

void Execute()
{
	Scene::GetSingleton()->Execute();
}

void SetResolution(uint32_t width, uint32_t height) {
	Renderer::GetSingleton()->SetResolution({ width, height });
}

void GetResolution(uint32_t& width, uint32_t& height)
{
	auto resolution = Renderer::GetSingleton()->GetResolution();

	width = resolution.x;
	height = resolution.y;
}

uint32_t PostExecution()
{
	return Renderer::GetSingleton()->PostExecution();
}

void UpdateFeatureData(void* data, uint32_t size)
{
	auto* scene = Scene::GetSingleton();
	scene->UpdateFeatureData(data, size);
}

void SetSkyHemisphere(void* skyHemi)
{
	auto* scene = Scene::GetSingleton();
	scene->SetSkyHemisphere(skyHemi);
}

void SetSkinDetailNormal(void* skinDetailNormal)
{
	auto* scene = Scene::GetSingleton();
	scene->SetSkinDetailNormal(skinDetailNormal);
}

void SetWaterFlowMap(void* waterFlowMap)
{
	auto* scene = Scene::GetSingleton();
	scene->SetWaterFlowMap(waterFlowMap);
}

void GetPassTimings(eastl::vector<PassTiming>& passTimings)
{
	passTimings = Renderer::GetSingleton()->GetPassTimings();
}

void GetSceneGraphCounters(uint32_t& textures, uint32_t& models, uint32_t& instances)
{
	auto* sceneGraph = Scene::GetSingleton()->GetSceneGraph();
	auto& textureManager = sceneGraph->GetTextureManager();

	textures = static_cast<uint32_t>(textureManager->m_Textures.size());
	models = static_cast<uint32_t>(sceneGraph->GetDirectMeshes().size());
	instances = static_cast<uint32_t>(sceneGraph->GetOwnerClusters().size() + sceneGraph->GetOrphanClusters().size());
}

void UpdateSettings(Settings settings)
{
	auto* scene = Scene::GetSingleton();
	scene->UpdateSettings(settings);
}

void GetRRInput(void*& diffuseAlbedo, void*& specularAlbedo, void*& specularHitDistance)
{
	auto* renderer = Renderer::GetSingleton();
	auto& textureManager = renderer->RenderTargetManager();

	if (renderer->IsVulkan()) {
		// DXVK interop path: hand back the D3D11 shared textures the host wraps into VkImages.
		diffuseAlbedo = textureManager.GetSharedTexture(RenderTarget::DiffuseAlbedo).shared;
		specularAlbedo = textureManager.GetSharedTexture(RenderTarget::RRSpecularAlbedo).shared;
		specularHitDistance = textureManager.GetSharedTexture(RenderTarget::RRSpecularHitDist).shared;
	} else {
		diffuseAlbedo = textureManager.GetTexture(RenderTarget::DiffuseAlbedo)->getNativeObject(nvrhi::ObjectTypes::D3D12_Resource);
		specularAlbedo = textureManager.GetTexture(RenderTarget::RRSpecularAlbedo)->getNativeObject(nvrhi::ObjectTypes::D3D12_Resource);
		specularHitDistance = textureManager.GetTexture(RenderTarget::RRSpecularHitDist)->getNativeObject(nvrhi::ObjectTypes::D3D12_Resource);
	}
}

void SetSharedTextures(void* albedo, void* normalRoughness, void* gnmao)
{
	auto* renderer = Renderer::GetSingleton();
	renderer->SetRenderTargets(albedo, normalRoughness, gnmao);
}

void GetSharedTextures(SharedTexture& depth, SharedTexture& motionVector, SharedTexture& main)
{
	auto& textureManager = Renderer::GetSingleton()->RenderTargetManager();

	depth = textureManager.GetSharedTexture(RenderTarget::ClipDepth);
	motionVector = textureManager.GetSharedTexture(RenderTarget::MotionVectors3D);
	main = textureManager.GetSharedTexture(RenderTarget::Main);
}

// Fallout 4: the ray-traced shadow mask, sun visibility in red. Empty on Skyrim, which writes the game's own mask.
void GetShadowMask(SharedTexture& shadowMask)
{
#if defined(FALLOUT4)
	shadowMask = Renderer::GetSingleton()->RenderTargetManager().GetSharedTexture(RenderTarget::ShadowMask);
#else
	shadowMask = {};
#endif
}

void UpdateJitter(float2 jitter)
{
	Renderer::GetSingleton()->UpdateJitter(jitter);
}

uint32_t GetAccumulatedFrameCount()
{
	auto* renderGraph = Renderer::GetSingleton()->GetRenderGraph();
	auto* accumulationPass = renderGraph ? renderGraph->GetPass<Pass::Common::Accumulation>() : nullptr;
	if (accumulationPass)
		return accumulationPass->GetAccumulatedFrames();
	return 0;
}

void GetVRAMUsage(eastl::vector<eastl::pair<eastl::string, eastl::vector<eastl::pair<eastl::string, uint64_t>>>>& outData)
{
	VRAMTracker::Collect(outData);
}

void ReloadShaders()
{
	Scene::GetSingleton()->ReloadShaders();
}

bool GetVolumetricVisibility(VolumetricVisibility& output)
{
	return Pass::Raytracing::VolumetricVisibility::GetOutput(output);
}
