#pragma once

#include "Constants.h"
#include <nvrhi/nvrhi.h>

namespace Util
{
	namespace Geometry
	{
		std::uint16_t GetSkyrimVertexSize(RE::BSGraphics::Vertex::Flags flags);

		uint16_t GetStoredVertexSize(RE::BSGraphics::VertexDesc desc);

		nvrhi::Format GetVertexPositionFormat(RE::BSGraphics::VertexDesc desc);

		bool IsDismemberSkinInstance(RE::NiObject* skinInstance);

		void GetDismemberPartitionVisibility(RE::NiObject* skinInstance, eastl::vector<bool>& outVisibility);

		bool IsBlocklisted(const char* name);

		// A drawn range of a segmented shape's index buffer.
		struct SegmentRange
		{
			uint32_t start;    // in indices
			uint32_t numTris;
			bool     visible = true;

			bool operator==(const SegmentRange&) const = default;
		};

#if defined(FALLOUT4)
		// Appends the index ranges the engine draws for a segmented shape, as BSGeometrySegmentData::UpdateDrawData
		// builds them, without touching the engine's draw data. Without segment data, the whole shape.
		void CollectSegmentRanges(const RE::BSGeometrySegmentData* a_data, uint32_t a_triangleCount, bool a_bypassVisibility, eastl::vector<SegmentRange>& a_out);
#endif
	}
}