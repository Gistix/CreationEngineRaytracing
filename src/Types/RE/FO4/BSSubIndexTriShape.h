#pragma once

#include "RE/N/NiObject.h"
#include "REX/W32/BASE.h"
#include "Types/RE/FO4/BSGeometrySegmentData.h"

namespace RE
{
	class __declspec(novtable) BSSubIndexTriShape :
		public BSTriShape
	{
	public:
		static constexpr auto RTTI{ RTTI::BSSubIndexTriShape };
		static constexpr auto VTABLE{ VTABLE::BSSubIndexTriShape };
		static constexpr auto Ni_RTTI{ Ni_RTTI::BSSubIndexTriShape };

		BSSubIndexTriShape() { REX::EMPLACE_VTABLE(this); }
		virtual ~BSSubIndexTriShape() = default;  // NOLINT(modernize-use-override) 00

		// override (BSTriShape)
		const NiRTTI* GetRTTI() const override;                           // 02
		NiObject* CreateClone(NiCloningProcess& a_cloning) override;	  // 17
		void          LoadBinary(NiStream& a_stream) override;            // 18
		void          LinkObject(NiStream& a_stream) override;            // 19
		bool          RegisterStreamables(NiStream& a_stream) override;   // 1A
		void          SaveBinary(NiStream& a_stream) override;            // 1B
		bool          IsEqual(NiObject* a_object) override;               // 1C

		// members
		BSGeometrySegmentData*    segmentData;        // 170 BSSubIndexTriShape::GetSegmentData
		BSGraphics::IndexBuffer*  customIndexBuffer;  // 178 BSSubIndexTriShape::SetCustomIndexBuffer (dismemberment), drawn instead of rendererData->indexBuffer
		std::uint32_t             customIndexCount;   // 180
	};
	static_assert(offsetof(BSSubIndexTriShape, segmentData) == 0x170);
	static_assert(offsetof(BSSubIndexTriShape, customIndexBuffer) == 0x178);
	static_assert(offsetof(BSSubIndexTriShape, customIndexCount) == 0x180);
}
