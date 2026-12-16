#include "RasterViews.h"
#include "Utils/Adapter.h"

namespace Pass::Raster::GPUDriven
{
	namespace
	{
		// Column vector convention: out = a * v
		using Mat4 = std::array<std::array<float, 4>, 4>;

		Mat4 Mul(const Mat4& a, const Mat4& b)
		{
			Mat4 r{};
			for (size_t i = 0; i < 4; i++)
				for (size_t j = 0; j < 4; j++)
					for (size_t k = 0; k < 4; k++)
						r[i][j] += a[i][k] * b[k][j];
			return r;
		}

		// CERT matrices are row vector (CameraData::ViewProj, read column major by HLSL): store the transpose
		float4x4 ToRowVector(const Mat4& a)
		{
			float4x4 r;
			for (size_t i = 0; i < 4; i++)
				for (size_t j = 0; j < 4; j++)
					r.m[i][j] = a[j][i];
			return r;
		}

		// Gribb-Hartmann planes of a row vector view projection, D3D clip depth [0, w], normals pointing inwards
		void ExtractPlanes(const float4x4& m, float4 (&planes)[6])
		{
			const auto column = [&](size_t c) { return float4(m.m[0][c], m.m[1][c], m.m[2][c], m.m[3][c]); };

			const float4 c0 = column(0);
			const float4 c1 = column(1);
			const float4 c2 = column(2);
			const float4 c3 = column(3);

			planes[0] = c3 + c0;  // left
			planes[1] = c3 - c0;  // right
			planes[2] = c3 + c1;  // bottom
			planes[3] = c3 - c1;  // top
			planes[4] = c2;       // near
			planes[5] = c3 - c2;  // far

			for (auto& plane : planes) {
				const float length = std::sqrt(plane.x * plane.x + plane.y * plane.y + plane.z * plane.z);
				if (length > 0.0f)
					plane /= length;
			}
		}

		RasterView MakeView(const float4x4& viewProj, uint32_t flags, const float4& viewportRect, uint32_t slice)
		{
			RasterView view{};
			view.ViewProj = viewProj;
			view.PrevViewProj = viewProj;
			ExtractPlanes(viewProj, view.FrustumPlanes);
			view.ViewportRect = viewportRect;
			view.Flags = flags;
			view.Slice = slice;
			return view;
		}

#if defined(FALLOUT4)
		// worldToShadow (BSShadowLight::ShadowMapData) is what the lighting shaders look the shadow maps up with, so the
		// raster uses the same transform:
		//   clip = ShadowToClip * worldToShadow * translate(cameraPosition) * cameraRelativePosition
		// worldToShadow is absolute world space and row vector (the engine stores the translation in row 3), and spans
		// the whole shadow target (RenderShadowMap widens the frustum from the map's viewport). The engine's matrix build
		// puts orthographic maps (the sun's cascades) in UV space; perspective ones (spot lights) stay in clip space, with
		// y pointing down: their shaders do uv = xy / w * 0.5 + 0.5.
		float4x4 ShadowViewProj(const float (&worldToShadow)[4][4], bool orthographic, const float3& cameraPosition)
		{
			Mat4 shadow{};
			for (size_t i = 0; i < 4; i++)
				for (size_t j = 0; j < 4; j++)
					shadow[i][j] = worldToShadow[j][i];

			const Mat4 cameraTranslation{ {
				{ 1.0f, 0.0f, 0.0f, cameraPosition.x },
				{ 0.0f, 1.0f, 0.0f, cameraPosition.y },
				{ 0.0f, 0.0f, 1.0f, cameraPosition.z },
				{ 0.0f, 0.0f, 0.0f, 1.0f },
			} };

			// clip.xy = (2u - w, w - 2v)
			const Mat4 uvToClip{ {
				{ 2.0f, 0.0f, 0.0f, -1.0f },
				{ 0.0f, -2.0f, 0.0f, 1.0f },
				{ 0.0f, 0.0f, 1.0f, 0.0f },
				{ 0.0f, 0.0f, 0.0f, 1.0f },
			} };

			const Mat4 flipY{ {
				{ 1.0f, 0.0f, 0.0f, 0.0f },
				{ 0.0f, -1.0f, 0.0f, 0.0f },
				{ 0.0f, 0.0f, 1.0f, 0.0f },
				{ 0.0f, 0.0f, 0.0f, 1.0f },
			} };

			return ToRowVector(Mul(orthographic ? uvToClip : flipY, Mul(shadow, cameraTranslation)));
		}

		// This frame's worldToShadow of a shadow map. ShadowMapData::worldToShadow is only written by
		// BSShadowLight::RenderShadowMap, during DeferredLights: at Execute (deferred prepass) it still holds last
		// frame's fit: the cascades follow the camera, and spot light maps are resized by the distance to it. The shadow
		// cameras and viewports are this frame's by then (Hooks::UpdateShadowCamerasEarly), so this repeats
		// RenderShadowMap's tail: widen the frustum from the map's viewport to the whole target, then the engine's matrix
		// build (pure math, writes only the matrix).
		void CurrentWorldToShadow(RE::BSShadowLight* light, const RE::BSShadowLight::ShadowMapData& data, uint2 targetSize, float (&out)[4][4])
		{
			std::memcpy(out, data.worldToShadow, sizeof(out));

			if (!data.camera || !targetSize.x || !targetSize.y)
				return;

			// BSShadowLight vfunc +0x38, as RenderShadowMap: when set, no viewport widening and no UV bias
			using OwnMatrixSpace_t = bool (*)(RE::BSShadowLight*);
			const bool ownMatrixSpace = (*reinterpret_cast<OwnMatrixSpace_t**>(light))[7](light);

			RE::NiFrustum frustum = data.camera->viewFrustum;
			if (!ownMatrixSpace) {
				// viewport: left, right, then the vertical bounds as RenderShadowMap reads them (high, low)
				const float width = static_cast<float>(targetSize.x);
				const float height = static_cast<float>(targetSize.y);
				const int32_t vpHeight = data.viewport[2] - data.viewport[3];
				const int32_t vpWidth = data.viewport[1] - data.viewport[0];
				if (vpHeight <= 0 || vpWidth <= 0)
					return;

				const float span = (height / static_cast<float>(vpHeight)) * (frustum.top - frustum.bottom);
				frustum.bottom -= (static_cast<float>(data.viewport[3]) * span) / height;
				frustum.top = frustum.bottom + span;
				frustum.right = (width / static_cast<float>(vpWidth)) * (frustum.right - frustum.left) + frustum.left;
			}

			using BuildWorldToShadow_t = void (*)(RE::BSShadowLight*, float (*)[4][4], RE::NiCamera*, RE::NiFrustum*, bool);
			static REL::Relocation<BuildWorldToShadow_t> buildWorldToShadow{ REL::VariantID{ 1204055, 2318435 } };
			alignas(16) float matrix[4][4];
			buildWorldToShadow(light, &matrix, data.camera, &frustum, ownMatrixSpace);
			std::memcpy(out, matrix, sizeof(out));
		}

		// A sun cascade only holds the shadows of what the main camera sees within the cascade's camera depth slab:
		// ShadowMapData::clipPlanes near and far, which UpdateCamerasI places at the previous split minus the blend band
		// and the cascade's split plus the blend band, along the camera's forward axis (absolute world space, inside
		// where dot(normal, p) >= constant). The receivers are the main camera's side planes and that slab; the cull
		// sweeps each caster along the light (the cascade's shadow depth axis) against them.
		void SetSunReceivers(RasterView& view, const RE::BSShadowLight::ShadowMapData& data, const RasterView& mainView, const float3& cameraPosition)
		{
			// Left, right, bottom, top of the main camera, camera relative already
			for (uint32_t i = 0; i < 4; i++)
				view.ReceiverPlanes[i] = mainView.FrustumPlanes[i];

			for (uint32_t i = 0; i < 2; i++) {
				const auto& plane = data.clipPlanes.cullingPlanes[i];
				const float length = std::sqrt(plane.normal.x * plane.normal.x + plane.normal.y * plane.normal.y + plane.normal.z * plane.normal.z);
				if (length < 1e-4f)
					return;

				const float3 normal(plane.normal.x / length, plane.normal.y / length, plane.normal.z / length);
				const float w = (normal.x * cameraPosition.x + normal.y * cameraPosition.y + normal.z * cameraPosition.z) - plane.constant / length;
				view.ReceiverPlanes[4 + i] = float4(normal.x, normal.y, normal.z, w);
			}

			// Shadow depth row of the view projection: larger depth is farther along the light
			const float3 depthAxis(view.ViewProj.m[0][2], view.ViewProj.m[1][2], view.ViewProj.m[2][2]);
			const float length = std::sqrt(depthAxis.x * depthAxis.x + depthAxis.y * depthAxis.y + depthAxis.z * depthAxis.z);
			if (length < 1e-8f)
				return;

			view.LightDirection = float4(depthAxis.x / length, depthAxis.y / length, depthAxis.z / length, 0.0f);
			view.Flags |= RasterViewFlags::ReceiverCull;
		}

		void AddShadowLight(RE::BSShadowLight* light, uint32_t flags, const float3& cameraPosition, const ShadowTargets& targets, ViewSet& out)
		{
			if (!light || !light->shadowMapData)
				return;

			for (uint32_t i = 0; i < light->shadowMapCount; i++) {
				if (out.views.size() >= kMaxViews)
					return;

				const auto& data = light->shadowMapData[i];

				const bool direct = (flags & RasterViewFlags::SunShadow) && targets.sunSlices > 0;

				uint32_t sliceIndex;
				if (direct) {
					if (data.arraySlice >= targets.sunSlices)
						continue;
					sliceIndex = data.arraySlice;
					out.sunSliceMask |= 1u << sliceIndex;
				} else {
					if (out.numSlices >= targets.slices)
						return;
					sliceIndex = out.numSlices++;
				}

				// RenderShadowMap widens the map's frustum from its viewport to the whole target before building
				// worldToShadow, so the matrix already places the map inside the target: draw and merge the full slice.
				// (ShadowMapData::viewport holds the vertical bounds swapped, top > bottom.)
				const float4 viewportRect(0.0f, 0.0f, static_cast<float>(targets.size.x), static_cast<float>(targets.size.y));

				float worldToShadow[4][4];
				CurrentWorldToShadow(light, data, targets.size, worldToShadow);

				const bool orthographic = data.camera ? data.camera->viewFrustum.ortho : (flags & RasterViewFlags::SunShadow) != 0;
				auto view = MakeView(ShadowViewProj(worldToShadow, orthographic, cameraPosition), RasterViewFlags::Shadow | flags, viewportRect, sliceIndex);
				if (flags & RasterViewFlags::SunShadow)
					SetSunReceivers(view, data, out.views[0], cameraPosition);
				out.views.push_back(view);

				out.shadowAccumulators.push_back(data.accumulator);

				if (direct)
					continue;

				auto& shadowView = out.outputs.shadowViews[out.outputs.shadowViewCount++];
				shadowView.light = light;
				// BSShadowFrustumLight::Render sets the map's own copy, not yet on a light's first frame
				shadowView.depthStencilTarget = static_cast<uint32_t>(RE::BSGraphics::RenderTargetManager::QShadowMapArrayDepthStencil());
				shadowView.arraySlice = data.arraySlice;
				shadowView.slice = sliceIndex;
				shadowView.viewport[0] = 0;
				shadowView.viewport[1] = static_cast<int32_t>(targets.size.x);
				shadowView.viewport[2] = 0;
				shadowView.viewport[3] = static_cast<int32_t>(targets.size.y);
			}
		}
#endif
	}

	void GatherViews(const CameraData& camera, const RasterSettings& settings, uint2 renderSize, const ShadowTargets& shadowTargets, ViewSet& out)
	{
		out.views.clear();
		out.numSlices = 0;
		out.sunSliceMask = 0;
		out.shadowAccumulators.clear();
		out.outputs = {};

		// Main camera: unjittered here, the vertex shader adds the jitter (RasterViewFlags::Main)
		{
			uint32_t flags = RasterViewFlags::Main;
			if (settings.OcclusionCulling)
				flags |= RasterViewFlags::OcclusionCull;

			auto mainView = MakeView(camera.ViewProj, flags, float4(0.0f, 0.0f, static_cast<float>(renderSize.x), static_cast<float>(renderSize.y)), 0);
			mainView.PrevViewProj = camera.PrevViewProj;
			out.views.push_back(mainView);
		}

#if defined(FALLOUT4)
		auto* shadowSceneNode = Util::Adapter::GetShadowSceneNode(0);
		if (!shadowSceneNode)
			return;

		AddShadowLight(shadowSceneNode->directionalShadowLight, RasterViewFlags::SunShadow, camera.Position, shadowTargets, out);

		for (auto& light : shadowSceneNode->shadowLights) {
			// Parabolic (omni) maps need a paraboloid projection in the vertex shader: not rendered (the game draws none either)
			auto* frustumLight = RE::fallout_cast<RE::BSShadowFrustumLight*>(light.get());

			// The game renders no map for the lights its fit found out of view
			if (frustumLight && frustumLight->cullResult != 255)
				AddShadowLight(frustumLight, 0, camera.Position, shadowTargets, out);
		}
#else
		// TODO: Skyrim shadow maps (BSShadowDirectionalLight cascades live in a texture array there)
		(void)shadowTargets;
#endif
	}
}
