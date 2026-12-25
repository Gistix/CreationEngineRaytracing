#ifndef STANDALONE_IS_FINITE_HLSLI
#define STANDALONE_IS_FINITE_HLSLI

// Tests the bits, the compiler may optimize isnan and isinf away
bool IsFinite(float3 value)
{
    return all((asuint(value) & 0x7F800000) != 0x7F800000);
}

#endif
