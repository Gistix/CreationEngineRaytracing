#pragma once

namespace RE
{
	// BSShader::shaderType values
	enum class BSShaderType : std::int32_t
	{
		kEffect = 0,
		kUtility = 1,
		kDistantTree = 2,
		kParticle = 3,
		kDeferred = 4,  // BSDFPrePassShader, BSDFLightShader
		kSky = 7,
		kLighting = 8,
		kBloodSplatter = 9,
		kWater = 10,
		kImageSpace = 12
	};
}