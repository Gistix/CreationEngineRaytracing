#pragma once

// Latest ray-traced volumetric visibility volume, exported to Community Shaders.
// Plain arrays only: this layout is mirrored in CS's CreationEngineRaytracing.h.
struct VolumetricVisibility
{
	ID3D11Texture3D* texture = nullptr;  // R16G16_FLOAT. R: sun visibility, G: local light visibility ratio
	float viewProj[16] = {};             // Unjittered, camera-relative view projection the volume was built with
	float cameraData[4] = {};            // x: far, y: near, z: far - near, w: far * near
	float cameraPosition[3] = {};        // World position the volume is relative to
	uint32_t frameIndex = 0;
	uint32_t gridSize[3] = {};
	uint32_t valid = 0;
	float gridZParams[3] = {};           // Slice = log2(viewDepth * x + y) * z
	float pad = 0.0f;
};
