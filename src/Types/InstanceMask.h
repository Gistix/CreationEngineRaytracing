#pragma once

enum InstanceMask : uint8_t
{
	None = 0,
	Default = 1 << 0,
	Water = 1 << 1,
	FrustumCulled = 1 << 2,
	Decal = 1 << 7,  // Decal boxes, only for the decal query
	All = 0xFF & ~Decal
};

DEFINE_ENUM_FLAG_OPERATORS(InstanceMask);