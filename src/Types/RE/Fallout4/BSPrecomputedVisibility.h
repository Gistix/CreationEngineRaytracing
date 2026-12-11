#pragma once

#include "PCH.h"

namespace RE::BSPrecomputedVisibility
{
	// Entry of the visible list filled by the main camera previs walks (sub_1421ADEA0, sub_1421AE5C0) and their
	// BSFadeNode geometry loops; BSPreCulledObjects reads it back when the main accumulator is filled.
	struct VisibleEntry
	{
		// members
		NiAVObject*   object;  // 00
		std::uint32_t flags;   // 08 - bit 0: not visible
		std::uint32_t pad0C;   // 0C
	};
	static_assert(sizeof(VisibleEntry) == 0x10);

	// Second argument of the BSFadeNode geometry loops (sub_1421AD530, sub_1421ADC30), built on the walk's stack
	struct FadeGeometryContext
	{
		// members
		NiPoint3*                  min;         // 00 - scratch AABB of the tested entry
		NiPoint3*                  max;         // 08
		void**                     occlusion;   // 10 - Umbra::OcclusionBuffer, or the walk's visibility data
		BSTArray<VisibleEntry>**   visible;     // 18
		BSTArray<NiPoint3>**       bounds;      // 20 - min/max pairs of visible entries, null array when not collected
		bool*                      anyVisible;  // 28
	};
	static_assert(sizeof(FadeGeometryContext) == 0x30);
}
