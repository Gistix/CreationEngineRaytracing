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
		// worldToShadow (BSShadowLight::ShadowMapData) maps world positions to shadow map UV and depth, which is what
		// the lighting shaders compare against, so the raster uses the same transform:
		//   clip = UVToClip * worldToShadow * translate(cameraPosition) * cameraRelativePosition
		// TODO: verify against a capture that worldToShadow is in absolute world space (not PosAdjust relative),
		// column vector, and that its UV spans the cascade viewport (not the whole atlas).
		float4x4 ShadowViewProj(const float (&worldToShadow)[4][4], const float3& cameraPosition)
		{
			Mat4 shadow{};
			for (size_t i = 0; i < 4; i++)
				for (size_t j = 0; j < 4; j++)
					shadow[i][j] = worldToShadow[i][j];

			const Mat4 cameraTranslation{ {
				{ 1.0f, 0.0f, 0.0f, cameraPosition.x },
				{ 0.0f, 1.0f, 0.0f, cameraPosition.y },
				{ 0.0f, 0.0f, 1.0f, cameraPosition.z },
				{ 0.0f, 0.0f, 0.0f, 1.0f },
			} };

			// Homogeneous: clip.xy = (2u - w, w - 2v), works for the orthographic cascades and the spot projections
			const Mat4 uvToClip{ {
				{ 2.0f, 0.0f, 0.0f, -1.0f },
				{ 0.0f, -2.0f, 0.0f, 1.0f },
				{ 0.0f, 0.0f, 1.0f, 0.0f },
				{ 0.0f, 0.0f, 0.0f, 1.0f },
			} };

			return ToRowVector(Mul(uvToClip, Mul(shadow, cameraTranslation)));
		}

		void AddShadowLight(RE::BSShadowLight* light, uint32_t flags, const float3& cameraPosition, uint32_t maxSlices, ViewSet& out)
		{
			if (!light || !light->shadowMapData)
				return;

			for (uint32_t i = 0; i < light->shadowMapCount; i++) {
				if (out.outputs.shadowViewCount >= kMaxRasterShadowViews)
					return;

				const auto& data = light->shadowMapData[i];

				auto slice = eastl::find_if(out.slices.begin(), out.slices.end(), [&](const ShadowSlice& s) {
					return s.depthStencilTarget == data.depthStencilTarget && s.arraySlice == data.arraySlice;
				});

				if (slice == out.slices.end()) {
					if (out.slices.size() >= maxSlices)
						continue;
					out.slices.push_back({ data.depthStencilTarget, data.arraySlice });
					slice = out.slices.end() - 1;
				}

				const uint32_t sliceIndex = static_cast<uint32_t>(slice - out.slices.begin());

				const float4 viewportRect(
					static_cast<float>(data.viewport[0]),
					static_cast<float>(data.viewport[2]),
					static_cast<float>(data.viewport[1] - data.viewport[0]),
					static_cast<float>(data.viewport[3] - data.viewport[2]));

				out.views.push_back(MakeView(ShadowViewProj(data.worldToShadow, cameraPosition), RasterViewFlags::Shadow | flags, viewportRect, sliceIndex));

				out.shadowAccumulators.push_back(data.accumulator);

				auto& shadowView = out.outputs.shadowViews[out.outputs.shadowViewCount++];
				shadowView.light = light;
				shadowView.depthStencilTarget = data.depthStencilTarget;
				shadowView.arraySlice = data.arraySlice;
				shadowView.slice = sliceIndex;
				std::memcpy(shadowView.viewport, data.viewport, sizeof(shadowView.viewport));
			}
		}
#endif
	}

	void GatherViews(const CameraData& camera, const RasterSettings& settings, uint2 renderSize, uint32_t maxSlices, ViewSet& out)
	{
		out.views.clear();
		out.slices.clear();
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

		if (settings.SunShadows)
			AddShadowLight(shadowSceneNode->directionalShadowLight, RasterViewFlags::SunShadow, camera.Position, maxSlices, out);

		if (settings.LocalShadows) {
			for (auto& light : shadowSceneNode->shadowLights) {
				// Parabolic (omni) maps need a paraboloid projection in the vertex shader: they stay with the game
				if (auto* frustumLight = RE::fallout_cast<RE::BSShadowFrustumLight*>(light.get()))
					AddShadowLight(frustumLight, 0, camera.Position, maxSlices, out);
			}
		}
#else
		// TODO: Skyrim shadow maps (BSShadowDirectionalLight cascades live in a texture array there)
		(void)maxSlices;
#endif
	}
}
