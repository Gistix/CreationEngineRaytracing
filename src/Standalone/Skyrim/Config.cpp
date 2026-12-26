#include "Config.h"

#include <charconv>
#include <fstream>

namespace Standalone
{
	namespace
	{
		constexpr auto kDefaults = L"Data/MCM/Config/CreationEngineRaytracing/settings.ini";
		// Only holds what was changed in the menu
		constexpr auto kSettings = L"Data/MCM/Settings/CreationEngineRaytracing.ini";

		// "key:section" as in the menu, lower case
		using Entries = std::unordered_map<std::string, std::string>;

		std::string ToLower(std::string_view a_text)
		{
			std::string result(a_text);
			std::ranges::transform(result, result.begin(), [](unsigned char a_char) { return static_cast<char>(std::tolower(a_char)); });
			return result;
		}

		std::string_view Trim(std::string_view a_text)
		{
			constexpr std::string_view kSpace = " \t\r\n";
			const auto first = a_text.find_first_not_of(kSpace);
			return first == std::string_view::npos ? std::string_view{} : a_text.substr(first, a_text.find_last_not_of(kSpace) - first + 1);
		}

		// The Windows profile functions miss the first section of files that start with a UTF-8 signature
		void ReadIni(const wchar_t* a_path, Entries& a_entries)
		{
			std::ifstream file{ std::filesystem::path(a_path) };
			std::string section;
			std::string line;
			while (std::getline(file, line)) {
				std::string_view text = line;
				if (text.starts_with("\xEF\xBB\xBF"))
					text.remove_prefix(3);
				text = Trim(text);
				if (text.empty() || text.front() == ';' || text.front() == '#')
					continue;

				if (text.front() == '[') {
					section = ToLower(Trim(text.substr(1, text.find(']') - 1)));
				} else if (const auto equals = text.find('='); equals != std::string_view::npos) {
					a_entries[ToLower(Trim(text.substr(0, equals))) + ':' + section] = Trim(text.substr(equals + 1));
				}
			}
		}

		std::optional<float> ToNumber(std::string_view a_text)
		{
			const auto text = ToLower(a_text);
			if (text == "true")
				return 1.0f;
			if (text == "false")
				return 0.0f;

			float value = 0.0f;
			const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
			if (error != std::errc{} || !std::isfinite(value))
				return std::nullopt;
			return value;
		}

		Config::Values GetDefaults()
		{
			Config::Values values;
			values.settings.GeneralSettings.Mode = Mode::PathTracing;
			values.settings.ExperimentalSettings.PathTracingCull = PTCullMode::Enabled;
			// The traced image covers the game's own grass and distant trees
			values.settings.ExperimentalSettings.RenderTreeLOD = true;
			values.settings.ExperimentalSettings.RenderGrass = true;
			// Only Community Shaders reads the result
			values.settings.VolumetricSettings.Enabled = false;
			return values;
		}

		// Visits every setting of the menu with its range
		template <class F>
		void ForEachSetting(Config::Values& a_values, F&& a_visit)
		{
			auto& [enabled, linearLighting, upscaling, model, hair, settings, renderer] = a_values;

			a_visit("bEnabled:General", enabled, 0, 1);
			a_visit("bRenderTreeLOD:General", settings.ExperimentalSettings.RenderTreeLOD, 0, 1);
			a_visit("bRenderGrass:General", settings.ExperimentalSettings.RenderGrass, 0, 1);
			a_visit("iRasterCull:General", settings.ExperimentalSettings.PathTracingCull, 0, 2);
			a_visit("bLinearLighting:General", linearLighting, 0, 1);
			a_visit("iBounces:General", settings.RaytracingSettings.Bounces, 1, 8);
			a_visit("iSamplesPerPixel:General", settings.RaytracingSettings.SamplesPerPixel, 1, 16);
			a_visit("iRussianRoulette:General", settings.RaytracingSettings.RussianRoulette, 0, 2);
			a_visit("iDenoiser:General", settings.GeneralSettings.Denoiser, 0, 4);
			a_visit("iUpscaling:General", upscaling, 0, 4);
			a_visit("iReconstructionModel:General", model, 0, 3);
			a_visit("bStablePlanes:General", settings.AdvancedSettings.StablePlanes, 0, 1);

			a_visit("bShaderExecutionReordering:Advanced", settings.AdvancedSettings.ShaderExecutionReordering, 0, 1);
			a_visit("bUseRayQuery:Advanced", renderer.UseRayQuery, 0, 1);
			a_visit("bValidationLayer:Debug", renderer.ValidationLayer, 0, 1);

			a_visit("fRoughnessMin:Material", settings.MaterialSettings.Roughness.x, 0, 1);
			a_visit("fRoughnessMax:Material", settings.MaterialSettings.Roughness.y, 0, 1);
			a_visit("fMetalnessMin:Material", settings.MaterialSettings.Metalness.x, 0, 1);
			a_visit("fMetalnessMax:Material", settings.MaterialSettings.Metalness.y, 0, 1);
			a_visit("iDiffuseBRDF:Material", settings.AdvancedSettings.DiffuseBRDF, 0, 4);

			auto& lighting = settings.LightingSettings;
			a_visit("fDirectional:Lighting", lighting.Directional, 0, 20);
			a_visit("fPoint:Lighting", lighting.Point, 0, 20);
			a_visit("bLodDimmer:Lighting", lighting.LodDimmer, 0, 1);
			a_visit("fEmissive:Lighting", lighting.Emissive, 0, 20);
			a_visit("fEffect:Lighting", lighting.Effect, 0, 20);
			a_visit("fSky:Lighting", lighting.Sky, 0, 20);
			a_visit("iCelestialColors:Lighting", lighting.CelestialColors, 0, 2);

			a_visit("iHairBSDF:Hair", settings.AdvancedSettings.HairBSDF, 0, 2);
			a_visit("fAzimuthalRoughness:Hair", settings.AdvancedSettings.HairAzimuthalRoughness, 0.05f, 1);
			a_visit("bMaterialOverride:Hair", hair.enabled, 0, 1);
			a_visit("fSmoothness:Hair", hair.smoothness, 0, 1);
			a_visit("fBaseColorMult:Hair", hair.baseColorMult, 0, 10);

			auto& sss = settings.AdvancedSettings.SSSSettings;
			a_visit("bEnabled:SubsurfaceScattering", sss.Enabled, 0, 1);
			a_visit("iSampleCount:SubsurfaceScattering", sss.SampleCount, 1, 4);
			a_visit("fMaxSampleRadius:SubsurfaceScattering", sss.MaxSampleRadius, 0.01f, 64);
			a_visit("bTransmission:SubsurfaceScattering", sss.EnableTransmission, 0, 1);
			a_visit("bMaterialOverride:SubsurfaceScattering", sss.MaterialOverride, 0, 1);
			a_visit("fTransmissionColorR:SubsurfaceScattering", sss.OverrideTransmissionColor.x, 0, 1);
			a_visit("fTransmissionColorG:SubsurfaceScattering", sss.OverrideTransmissionColor.y, 0, 1);
			a_visit("fTransmissionColorB:SubsurfaceScattering", sss.OverrideTransmissionColor.z, 0, 1);
			a_visit("fScatteringColorR:SubsurfaceScattering", sss.OverrideScatteringColor.x, 0, 1);
			a_visit("fScatteringColorG:SubsurfaceScattering", sss.OverrideScatteringColor.y, 0, 1);
			a_visit("fScatteringColorB:SubsurfaceScattering", sss.OverrideScatteringColor.z, 0, 1);
			a_visit("fScale:SubsurfaceScattering", sss.OverrideScale, 0.01f, 1000);
			a_visit("fAnisotropy:SubsurfaceScattering", sss.OverrideAnisotropy, -0.99f, 0.99f);

			a_visit("bEnabled:SHaRC", settings.SHaRCSettings.Enabled, 0, 1);

			auto& di = settings.ReSTIRDI;
			a_visit("bEnabled:ReSTIRDI", di.Enabled, 0, 1);
			a_visit("iMaxHistory:ReSTIRDI", di.MaxHistoryLength, 1, 64);
			a_visit("iSpatialSamples:ReSTIRDI", di.SpatialNumSamples, 0, 8);
			a_visit("fSpatialRadius:ReSTIRDI", di.SpatialSamplingRadius, 1, 64);
			a_visit("bBoilingFilter:ReSTIRDI", di.EnableBoilingFilter, 0, 1);
			a_visit("fBoilingFilterStrength:ReSTIRDI", di.BoilingFilterStrength, 0, 1);
			a_visit("bDiscardInvisible:ReSTIRDI", di.DiscardInvisibleSamples, 0, 1);

			auto& gi = settings.ReSTIRGI;
			a_visit("bEnabled:ReSTIRGI", gi.Enabled, 0, 1);
			a_visit("iResampling:ReSTIRGI", gi.ResamplingMode, 0, 4);
			a_visit("iMaxHistory:ReSTIRGI", gi.MaxHistoryLength, 1, 64);
			a_visit("iMaxAge:ReSTIRGI", gi.MaxReservoirAge, 1, 255);
			a_visit("iBiasCorrection:ReSTIRGI", gi.TemporalBiasCorrection, 0, 2);
			a_visit("iSpatialSamples:ReSTIRGI", gi.SpatialNumSamples, 0, 8);
			a_visit("fSpatialRadius:ReSTIRGI", gi.SpatialSamplingRadius, 1, 64);
			a_visit("bBoilingFilter:ReSTIRGI", gi.EnableBoilingFilter, 0, 1);
			a_visit("fBoilingFilterStrength:ReSTIRGI", gi.BoilingFilterStrength, 0, 1);
			a_visit("bFinalVisibility:ReSTIRGI", gi.EnableFinalVisibility, 0, 1);
			a_visit("bFinalMIS:ReSTIRGI", gi.EnableFinalMIS, 0, 1);
		}
	}

	Config& Config::Get()
	{
		static Config instance;
		return instance;
	}

	void Config::Load()
	{
		std::error_code error;
		if (!std::filesystem::exists(kDefaults, error))
			logger::warn("[Standalone] The settings menu's files are missing, using the built-in defaults");

		m_WriteTime = std::filesystem::last_write_time(kSettings, error);
		Read();
	}

	void Config::Read()
	{
		Entries entries;
		ReadIni(kDefaults, entries);
		ReadIni(kSettings, entries);

		m_Values = GetDefaults();
		ForEachSetting(m_Values, [&](std::string_view a_id, auto& a_value, float a_min, float a_max) {
			const auto entry = entries.find(ToLower(a_id));
			const auto number = entry != entries.end() ? ToNumber(entry->second) : std::nullopt;
			if (!number)
				return;

			using T = std::remove_reference_t<decltype(a_value)>;
			// The menu saves -1 when a list is closed without a choice
			if (std::is_enum_v<T> && *number < 0.0f)
				return;

			const float value = std::clamp(*number, a_min, a_max);
			if constexpr (std::is_same_v<T, bool>)
				a_value = value != 0.0f;
			else if constexpr (std::is_same_v<T, ReSTIRGIBiasCorrection>)
				// The menu counts options, there is no value 2
				a_value = value == 2.0f ? ReSTIRGIBiasCorrection::Raytraced : static_cast<T>(static_cast<int>(value));
			else if constexpr (std::is_enum_v<T>)
				a_value = static_cast<T>(static_cast<int>(value));
			else
				a_value = static_cast<T>(value);
		});

		// The renderer keeps the game from drawing what it replaces, only while it is enabled
		m_Values.settings.Enabled = m_Values.enabled;
	}

	bool Config::Update()
	{
		const auto now = std::chrono::steady_clock::now();
		if (now < m_NextCheck)
			return false;
		m_NextCheck = now + std::chrono::seconds(1);

		// Missing until something is changed in the menu
		std::error_code error;
		const auto writeTime = std::filesystem::last_write_time(kSettings, error);
		if (error || writeTime == m_WriteTime)
			return false;

		m_WriteTime = writeTime;
		Read();
		logger::info("[Standalone] Settings changed, applied");
		return true;
	}
}
