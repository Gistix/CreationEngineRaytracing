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

		void Normalize(float4& plane)
		{
			const float length = std::sqrt(plane.x * plane.x + plane.y * plane.y + plane.z * plane.z);
			if (length > 0.0f)
				plane /= length;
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

			for (auto& plane : planes)
				Normalize(plane);
		}

		// Moves the side planes to the edges of a part of the target
		void CropSidePlanes(RasterView& view, const nvrhi::Rect& rect, uint2 size)
		{
			const auto column = [&](size_t c) { const auto& m = view.ViewProj; return float4(m.m[0][c], m.m[1][c], m.m[2][c], m.m[3][c]); };
			const float4 x = column(0);
			const float4 y = column(1);
			const float4 w = column(3);

			const float width = static_cast<float>(size.x);
			const float height = static_cast<float>(size.y);

			view.FrustumPlanes[0] = x - w * (2.0f * rect.minX / width - 1.0f);
			view.FrustumPlanes[1] = w * (2.0f * rect.maxX / width - 1.0f) - x;
			view.FrustumPlanes[2] = y - w * (1.0f - 2.0f * rect.maxY / height);
			view.FrustumPlanes[3] = w * (1.0f - 2.0f * rect.minY / height) - y;

			for (uint32_t i = 0; i < 4; i++)
				Normalize(view.FrustumPlanes[i]);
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
		// The part of the target a shadow map takes, empty when it has none. ShadowMapData::viewport is left, right, then
		// the vertical bounds from the bottom of the target (high, low).
		nvrhi::Rect MapRect(const RE::BSShadowLight::ShadowMapData& data, uint2 size)
		{
			const int32_t width = static_cast<int32_t>(size.x);
			const int32_t height = static_cast<int32_t>(size.y);

			return nvrhi::Rect(
				std::clamp(data.viewport[0], 0, width), std::clamp(data.viewport[1], 0, width),
				std::clamp(height - data.viewport[2], 0, height), std::clamp(height - data.viewport[3], 0, height));
		}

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

		// Omni lights keep a plain light space matrix, the lighting does the paraboloid projection itself
		float4x4 LightSpace(const float (&worldToShadow)[4][4], const float3& cameraPosition)
		{
			Mat4 shadow{};
			for (size_t i = 0; i < 4; i++)
				for (size_t j = 0; j < 4; j++)
					shadow[i][j] = worldToShadow[j][i];

			for (size_t i = 0; i < 4; i++)
				shadow[i][3] += shadow[i][0] * cameraPosition.x + shadow[i][1] * cameraPosition.y + shadow[i][2] * cameraPosition.z;

			return ToRowVector(shadow);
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

		void AddShadowLight(RE::BSShadowLight* light, uint32_t flags, const float3& cameraPosition, const ShadowTargets& targets, bool direct, ViewSet& out)
		{
			if (!light || !light->shadowMapData)
				return;

			for (uint32_t i = 0; i < light->shadowMapCount; i++) {
				if (out.views.size() >= kMaxViews)
					return;

				const auto& data = light->shadowMapData[i];

				uint32_t sliceIndex;
				if (direct) {
					if (data.arraySlice >= targets.sunSlices)
						continue;
					sliceIndex = data.arraySlice;
					if (flags & RasterViewFlags::SunShadow)
						out.sunSliceMask |= 1u << sliceIndex;
				} else if (flags & RasterViewFlags::SunShadow) {
					// Leaves a slice to the other lights
					if (out.numSlices + 1 >= targets.slices)
						return;
					sliceIndex = out.numSlices++;
				} else
					sliceIndex = 0;  // PackLocalMaps

				// RenderShadowMap widens the map's frustum from its viewport to the whole target before building
				// worldToShadow, so the matrix already places the map inside the target: the viewport is the full slice.
				const float4 viewportRect(0.0f, 0.0f, static_cast<float>(targets.size.x), static_cast<float>(targets.size.y));

				float worldToShadow[4][4];
				CurrentWorldToShadow(light, data, targets.size, worldToShadow);

				const bool orthographic = data.camera ? data.camera->viewFrustum.ortho : (flags & RasterViewFlags::SunShadow) != 0;
				auto view = MakeView(ShadowViewProj(worldToShadow, orthographic, cameraPosition), RasterViewFlags::Shadow | flags, viewportRect, sliceIndex);

				nvrhi::Rect rect(static_cast<int>(targets.size.x), static_cast<int>(targets.size.y));
				if (flags & RasterViewFlags::SunShadow)
					SetSunReceivers(view, data, out.views[0], cameraPosition);
				else if (const auto mapRect = MapRect(data, targets.size); mapRect.width() > 0 && mapRect.height() > 0) {
					// The rest of the slice belongs to no light
					rect = mapRect;
					CropSidePlanes(view, rect, targets.size);
					out.scissors[out.views.size()] = rect;
				}
				out.direct[out.views.size()] = direct;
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
				shadowView.viewport[0] = rect.minX;
				shadowView.viewport[1] = rect.maxX;
				shadowView.viewport[2] = rect.minY;
				shadowView.viewport[3] = rect.maxY;
				std::copy(std::begin(shadowView.viewport), std::end(shadowView.viewport), shadowView.source);

				if (!(flags & RasterViewFlags::SunShadow))
					out.packedViews.push_back({ static_cast<uint32_t>(out.views.size() - 1), out.outputs.shadowViewCount - 1 });
			}
		}

		// Both halves or nothing. The front half is in slice 0 of the game's target and the back half in slice 1, each a
		// square at the bottom left.
		void AddOmniLight(RE::BSShadowParabolicLight* light, const float3& cameraPosition, const ShadowTargets& targets, bool direct, ViewSet& out)
		{
			const uint32_t halves = light->shadowMapCount;
			if (!light->shadowMapData || !light->light || halves < 1 || halves > 2)
				return;
			if (out.views.size() + halves > kMaxViews)
				return;

			const float radius = light->light->GetRadius();
			if (!(radius > 0.0f))
				return;

			for (uint32_t i = 0; i < halves; i++) {
				const auto& data = light->shadowMapData[i];
				const auto rect = MapRect(data, targets.size);
				if (!data.camera || rect.width() <= 0 || rect.height() <= 0)
					return;
			}

			// The lighting reads both halves with the first one's matrix
			float worldToShadow[4][4];
			CurrentWorldToShadow(light, light->shadowMapData[0], targets.size, worldToShadow);
			const float4x4 lightSpace = LightSpace(worldToShadow, cameraPosition);

			const auto axis = [&](size_t c) { return float4(lightSpace.m[0][c], lightSpace.m[1][c], lightSpace.m[2][c], lightSpace.m[3][c]); };
			const float4 axes[3] = { axis(0), axis(1), axis(2) };
			float lengths[3];
			for (size_t a = 0; a < 3; a++) {
				lengths[a] = std::sqrt(axes[a].x * axes[a].x + axes[a].y * axes[a].y + axes[a].z * axes[a].z);
				if (!(lengths[a] > 1e-6f))
					return;
			}

			const float determinant =
				axes[0].x * (axes[1].y * axes[2].z - axes[1].z * axes[2].y) -
				axes[0].y * (axes[1].x * axes[2].z - axes[1].z * axes[2].x) +
				axes[0].z * (axes[1].x * axes[2].y - axes[1].y * axes[2].x);

			for (uint32_t i = 0; i < halves; i++) {
				const auto rect = MapRect(light->shadowMapData[i], targets.size);

				RasterView view{};
				view.ViewProj = lightSpace;
				view.PrevViewProj = lightSpace;
				view.ViewportRect = float4(static_cast<float>(rect.minX), static_cast<float>(rect.minY), static_cast<float>(rect.width()), static_cast<float>(rect.height()));
				view.Flags = RasterViewFlags::Shadow | RasterViewFlags::Paraboloid | (i ? RasterViewFlags::ParaboloidBack : 0u);
				view.Slice = direct ? i : 0;  // PackLocalMaps
				view.LightRadius = radius;

				// The half of the light's bounding box in front of the plane between the halves
				for (uint32_t p = 0; p < 6; p++) {
					const auto& a = axes[p / 2];
					const float side = (p & 1) ? -1.0f : 1.0f;
					const bool splits = p / 2 == 2 && (i == 0) == (side > 0.0f);

					auto& plane = view.FrustumPlanes[p];
					plane = float4(a.x * side, a.y * side, a.z * side, a.w * side + (splits ? 0.0f : radius));
					plane /= lengths[p / 2];
				}

				out.mirrored[out.views.size()] = determinant < 0.0f;
				out.direct[out.views.size()] = direct;
				out.views.push_back(view);

				if (direct)
					continue;

				auto& shadowView = out.outputs.shadowViews[out.outputs.shadowViewCount++];
				shadowView.light = light;
				shadowView.depthStencilTarget = static_cast<uint32_t>(RE::BSGraphics::RenderTargetManager::QShadowMapArrayDepthStencil());
				shadowView.arraySlice = i;
				shadowView.slice = view.Slice;
				shadowView.viewport[0] = rect.minX;
				shadowView.viewport[1] = rect.maxX;
				shadowView.viewport[2] = rect.minY;
				shadowView.viewport[3] = rect.maxY;
				out.packedViews.push_back({ static_cast<uint32_t>(out.views.size() - 1), out.outputs.shadowViewCount - 1 });
			}
		}

		// Places the spot and omni light maps into the slices the sun left, on shelves from tall to flat. Halves the
		// largest map until everything fits: every light gets its shadows.
		void PackLocalMaps(const ShadowTargets& targets, ViewSet& out)
		{
			if (out.packedViews.empty() || out.numSlices >= targets.slices)
				return;

			struct Map
			{
				ViewSet::PackedView packed;
				uint2 size;
				float scale = 1.0f;
				uint2 offset{};
				uint32_t slice = 0;
			};
			struct Shelf
			{
				uint32_t slice, y, height, x;
			};

			eastl::fixed_vector<Map, kMaxRasterShadowViews, false> maps;
			for (const auto& packed : out.packedViews) {
				const auto& [left, right, top, bottom] = out.outputs.shadowViews[packed.output].viewport;
				maps.push_back({ packed, uint2(right - left, bottom - top) });
			}

			const auto scaled = [](const Map& map) {
				return uint2(static_cast<uint32_t>(std::ceil(map.size.x * map.scale)), static_cast<uint32_t>(std::ceil(map.size.y * map.scale)));
			};

			const auto place = [&] {
				eastl::fixed_vector<Shelf, kMaxRasterShadowViews, false> shelves;
				uint32_t slice = out.numSlices;
				uint32_t y = 0;

				for (auto& map : maps) {
					const auto size = scaled(map);
					auto shelf = eastl::find_if(shelves.begin(), shelves.end(), [&](const Shelf& s) { return s.height >= size.y && s.x + size.x <= targets.size.x; });
					if (shelf == shelves.end()) {
						if (y + size.y > targets.size.y) {
							slice++;
							y = 0;
						}
						if (slice >= targets.slices)
							return false;
						shelves.push_back({ slice, y, size.y, 0 });
						shelf = shelves.end() - 1;
						y += size.y;
					}
					map.offset = uint2(shelf->x, shelf->y);
					map.slice = shelf->slice;
					shelf->x += size.x;
				}
				return true;
			};

			const auto taller = [&](const Map& a, const Map& b) { return scaled(a).y > scaled(b).y; };
			eastl::sort(maps.begin(), maps.end(), taller);
			while (!place()) {
				maps.front().scale *= 0.5f;
				eastl::sort(maps.begin(), maps.end(), taller);
			}

			for (const auto& map : maps) {
				const auto size = scaled(map);
				const auto offset = float2(static_cast<float>(map.offset.x), static_cast<float>(map.offset.y));

				auto& shadowView = out.outputs.shadowViews[map.packed.output];
				shadowView.slice = map.slice;
				shadowView.scale = map.scale;
				shadowView.source[0] = static_cast<int32_t>(map.offset.x);
				shadowView.source[1] = static_cast<int32_t>(map.offset.x + size.x);
				shadowView.source[2] = static_cast<int32_t>(map.offset.y);
				shadowView.source[3] = static_cast<int32_t>(map.offset.y + size.y);

				auto& view = out.views[map.packed.view];
				view.Slice = map.slice;

				// A spot light's projection spans the engine's whole target, an omni light's only its map
				if (view.Flags & RasterViewFlags::Paraboloid)
					view.ViewportRect = float4(offset.x, offset.y, map.size.x * map.scale, map.size.y * map.scale);
				else
					view.ViewportRect = float4(
						offset.x - shadowView.viewport[0] * map.scale, offset.y - shadowView.viewport[2] * map.scale,
						targets.size.x * map.scale, targets.size.y * map.scale);

				out.scissors[map.packed.view] = nvrhi::Rect(shadowView.source[0], shadowView.source[1], shadowView.source[2], shadowView.source[3]);
			}
		}

		// Slices of the engine's array to copy a light into, 0 when the caller's copy is the better one: that one takes
		// only the light's part of the target, but is several times slower per pixel
		uint32_t DirectSlices(const RE::BSShadowLight* light, bool omni, const ShadowTargets& targets)
		{
			if (!light->shadowMapData || !light->shadowMapCount)
				return 0;

			uint32_t mask = 0;
			int64_t pixels = 0;
			for (uint32_t i = 0; i < light->shadowMapCount; i++) {
				const auto& data = light->shadowMapData[i];
				const uint32_t slice = omni ? i : data.arraySlice;
				if (slice >= targets.sunSlices || (mask & (1u << slice)))
					return 0;
				mask |= 1u << slice;

				const auto rect = MapRect(data, targets.size);
				pixels += static_cast<int64_t>(rect.width()) * rect.height();
			}

			const int64_t slicePixels = static_cast<int64_t>(targets.size.x) * targets.size.y;
			return pixels * 3 > slicePixels * light->shadowMapCount ? mask : 0;
		}
#endif
	}

	void GatherViews(const CameraData& camera, const RasterSettings& settings, uint2 renderSize, const ShadowTargets& shadowTargets, ViewSet& out)
	{
		out.views.clear();
		out.numSlices = 0;
		out.sunSliceMask = 0;
		out.directLight = nullptr;
		out.directLightSliceMask = 0;
		out.shadowAccumulators.clear();
		out.mirrored.fill(false);
		out.direct.fill(false);
		out.scissors.fill(std::nullopt);
		out.packedViews.clear();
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

		// The lights share the slices of the engine's array: the sun has them first, without it the first light the game
		// renders does. The others are drawn over it one at a time, by the caller.
		bool engineArrayFree = shadowTargets.sunSlices > 0;

		if (Util::Adapter::HasSunShadows()) {
			AddShadowLight(shadowSceneNode->directionalShadowLight, RasterViewFlags::SunShadow, camera.Position, shadowTargets, engineArrayFree, out);
			engineArrayFree = false;
		}

		if (!shadowTargets.slices)
			return;

		for (auto& light : shadowSceneNode->shadowLights) {
			// The game renders no map for the lights its fit found out of view
			if (!light || light->cullResult == 255)
				continue;

			auto* frustumLight = RE::fallout_cast<RE::BSShadowFrustumLight*>(light.get());
			auto* omniLight = frustumLight ? nullptr : RE::fallout_cast<RE::BSShadowParabolicLight*>(light.get());

			const uint32_t directSlices = std::exchange(engineArrayFree, false) && (frustumLight || omniLight) ? DirectSlices(static_cast<RE::BSShadowLight*>(light.get()), omniLight != nullptr, shadowTargets) : 0;
			const bool direct = directSlices != 0;

			const auto views = out.views.size();
			if (frustumLight)
				AddShadowLight(frustumLight, 0, camera.Position, shadowTargets, direct, out);
			else if (omniLight)
				AddOmniLight(omniLight, camera.Position, shadowTargets, direct, out);

			if (direct && out.views.size() > views) {
				out.directLight = light.get();
				out.directLightSliceMask = directSlices;
			}
		}

		PackLocalMaps(shadowTargets, out);
#else
		// TODO: Skyrim shadow maps (BSShadowDirectionalLight cascades live in a texture array there)
		(void)shadowTargets;
#endif
	}
}
