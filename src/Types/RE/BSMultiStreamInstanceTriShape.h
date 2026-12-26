#pragma once

#include "PCH.h"

#if defined(FALLOUT4)

namespace RE
{
	// Not in CommonLibF4. One shape per grass type and 12x12 cell block, drawn once per instance group.
	class __declspec(novtable) BSMultiStreamInstanceTriShape : public BSTriShape
	{
	public:
		// BSMultiBoundAABB with the group's instance stream
		struct InstanceGroup
		{
			std::byte                 multiBound[0x40];  // 00
			BSGraphics::VertexBuffer* vertexBuffer;      // 40 - keeps its CPU copy
			std::uint32_t             triangleCount;     // 48
			std::uint32_t             instanceCount;     // 4C
			bool                      visible;           // 50
			bool                      hidden;            // 51
			std::byte                 pad52[0xE];        // 52
		};
		static_assert(offsetof(InstanceGroup, vertexBuffer) == 0x40);
		static_assert(offsetof(InstanceGroup, instanceCount) == 0x4C);
		static_assert(sizeof(InstanceGroup) == 0x60);

		struct GroupAttachTask
		{
			BSMultiStreamInstanceTriShape* trishape;       // 00
			InstanceGroup*                 instanceGroup;  // 08
			BSTArray<std::uint32_t>*       groupIndices;   // 10
		};
		static_assert(sizeof(GroupAttachTask) == 0x18);

		// members
		BSTArray<InstanceGroup*> instanceGroups;  // 170
		std::byte                pad188[0x28];    // 188
	};
	static_assert(offsetof(BSMultiStreamInstanceTriShape, instanceGroups) == 0x170);
	static_assert(sizeof(BSMultiStreamInstanceTriShape) == 0x1B0);
}

#endif
