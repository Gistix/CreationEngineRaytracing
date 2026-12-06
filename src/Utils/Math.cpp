#include "Math.h"

namespace Util
{
	namespace Math
	{
		uint2 GetDispatchCount(uint2 resolution, float threads)
		{
			uint dispatchX = static_cast<uint>(std::ceil(resolution.x / threads));
			uint dispatchY = static_cast<uint>(std::ceil(resolution.y / threads));

			return { dispatchX, dispatchY };
		}

		uint32_t DivideRoundUp(uint32_t x, uint32_t divisor)
		{
			return (x + divisor - 1) / divisor;
		}

		uint32_t DivideRoundUp(uint32_t x, float divisor)
		{
			return static_cast<uint32_t>(ceil(x / divisor));
		}

		float2 Float2(RE::NiPoint2 niPoint)
		{
			return float2(niPoint.x, niPoint.y);
		}

		float3 Float3(RE::NiPoint3 niPoint)
		{
			return float3(niPoint.x, niPoint.y, niPoint.z);
		}

		float3 Float3(RE::NiColor niColor)
		{
#if defined(SKYRIM)
			return float3(niColor.red, niColor.green, niColor.blue);
#elif defined(FALLOUT4)
			return float3(niColor.r, niColor.g, niColor.b);
#endif
		}

		float4 Float4(RE::NiColorA niColor)
		{
#if defined(SKYRIM)
			return float4(niColor.red, niColor.green, niColor.blue, niColor.alpha);
#elif defined(FALLOUT4)
			return float4(niColor.r, niColor.g, niColor.b, niColor.a);
#endif
		}

		float3 Normalize(float3 vector)
		{
			vector.Normalize();
			return vector;
		}

		float3 Pow(float3 vector, float exponent)
		{
			const auto clamped = DirectX::XMVectorMax(vector, DirectX::XMVectorZero());
			return DirectX::XMVectorPow(clamped, DirectX::XMVectorReplicate(exponent));
		}

		DirectX::XMMATRIX GetXMFromNiTransform(const RE::NiTransform& Transform)
		{
			DirectX::XMMATRIX temp;

			const RE::NiMatrix3& m = Transform.rotate;
			const float scale = Transform.scale;

			const float3 col0 = GetMatrixColumn(m, 0);
			const float3 col1 = GetMatrixColumn(m, 1);
			const float3 col2 = GetMatrixColumn(m, 2);

			temp.r[0] = DirectX::XMVectorScale(DirectX::XMVectorSet(col0.x, col0.y, col0.z, 0.0f), scale);
			temp.r[1] = DirectX::XMVectorScale(DirectX::XMVectorSet(col1.x, col1.y, col1.z, 0.0f), scale);
			temp.r[2] = DirectX::XMVectorScale(DirectX::XMVectorSet(col2.x, col2.y, col2.z, 0.0f), scale);

			temp.r[3] = DirectX::XMVectorSet(
				Transform.translate.x,
				Transform.translate.y,
				Transform.translate.z,
				1.0f);

			return temp;
		}

		bool MatrixNearEqual(const float3x4& a, const float3x4& b, float epsilon)
		{
			using namespace DirectX;

			XMVECTOR eps = XMVectorReplicate(epsilon);

			XMVECTOR a0 = XMLoadFloat4(reinterpret_cast<const XMFLOAT4*>(&a._11));
			XMVECTOR b0 = XMLoadFloat4(reinterpret_cast<const XMFLOAT4*>(&b._11));

			XMVECTOR a1 = XMLoadFloat4(reinterpret_cast<const XMFLOAT4*>(&a._21));
			XMVECTOR b1 = XMLoadFloat4(reinterpret_cast<const XMFLOAT4*>(&b._21));

			XMVECTOR a2 = XMLoadFloat4(reinterpret_cast<const XMFLOAT4*>(&a._31));
			XMVECTOR b2 = XMLoadFloat4(reinterpret_cast<const XMFLOAT4*>(&b._31));

			return
				XMVector4EqualInt(XMVectorNearEqual(a0, b0, eps), XMVectorTrueInt()) &&
				XMVector4EqualInt(XMVectorNearEqual(a1, b1, eps), XMVectorTrueInt()) &&
				XMVector4EqualInt(XMVectorNearEqual(a2, b2, eps), XMVectorTrueInt());
		}

		bool Intersects(const float2& aCenter, const float2& aSize, const float2& bCenter, const float2& bSize)
		{
			float2 aHalf = aSize * 0.5f;
			float2 bHalf = bSize * 0.5f;

			return
				abs(aCenter.x - bCenter.x) <= (aHalf.x + bHalf.x) &&
				abs(aCenter.y - bCenter.y) <= (aHalf.y + bHalf.y);
		}

		uint64_t Align64KB(uint64_t size)
		{
			constexpr uint32_t ALIGNMENT = 64 * 1024; // 65536
			return (size + ALIGNMENT - 1) & ~(ALIGNMENT - 1);
		}
	}
}