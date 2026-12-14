#include "PhaseBUpdateBench.h"
#include "Core/ThreadPool.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <memory>
#include <numeric>
#include <random>
#include <string>
#include <vector>

#include <intrin.h>
#include <xmmintrin.h>

// Phase B of SceneGraph::Update for the ~18k static (Default) meshes of an FO4 exterior, replayed on synthetic
// data with the same pointer chain BaseMesh::Update follows each frame:
//
//   mesh -> tri shape (world, bound, property pointers) -> alpha property
//                                                       -> shader property -> emit color
//                                                                          -> material -> 5 textures -> renderer
//                                                                                                     texture
//
// plus the CPU mirrors it compares against (properties and transform slots, written only on change) and the
// once-per-frame material update guarded by a CAS. Every object sits at a shuffled address, so each step is
// a likely cache miss that depends on the previous one.
//
// In game (Extended timings, 23 workers): ~37 ms of CPU for 18.3k meshes, split Material 14.9, Properties
// 10.3, Transform 5.4. Compare strategies against each other here, not against those numbers.

namespace Bench
{
	namespace
	{
		using Clock = std::chrono::high_resolution_clock;

		// ---------------------------------------------------------------------------------------------
		// Game-side stand-ins. Field offsets are spread over cache lines like the real objects.
		// ---------------------------------------------------------------------------------------------

		struct GRendererTexture
		{
			void* resource;
			char pad[56];
		};

		struct GTexture
		{
			char header[32];
			GRendererTexture* rendererTexture;
			char pad[24];
		};

		struct GMaterial
		{
			uint32_t type;
			uint32_t feature;
			uint32_t hashKey;
			float texCoordOffset[2];
			float texCoordScale[2];
			char pad0[36];
			// second line: lighting parameters
			float params[16];
			// third line: textures
			GTexture* textures[5];
			char pad1[24];
		};

		struct GShaderProperty
		{
			char header[48];
			uint64_t flags;
			float alpha;
			uint32_t materialType;
			// second line
			GMaterial* material;
			float* emitColor;
			float emitColorScale;
			char pad[44];
		};

		struct GAlphaProperty
		{
			char header[48];
			uint16_t flags;
			uint8_t alphaTestRef;
			char pad[13];
		};

		// ~BSTriShape: world transform and bound on their own lines, the property pointers further down
		struct GTriShape
		{
			char header[64];
			float world[13];  // rotate 3x3, translate, scale
			float bound[4];
			char pad0[60];
			char other[128];
			GAlphaProperty* alphaProperty;
			GShaderProperty* shaderProperty;
			char pad1[48];
		};

		// ---------------------------------------------------------------------------------------------
		// Our side
		// ---------------------------------------------------------------------------------------------

		struct PropertiesData
		{
			uint32_t shaderFlags;
			uint32_t alphaFlags;
			float alphaThreshold;
			float alpha;
			float emissive[4];
			char rest[32];
		};

		struct TransformData
		{
			float transform[12];
			float prevTransform[12];
		};

		struct MaterialData
		{
			uint32_t feature;
			float texCoordOffset[2];
			float texCoordScale[2];
			float params[16];
			uint32_t textures[5];
		};

		struct Material
		{
			std::atomic<uint64_t> lastUpdate{ 0 };
			GMaterial* source = nullptr;
			uint32_t hashKey = 0;
			uint32_t type = 0;
			uint32_t feature = 0;
			GTexture* sourceTextures[5] = {};
			void* sourceResources[5] = {};
			MaterialData data{};
			uint32_t mirrorIndex = 0;
		};

		struct Mesh
		{
			GTriShape* triShape = nullptr;
			Material* material = nullptr;
			GMaterial* sourceMaterial = nullptr;
			uint32_t meshIndex = 0;
			uint32_t flags = 0;
			uint32_t dirty = 0;
			PropertiesData properties{};
			float bound[4] = {};
			float transform[12] = {};
			float prevTransform[12] = {};
			char pad[64];
		};

		// Shuffled placement inside one arena
		template <class T>
		class Arena
		{
		public:
			Arena(size_t a_count, std::mt19937_64& a_rng) :
				m_Storage(new T[a_count]()), m_Order(a_count)
			{
				std::iota(m_Order.begin(), m_Order.end(), size_t{ 0 });
				std::shuffle(m_Order.begin(), m_Order.end(), a_rng);
			}
			T* Next() { return &m_Storage[m_Order[m_Used++]]; }

		private:
			std::unique_ptr<T[]> m_Storage;
			std::vector<size_t> m_Order;
			size_t m_Used = 0;
		};

		struct Data
		{
			static constexpr size_t kMeshes = 18'300;
			static constexpr size_t kMaterials = 3'000;
			static constexpr size_t kTextures = 6'000;

			std::mt19937_64 rng{ 7 };

			Arena<GRendererTexture> rendererTextures{ kTextures, rng };
			Arena<GTexture> textures{ kTextures, rng };
			Arena<GMaterial> gameMaterials{ kMaterials, rng };
			Arena<GShaderProperty> shaderProperties{ kMeshes, rng };
			Arena<GAlphaProperty> alphaProperties{ kMeshes, rng };
			Arena<GTriShape> triShapes{ kMeshes, rng };
			std::vector<std::unique_ptr<float[]>> emitColors;
			std::vector<std::unique_ptr<Material>> materials;
			std::vector<std::unique_ptr<Mesh>> meshes;

			// Update list in traversal order: meshes at unrelated addresses
			std::vector<Mesh*> updateList;

			// Mirrors written on change only, as DirtyRangeTracker::Write
			std::vector<PropertiesData> propertiesMirror;
			std::vector<TransformData> transformMirror;
			std::vector<MaterialData> materialMirror;

			Data()
			{
				std::vector<GTexture*> textureList;
				for (size_t i = 0; i < kTextures; ++i) {
					auto* rt = rendererTextures.Next();
					rt->resource = rt;
					auto* t = textures.Next();
					t->rendererTexture = rt;
					textureList.push_back(t);
				}

				std::vector<GMaterial*> gameMaterialList;
				for (size_t i = 0; i < kMaterials; ++i) {
					auto* m = gameMaterials.Next();
					m->type = 1;
					m->feature = static_cast<uint32_t>(rng() % 4);
					m->hashKey = static_cast<uint32_t>(rng());
					for (auto*& t : m->textures)
						t = textureList[rng() % textureList.size()];
					gameMaterialList.push_back(m);

					auto material = std::make_unique<Material>();
					material->source = m;
					material->hashKey = m->hashKey;
					material->type = m->type;
					material->feature = m->feature;
					material->mirrorIndex = static_cast<uint32_t>(i);
					materials.push_back(std::move(material));
				}
				materialMirror.resize(kMaterials);
				propertiesMirror.resize(kMeshes);
				transformMirror.resize(kMeshes);

				// Allocate the meshes in a scrambled order, like objects created over a play session
				std::vector<size_t> allocOrder(kMeshes);
				std::iota(allocOrder.begin(), allocOrder.end(), size_t{ 0 });
				std::shuffle(allocOrder.begin(), allocOrder.end(), rng);
				meshes.resize(kMeshes);

				for (size_t n = 0; n < kMeshes; ++n) {
					const size_t i = allocOrder[n];
					auto* tri = triShapes.Next();
					for (int k = 0; k < 13; ++k)
						tri->world[k] = static_cast<float>(rng() % 1000);
					tri->alphaProperty = (rng() % 4 == 0) ? alphaProperties.Next() : nullptr;
					auto* sp = shaderProperties.Next();
					sp->alpha = 1.0f;
					sp->materialType = 2;
					const size_t materialIdx = rng() % kMaterials;
					sp->material = gameMaterialList[materialIdx];
					if (rng() % 8 == 0) {
						emitColors.push_back(std::make_unique<float[]>(16));
						sp->emitColor = emitColors.back().get();
					}
					tri->shaderProperty = sp;

					auto mesh = std::make_unique<Mesh>();
					mesh->triShape = tri;
					mesh->material = materials[materialIdx].get();
					mesh->sourceMaterial = sp->material;
					mesh->meshIndex = static_cast<uint32_t>(i);
					meshes[i] = std::move(mesh);
				}

				for (auto& m : meshes)
					updateList.push_back(m.get());
				std::shuffle(updateList.begin(), updateList.end(), rng);
			}
		};

		// ---------------------------------------------------------------------------------------------
		// The per-mesh update, following BaseMesh::Update
		// ---------------------------------------------------------------------------------------------

		template <class T>
		void WriteIfChanged(T& a_mirror, const T& a_value)
		{
			if (std::memcmp(&a_mirror, &a_value, sizeof(T)) != 0)
				std::memcpy(&a_mirror, &a_value, sizeof(T));
		}

		void UpdateMaterial(Data& a_data, Material& a_material, GMaterial* a_source, uint64_t a_frame)
		{
			uint64_t last = a_material.lastUpdate.load(std::memory_order_relaxed);
			if (last == a_frame || !a_material.lastUpdate.compare_exchange_strong(last, a_frame, std::memory_order_relaxed))
				return;

			auto& d = a_material.data;
			d.feature = a_source->feature;
			std::memcpy(d.texCoordOffset, a_source->texCoordOffset, sizeof(d.texCoordOffset));
			std::memcpy(d.texCoordScale, a_source->texCoordScale, sizeof(d.texCoordScale));
			std::memcpy(d.params, a_source->params, sizeof(d.params));

			for (int t = 0; t < 5; ++t) {
				GTexture* tex = a_source->textures[t];
				void* resource = tex ? tex->rendererTexture->resource : nullptr;
				if (tex != a_material.sourceTextures[t] || resource != a_material.sourceResources[t]) {
					a_material.sourceTextures[t] = tex;
					a_material.sourceResources[t] = resource;
					d.textures[t] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(tex) >> 6);
				}
			}

			WriteIfChanged(a_data.materialMirror[a_material.mirrorIndex], d);
		}

		void UpdateMesh(Data& a_data, Mesh& a_mesh, uint64_t a_frame)
		{
			GTriShape* tri = a_mesh.triShape;

			// Properties::Update
			PropertiesData props = a_mesh.properties;
			props.alphaFlags = 0;
			if (auto* ap = tri->alphaProperty) {
				props.alphaFlags = ap->flags & 3;
				props.alphaThreshold = ap->alphaTestRef / 255.0f;
			}
			GShaderProperty* sp = tri->shaderProperty;
			GMaterial* gm = sp->material;
			props.shaderFlags = static_cast<uint32_t>(sp->flags);
			props.alpha = sp->alpha;
			if (sp->materialType == 2 && gm) {
				props.shaderFlags |= gm->feature << 24;
				if (sp->emitColor) {
					props.emissive[0] = sp->emitColor[0];
					props.emissive[1] = sp->emitColor[1];
					props.emissive[2] = sp->emitColor[2];
				}
				props.emissive[3] = sp->emitColorScale;
			}
			a_mesh.properties = props;

			// WriteProperties
			WriteIfChanged(a_data.propertiesMirror[a_mesh.meshIndex], props);

			// Transform
			std::memcpy(a_mesh.bound, tri->bound, sizeof(a_mesh.bound));
			float transform[12];
			for (int r = 0; r < 3; ++r) {
				for (int c = 0; c < 3; ++c)
					transform[r * 4 + c] = tri->world[c * 3 + r] * tri->world[12];
				transform[r * 4 + 3] = tri->world[9 + r];
			}
			if (std::memcmp(transform, a_mesh.transform, sizeof(transform)) != 0 ||
				std::memcmp(a_mesh.transform, a_mesh.prevTransform, sizeof(transform)) != 0)
				a_mesh.dirty |= 1;
			std::memcpy(a_mesh.prevTransform, a_mesh.transform, sizeof(transform));
			std::memcpy(a_mesh.transform, transform, sizeof(transform));
			TransformData td;
			std::memcpy(td.transform, a_mesh.transform, sizeof(transform));
			std::memcpy(td.prevTransform, a_mesh.prevTransform, sizeof(transform));
			WriteIfChanged(a_data.transformMirror[a_mesh.meshIndex], td);

			// UpdateMaterial: source check, then the once-per-frame material update
			if (gm != a_mesh.sourceMaterial || gm->hashKey != a_mesh.material->hashKey ||
				gm->type != a_mesh.material->type || gm->feature != a_mesh.material->feature)
				a_mesh.sourceMaterial = gm;
			UpdateMaterial(a_data, *a_mesh.material, gm, a_frame);
		}

		// ---------------------------------------------------------------------------------------------
		// Prefetching: start the dependent loads for meshes further down the list while this one runs.
		// Each stage only reads pointers out of lines an earlier stage already requested.
		// ---------------------------------------------------------------------------------------------

		inline void Prefetch(const void* a_p)
		{
			_mm_prefetch(static_cast<const char*>(a_p), _MM_HINT_T0);
		}

		struct PrefetchDistances
		{
			size_t mesh;      // mesh object
			size_t tri;       // tri shape lines (world/bound and property pointers)
			size_t props;     // shader/alpha property, mesh's material object
			size_t material;  // game material and emit color
		};

		void PrefetchAhead(const std::vector<Mesh*>& a_list, size_t i, const PrefetchDistances& a_d)
		{
			const size_t n = a_list.size();
			if (i + a_d.mesh < n) {
				const auto* m = a_list[i + a_d.mesh];
				Prefetch(m);
				Prefetch(reinterpret_cast<const char*>(m) + 64);
			}
			if (i + a_d.tri < n) {
				const auto* tri = a_list[i + a_d.tri]->triShape;
				Prefetch(&tri->world);
				Prefetch(&tri->shaderProperty);
			}
			if (i + a_d.props < n) {
				const auto* m = a_list[i + a_d.props];
				const auto* tri = m->triShape;
				if (tri->alphaProperty)
					Prefetch(&tri->alphaProperty->flags);
				Prefetch(&tri->shaderProperty->flags);
				Prefetch(&tri->shaderProperty->material);
				Prefetch(m->material);
			}
			if (i + a_d.material < n) {
				const auto* sp = a_list[i + a_d.material]->triShape->shaderProperty;
				if (sp->material) {
					Prefetch(sp->material);
					Prefetch(&sp->material->textures);
				}
				if (sp->emitColor)
					Prefetch(sp->emitColor);
			}
		}

		// ---------------------------------------------------------------------------------------------
		// Measurement
		// ---------------------------------------------------------------------------------------------

		class CacheFlusher
		{
		public:
			CacheFlusher() : m_Buffer(kSize, 1) {}

			void Flush(ThreadPool& a_pool)
			{
				constexpr size_t kChunk = 1 << 20;
				a_pool.ParallelFor(kSize / kChunk, 1, [&](size_t, size_t i) {
					uint8_t* p = m_Buffer.data() + i * kChunk;
					for (size_t j = 0; j < kChunk; j += 64)
						p[j] += 1;
				});
			}

		private:
			static constexpr size_t kSize = size_t{ 192 } << 20;
			std::vector<uint8_t> m_Buffer;
		};

		struct Result
		{
			double meanMs;
			double medianMs;
			double cpuMs;  // summed busy time over all tasks
		};

		template <class Fn>
		Result Measure(ThreadPool& a_pool, CacheFlusher& a_flusher, bool a_cold, uint64_t& a_frame, Fn&& a_run)
		{
			constexpr size_t kFrames = 150;
			std::vector<double> wall;
			std::vector<double> cpu;
			for (size_t f = 0; f < kFrames + 5; ++f) {
				if (a_cold)
					a_flusher.Flush(a_pool);
				++a_frame;
				const auto start = Clock::now();
				const double busy = a_run(a_frame);
				const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
				if (f >= 5) {
					wall.push_back(ms);
					cpu.push_back(busy);
				}
			}
			std::sort(wall.begin(), wall.end());
			return { std::accumulate(wall.begin(), wall.end(), 0.0) / wall.size(), wall[wall.size() / 2],
				std::accumulate(cpu.begin(), cpu.end(), 0.0) / cpu.size() };
		}

		void PrintRow(const std::string& a_label, const Result& a_r, double a_baseMs)
		{
			std::cout << "  " << std::left << std::setw(34) << a_label << std::right << std::fixed << std::setprecision(3)
					  << std::setw(9) << a_r.meanMs << " ms" << std::setw(9) << a_r.medianMs << " ms"
					  << std::setw(9) << std::setprecision(2) << a_r.cpuMs << " ms"
					  << std::setw(8) << (a_baseMs / a_r.meanMs) << "x\n";
		}
	}

	void RunPhaseBUpdateBenchmarks()
	{
		std::cout << "\n=================================================================\n";
		std::cout << "        PHASE B MESH UPDATE (synthetic FO4 static meshes)\n";
		std::cout << "=================================================================\n";

		Data data;
		std::cout << "Meshes: " << Data::kMeshes << ", materials: " << Data::kMaterials << ", textures: " << Data::kTextures << "\n";

		const size_t hw = std::max<size_t>(2, std::thread::hardware_concurrency());
		std::vector<size_t> workerCounts{ 11, hw - 1 };
		workerCounts.erase(std::unique(workerCounts.begin(), workerCounts.end()), workerCounts.end());

		const PrefetchDistances shortAhead{ 8, 6, 4, 2 };
		const PrefetchDistances longAhead{ 16, 12, 8, 4 };

		CacheFlusher flusher;
		uint64_t frame = 0;

		for (const bool cold : { false, true }) {
			std::cout << "\n" << (cold ? "Cold caches (evicted before each frame)" : "Warm caches") << "\n";
			std::cout << "  " << std::left << std::setw(34) << "strategy" << std::right << std::setw(12) << "mean" << std::setw(12)
					  << "median" << std::setw(12) << "cpu" << std::setw(9) << "speedup\n";

			double baseMs = 0.0;
			for (size_t workers : workerCounts) {
				ThreadPool pool(workers);
				const std::string suffix = " x" + std::to_string(workers);
				std::vector<double> busy(workers * 16);  // one cache line per task

				auto run = [&](const PrefetchDistances* a_prefetch) {
					return [&, a_prefetch](uint64_t a_frame) {
						std::fill(busy.begin(), busy.end(), 0.0);
						pool.ParallelFor(data.updateList.size(), 32, [&](size_t t, size_t i) {
							const auto s = Clock::now();
							if (a_prefetch)
								PrefetchAhead(data.updateList, i, *a_prefetch);
							UpdateMesh(data, *data.updateList[i], a_frame);
							busy[t * 16] += std::chrono::duration<double, std::milli>(Clock::now() - s).count();
						});
						return std::accumulate(busy.begin(), busy.end(), 0.0);
					};
				};

				const Result none = Measure(pool, flusher, cold, frame, run(nullptr));
				if (baseMs == 0.0)
					baseMs = none.meanMs;
				const Result pfShort = Measure(pool, flusher, cold, frame, run(&shortAhead));
				const Result pfLong = Measure(pool, flusher, cold, frame, run(&longAhead));

				PrintRow("no prefetch" + suffix, none, baseMs);
				PrintRow("prefetch 8/6/4/2" + suffix, pfShort, baseMs);
				PrintRow("prefetch 16/12/8/4" + suffix, pfLong, baseMs);
			}
		}
	}
}
