#include "interop/CameraData.hlsli"

ConstantBuffer<CameraData> Camera       : register(b0);

#include "include/Common.hlsli"
#include "include/WaveSize.hlsli"
#include "include/Vulkan.hlsli"

Texture2D<float> HitDistance            : register(t0);
Texture2D<float> ClipDepth              : register(t1);
Texture2D<float4> NormalRoughness       : register(t2);

VK_STORAGE_FORMAT("r32f") RWTexture2D<float> Output : register(u0);

// Pixels between two samples, set for each of the two steps
#ifndef STEP_SIZE
#   define STEP_SIZE 1
#endif

static const int kRadius = 2;

static const float kMaxDepthDifference = 0.05f;
static const float kMinNormalCosine = 0.5f;
// The distances found by rough surfaces are too scattered for smooth ones
static const float kMaxRoughnessDifference = 0.2f;

static const float kMaxHitDistance = 65504.0f;

// A path only finds the distance to what a surface reflects when it leaves through the specular lobe, the other pixels
// are left at 0. DLSS-RR would move their reflection like the surface, so they borrow the distance of their neighbours.
WAVE_SIZE(32)
[numthreads(8, 8, 1)]
void Main(uint2 idx : SV_DispatchThreadID)
{
    const int2 size = int2(Camera.RenderSize);

    if (any(int2(idx) >= size))
        return;

    const float hitDistance = HitDistance[idx];
    const float4 normalRoughness = NormalRoughness[idx];

    Output[idx] = hitDistance;

    if (hitDistance > 0.0f)
        return;

    const float viewDepth = ScreenToViewDepth(ClipDepth[idx], Camera.CameraData);

    // The reflection is seen as if it was that far behind the surface, and moves on screen by the inverse of its distance.
    // Averaging that keeps the sky from drowning out everything else.
    float inverseSum = 0.0f;
    float weightSum = 0.0f;

    for (int y = -kRadius; y <= kRadius; y++)
    {
        for (int x = -kRadius; x <= kRadius; x++)
        {
            const int2 samplePos = int2(idx) + int2(x, y) * STEP_SIZE;
            if (any(samplePos < 0) || any(samplePos >= size))
                continue;

            const float sampleHitDistance = HitDistance[samplePos];
            if (sampleHitDistance <= 0.0f)
                continue;

            const float sampleViewDepth = ScreenToViewDepth(ClipDepth[samplePos], Camera.CameraData);
            if (abs(sampleViewDepth - viewDepth) > kMaxDepthDifference * viewDepth)
                continue;

            const float4 sampleNormalRoughness = NormalRoughness[samplePos];
            if (abs(sampleNormalRoughness.w - normalRoughness.w) > kMaxRoughnessDifference ||
                dot(sampleNormalRoughness.xyz, normalRoughness.xyz) < kMinNormalCosine)
                continue;

            inverseSum += 1.0f / (viewDepth + sampleHitDistance);
            weightSum += 1.0f;
        }
    }

    if (weightSum > 0.0f)
        Output[idx] = clamp(weightSum / inverseSum - viewDepth, 0.0f, kMaxHitDistance);
}
