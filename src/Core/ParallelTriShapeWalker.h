#pragma once

#include "Constants.h"
#include "Types/RE/RE.h"
#include "Utils/Adapter.h"
#include "Utils/Traversal.h"

#include <eastl/vector.h>
#include <eastl/unordered_map.h>
#include <eastl/utility.h>
#include <memory>

class BaseMesh;
class SceneGraph;

class ParallelTriShapeWalker
{
public:
	// A subtree still to be walked, with the reference inherited from its parents.
	struct Branch
	{
		RE::NiAVObject* object;
		RE::TESObjectREFR* refr;
	};

	// Children [begin, end) of a wide node, or a single subtree when end is 0.
	struct Block
	{
		RE::NiAVObject* object;
		RE::TESObjectREFR* refr;
		uint32_t begin;
		uint32_t end;
	};

	ParallelTriShapeWalker(
		SceneGraph* a_sceneGraph,
		RE::NiAVObject* a_firstPersonRoot,
		bool a_skipOffScreen,
		uint32_t a_revisitFrame);

	// Routes a leaf into the per-worker buffer [workerIdx].
	void VisitLeaf(RE::BSTriShape* bsTriShape, RE::TESObjectREFR* refr, size_t workerIdx);

	// Walks a single subtree serially, routing leaves into per-worker buffer [workerIdx].
	void ProcessSubtree(RE::NiAVObject* object, RE::TESObjectREFR* parentRefr, size_t workerIdx);

	// Opens the top of the tree breadth first into at least ParallelTraversalSeeds branches (fewer in small scenes).
	// Leaves and wide nodes met on the way go to slot 0. Branches before the returned index are already done.
	size_t Open(RE::NiAVObject* root, eastl::vector<Branch>& branches);

	// Walks a branch down to the wide nodes, which are added to the slot's blocks instead of being walked.
	void Descend(const Branch& branch, size_t workerIdx);

	// Walks the subtrees of a block.
	void ProcessBlock(const Block& block, size_t workerIdx);

private:
	// Whether the walk goes into a placed object. Off screen ones are only visited every OffScreenRevisitInterval frames.
	Util::Traversal::FadeNodeVisit VisitFadeNode(RE::NiAVObject* fadeNode, size_t workerIdx);

	void AddBlocks(RE::NiNode* node, RE::TESObjectREFR* refr, const eastl::vector<RE::NiAVObject*>& portalChildren, size_t workerIdx);

	SceneGraph* m_SceneGraph{ nullptr };
	RE::NiAVObject* m_FirstPersonRoot{ nullptr };
	bool m_SkipOffScreen{ false };
	uint32_t m_RevisitFrame{ 0 };
};
