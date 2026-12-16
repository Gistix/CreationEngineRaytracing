#pragma once

#include "Constants.h"
#include "Utils/Culling.h"
#include <eastl/unordered_set.h>

namespace Util
{
	namespace Traversal
	{
		// What to do with the subtree of a BSFadeNode (the root of every placed object)
		enum class FadeNodeVisit
		{
			Walk,    // Walk it, asking again for the fade nodes below
			WalkAll, // Walk all of it
			Skip
		};

		template <bool AllowFork = false, typename LeafFunc, typename ForkFunc = std::nullptr_t, typename FadeNodeFunc = std::nullptr_t>
		static CESEAdapter::RE::BSVisitControl SceneGraphTriShapes(
			RE::NiAVObject* a_object,
			LeafFunc&& a_leafFunc,
			RE::TESObjectREFR* parentRefr = nullptr,
			RE::NiAVObject* firstPersonRoot = nullptr,
			ForkFunc&& a_forkFunc = nullptr,
			[[ maybe_unused ]] bool inOrderedNode = false,
			size_t forkThreshold = Constants::ParallelTraversalFanoutThreshold,
			FadeNodeFunc&& a_fadeNodeFunc = nullptr)
		{
			auto result = CESEAdapter::RE::BSVisitControl::kContinue;

			if (!a_object)
				return result;

			const bool isVisibleFP = (a_object == firstPersonRoot);
			if (!isVisibleFP && Util::Adapter::IsNiAVObjectHidden(a_object))
				return result;

			// Early return for TriShapes — most common actionable leaf
			if (auto geom = Util::Adapter::AsTriShape(a_object)) {
#if defined(FALLOUT4)
				// Under an ordered node, only the shapes the game stops drawing for path tracing
				if (inOrderedNode && !Util::Culling::ShouldCull(geom))
					return CESEAdapter::RE::BSVisitControl::kContinue;
#endif

				if constexpr (std::is_invocable_r_v<CESEAdapter::RE::BSVisitControl, LeafFunc, RE::BSTriShape*, RE::TESObjectREFR*>) {
					return a_leafFunc(geom, parentRefr);
				} else {
					a_leafFunc(geom, parentRefr);
					return CESEAdapter::RE::BSVisitControl::kContinue;
				}
			}

			auto rtti = a_object->GetRTTI();

			if constexpr (!std::is_null_pointer_v<std::remove_cvref_t<FadeNodeFunc>>) {
				if (rtti == Constants::rtti::BSFadeNode.get()) {
					const FadeNodeVisit visit = a_fadeNodeFunc(a_object);
					if (visit == FadeNodeVisit::Skip)
						return result;
					if (visit == FadeNodeVisit::WalkAll)
						return SceneGraphTriShapes<AllowFork>(a_object, a_leafFunc, parentRefr, firstPersonRoot, a_forkFunc, inOrderedNode, forkThreshold);
				}
			}

#if defined(FALLOUT4)
			if (rtti == Constants::rtti::NiBillboardNode.get())
				return result;

			// Fallout 4 puts some lighting shapes under ordered nodes (barrels with fire inside)
			const bool ordered = inOrderedNode || rtti == Constants::rtti::BSOrderedNode.get();
#else
			if (rtti == Constants::rtti::NiBillboardNode.get() || rtti == Constants::rtti::BSOrderedNode.get())
				return result;

			constexpr bool ordered = false;
#endif

			// Only nodes can have children or be FadeNodes
			auto node = Util::Adapter::AsNode(a_object);
			if (!node)
				return result;

			if (auto switchNode = Util::Adapter::AsSwitchNode(node)) {
				auto index = static_cast<uint16_t>(switchNode->index);
				auto childAt = Util::Adapter::GetChildAt(node, index);
				if (childAt)
					result = SceneGraphTriShapes<AllowFork>(childAt, a_leafFunc, parentRefr, firstPersonRoot, a_forkFunc, ordered, forkThreshold, a_fadeNodeFunc);
				return result;
			}

			// Propagate owner refr through FadeNodes
			auto refr = parentRefr;
			if (rtti == Constants::rtti::BSFadeNode.get()) {
				if (auto owner = Util::Adapter::GetOwner(a_object))
					refr = owner;
			}

			eastl::vector<RE::NiAVObject*> portalChildren;
			if (rtti == Constants::rtti::ShadowSceneNode.get()) {
				Util::Adapter::GetAlwaysRenderChildren(node, portalChildren);
			}

			auto& children = Util::Adapter::GetChildren(node);

			if constexpr (AllowFork) {
				// Forked children lose the ordered flag, ordered subtrees are small anyway
				if (!ordered && children.size() >= forkThreshold) {
					a_forkFunc(node, refr, portalChildren);
					return result;
				}
			}

			for (auto& child : children) {
				if (child) {
					result = SceneGraphTriShapes<AllowFork>(child.get(), a_leafFunc, refr, firstPersonRoot, a_forkFunc, ordered, forkThreshold, a_fadeNodeFunc);
					if (result == CESEAdapter::RE::BSVisitControl::kStop)
						return result;
				}
			}

			for (auto* child : portalChildren) {
				if (child) {
					result = SceneGraphTriShapes<AllowFork>(child, a_leafFunc, refr, firstPersonRoot, a_forkFunc, ordered, forkThreshold, a_fadeNodeFunc);
					if (result == CESEAdapter::RE::BSVisitControl::kStop)
						return result;
				}
			}

			return result;
		}

		template <typename Func>
		static CESEAdapter::RE::BSVisitControl ScenegraphTriShapes(
			RE::NiAVObject* a_object, 
			Func&& a_func,
			RE::TESObjectREFR* parentRefr = nullptr,
			RE::NiAVObject* firstPersonRoot = nullptr)
		{
			return SceneGraphTriShapes<false>(a_object, std::forward<Func>(a_func), parentRefr, firstPersonRoot);
		}
	}
}
