#include "SceneTraversalBench.h"
#include "Core/ThreadPool.h"
#include "ankerl/unordered_dense.h"

#include <EASTL/vector.h>
#include <EASTL/utility.h>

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

// Phase A of SceneGraph::Update (serial descent that forks wide nodes, parallel subtree walk, per-worker
// output slots, concat) replayed on a synthetic scene tree. The tree is shaped on Extended timings from an
// FO4 exterior: ~12.6k subtrees forked below wide nodes, ~3.5k leaves reached by the serial descent itself,
// ~20.5k leaves in total. Nodes, renderer data and meshes are placed at shuffled addresses so the walk
// chases pointers through memory like the game's tree, and "cold" runs evict the caches between frames.
//
// Absolute numbers will not match the game (no game threads competing, different data), so compare the
// strategies against each other and against the in-game ratios.

namespace Bench
{
	namespace
	{
		using Clock = std::chrono::high_resolution_clock;

		constexpr size_t kForkThreshold = 32;  // Constants::ParallelTraversalFanoutThreshold
		constexpr size_t kGrain = 16;          // Phase A ParallelFor grain

		// ---------------------------------------------------------------------------------------------
		// Scene stand-ins, sized roughly like the game objects the walk touches
		// ---------------------------------------------------------------------------------------------

		struct Buffer
		{
			uint64_t dataOffset;
			char pad[56];
		};

		struct RendererData
		{
			Buffer* vertexBuffer;
			Buffer* indexBuffer;
			char pad[48];
		};

		struct Refr
		{
			uint32_t formID;
			char pad[60];
		};

		enum class Kind : uint32_t
		{
			Node,
			FadeNode,
			Leaf
		};

		// ~NiAVObject/NiNode: flags and type up front, world transform and bound in the middle, children last
		struct Node
		{
			uint32_t flags;  // bit 0: hidden
			Kind kind;
			Refr* owner;  // fade nodes
			RendererData* rendererData;  // leaves
			float world[12];
			float bound[4];
			char pad[160];
			Node** children;
			uint32_t childCount;
		};

		struct Mesh
		{
			Buffer* vertexBuffer;
			Buffer* indexBuffer;
			uint64_t vertexOffset;
			uint64_t indexOffset;
			char pad[96];
		};

		// Places objects at shuffled addresses inside one arena, so neighbours in the tree are far apart.
		template <class T>
		class ScatteredArena
		{
		public:
			ScatteredArena(size_t a_count, std::mt19937_64& a_rng) :
				m_Storage(std::make_unique<T[]>(a_count)), m_Order(a_count)
			{
				std::iota(m_Order.begin(), m_Order.end(), size_t{ 0 });
				std::shuffle(m_Order.begin(), m_Order.end(), a_rng);
			}

			T* Next()
			{
				T* p = &m_Storage[m_Order[m_Used++]];
				std::memset(p, 0, sizeof(T));
				return p;
			}

			size_t Used() const { return m_Used; }

		private:
			std::unique_ptr<T[]> m_Storage;
			std::vector<size_t> m_Order;
			size_t m_Used = 0;
		};

		struct Scene
		{
			Node* root = nullptr;
			ankerl::unordered_dense::map<Node*, Mesh*> meshes;

			std::unique_ptr<ScatteredArena<Node>> nodes;
			std::unique_ptr<ScatteredArena<RendererData>> rendererData;
			std::unique_ptr<ScatteredArena<Buffer>> buffers;
			std::unique_ptr<ScatteredArena<Refr>> refrs;
			std::unique_ptr<ScatteredArena<Mesh>> meshStorage;
			std::vector<std::unique_ptr<Node*[]>> childArrays;

			size_t leafCount = 0;
			size_t serialLeafCount = 0;
			size_t forkedCount = 0;

			std::mt19937_64 rng{ 1337 };

			Node** NewChildren(size_t a_count)
			{
				childArrays.push_back(std::make_unique<Node*[]>(a_count));
				return childArrays.back().get();
			}

			Node* NewLeaf()
			{
				Node* leaf = nodes->Next();
				leaf->kind = Kind::Leaf;
				leaf->flags = std::bernoulli_distribution(0.02)(rng) ? 1u : 0u;

				auto* rd = rendererData->Next();
				rd->vertexBuffer = buffers->Next();
				rd->indexBuffer = buffers->Next();
				rd->vertexBuffer->dataOffset = rng() & 0xFFFF;
				rd->indexBuffer->dataOffset = rng() & 0xFFFF;
				leaf->rendererData = rd;

				// ~8% of shapes are new this frame (create list)
				if (!std::bernoulli_distribution(0.08)(rng)) {
					auto* mesh = meshStorage->Next();
					mesh->vertexBuffer = rd->vertexBuffer;
					mesh->indexBuffer = rd->indexBuffer;
					mesh->vertexOffset = rd->vertexBuffer->dataOffset;
					mesh->indexOffset = rd->indexBuffer->dataOffset;
					meshes.emplace(leaf, mesh);
				}

				++leafCount;
				return leaf;
			}

			Node* NewNode(Kind a_kind, size_t a_childCount)
			{
				Node* node = nodes->Next();
				node->kind = a_kind;
				node->childCount = static_cast<uint32_t>(a_childCount);
				node->children = NewChildren(a_childCount);
				if (a_kind == Kind::FadeNode)
					node->owner = refrs->Next();
				return node;
			}

			// One child of a wide node: a fade node (object reference) holding a small, varied subtree.
			// Averages ~1.35 leaves, matching ~17k leaves over ~12.6k forked children.
			Node* NewObjectSubtree()
			{
				const uint32_t r = static_cast<uint32_t>(rng() % 100);
				if (r < 70) {
					Node* fade = NewNode(Kind::FadeNode, 1);
					fade->children[0] = NewLeaf();
					return fade;
				}
				if (r < 95) {
					Node* fade = NewNode(Kind::FadeNode, 1);
					Node* inner = NewNode(Kind::Node, 2);
					inner->children[0] = NewLeaf();
					inner->children[1] = NewLeaf();
					fade->children[0] = inner;
					return fade;
				}
				// A few heavier objects (actors, furniture sets)
				Node* fade = NewNode(Kind::FadeNode, 3);
				for (uint32_t i = 0; i < 3; ++i) {
					Node* inner = NewNode(Kind::Node, 2);
					inner->children[0] = NewLeaf();
					inner->children[1] = NewLeaf();
					fade->children[i] = inner;
				}
				return fade;
			}

			// Narrow subtree walked by the serial descent itself (fewer than 32 children per node).
			Node* NewNarrowSubtree(size_t a_depth)
			{
				if (a_depth == 0)
					return NewLeaf();

				const size_t childCount = 3 + rng() % 9;  // 3..11
				Node* node = NewNode(Kind::Node, childCount);
				for (size_t i = 0; i < childCount; ++i)
					node->children[i] = NewNarrowSubtree(a_depth - 1);
				return node;
			}

			static Scene Generate()
			{
				constexpr size_t kWideNodes = 40;
				constexpr size_t kWideChildren = 315;   // 40 * 315 = 12,600 forked subtrees
				constexpr size_t kNarrowRoots = 40;     // with the extras below, ~3.5k leaves reached by the serial walk

				Scene s;
				// Generous upper bounds; only the used part is touched.
				s.nodes = std::make_unique<ScatteredArena<Node>>(80'000, s.rng);
				s.rendererData = std::make_unique<ScatteredArena<RendererData>>(40'000, s.rng);
				s.buffers = std::make_unique<ScatteredArena<Buffer>>(80'000, s.rng);
				s.refrs = std::make_unique<ScatteredArena<Refr>>(20'000, s.rng);
				s.meshStorage = std::make_unique<ScatteredArena<Mesh>>(40'000, s.rng);
				s.meshes.reserve(40'000);

				// Root -> cell groups -> cells, each cell holding one wide object list (forked) and, for the
				// first kNarrowRoots cells, a narrow subtree the serial descent walks itself. The levels above
				// the wide nodes stay under the fork threshold, as in the game.
				const size_t cellCount = kWideNodes;
				s.root = s.NewNode(Kind::Node, 4);
				const size_t groups = 8;
				Node* cellGroups = s.NewNode(Kind::Node, groups);

				size_t narrowLeft = kNarrowRoots;
				for (size_t g = 0; g < groups; ++g) {
					const size_t cellsInGroup = cellCount / groups;
					Node* group = s.NewNode(Kind::Node, cellsInGroup);
					for (size_t c = 0; c < cellsInGroup; ++c) {
						// cell: [wide object list, narrow subtree(s)]
						const size_t narrowHere = narrowLeft > 0 ? 1 : 0;
						Node* cell = s.NewNode(Kind::Node, 1 + narrowHere);
						Node* wide = s.NewNode(Kind::Node, kWideChildren);
						for (size_t i = 0; i < kWideChildren; ++i)
							wide->children[i] = s.NewObjectSubtree();
						s.forkedCount += kWideChildren;
						cell->children[0] = wide;

						if (narrowHere) {
							const size_t before = s.leafCount;
							cell->children[1] = s.NewNarrowSubtree(2);
							s.serialLeafCount += s.leafCount - before;
							--narrowLeft;
						}
						group->children[c] = cell;
					}
					cellGroups->children[g] = group;
				}

				s.root->children[0] = cellGroups;
				// A few always-present narrow roots (sky, water, player) walked serially
				for (size_t i = 1; i < 4; ++i) {
					const size_t before = s.leafCount;
					s.root->children[i] = s.NewNarrowSubtree(3);
					s.serialLeafCount += s.leafCount - before;
				}
				return s;
			}
		};

		// ---------------------------------------------------------------------------------------------
		// Output slots: the old packed layout and the padded one now in SceneGraph
		// ---------------------------------------------------------------------------------------------

		using UpdateEntry = eastl::pair<Mesh*, Refr*>;
		using CreateEntry = eastl::pair<Node*, Refr*>;

		struct PackedSlots
		{
			eastl::vector<eastl::vector<UpdateEntry>> update;
			eastl::vector<eastl::vector<CreateEntry>> create;
			eastl::vector<eastl::vector<Mesh*>> visible;

			void Resize(size_t a_n)
			{
				update.resize(a_n);
				create.resize(a_n);
				visible.resize(a_n);
				for (size_t i = 0; i < a_n; ++i) {
					update[i].reserve(256);
					create[i].reserve(64);
					visible[i].reserve(256);
				}
			}
			size_t Size() const { return update.size(); }
			auto& Update(size_t i) { return update[i]; }
			auto& Create(size_t i) { return create[i]; }
			auto& Visible(size_t i) { return visible[i]; }
		};

		struct PaddedSlots
		{
			struct Slot
			{
				char padFront[64];
				eastl::vector<UpdateEntry> update;
				eastl::vector<CreateEntry> create;
				eastl::vector<Mesh*> visible;
			};
			std::vector<Slot> slots;

			void Resize(size_t a_n)
			{
				slots.resize(a_n);
				for (auto& s : slots) {
					s.update.reserve(256);
					s.create.reserve(64);
					s.visible.reserve(256);
				}
			}
			size_t Size() const { return slots.size(); }
			auto& Update(size_t i) { return slots[i].update; }
			auto& Create(size_t i) { return slots[i].create; }
			auto& Visible(size_t i) { return slots[i].visible; }
		};

		// ---------------------------------------------------------------------------------------------
		// Traversal, mirroring Util::Traversal::SceneGraphTriShapes and ParallelTriShapeWalker::VisitLeaf
		// ---------------------------------------------------------------------------------------------

		template <class Slots>
		struct Walker
		{
			const Scene* scene;
			Slots* slots;

			void VisitLeaf(Node* a_leaf, Refr* a_refr, size_t a_slot)
			{
				auto it = scene->meshes.find(a_leaf);

				// FO4: a shape whose buffers changed is treated as new
				if (it != scene->meshes.end()) {
					const RendererData* rd = a_leaf->rendererData;
					const Mesh* mesh = it->second;
					if (rd->vertexBuffer != mesh->vertexBuffer || rd->indexBuffer != mesh->indexBuffer ||
						rd->vertexBuffer->dataOffset != mesh->vertexOffset || rd->indexBuffer->dataOffset != mesh->indexOffset)
						it = scene->meshes.end();
				}

				if (it != scene->meshes.end()) {
					slots->Update(a_slot).push_back({ it->second, a_refr });
					slots->Visible(a_slot).push_back(it->second);
				} else {
					slots->Create(a_slot).push_back({ a_leaf, a_refr });
				}
			}

			template <bool AllowFork, class ForkFn>
			void Traverse(Node* a_node, Refr* a_refr, size_t a_slot, ForkFn&& a_fork)
			{
				if (!a_node || (a_node->flags & 1u))
					return;

				if (a_node->kind == Kind::Leaf) {
					VisitLeaf(a_node, a_refr, a_slot);
					return;
				}

				Refr* refr = a_node->kind == Kind::FadeNode && a_node->owner ? a_node->owner : a_refr;

				if constexpr (AllowFork) {
					if (a_node->childCount >= kForkThreshold) {
						for (uint32_t i = 0; i < a_node->childCount; ++i) {
							if (a_node->children[i])
								a_fork(a_node->children[i], refr);
						}
						return;
					}
				}

				for (uint32_t i = 0; i < a_node->childCount; ++i)
					Traverse<AllowFork>(a_node->children[i], refr, a_slot, a_fork);
			}

			// Reports wide nodes whole instead of child by child
			template <class WideFn>
			void TraverseWide(Node* a_node, Refr* a_refr, size_t a_slot, WideFn&& a_wide)
			{
				if (a_node->flags & 1)
					return;
				if (a_node->kind == Kind::Leaf) {
					VisitLeaf(a_node, a_refr, a_slot);
					return;
				}
				Refr* refr = a_node->kind == Kind::FadeNode && a_node->owner ? a_node->owner : a_refr;
				if (a_node->childCount >= kForkThreshold) {
					a_wide(a_node, refr);
					return;
				}
				for (uint32_t i = 0; i < a_node->childCount; ++i)
					if (a_node->children[i])
						TraverseWide(a_node->children[i], refr, a_slot, a_wide);
			}

			void ProcessSubtree(Node* a_node, Refr* a_refr, size_t a_slot)
			{
				Traverse<false>(a_node, a_refr, a_slot, [](Node*, Refr*) {});
			}
		};

		// Flat results, as Phase A leaves them for Phase B
		struct FlatLists
		{
			eastl::vector<UpdateEntry> update;
			eastl::vector<CreateEntry> create;
			eastl::vector<Mesh*> visible;

			void Clear()
			{
				update.clear();
				create.clear();
				visible.clear();
			}
		};

		template <class Slots>
		void Concat(Slots& a_slots, FlatLists& a_out)
		{
			for (size_t i = 0; i < a_slots.Size(); ++i) {
				auto& u = a_slots.Update(i);
				auto& c = a_slots.Create(i);
				auto& v = a_slots.Visible(i);
				a_out.update.insert(a_out.update.end(), u.begin(), u.end());
				a_out.create.insert(a_out.create.end(), c.begin(), c.end());
				a_out.visible.insert(a_out.visible.end(), v.begin(), v.end());
				u.clear();
				c.clear();
				v.clear();
			}
		}

		// ---------------------------------------------------------------------------------------------
		// The pipelined variant tried in game: one producer, many consumers, published in batches of 64
		// ---------------------------------------------------------------------------------------------

		using ForkEntry = eastl::pair<Node*, Refr*>;

		class ForkQueue
		{
		public:
			static constexpr size_t kCapacity = 1 << 18;
			static constexpr size_t kPublishBatch = 64;

			ForkQueue() : m_Entries(std::make_unique<ForkEntry[]>(kCapacity)) {}

			void Reset()
			{
				m_Pushed = 0;
				m_Count.store(0, std::memory_order_relaxed);
				m_Next.store(0, std::memory_order_relaxed);
				m_Closed.store(false, std::memory_order_relaxed);
			}

			bool Push(const ForkEntry& a_entry)
			{
				if (m_Pushed >= kCapacity)
					return false;
				m_Entries[m_Pushed++] = a_entry;
				if (m_Pushed % kPublishBatch == 0)
					m_Count.store(m_Pushed, std::memory_order_release);
				return true;
			}

			void Close()
			{
				m_Count.store(m_Pushed, std::memory_order_release);
				m_Closed.store(true, std::memory_order_release);
			}

			template <class Fn>
			void Consume(size_t a_grain, Fn&& a_fn)
			{
				for (;;) {
					const size_t begin = m_Next.fetch_add(a_grain, std::memory_order_relaxed);
					size_t end = begin + a_grain;
					size_t available = 0;
					for (uint32_t spins = 0;; ++spins) {
						const bool closed = m_Closed.load(std::memory_order_acquire);
						available = m_Count.load(std::memory_order_acquire);
						if (available >= end || closed)
							break;
						if (spins < 64)
							_mm_pause();
						else
							std::this_thread::yield();
					}
					end = std::min(end, available);
					if (begin >= end)
						return;
					for (size_t i = begin; i < end; ++i)
						a_fn(m_Entries[i]);
				}
			}

		private:
			std::unique_ptr<ForkEntry[]> m_Entries;
			char m_Pad0[64];
			size_t m_Pushed = 0;
			char m_Pad1[64];
			std::atomic<size_t> m_Count{ 0 };
			char m_Pad2[64];
			std::atomic<size_t> m_Next{ 0 };
			char m_Pad3[64];
			std::atomic<bool> m_Closed{ false };
		};

		// ---------------------------------------------------------------------------------------------
		// Strategies
		// ---------------------------------------------------------------------------------------------

		struct Counts
		{
			size_t update = 0;
			size_t create = 0;
			size_t visible = 0;
			bool operator==(const Counts&) const = default;
		};

		Counts CountsOf(const FlatLists& a_lists)
		{
			return { a_lists.update.size(), a_lists.create.size(), a_lists.visible.size() };
		}

		// Everything on one thread
		void RunSerial(const Scene& a_scene, PaddedSlots& a_slots, FlatLists& a_out)
		{
			Walker<PaddedSlots> walker{ &a_scene, &a_slots };
			walker.ProcessSubtree(a_scene.root, nullptr, 0);
			Concat(a_slots, a_out);
		}

		// Shipping structure: serial descent collects forks, then ParallelFor over them
		template <class Slots>
		void RunBatch(ThreadPool& a_pool, const Scene& a_scene, Slots& a_slots, eastl::vector<ForkEntry>& a_forks, FlatLists& a_out)
		{
			Walker<Slots> walker{ &a_scene, &a_slots };
			a_forks.clear();
			walker.Traverse<true>(a_scene.root, nullptr, 0, [&](Node* a_child, Refr* a_refr) {
				a_forks.push_back({ a_child, a_refr });
			});

			a_pool.ParallelFor(a_forks.size(), kGrain, [&](size_t a_task, size_t i) {
				walker.ProcessSubtree(a_forks[i].first, a_forks[i].second, a_task + 1);
			});

			Concat(a_slots, a_out);
		}

		// The main thread only opens the top of the tree; workers descend the branches below it and report the wide
		// nodes they meet, then everybody shares those nodes' children. Same visits as the batch, no serial descent.
		struct SplitScratch
		{
			struct Block { Node* const* children; uint32_t count; Refr* refr; };
			struct Slot { char pad[64]; eastl::vector<Block> blocks; };
			eastl::vector<ForkEntry> seeds;
			std::vector<Slot> slots;
			eastl::vector<Block> blocks;
		};

		void RunSplit(ThreadPool& a_pool, const Scene& a_scene, PaddedSlots& a_slots, SplitScratch& a_scratch, FlatLists& a_out, size_t a_seeds)
		{
			Walker<PaddedSlots> walker{ &a_scene, &a_slots };
			auto& seeds = a_scratch.seeds;
			seeds.clear();
			a_scratch.blocks.clear();
			a_scratch.slots.resize(a_slots.Size());

			const auto addBlocks = [](eastl::vector<SplitScratch::Block>& a_blocks, Node* a_node, Refr* a_refr) {
				for (uint32_t i = 0; i < a_node->childCount; i += kGrain)
					a_blocks.push_back({ a_node->children + i, std::min<uint32_t>(kGrain, a_node->childCount - i), a_refr });
			};

			// Breadth first, so the seeds are the highest (largest) branches
			seeds.push_back({ a_scene.root, nullptr });
			size_t next = 0;
			while (next < seeds.size() && seeds.size() - next < a_seeds) {
				const auto [node, parentRefr] = seeds[next++];
				if (node->flags & 1)
					continue;
				if (node->kind == Kind::Leaf) {
					walker.VisitLeaf(node, parentRefr, 0);
					continue;
				}
				Refr* refr = node->kind == Kind::FadeNode && node->owner ? node->owner : parentRefr;
				if (node->childCount >= kForkThreshold)
					addBlocks(a_scratch.slots[0].blocks, node, refr);
				else
					for (uint32_t i = 0; i < node->childCount; ++i)
						if (node->children[i])
							seeds.push_back({ node->children[i], refr });
			}

			a_pool.ParallelFor(seeds.size() - next, 1, [&](size_t a_task, size_t i) {
				walker.TraverseWide(seeds[next + i].first, seeds[next + i].second, a_task + 1, [&](Node* a_node, Refr* a_refr) {
					addBlocks(a_scratch.slots[a_task + 1].blocks, a_node, a_refr);
				});
			});

			for (auto& slot : a_scratch.slots) {
				a_scratch.blocks.insert(a_scratch.blocks.end(), slot.blocks.begin(), slot.blocks.end());
				slot.blocks.clear();
			}

			a_pool.ParallelFor(a_scratch.blocks.size(), 1, [&](size_t a_task, size_t i) {
				const auto& block = a_scratch.blocks[i];
				for (uint32_t c = 0; c < block.count; ++c)
					if (block.children[c])
						walker.ProcessSubtree(block.children[c], block.refr, a_task + 1);
			});

			Concat(a_slots, a_out);
		}

		// Workers consume forks while the descent is still running; main drains after the walk.
		// Only a_early workers start with the walk; the rest are dispatched once it ends, so fewer threads
		// compete with the descent (SMT sibling, other CCD) while it runs.
		void RunPipelined(ThreadPool& a_pool, const Scene& a_scene, PaddedSlots& a_slots, ForkQueue& a_queue, FlatLists& a_out, size_t a_early)
		{
			Walker<PaddedSlots> walker{ &a_scene, &a_slots };
			a_queue.Reset();

			auto consume = [&](size_t a_slot) {
				a_queue.Consume(kGrain, [&](const ForkEntry& a_entry) {
					walker.ProcessSubtree(a_entry.first, a_entry.second, a_slot);
				});
			};

			const size_t workers = a_pool.GetThreadCount();
			const size_t early = std::min(a_early, workers);
			for (size_t t = 0; t < early; ++t)
				a_pool.Enqueue([&consume, t]() { consume(t + 1); });

			walker.Traverse<true>(a_scene.root, nullptr, 0, [&](Node* a_child, Refr* a_refr) {
				if (!a_queue.Push({ a_child, a_refr }))
					walker.ProcessSubtree(a_child, a_refr, 0);
			});
			a_queue.Close();

			for (size_t t = early; t < workers; ++t)
				a_pool.Enqueue([&consume, t]() { consume(t + 1); });

			consume(0);
			a_pool.WaitAll();

			Concat(a_slots, a_out);
		}

		// ---------------------------------------------------------------------------------------------
		// Measurement
		// ---------------------------------------------------------------------------------------------

		struct Result
		{
			double meanMs = 0.0;
			double medianMs = 0.0;
			double p95Ms = 0.0;
		};

		Result Summarize(std::vector<double>& a_samples)
		{
			std::sort(a_samples.begin(), a_samples.end());
			const double sum = std::accumulate(a_samples.begin(), a_samples.end(), 0.0);
			return { sum / a_samples.size(), a_samples[a_samples.size() / 2], a_samples[a_samples.size() * 95 / 100] };
		}

		// Evicts L1-L3 on every core: each worker streams through its share of a buffer larger than both CCDs' L3.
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
				// And the main thread's own caches
				uint64_t sink = 0;
				for (size_t j = 0; j < kSize; j += 64)
					sink += m_Buffer[j];
				m_Sink += sink;
			}

		private:
			static constexpr size_t kSize = size_t{ 192 } << 20;
			std::vector<uint8_t> m_Buffer;
			volatile uint64_t m_Sink = 0;
		};

		template <class Fn>
		Result Measure(ThreadPool& a_pool, CacheFlusher& a_flusher, bool a_cold, size_t a_frames, FlatLists& a_out, Fn&& a_run)
		{
			std::vector<double> samples;
			samples.reserve(a_frames);

			for (size_t f = 0; f < a_frames + 5; ++f) {
				if (a_cold)
					a_flusher.Flush(a_pool);

				a_out.Clear();
				const auto start = Clock::now();
				a_run();
				const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();

				if (f >= 5)  // warm-up
					samples.push_back(ms);
			}
			return Summarize(samples);
		}

		void PrintRow(const std::string& a_label, const Result& a_r, double a_baselineMs)
		{
			std::cout << "  " << std::left << std::setw(30) << a_label
					  << std::right << std::fixed << std::setprecision(3)
					  << std::setw(9) << a_r.meanMs << " ms"
					  << std::setw(9) << a_r.medianMs << " ms"
					  << std::setw(9) << a_r.p95Ms << " ms"
					  << std::setw(8) << std::setprecision(2) << (a_baselineMs / a_r.meanMs) << "x\n";
		}
	}

	void RunSceneTraversalBenchmarks()
	{
		std::cout << "\n=================================================================\n";
		std::cout << "        PHASE A SCENE TRAVERSAL (synthetic FO4 exterior)\n";
		std::cout << "=================================================================\n";

		const Scene scene = Scene::Generate();
		std::cout << "Tree: " << scene.nodes->Used() << " nodes, " << scene.leafCount << " leaves, "
				  << scene.forkedCount << " forked subtrees, " << scene.serialLeafCount << " leaves on the serial walk, "
				  << scene.meshes.size() << " registered meshes\n";

		const size_t hw = std::max<size_t>(2, std::thread::hardware_concurrency());
		std::vector<size_t> workerCounts;
		for (size_t w : { size_t{ 5 }, size_t{ 11 }, hw - 1 }) {
			if (w < hw && std::find(workerCounts.begin(), workerCounts.end(), w) == workerCounts.end())
				workerCounts.push_back(w);
		}

		constexpr size_t kFrames = 200;
		CacheFlusher flusher;
		FlatLists out;
		eastl::vector<ForkEntry> forks;
		ForkQueue queue;

		// Reference result for correctness checks
		Counts reference;
		{
			PaddedSlots slots;
			slots.Resize(1);
			RunSerial(scene, slots, out);
			reference = CountsOf(out);
			out.Clear();
		}

		for (const bool cold : { false, true }) {
			std::cout << "\n" << (cold ? "Cold caches (evicted before each frame)" : "Warm caches") << "\n";

			ThreadPool serialPool(hw - 1);  // only used to flush caches in the serial run
			PaddedSlots serialSlots;
			serialSlots.Resize(1);
			const Result serial = Measure(serialPool, flusher, cold, kFrames, out, [&] { RunSerial(scene, serialSlots, out); });

			std::cout << "  " << std::left << std::setw(30) << "strategy" << std::right
					  << std::setw(12) << "mean" << std::setw(12) << "median" << std::setw(12) << "p95" << std::setw(9) << "speedup\n";
			PrintRow("serial (1 thread)", serial, serial.meanMs);

			for (size_t workers : workerCounts) {
				ThreadPool pool(workers);
				const std::string suffix = " x" + std::to_string(workers);

				PackedSlots packed;
				packed.Resize(workers + 1);
				PaddedSlots padded;
				padded.Resize(workers + 1);

				bool ok = true;
				auto check = [&] {
					if (!(CountsOf(out) == reference))
						ok = false;
				};

				const Result batchPacked = Measure(pool, flusher, cold, kFrames, out, [&] { RunBatch(pool, scene, packed, forks, out); });
				check();
				const Result batchPadded = Measure(pool, flusher, cold, kFrames, out, [&] { RunBatch(pool, scene, padded, forks, out); });
				check();
				PrintRow("batch, packed slots" + suffix, batchPacked, serial.meanMs);
				PrintRow("batch, padded slots" + suffix, batchPadded, serial.meanMs);

				SplitScratch split;
				for (size_t seeds : { size_t{ 64 }, size_t{ 256 } }) {
					const Result result = Measure(pool, flusher, cold, kFrames, out, [&] { RunSplit(pool, scene, padded, split, out, seeds); });
					check();
					PrintRow("split descent, " + std::to_string(seeds) + " seeds" + suffix, result, serial.meanMs);
				}

				// Pipelined with every worker on the walk, then with fewer early consumers
				for (size_t early : { workers, size_t{ 8 }, size_t{ 4 } }) {
					if (early > workers || (early != workers && early >= workers))
						continue;
					const Result pipelined = Measure(pool, flusher, cold, kFrames, out, [&] { RunPipelined(pool, scene, padded, queue, out, early); });
					check();
					PrintRow("pipelined, " + std::to_string(early) + " early" + suffix, pipelined, serial.meanMs);
				}

				if (!ok)
					std::cout << "  !! result mismatch vs serial for x" << workers << "\n";
			}
		}
	}
}
