#pragma once

#include <PCH.h>

#include "Constants.h"
#include "RasterViews.h"
#include "RaytracingData.hlsli"
#include "ShaderUtils.h"

class Renderer;

namespace Pass::Raster::GPUDriven
{
	// State shared by the raster passes (SceneDepth, ShadowDepth, DeferredGBuffer), owned by Scene
	// like the TLAS pass is: views, culling output, depth targets, the HiZ and the pipelines.
	//
	// Indirect arguments are compacted: the cull appends the visible records of every (view, class) list and counts
	// them in m_DrawCountBuffer, and the lists are drawn with drawIndirectCount, so culled draws cost no commands.
	// Each list has an indexed twin (m_IndexedArgsBuffer) for the draws whose indices sit in an index pool (IndexPools).
	// It is split into one section and count per pool, drawn with drawIndexedIndirectCount from that pool.
	class Context
	{
	public:
		enum class DepthPipeline : uint32_t
		{
			Main,
			SunShadow,    // slope bias, depth clip off (pancaking casters behind the near plane)
			LocalShadow,  // slope bias
			// As LocalShadow, for views whose projection mirrors the winding
			LocalShadowMirrored,
			// The same for a view copied into the engine's array
			DirectShadow,
			DirectShadowMirrored,
			Count
		};

		explicit Context(Renderer* renderer);

		void SetSettings(const RasterSettings& settings) { m_Settings = settings; }
		const RasterSettings& GetSettings() const { return m_Settings; }

		void SetTargets(const RasterTargets& targets);
		bool HasTargets() const { return m_Targets.albedo && m_Targets.depth; }

		const RasterOutputs& GetOutputs() const { return m_ViewSet.outputs; }

		void CreatePipelines();

		// Gathers this frame's views, before the scene update so it can test against them (IsVisible)
		void UpdateViews();

		// Whether any view can draw a world space sphere, the frustum and receiver tests of Cull.hlsl. True without views.
		bool IsVisible(const float3& center, float radius) const;

		// Sizes the buffers, uploads views and cull constants. False when there is nothing to draw.
		bool BeginFrame(nvrhi::ICommandList* commandList);

		void Cull(nvrhi::ICommandList* commandList, uint32_t phase);
		void BuildHiZ(nvrhi::ICommandList* commandList);

		// Draws every class list of `viewIndex` (or the main view's recovery lists) into `framebuffer`
		void DrawDepth(nvrhi::ICommandList* commandList, nvrhi::IFramebuffer* framebuffer, DepthPipeline pipeline, uint32_t viewIndex, bool recovery);
		void DrawGBuffer(nvrhi::ICommandList* commandList, bool recovery);

		void ResolveDepth(nvrhi::ICommandList* commandList, nvrhi::ITexture* source, nvrhi::ITexture* destination, std::span<const DepthRegion> regions);

		nvrhi::ITexture* GetMainDepth() const { return m_MainDepth; }
		nvrhi::ITexture* GetShadowDepth() const { return m_ShadowDepth; }
		nvrhi::ITexture* GetSharedShadowDepth() const { return m_SharedShadowDepth; }
		// The sun's cascades, or without a sun the first spot or omni light, in the engine's format. Copied slice by slice
		// into the engine's own shadow array opened on D3D12. Both null when that failed. Not drawn into the engine's array
		// directly: D3D11 sharing costs it the depth compression, which makes the draws several times slower.
		nvrhi::ITexture* GetSunShadowDepth() const { return m_SunShadowDepth; }
		nvrhi::ITexture* GetEngineShadowDepth() const { return m_EngineShadowDepth; }
		nvrhi::ITexture* GetSharedDepth() const { return m_SharedDepth; }
		nvrhi::IFramebuffer* GetMainDepthFramebuffer();
		// Where a shadow view draws: the array copied into the engine's or a slice of CERT's shadow depth
		nvrhi::IFramebuffer* GetShadowFramebuffer(uint32_t viewIndex);

		const ViewSet& GetViewSet() const { return m_ViewSet; }

		// BeginFrame succeeded: views, args and the main depth are valid for this frame
		bool IsFrameActive() const { return m_FrameActive; }

		// A shadow map CERT rendered this frame, so the game must not draw CERT's geometry into it
		bool IsShadowAccumulator(const void* accumulator) const
		{
			return m_FrameActive && eastl::find(m_ViewSet.shadowAccumulators.begin(), m_ViewSet.shadowAccumulators.end(), accumulator) != m_ViewSet.shadowAccumulators.end();
		}

		// Slices of the engine's shadow array holding this frame's cascades, which the sun's shadow render must not
		// clear. Once per frame: the spot lights draw over slice 0 afterwards.
		uint32_t TakeSunShadowSlices();
		// The same for a spot or omni light about to render. None left once another light rendered over them.
		uint32_t TakeLocalShadowSlices(const void* light);
		// The game cleared them anyway: from the next frame on the cascades go through the caller's copy
		void OnSunShadowsCleared();

		bool UsesRecovery() const { return !m_ViewSet.views.empty() && (m_ViewSet.views[0].Flags & RasterViewFlags::OcclusionCull); }

		void ResolutionChanged();
		void SceneTexturesChanged() { m_GraphicsBindingSetDirty.fill(true); }

	private:
		Renderer* m_Renderer;

		RasterSettings m_Settings;
		RasterTargets m_Targets;
		ViewSet m_ViewSet;
		// CameraData::Position the views are relative to
		float3 m_ViewOrigin{};

		uint32_t m_NumDraws = 0;
		uint32_t m_MaxDraws = 0;

		// Caller textures opened on D3D12
		nvrhi::TextureHandle m_GBufferTargets[6];
		nvrhi::TextureHandle m_SharedDepth;
		nvrhi::TextureHandle m_SharedShadowDepth;

		// Engine texture opened on D3D12, see GetSunShadowDepth
		winrt::com_ptr<ID3D11Texture2D> m_EngineShadowTexture;
		nvrhi::TextureHandle m_EngineShadowDepth;
		nvrhi::TextureHandle m_SunShadowDepth;
		bool m_SunShadowsCleared = false;

		// CERT owned depth
		nvrhi::TextureHandle m_MainDepth;
		nvrhi::TextureHandle m_ShadowDepth;
		nvrhi::TextureHandle m_HiZ;
		uint32_t m_HiZMipCount = 0;
		uint2 m_HiZSize{};

		nvrhi::BufferHandle m_ViewBuffer;
		nvrhi::BufferHandle m_CullConstants;
		nvrhi::BufferHandle m_ArgsBuffer;
		nvrhi::BufferHandle m_IndexedArgsBuffer;
		nvrhi::BufferHandle m_DrawCountBuffer;
		// The indexed vertex shaders compiled, otherwise every draw is non-indexed
		bool m_IndexedReady = false;
		nvrhi::BufferHandle m_OccludedBits;

		eastl::unique_ptr<RaytracingData> m_RaytracingData;
		nvrhi::BufferHandle m_RaytracingBuffer;

		nvrhi::SamplerHandle m_LinearWrapSampler;
		nvrhi::SamplerHandle m_LinearClampSampler;
		nvrhi::SamplerHandle m_PointWrapSampler;

		// Culling
		nvrhi::ShaderHandle m_CullShader;
		nvrhi::BindingLayoutHandle m_CullBindingLayout;
		nvrhi::ComputePipelineHandle m_CullPipeline;

		// HiZ, one binding set per mip
		nvrhi::ShaderHandle m_HiZShader;
		nvrhi::BindingLayoutHandle m_HiZBindingLayout;
		nvrhi::ComputePipelineHandle m_HiZPipeline;
		eastl::vector<nvrhi::BindingSetHandle> m_HiZBindingSets;

		// Depth resolve into the shared R32 textures
		nvrhi::ShaderHandle m_ResolveShader;
		nvrhi::BindingLayoutHandle m_ResolveBindingLayout;
		nvrhi::ComputePipelineHandle m_ResolvePipeline;

		// Raster, one layout for every pipeline (GPUDriven/Registers.hlsli)
		nvrhi::BindingLayoutHandle m_GraphicsBindingLayout;
		eastl::array<nvrhi::BindingSetHandle, Constants::MAX_FRAMES_IN_FLIGHT> m_GraphicsBindingSets;
		eastl::array<bool, Constants::MAX_FRAMES_IN_FLIGHT> m_GraphicsBindingSetDirty{};

		// [indexed]
		nvrhi::ShaderHandle m_DepthVS[2];
		nvrhi::ShaderHandle m_AlphaTestVS[2];
		nvrhi::ShaderHandle m_AlphaTestPS;
		nvrhi::ShaderHandle m_GBufferVS[2];
		nvrhi::ShaderHandle m_GBufferPS;

		// [pipeline][class][indexed], created against the first framebuffer they draw into
		nvrhi::GraphicsPipelineHandle m_DepthPipelines[static_cast<uint32_t>(DepthPipeline::Count)][RasterDrawClass::Count][2];
		nvrhi::GraphicsPipelineHandle m_GBufferPipelines[RasterDrawClass::Count][2];

		nvrhi::FramebufferHandle m_MainDepthFramebuffer;
		eastl::vector<nvrhi::FramebufferHandle> m_ShadowFramebuffers;
		eastl::vector<nvrhi::FramebufferHandle> m_SunShadowFramebuffers;
		nvrhi::FramebufferHandle m_GBufferFramebuffer;

		void EnsureBuffers(uint32_t numDraws);
		void EnsureDepthTargets();
		void UpdateSunShadowDepth();
		void CheckGraphicsBindings();
		eastl::vector<nvrhi::IBindingLayout*> GetGraphicsLayouts() const;
		nvrhi::BindingSetVector GetGraphicsBindings() const;

		nvrhi::IGraphicsPipeline* GetDepthPipeline(DepthPipeline pipeline, uint32_t drawClass, bool indexed, nvrhi::IFramebuffer* framebuffer);
		nvrhi::IGraphicsPipeline* GetGBufferPipeline(uint32_t drawClass, bool indexed);
		void ResetPipelines(bool depth);

		// [class][indexed]
		using ClassPipelines = eastl::array<eastl::array<nvrhi::IGraphicsPipeline*, 2>, RasterDrawClass::Count>;

		void DrawLists(nvrhi::ICommandList* commandList, nvrhi::GraphicsState& state, const ClassPipelines& pipelines, uint32_t argsBase, uint32_t viewIndex);

		// Args layout: [view][draw] for kMaxViews views, then the main view's recovery [draw], each split into its lists
		// (IndexPools::Section). One record count per view and list.
		uint32_t ViewArgsBase(uint32_t viewIndex) const { return viewIndex * m_MaxDraws; }
		uint32_t RecoveryArgsBase() const { return ViewArgsBase(kMaxViews); }

		eastl::array<nvrhi::BindingSetHandle, Constants::MAX_FRAMES_IN_FLIGHT> m_CullBindingSets;
		eastl::array<bool, Constants::MAX_FRAMES_IN_FLIGHT> m_CullBindingSetDirty{};
		bool m_HiZNeedsClear = false;
		bool m_FrameActive = false;
	};
}
