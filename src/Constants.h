#pragma once

namespace Constants
{
	namespace Material
	{
		static constexpr uint32_t EMISSIVE_COLOR = 1;

		static constexpr uint32_t NORMALMAP_TEXTURE = 1;
	}

	static constexpr uint32_t NVRHI_CMDLIST_UPLOAD_CHUNK_SIZE = 4 * 1024 * 1024;
	static constexpr uint32_t NVRHI_CMDLIST_SCRATCH_CHUNK_SIZE = NVRHI_CMDLIST_UPLOAD_CHUNK_SIZE;

	static constexpr uint32_t MAX_CB_VERSIONS = 16;

	static constexpr uint32_t MAX_FRAMES_IN_FLIGHT = 3;

	static constexpr uint32_t PLAYER_REFR_FORMID = 0x00000014;

	static constexpr uint32_t LIGHTS_MAX = 1024;

	static constexpr uint32_t RESTIR_NEIGHBOR_OFFSETS = 8192; // Power of two

	// Global capacity of the per-instance light index list produced on the GPU.
	static constexpr uint32_t INSTANCE_LIGHT_LIST_MAX = 1u << 20;

	static constexpr uint32_t NUM_MESHES_MIN = 1024;
	static constexpr uint32_t NUM_MESHES_MAX = 65535;

	static constexpr uint32_t MATERIAL_BUFFER_BYTES = 16 * 1024 * 1024;

	static constexpr uint32_t TLAS_INSTANCES_MIN = 2048;
	static constexpr uint32_t TLAS_INSTANCES_THRESHOLD = 256;
	static constexpr uint32_t TLAS_INSTANCES_STEP = 512;

	static constexpr uint32_t LIGHT_TLAS_INSTANCES_MIN = 64;
	static constexpr uint32_t LIGHT_TLAS_INSTANCES_THRESHOLD = 16;
	static constexpr uint32_t LIGHT_TLAS_INSTANCES_STEP = 32;

	static constexpr uint32_t NUM_INSTANCES_MAX = UINT16_MAX;

	// Pre-sized instance transform pool (world matrices for grouped/merged instance BLASes).
	static constexpr uint32_t NUM_INSTANCE_TRANSFORMS_MAX = 1u << 18;
	static constexpr uint32_t NUM_GRASS_INSTANCES_MAX = NUM_INSTANCE_TRANSFORMS_MAX;

	static constexpr uint32_t NUM_TEXTURES_MIN = 512;
	static constexpr uint32_t NUM_TEXTURES_MAX = 16 * 1024;

	static constexpr uint32_t NUM_CUBEMAPS_MAX = 256;

	static constexpr uint32_t INVALID_FRAME_ID = UINT32_MAX;

	static constexpr uint64_t INVALID_FRAME_INDEX = UINT64_MAX;

	static constexpr uint32_t MAX_BLAS_UPDATES_BEFORE_MAINTENANCE = 256;

	// Build updatable/dynamic BLASes with PreferFastTrace instead of PreferFastBuild (refits unaffected).
	static constexpr bool BLAS_FORCE_FAST_TRACE = false;

	static constexpr uint32_t MAX_BLAS_MAINTENANCE_REBUILDS_PER_FRAME = 8;

	// Minimum child count for a NiNode to fan-out its children into the thread pool during SceneGraph::Update's
	// Phase A traversal. Below this count, recursion stays serial to avoid scheduler overhead.
	static constexpr size_t ParallelTraversalFanoutThreshold = 32;

	// Phase A: branches the main thread opens at the top of the tree before the workers take over, and how many
	// children of a wide node a worker claims at once (cert_benchmarks traversal).
	static constexpr size_t ParallelTraversalSeeds = 64;
	static constexpr uint32_t ParallelTraversalBlockSize = 16;

	// Raster only: the walk skips the objects no raster view can see, but still visits each of them once in this many
	// frames to pick up what the game added to, changed in or removed from them.
	static constexpr uint32_t OffScreenRevisitInterval = 8;

	static constexpr uint32_t OMM_SUBDIV_LEVEL = 3;

	static constexpr float WATER_ABSORPTION_REFERENCE_DEPTH = 600.0f;

	namespace ExtraData
	{
		static constexpr auto LandLOD = "CERT::LandLOD";
		static constexpr auto OMMData = "CERT::OMM";
	}

	static constexpr uint32_t PT_DISPATCH_THREADS = 8;

	static constexpr uint32_t GI_DISPATCH_THREADS = 8;

	static constexpr uint32_t DEBUG_DISPATCH_THREADS = 16;
	
	namespace rtti
	{
		static REL::Relocation<const RE::NiRTTI*> NiBillboardNode{ NiRTTI(NiBillboardNode) };
		static REL::Relocation<const RE::NiRTTI*> BSOrderedNode{ NiRTTI(BSOrderedNode) };
		static REL::Relocation<const RE::NiRTTI*> BSDistantTreeShaderProperty{ NiRTTI(BSDistantTreeShaderProperty) };
		static REL::Relocation<const RE::NiRTTI*> BSGrassShaderProperty{ NiRTTI(BSGrassShaderProperty) };
#if defined(SKYRIM)
		static REL::Relocation<const RE::NiRTTI*> BSDismemberSkinInstance{ NiRTTI(BSDismemberSkinInstance) };
#endif
		static REL::Relocation<const RE::NiRTTI*> ShadowSceneNode{ NiRTTI(ShadowSceneNode) };
		static REL::Relocation<const RE::NiRTTI*> BSFadeNode{ NiRTTI(BSFadeNode) };
		static REL::Relocation<const RE::NiRTTI*> NiSwitchNode{ NiRTTI(NiSwitchNode) };
		static REL::Relocation<const RE::NiRTTI*> BSTriShape{ NiRTTI(BSTriShape) };
		static REL::Relocation<const RE::NiRTTI*> BSDynamicTriShape{ NiRTTI(BSDynamicTriShape) };
	}

	static constexpr float3x4 kIdentityTransform = {
			1.0f, 0.0f, 0.0f, 0.0f,
			0.0f, 1.0f, 0.0f, 0.0f,
			0.0f, 0.0f, 1.0f, 0.0f
	};
}