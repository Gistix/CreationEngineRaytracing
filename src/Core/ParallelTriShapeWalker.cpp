#include "Core/ParallelTriShapeWalker.h"
#include "Scene.h"
#include "SceneGraph.h"
#include "Core/Mesh/BaseMesh.h"
#include "Utils/Traversal.h"

ParallelTriShapeWalker::ParallelTriShapeWalker(
	SceneGraph* a_sceneGraph,
	RE::NiAVObject* a_firstPersonRoot,
	bool a_skipOffScreen,
	uint32_t a_revisitFrame)
	: m_SceneGraph(a_sceneGraph),
	  m_FirstPersonRoot(a_firstPersonRoot),
	  m_SkipOffScreen(a_skipOffScreen),
	  m_RevisitFrame(a_revisitFrame)
{
}

Util::Traversal::FadeNodeVisit ParallelTriShapeWalker::VisitFadeNode(RE::NiAVObject* fadeNode, size_t workerIdx)
{
	using Util::Traversal::FadeNodeVisit;

	if (!m_SkipOffScreen || fadeNode == m_FirstPersonRoot)
		return FadeNodeVisit::WalkAll;

	// Spread the revisits evenly over the frames
	const uint64_t hash = (reinterpret_cast<uintptr_t>(fadeNode) >> 4) * 0x9E3779B97F4A7C15ull;
	if (((hash >> 32) + m_RevisitFrame) % Constants::OffScreenRevisitInterval == 0)
		return FadeNodeVisit::WalkAll;

	// Nodes that were never given a bound say nothing about what is below them
	const auto& bound = fadeNode->worldBound;
	if (Util::Adapter::GetNiBoundRadius(bound) <= 0.0f || Scene::GetSingleton()->IsVisibleToRaster(bound))
		return FadeNodeVisit::Walk;

	m_SceneGraph->m_WorkerSlots[workerIdx].skippedBranches++;
	return FadeNodeVisit::Skip;
}

void ParallelTriShapeWalker::VisitLeaf(RE::BSTriShape* bsTriShape, RE::TESObjectREFR* refr, size_t workerIdx)
{
	if (!bsTriShape) {
		logger::critical("[PhaseA-DBG] VisitLeaf[{0}] was passed a NULL bsTriShape (refr={1:p})", workerIdx, static_cast<const void*>(refr));
		return;
	}

	auto* shaderProperty = Util::Adapter::GetShaderProperty(bsTriShape);
	if (shaderProperty) {
		if (shaderProperty->alpha <= std::numeric_limits<float>::epsilon())
			return;

		if (shaderProperty->flags.all(RE::BSShaderProperty::EShaderPropertyFlag::kRefraction))
			return;
	}

	auto it = m_SceneGraph->m_Meshes.find(bsTriShape);

#if defined(FALLOUT4)
	// The game swapped the shape's buffers after we built from it (seen on in-game loads). Treat it as new
	// so Phase C replaces the mesh this frame instead of tracing the old, possibly reused, pool memory.
	if (it != m_SceneGraph->m_Meshes.end() && BaseMesh::ReadSourceBuffers(bsTriShape) != it->second->GetSourceBuffers())
		it = m_SceneGraph->m_Meshes.end();
#endif

	if (it != m_SceneGraph->m_Meshes.end()) {
		auto mesh = it->second.get();
		auto& slot = m_SceneGraph->m_WorkerSlots[workerIdx];
		slot.updateList.push_back({ mesh, refr });
	} else {
		m_SceneGraph->m_WorkerSlots[workerIdx].createList.push_back({ bsTriShape, refr });
	}
}

void ParallelTriShapeWalker::ProcessSubtree(RE::NiAVObject* object, RE::TESObjectREFR* parentRefr, size_t workerIdx)
{
	Util::Traversal::SceneGraphTriShapes<false>(
		object,
		[this, workerIdx](RE::BSTriShape* bsTriShape, RE::TESObjectREFR* refr) {
			VisitLeaf(bsTriShape, refr, workerIdx);
		},
		parentRefr,
		m_FirstPersonRoot,
		nullptr,
		false,
		Constants::ParallelTraversalFanoutThreshold,
		[this, workerIdx](RE::NiAVObject* fadeNode) { return VisitFadeNode(fadeNode, workerIdx); }
	);
}

void ParallelTriShapeWalker::AddBlocks(RE::NiNode* node, RE::TESObjectREFR* refr, const eastl::vector<RE::NiAVObject*>& portalChildren, size_t workerIdx)
{
	auto& blocks = m_SceneGraph->m_WorkerSlots[workerIdx].blocks;

	// Every slot of the array, as iterating it does; freed ones are null
	const uint32_t count = Util::Adapter::GetChildren(node).capacity();
	for (uint32_t begin = 0; begin < count; begin += Constants::ParallelTraversalBlockSize)
		blocks.push_back({ node, refr, begin, std::min(begin + Constants::ParallelTraversalBlockSize, count) });

	for (auto* child : portalChildren) {
		if (child)
			blocks.push_back({ child, refr, 0, 0 });
	}
}

size_t ParallelTriShapeWalker::Open(RE::NiAVObject* root, eastl::vector<Branch>& branches)
{
	branches.clear();
	branches.push_back({ root, nullptr });

	// Breadth first: what is left for the workers are the highest, and so the largest, branches
	size_t next = 0;
	while (next < branches.size() && branches.size() - next < Constants::ParallelTraversalSeeds) {
		const Branch branch = branches[next++];

		// Threshold 0 hands every node to the fork function, which opens a single level. Ordered nodes never
		// fork: their (small) subtrees are walked here.
		Util::Traversal::SceneGraphTriShapes<true>(
			branch.object,
			[this](RE::BSTriShape* bsTriShape, RE::TESObjectREFR* refr) {
				VisitLeaf(bsTriShape, refr, 0);
			},
			branch.refr,
			m_FirstPersonRoot,
			[&](RE::NiNode* node, RE::TESObjectREFR* refr, const eastl::vector<RE::NiAVObject*>& portalChildren) {
				auto& children = Util::Adapter::GetChildren(node);
				if (children.size() >= Constants::ParallelTraversalFanoutThreshold) {
					AddBlocks(node, refr, portalChildren, 0);
					return;
				}

				for (auto& child : children) {
					if (child)
						branches.push_back({ child.get(), refr });
				}
				for (auto* child : portalChildren) {
					if (child)
						branches.push_back({ child, refr });
				}
			},
			false,
			0);
	}

	return next;
}

void ParallelTriShapeWalker::Descend(const Branch& branch, size_t workerIdx)
{
	Util::Traversal::SceneGraphTriShapes<true>(
		branch.object,
		[this, workerIdx](RE::BSTriShape* bsTriShape, RE::TESObjectREFR* refr) {
			VisitLeaf(bsTriShape, refr, workerIdx);
		},
		branch.refr,
		m_FirstPersonRoot,
		[this, workerIdx](RE::NiNode* node, RE::TESObjectREFR* refr, const eastl::vector<RE::NiAVObject*>& portalChildren) {
			AddBlocks(node, refr, portalChildren, workerIdx);
		},
		false,
		Constants::ParallelTraversalFanoutThreshold,
		[this, workerIdx](RE::NiAVObject* fadeNode) { return VisitFadeNode(fadeNode, workerIdx); }
	);
}

void ParallelTriShapeWalker::ProcessBlock(const Block& block, size_t workerIdx)
{
	if (block.end == 0) {
		ProcessSubtree(block.object, block.refr, workerIdx);
		return;
	}

	auto& children = Util::Adapter::GetChildren(static_cast<RE::NiNode*>(block.object));
	for (uint32_t i = block.begin; i < block.end; ++i) {
		if (auto* child = children[static_cast<uint16_t>(i)].get())
			ProcessSubtree(child, block.refr, workerIdx);
	}
}
