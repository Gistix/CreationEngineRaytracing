#pragma once

#include "Types/Settings.h"
#include "Types/RasterSettings.h"
#include "Types/PassTiming.h"
#include "Types/SharedTexture.h"
#include "Types/VRAMStats.h"
#include "Types/VolumetricVisibility.h"

extern "C" {
	CERT_API bool InitializeRenderer(RendererSettings* rendererSettings, ID3D11Device5* d3d11Device, ID3D12Device5* d3d12Device, ID3D12CommandQueue* commandQueue, ID3D12CommandQueue* computeCommandQueue, ID3D12CommandQueue* copyCommandQueue);
	CERT_API bool InitializeVulkanRenderer(RendererSettings* rendererSettings, void* instance, void* physicalDevice, void* device, void* graphicsQueue, int graphicsQueueIndex, void* transferQueue, int transferQueueIndex, void* computeQueue, int computeQueueIndex);
	CERT_API void Initialize(Settings);
	CERT_API void UpdateCamera();
	CERT_API void Execute();
	CERT_API void SetResolution(uint32_t width, uint32_t height);
	CERT_API void GetResolution(uint32_t& width, uint32_t& height);
	CERT_API uint32_t PostExecution();
	CERT_API void UpdateFeatureData(void* data, uint32_t size);
	CERT_API void SetSkyHemisphere(void* skyHemi);
	CERT_API void SetSkinDetailNormal(void* skinDetailNormal);
	CERT_API void SetWaterFlowMap(void* waterFlowMap);
	CERT_API void GetPassTimings(eastl::vector<PassTiming>&);
	CERT_API void GetSceneGraphCounters(uint32_t& textures, uint32_t& models, uint32_t& instances);
	CERT_API void UpdateSettings(Settings);
	CERT_API void GetRRInput(void*& diffuseAlbedo, void*& specularAlbedo, void*& specularHitDistance);
	CERT_API void SetSharedTextures(void* albedo, void* normalRoughness, void* gnmao);
	CERT_API void GetSharedTextures(SharedTexture& depth, SharedTexture& motionVector, SharedTexture& main);
	CERT_API void UpdateJitter(float2 jitter);
	CERT_API uint32_t GetAccumulatedFrameCount();
	CERT_API uint64_t GetFakeDoubledVRAMUsage();
	CERT_API void GetVRAMUsage(eastl::vector<eastl::pair<eastl::string, eastl::vector<eastl::pair<eastl::string, uint64_t>>>>&);
	CERT_API void ReloadShaders();
	CERT_API bool GetVolumetricVisibility(VolumetricVisibility& output);

	// GPU driven raster (main depth prepass, deferred G-buffer, shadow maps)
	CERT_API void UpdateRasterSettings(RasterSettings settings);
	CERT_API void SetRasterTargets(const RasterTargets& targets);
	CERT_API void GetRasterOutputs(RasterOutputs& outputs);
}