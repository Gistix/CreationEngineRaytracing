#include "INISettings.h"

void INISettings::Initialize()
{
	auto GetBool = [](RE::Setting* setting) {
#if defined(SKYRIM)
		return setting ? setting->GetBool() : false;
#elif defined(FALLOUT4)
		// FO4 RE::Setting doesn't have GetBool() helper, but it has GetType() == kBinary and GetUChar() reads from the same union.
		return setting ? (setting->GetUChar() != 0) : false;
#endif
	};

	// Display
	enableProjecteUVDiffuseNormals = GetBool(RE::GetINISetting("bEnableProjecteUVDiffuseNormals:Display"));
	enableProjecteUVDiffuseNormalsOnCubemap = GetBool(RE::GetINISetting("bEnableProjecteUVDiffuseNormalsOnCubemap:Display"));
	projectedUVDiffuseNormalTilingScale = RE::GetINISetting("fProjectedUVDiffuseNormalTilingScale:Display") ? RE::GetINISetting("fProjectedUVDiffuseNormalTilingScale:Display")->GetFloat() : 1.0f;
	projectedUVNormalDetailTilingScale = RE::GetINISetting("fProjectedUVNormalDetailTilingScale:Display") ? RE::GetINISetting("fProjectedUVNormalDetailTilingScale:Display")->GetFloat() : 1.0f;

	auto GetFloat = [](const char* name, float fallback) {
		auto* setting = RE::GetINISetting(name);
		return setting ? setting->GetFloat() : fallback;
	};

	// Missing settings disable the dampening (start == end).
	leafAnimDampenDistStart = GetFloat("fLeafAnimDampenDistStart:Display", 0.0f);
	leafAnimDampenDistEnd = GetFloat("fLeafAnimDampenDistEnd:Display", 0.0f);

	grassWindMagnitudeMin = GetFloat("fGrassWindMagnitudeMin:Grass", 5.0f);
	grassWindMagnitudeMax = GetFloat("fGrassWindMagnitudeMax:Grass", 125.0f);
	windGrassMultiplier = GetFloat("fWindGrassMultiplier:Display", 1.0f);
	grassStartFadeDistance = GetFloat("fGrassStartFadeDistance:Grass", 7000.0f);
	grassFadeRange = GetFloat("fGrassFadeRange:Grass", 1000.0f);

#if defined(FALLOUT4)
	windLowestFrequency = GetFloat("fWindLowestFrequency:Weather", 0.5f);
	windHighestFrequency = GetFloat("fWindHighestFrequency:Weather", 4.0f);
	windSpeedLowestLowMultiplier = GetFloat("fWindSpeedLowestLowMultiplier:Weather", 0.0f);
	windSpeedHighestHighMultiplier = GetFloat("fWindSpeedHighestHighMultiplier:Weather", 1.5f);
#endif
}