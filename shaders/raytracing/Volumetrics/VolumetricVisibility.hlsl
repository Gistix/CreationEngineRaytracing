// Ray-traced visibility volume for Community Shaders volumetrics.
//
// A froxel volume aligned with the camera (same layout as CS's exponential height fog grid):
//   R = sun visibility (one shadow ray toward the sun disk, alpha tested)
//   G = local light visibility ratio: one light per froxel is picked proportionally to its
//       unshadowed contribution, so E[V] = shadowed / unshadowed in-scattering. Consumers keep
//       their own (unshadowed) light loop and multiply it by G.
// Both channels are temporally accumulated (ping-pong history, reprojected with the previous camera).
//
// Entry points:
//   TileDepthMain    - per froxel column: farthest opaque view depth (for culling hidden froxels)
//   LightCullingMain - per light cluster: indices of local lights overlapping the cluster bound
//   Main             - per froxel: trace and accumulate

#include "raytracing/Volumetrics/Registers.hlsli"

#include "include/Common.hlsli"
#include "raytracing/include/Common.hlsli"
#include "raytracing/include/Payload.hlsli"
#include "raytracing/include/Geometry.hlsli"

#include "raytracing/include/Materials/TexLODHelpers.hlsli"

#include "include/Surface.hlsli"
#include "include/SurfaceMaker.hlsli"

#include "include/Lighting.hlsli"

#include "raytracing/include/Transparency.hlsli"
#include "raytracing/include/Rays.hlsli"

#include "include/LightCulling.hlsli"

static const float kSkyViewDepth = 1e30f;

float SliceToViewDepth(float slice)
{
    const float3 zParams = Volumetric.GridZParams;
    const float sliceExp = exp2(min(slice / max(zParams.z, 1e-4f), 120.0f));
    return (sliceExp - zParams.y) / max(zParams.x, 1e-20f);
}

float ViewDepthToSlice(float viewDepth)
{
    const float3 zParams = Volumetric.GridZParams;
    return log2(max(viewDepth * zParams.x + zParams.y, 1e-6f)) * zParams.z;
}

// Camera-relative position of a continuous froxel coordinate (xy in cells, z in slices).
float3 FroxelToCameraRelative(float3 froxel, out float viewDepth)
{
    const float2 uv = froxel.xy * Volumetric.InvGridSize.xy;
    viewDepth = SliceToViewDepth(max(froxel.z, 0.0f));
    const float3 positionVS = ScreenToViewPosition(uv, viewDepth, Camera.NDCToView);
    return ViewToWorldPosition(positionVS, Camera.ViewInverse);
}

float HenyeyGreenstein(float cosTheta, float g)
{
    const float g2 = g * g;
    const float denom = 1.0f + g2 - 2.0f * g * cosTheta;
    return (1.0f - g2) / (4.0f * K_PI * pow(max(denom, 1e-5f), 1.5f));
}

uint GetClusterIndex(uint3 cluster)
{
    return (cluster.z * Volumetric.ClusterSize.y + cluster.y) * Volumetric.ClusterSize.x + cluster.x;
}

[numthreads(8, 8, 1)]
void TileDepthMain(uint3 DTid : SV_DispatchThreadID)
{
    const uint2 cell = DTid.xy;
    if (any(cell >= Volumetric.GridSize.xy))
        return;

    const uint pixelSize = Volumetric.PixelSize;
    const uint stride = max(1u, pixelSize / 8u);
    const uint2 base = cell * pixelSize;
    const uint2 maxPixel = max(Camera.RenderSize, uint2(1, 1)) - 1;

    float maxDepth = 0.0f;
    for (uint y = 0; y < pixelSize; y += stride)
    {
        for (uint x = 0; x < pixelSize; x += stride)
        {
            const uint2 pixel = min(base + uint2(x, y), maxPixel);
#if defined(GAME_DEPTH)
            const float depth = GameDepthToClipDepth(Depth[pixel]);
#else
            const float depth = Depth[pixel];
#endif
            const float viewDepth = depth >= SKY_Z ? kSkyViewDepth : ScreenToViewDepth(depth, Camera.CameraData);
            maxDepth = max(maxDepth, viewDepth);
        }
    }

    TileMaxDepth[cell] = maxDepth;
}

[numthreads(4, 4, 4)]
void LightCullingMain(uint3 DTid : SV_DispatchThreadID)
{
    const uint3 cluster = DTid;
    if (any(cluster >= Volumetric.ClusterSize))
        return;

    const float3 froxelMin = float3(cluster * Volumetric.ClusterDivisor);
    const float3 froxelMax = float3(min((cluster + 1) * Volumetric.ClusterDivisor, Volumetric.GridSize));

    float3 corners[8];
    float3 center = 0.0f;
    [unroll]
    for (uint i = 0; i < 8; i++)
    {
        const float3 froxel = float3(
            (i & 1) ? froxelMax.x : froxelMin.x,
            (i & 2) ? froxelMax.y : froxelMin.y,
            (i & 4) ? froxelMax.z : froxelMin.z);
        float unusedDepth;
        corners[i] = FroxelToCameraRelative(froxel, unusedDepth);
        center += corners[i];
    }
    center *= 0.125f;

    float radius = 0.0f;
    [unroll]
    for (uint j = 0; j < 8; j++)
        radius = max(radius, length(corners[j] - center));

    const float4 bound = float4(center + Camera.Position, radius);

    const uint clusterIndex = GetClusterIndex(cluster);
    const uint listBase = clusterIndex * Volumetric.MaxLightsPerCluster;

    uint count = 0;
    for (uint lightIdx = 0; lightIdx < Volumetric.NumLights && count < Volumetric.MaxLightsPerCluster; lightIdx++)
    {
        const Light light = Lights[lightIdx];
        if (light.Type == LightType::Directional)
            continue;

        if (LightAffectsSphere(light, bound))
        {
            ClusterLightIndices[listBase + count] = lightIdx;
            count++;
        }
    }

    ClusterLightCounts[clusterIndex] = count;
}

bool IsHiddenByDepth(uint3 coord)
{
    // Farthest opaque depth over the 3x3 tile neighbourhood, so froxels that bilinear
    // filtering can still reach from neighbouring pixels are never culled.
    const int2 maxCell = int2(Volumetric.GridSize.xy) - 1;
    float tileDepth = 0.0f;
    [unroll]
    for (int y = -1; y <= 1; y++)
    {
        [unroll]
        for (int x = -1; x <= 1; x++)
            tileDepth = max(tileDepth, TileMaxDepth[clamp(int2(coord.xy) + int2(x, y), 0, maxCell)]);
    }

    // One slice of margin for trilinear filtering along Z
    const float nearDepth = SliceToViewDepth(max(float(coord.z) - 1.0f, 0.0f));
    return nearDepth > tileDepth;
}

bool SampleHistory(float3 positionCR, out float2 history)
{
    history = float2(1.0f, 1.0f);

    if ((Volumetric.Flags & VolumetricFlags::HistoryValid) == 0)
        return false;

    const float3 positionWS = positionCR + Camera.Position;
    const float4 prevClip = mul(Camera.PrevViewProj, float4(positionWS - Camera.PositionPrev, 1.0f));
    if (prevClip.w <= 0.0f)
        return false;

    const float3 prevNDC = prevClip.xyz / prevClip.w;
    const float2 prevUV = prevNDC.xy * float2(0.5f, -0.5f) + 0.5f;
    const float prevViewDepth = ScreenToViewDepth(prevNDC.z, Camera.CameraData);
    const float3 uvw = float3(prevUV, ViewDepthToSlice(prevViewDepth) * Volumetric.InvGridSize.z);

    if (any(uvw < 0.0f) || any(uvw > 1.0f))
        return false;

    history = VolumeHistory.SampleLevel(ClampSampler, uvw, 0);
    return true;
}

float TraceSunVisibility(float3 positionWS, uint rayFlags, inout uint randomSeed)
{
    if (Raytracing.NumDirectionalLights == 0)
        return 1.0f;

    const Light sun = Raytracing.DirectionalLight;

    // Sun angular radius is ~0.00465 radians
    const float3 direction = TangentToWorld(sun.Direction, SampleConeUniform(randomSeed, cos(0.00465f)));
    const float3 transmission = TraceRayShadowFromPoint(Scene, positionWS, direction, 0.0f, Volumetric.SunRayLength, rayFlags, randomSeed);
    return dot(transmission, 1.0f / 3.0f);
}

float TraceLocalLightVisibility(uint3 coord, float3 positionWS, float3 viewDirection, uint rayFlags, inout uint randomSeed)
{
    const uint3 cluster = min(coord / Volumetric.ClusterDivisor, Volumetric.ClusterSize - 1);
    const uint clusterIndex = GetClusterIndex(cluster);
    const uint count = min(ClusterLightCounts[clusterIndex], Volumetric.MaxLightsPerCluster);
    const uint listBase = clusterIndex * Volumetric.MaxLightsPerCluster;

    // Weighted reservoir: pick one light proportionally to its unshadowed in-scattering.
    float totalWeight = 0.0f;
    float3 selectedDirection = 0.0f;
    float selectedDistance = 0.0f;

    for (uint i = 0; i < count; i++)
    {
        const Light light = Lights[ClusterLightIndices[listBase + i]];

        const float3 toLight = light.Position - positionWS;
        const float distance = length(toLight);
        if (distance < 1e-3f)
            continue;

        const float3 direction = toLight / distance;

        float lightSourceAngle = 0.0f;
        const float attenuation = GetAttenuation(light, direction, distance, lightSourceAngle);
        const float intensity = max(light.Color.r, max(light.Color.g, light.Color.b)) * light.Fade;
        const float phase = HenyeyGreenstein(dot(direction, -viewDirection), Volumetric.ScatteringAnisotropy);

        const float weight = max(attenuation * intensity * phase, 0.0f);
        if (weight <= 0.0f)
            continue;

        totalWeight += weight;
        if (Random(randomSeed) * totalWeight < weight)
        {
            selectedDirection = direction;
            selectedDistance = distance;
        }
    }

    // No light reaches this froxel: the ratio is undefined, leave the consumer's lighting untouched.
    if (totalWeight <= 0.0f)
        return 1.0f;

    const float tmax = max(selectedDistance - Volumetric.LightRayBias, 0.0f);
    if (tmax <= 0.0f)
        return 1.0f;

    const float3 transmission = TraceRayShadowFromPoint(Scene, positionWS, selectedDirection, 0.0f, tmax, rayFlags, randomSeed);
    return dot(transmission, 1.0f / 3.0f);
}

[numthreads(8, 8, 2)]
void Main(uint3 DTid : SV_DispatchThreadID)
{
    const uint3 coord = DTid;
    if (any(coord >= Volumetric.GridSize))
        return;

    float centerViewDepth;
    const float3 centerCR = FroxelToCameraRelative(float3(coord) + 0.5f, centerViewDepth);

    float2 history;
    const bool hasHistory = SampleHistory(centerCR, history);

    if ((Volumetric.Flags & VolumetricFlags::DepthCulling) && IsHiddenByDepth(coord))
    {
        VolumeOutput[coord] = history;
        return;
    }

    if ((Volumetric.Flags & VolumetricFlags::HalfRate) && hasHistory &&
        ((coord.x + coord.y + coord.z + Camera.FrameIndex) & 1) != 0)
    {
        VolumeOutput[coord] = history;
        return;
    }

    uint randomSeed = InitRandomSeed(
        uint2(coord.x, coord.y + coord.z * Volumetric.GridSize.y),
        uint2(Volumetric.GridSize.x, Volumetric.GridSize.y * Volumetric.GridSize.z),
        Camera.FrameIndex);

    const float3 jitter = float3(Random(randomSeed), Random(randomSeed), Random(randomSeed));

    float viewDepth;
    const float3 positionCR = FroxelToCameraRelative(float3(coord) + jitter, viewDepth);
    const float3 positionWS = positionCR + Camera.Position;

    const float distance = length(positionCR);
    const float3 viewDirection = positionCR / max(distance, 1e-4f);

    const uint rayFlags = distance > Volumetric.OpaqueDistance ? RAY_FLAG_FORCE_OPAQUE : RAY_FLAG_NONE;

    float2 visibility = float2(1.0f, 1.0f);

    if (Volumetric.Flags & VolumetricFlags::Sun)
        visibility.x = TraceSunVisibility(positionWS, rayFlags, randomSeed);

    if (Volumetric.Flags & VolumetricFlags::LocalLights)
        visibility.y = TraceLocalLightVisibility(coord, positionWS, viewDirection, rayFlags, randomSeed);

    const float historyWeight = hasHistory ? Volumetric.HistoryWeight : 0.0f;
    VolumeOutput[coord] = lerp(visibility, history, historyWeight);
}
