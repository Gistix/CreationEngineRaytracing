#pragma once

enum class Mode
{
	None,
	GlobalIllumination,
	PathTracing,
	Debug
};

enum class Denoiser
{
	None,
	NRD_Reblur,
	NRD_Relax,
	DLSS_RR,
	Accumulation
};

struct GeneralSettings
{
	Denoiser Denoiser = Denoiser::NRD_Reblur;
	Mode Mode = Mode::None;
	bool RaytracedShadows = false;
};

enum class RussianRoulette
{
	Disabled,
	Standard,
	Enhanced
};

struct RaytracingSettings
{
	int Bounces = 2;
	int SamplesPerPixel = 1;
	RussianRoulette RussianRoulette = RussianRoulette::Standard;
	float ResolutionScale = 1.0f;
	bool WaterIndirectLighting = true;
};

struct NRDSettings
{
	// Parameters shared by both NVIDIA NRD denoisers (REBLUR and RELAX).

	// [0; maxFastAccumulatedFrameNum) - number of reconstructed frames after history reset
	uint32_t historyFixFrameNum = 3;

	// (> 0) - base stride between pixels in 5x5 history reconstruction kernel
	uint32_t historyFixBasePixelStride = 14;
	uint32_t historyFixAlternatePixelStride = 14; // see "historyFixAlternatePixelStrideMaterialID"

	// [1; 3] - standard deviation scale of the color box for clamping slow "main" history to responsive "fast" history
	float fastHistoryClampingSigmaScale = 2.0f;

	// (pixels) - pre-accumulation spatial reuse pass blur radius (0 = disabled, must be used in case of badly defined signals and probabilistic sampling)
	float diffusePrepassBlurRadius = 30.0f;
	float specularPrepassBlurRadius = 50.0f;

	// (0; 0.2] - bigger values reduce sensitivity to shadows in spatial passes, smaller values are recommended for signals with relatively clean hit distance (like RTXDI/RESTIR)
	float minHitDistanceWeight = 0.1f;

	// (normalized %) - base fraction of diffuse or specular lobe angle used to drive normal based rejection
	// RELAX uses a proportionally larger value, see "kRelaxLobeAngleScale"
	float lobeAngleFraction = 0.15f;

	// (normalized %) - base fraction of center roughness used to drive roughness based rejection
	float roughnessFraction = 0.15f;

	// Helps to mitigate fireflies emphasized by DLSS. Very cheap and unbiased in most of the cases, better keep in enabled to maximize quality
	bool enableAntiFirefly = true;
};

struct NRDReblurSettings
{
	// [0; REBLUR_MAX_HISTORY_FRAME_NUM] - maximum number of linearly accumulated frames
	// Frame counts are meant for 60 FPS, above that they grow with the frame rate to keep the same time in seconds
	uint32_t maxAccumulatedFrameNum = 30;

	// [0; maxAccumulatedFrameNum] - maximum number of linearly accumulated frames for fast history
	// Values ">= maxAccumulatedFrameNum" disable fast history
	uint32_t maxFastAccumulatedFrameNum = 6;

	// [0; maxAccumulatedFrameNum] - maximum number of linearly accumulated frames for stabilized radiance
	// "0" disables the stabilization pass
	uint32_t maxStabilizedFrameNum = 30;

	// (pixels) - min denoising radius (for converged state)
	float minBlurRadius = 1.0f;

	// (pixels) - base (max) denoising radius (gets reduced over time)
	float maxBlurRadius = 30.0f;

	// (normalized %) - represents maximum allowed deviation from the local tangent plane
	float planeDistanceSensitivity = 0.02f;

	// [1; 3] - undesired sporadic outliers suppression to keep output stable (smaller values reduce aberration in exchange of bias)
	float fireflySuppressorMinRelativeScale = 2.0f;

	// In rare cases, when bright samples are so sparse that any other bright neighbor can't
	// be reached, the pre-pass transforms a bright pixel into a standalone bright blob.
	// This boolean allows the specular pre-pass to be used for motion estimation only.
	bool usePrepassOnlyForSpecularMotionEstimation = false;

	// NRD dropped this option. Kept only because hosts mirror this layout.
	bool unused = false;
};

struct NRDRelaxSettings
{
	// Accumulation time in seconds (per NRD best practices: accumulate in seconds, not frames).
	// Converted to max accumulated frames dynamically based on smoothed FPS.
	// Shorter times boil at low frame rates, 0.8 s is close to REBLUR's 30 frames at 36 FPS.
	float diffuseAccumulationSeconds = 0.8f;
	float specularAccumulationSeconds = 0.8f;

	// [0; RELAX_MAX_HISTORY_FRAME_NUM] - maximum number of linearly accumulated frames
	uint32_t diffuseMaxAccumulatedFrameNum = 30;
	uint32_t specularMaxAccumulatedFrameNum = 30;

	// [0; maxAccumulatedFrameNum) - maximum number of linearly accumulated frames for fast history
	// Values ">= maxAccumulatedFrameNum" disable fast history
	uint32_t diffuseMaxFastAccumulatedFrameNum = 6;
	uint32_t specularMaxFastAccumulatedFrameNum = 6;

	// A-trous edge stopping luminance sensitivity
	float diffusePhiLuminance = 2.0f;
	float specularPhiLuminance = 1.0f;

	// [2; 8] - number of iterations for A-Trous wavelet transform
	uint32_t atrousIterationNum = 5;

	// (>= 0) - how much variance we inject to specular if reprojection confidence is low
	float specularVarianceBoost = 0.0f;

	// (degrees) - slack for the specular lobe angle used in normal based rejection during A-Trous passes
	float specularLobeAngleSlack = 0.15f;

	// (normalized %) - depth threshold for spatial passes
	float depthThreshold = 0.003f;

	// Roughness based rejection
	bool enableRoughnessEdgeStopping = true;

	// Antilag settings (accelerates slow history toward fast history on motion/deltas)
	float antilagAccelerationAmount = 0.3f;
	float antilagSpatialSigmaScale = 4.5f;
	float antilagTemporalSigmaScale = 0.5f;
	float antilagResetAmount = 0.5f;

	// Spatial relaxation weights (relaxes spatial filter in areas with low confidence / motion)
	float confidenceDrivenRelaxationMultiplier = 0.5f;
	float confidenceDrivenLuminanceEdgeStoppingRelaxation = 0.5f;
	float confidenceDrivenNormalEdgeStoppingRelaxation = 0.5f;
	float luminanceEdgeStoppingRelaxation = 0.5f;
	float normalEdgeStoppingRelaxation = 0.3f;
	float roughnessEdgeStoppingRelaxation = 1.0f;
};

struct MaterialSettings
{
	float2 Roughness = { 0.0f, 1.0f };
	float2 Metalness = { 0.0f, 1.0f };
};

// Colour of the night directional lights (moons)
enum struct CelestialColorMode
{
	Default,   // Native directional light colour
	Hue,       // Moon base colours, brightness from the game's native directional light
	Absolute   // Moon base colours and intensities
};

struct LightingSettings
{
	float Directional = 5.0f;
	float Point = 5.0f;
	bool LodDimmer = false;
	float Emissive = 5.0f;
	float Effect = 5.0f;
	float Sky = 5.0f;
	CelestialColorMode CelestialColors = CelestialColorMode::Default;
};

struct SHaRCSettings
{
	bool Enabled = false;
	float SceneScale = 1.0f;
	int AccumFrameNum = 10;
	int StaleFrameNum = 64;
	float RadianceScale = 1e3f;
};

struct RISSettings
{
	bool Enabled = true;
	int MaxCandidates = 4;
};

enum struct DiffuseBRDF : int32_t
{
	Lambert,
	Burley,
	OrenNayar,
	Gotanda,
	Chan
};

enum struct HairBSDF : int32_t
{
	None,
	ChiangBSDF,
	FarFieldBCSDF
};

struct SSSSettings
{
	bool Enabled = false;
	int SampleCount = 1;
	float MaxSampleRadius = 1.0f;
	bool EnableTransmission = true;

	bool MaterialOverride = false;
	float3 OverrideTransmissionColor = float3(1.0f, 0.735f, 0.612f);
	float3 OverrideScatteringColor = float3(1.0f, 1.0f, 1.0f);
	float OverrideScale = 40.0f;
	float OverrideAnisotropy = -0.5f;
};

struct AdvancedSettings
{
	uint NumWorkerThreads = 8;
	float TexLODBias = -1.0f;
	bool VariableUpdateRate = true;
	bool GGXEnergyConservation = true;
	bool PerLightTLAS = false;
	bool ShaderExecutionReordering = true;
	RISSettings RIS;
	HairBSDF HairBSDF = HairBSDF::FarFieldBCSDF;
	float HairAzimuthalRoughness = 0.5f;
	DiffuseBRDF DiffuseBRDF = DiffuseBRDF::Burley;
	SSSSettings SSSSettings;
	bool StablePlanes = false;
	bool Decals = true; // Fallout 4: deferred decals (puddles, stains) in path tracing
};

struct WaterSettings
{
	float AbsorptionScale = 1.0f;
};

enum struct ReSTIRGIResamplingMode : int32_t
{
	None = 0,
	Temporal = 1,
	Spatial = 2,
	TemporalAndSpatial = 3,
	FusedSpatiotemporal = 4,
};

enum struct ReSTIRGIBiasCorrection : int32_t
{
	Off = 0,
	Basic = 1,
	Raytraced = 3
};

struct ReSTIRGISettings
{
	bool Enabled = false;
	ReSTIRGIResamplingMode ResamplingMode = ReSTIRGIResamplingMode::TemporalAndSpatial;

	// Temporal
	float TemporalDepthThreshold = 0.1f;
	float TemporalNormalThreshold = 0.5f;
	int MaxHistoryLength = 20;
	int MaxReservoirAge = 100;
	bool EnablePermutationSampling = true;
	bool EnableFallbackSampling = true;
	ReSTIRGIBiasCorrection TemporalBiasCorrection = ReSTIRGIBiasCorrection::Basic;

	// Spatial
	float SpatialDepthThreshold = 0.1f;
	float SpatialNormalThreshold = 0.5f;
	int SpatialNumSamples = 2;
	float SpatialSamplingRadius = 32.0f;
	ReSTIRGIBiasCorrection SpatialBiasCorrection = ReSTIRGIBiasCorrection::Basic;

	// Boiling filter
	bool EnableBoilingFilter = true;
	float BoilingFilterStrength = 0.4f;

	// Final shading
	bool EnableFinalVisibility = true;
	bool EnableFinalMIS = false;
};

// Resampled direct lighting for point and spot lights at primary hits (path tracing only)
struct ReSTIRDISettings
{
	bool Enabled = false;

	// Temporal
	int MaxHistoryLength = 20;
	bool EnablePermutationSampling = true;

	// Spatial
	int SpatialNumSamples = 2;
	int DisocclusionNumSamples = 8;
	float SpatialSamplingRadius = 32.0f;

	// Surface similarity
	float DepthThreshold = 0.1f;
	float NormalThreshold = 0.5f;

	// Boiling filter
	bool EnableBoilingFilter = true;
	float BoilingFilterStrength = 0.2f;

	// Drops occluded samples from the history: less noise in shadows, but darkens around shadow edges
	bool DiscardInvisibleSamples = false;
};

enum struct PTCullMode : uint32_t
{
	Disabled = 0,
	Enabled = 1,
	Full = 2
};

enum struct TextureMode : uint32_t
{
	Share = 0,
	Exclusive = 1
};

struct ExperimentalSettings
{
	PTCullMode PathTracingCull = PTCullMode::Enabled;
	TextureMode TextureMode = TextureMode::Share;
	uint32_t TextureCutOff = 0;
	bool GlobalLights = false;
	bool RenderTreeLOD = false;
	bool RenderGrass = false;
	bool GodrayShadows = true; // Fallout 4: keep the godray sun cascades
};

enum struct TimingMode
{
	Disabled,
	Standard,
	Extended
};

struct DebugSettings
{
	bool Markers = false;
	TimingMode Timings = TimingMode::Disabled;
};

// Ray-traced visibility volume consumed by Community Shaders volumetrics (fog, god rays, particles).
struct VolumetricSettings
{
	bool Enabled = true;
	bool SunShadows = true;
	bool LocalLightShadows = true;
	bool HalfRate = true;          // Update half the froxels per frame (checkerboard)
	bool DepthCulling = true;      // Skip froxels behind opaque geometry
	float SunRayLength = 32768.0f; // Game units
	float OpaqueDistance = 8192.0f; // Beyond this distance shadow rays treat alpha-tested geometry as opaque
	float HistoryWeight = 0.9f;
};

struct Settings
{
	bool Enabled = true;
	GeneralSettings GeneralSettings;
	LightingSettings LightingSettings;
	RaytracingSettings RaytracingSettings;
	NRDSettings NRDSettings;
	NRDReblurSettings NRDReblurSettings;
	NRDRelaxSettings NRDRelaxSettings;
	MaterialSettings MaterialSettings;
	SHaRCSettings SHaRCSettings;
	AdvancedSettings AdvancedSettings;
	WaterSettings WaterSettings;
	ExperimentalSettings ExperimentalSettings;
	ReSTIRGISettings ReSTIRGI;
	DebugSettings DebugSettings;
	VolumetricSettings VolumetricSettings;
	ReSTIRDISettings ReSTIRDI;
};

struct RendererSettings
{
	bool UseRayQuery = true;
	bool ValidationLayer = false;
};