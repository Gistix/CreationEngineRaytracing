#include "Config.h"

#include <fstream>

#include <nlohmann/json.hpp>

namespace Standalone
{
	namespace
	{
		constexpr auto kPath = PLUGIN_FOLDER "/CreationEngineRaytracing.json";

		nlohmann::json ToJson(const dmui::SettingValue& a_value)
		{
			return std::visit([](const auto& value) { return nlohmann::json(value); }, a_value);
		}

		// Empty when the file's value doesn't fit the setting
		std::optional<dmui::SettingValue> FromJson(const dmui::SettingDescriptor& a_setting, const nlohmann::json& a_json)
		{
			std::optional<dmui::SettingValue> value;
			if (std::holds_alternative<dmui::CheckboxSettingControl>(a_setting.control)) {
				if (a_json.is_boolean())
					value = a_json.get<bool>();
			} else if (std::holds_alternative<dmui::SignedSettingControl>(a_setting.control)) {
				if (a_json.is_number_integer())
					value = a_json.get<int64_t>();
			} else if (std::holds_alternative<dmui::DoubleSettingControl>(a_setting.control)) {
				if (a_json.is_number())
					value = a_json.get<double>();
			} else if (const auto* choice = std::get_if<dmui::ChoiceSettingControl>(&a_setting.control)) {
				if (a_json.is_string()) {
					auto name = a_json.get<std::string>();
					if (std::ranges::any_of(choice->options, [&](const auto& option) { return option.value == name; }))
						value = std::move(name);
				}
			}

			if (value)
				value = dmui::NormalizeSettingValue(a_setting, std::move(*value));
			return value;
		}

		// Floats go through the menu and the file as doubles, rounded so 0.1f doesn't become 0.10000000149
		double Widen(float a_value)
		{
			return std::round(static_cast<double>(a_value) * 1e4) / 1e4;
		}
	}

	Config& Config::Get()
	{
		static Config instance;
		return instance;
	}

	Settings Config::DefaultSettings()
	{
		// Calibrated for Fallout 4 by the Community Shaders host
		Settings settings{};
		settings.GeneralSettings.Mode = Mode::PathTracing;
		settings.RaytracingSettings.Bounces = 2;
		settings.LightingSettings.Directional = 2.0f;
		settings.LightingSettings.Point = 2.0f;
		settings.LightingSettings.Emissive = 2.0f;
		settings.LightingSettings.Effect = 2.0f;
		settings.LightingSettings.Sky = 2.0f;
		// Only Community Shaders reads the visibility volume
		settings.VolumetricSettings.Enabled = false;
		return settings;
	}

	template <class T>
	T Config::Read(Accessor<T> a_access)
	{
		std::scoped_lock lock(m_Mutex);
		return a_access(m_Values);
	}

	template <class T>
	void Config::Write(Accessor<T> a_access, T a_value)
	{
		std::scoped_lock lock(m_Mutex);
		a_access(m_Values) = a_value;
		m_Changed = true;
	}

	std::function<bool()> Config::When(Accessor<bool> a_access)
	{
		return [this, a_access] { return Read(a_access); };
	}

	void Config::Group(const char* a_id, const char* a_label)
	{
		auto& group = m_Groups.emplace_back();
		group.id = a_id;
		group.label = a_label;
	}

	dmui::SettingDescriptor& Config::Add(const char* a_id, const char* a_label, const char* a_description, dmui::SettingControl a_control, dmui::SettingBinding a_binding)
	{
		auto& setting = m_Groups.back().settings.emplace_back();
		setting.id = a_id;
		setting.label = a_label;
		setting.description = a_description;
		setting.control = std::move(a_control);
		setting.binding = std::move(a_binding);
		setting.defaultValue = setting.binding.get();
		setting.onEdit = [this](const dmui::SettingEditEvent& event) { m_SavePending |= event.completed; };
		return setting;
	}

	dmui::SettingDescriptor& Config::Toggle(const char* a_id, const char* a_label, const char* a_description, Accessor<bool> a_access)
	{
		return Add(a_id, a_label, a_description, dmui::CheckboxSettingControl{},
			dmui::BindSetting(
				[this, a_access] { return Read(a_access); },
				[this, a_access](bool value) { Write(a_access, value); return value; }));
	}

	dmui::SettingDescriptor& Config::Integer(const char* a_id, const char* a_label, const char* a_description, Accessor<int> a_access, int a_min, int a_max)
	{
		dmui::SignedSettingControl control;
		control.range = dmui::NumericSettingRange<int64_t>{ a_min, a_max };

		return Add(a_id, a_label, a_description, std::move(control),
			dmui::BindSetting(
				[this, a_access] { return static_cast<int64_t>(Read(a_access)); },
				[this, a_access](int64_t value) { Write(a_access, static_cast<int>(value)); return value; }));
	}

	dmui::SettingDescriptor& Config::Float(const char* a_id, const char* a_label, const char* a_description, Accessor<float> a_access, float a_min, float a_max)
	{
		dmui::DoubleSettingControl control;
		control.range = dmui::NumericSettingRange<double>{ Widen(a_min), Widen(a_max) };
		control.format = "%.2f";

		return Add(a_id, a_label, a_description, std::move(control),
			dmui::BindSetting(
				[this, a_access] { return Widen(Read(a_access)); },
				[this, a_access](double value) { Write(a_access, static_cast<float>(value)); return Widen(static_cast<float>(value)); }));
	}

	template <class E>
	dmui::SettingDescriptor& Config::Choice(const char* a_id, const char* a_label, const char* a_description, Accessor<E> a_access, std::vector<Option<E>> a_options)
	{
		dmui::ChoiceSettingControl control;
		for (const auto& option : a_options)
			control.options.push_back({ std::string(magic_enum::enum_name(option.value)), option.label, {}, true });

		return Add(a_id, a_label, a_description, std::move(control),
			dmui::BindSetting(
				[this, a_access] { return std::string(magic_enum::enum_name(Read(a_access))); },
				[this, a_access, options = std::move(a_options)](std::string name) {
					for (const auto& option : options) {
						if (magic_enum::enum_name(option.value) == name)
							Write(a_access, option.value);
					}
					return std::string(magic_enum::enum_name(Read(a_access)));
				}));
	}

	// Path to a setting inside Values
#define FIELD(path) [](Values& v) -> auto& { return v.path; }
#define CERT(path) FIELD(settings.path)

	Config::Config()
	{
		Group("general", "General");
		Toggle("Enabled", "Path Tracing", "Replaces the game's lighting with path tracing.", FIELD(enabled));
		Choice<PTCullMode>("RasterCull", "Raster Cull", "Skips the raster draws path tracing replaces.", CERT(ExperimentalSettings.PathTracingCull), {
			{ PTCullMode::Disabled, "Disabled" },
			{ PTCullMode::Enabled, "Enabled" },
			{ PTCullMode::Full, "Full" } });
		Choice<GodrayMode>("Godrays", "Volumetric Lighting", "The game's own godrays while Raster Cull is on, they aren't ray traced. Unshadowed is faster but shines through objects, Shadowed also draws the sun shadows they need.", FIELD(godrays), {
			{ GodrayMode::Disabled, "Disabled" },
			{ GodrayMode::Unshadowed, "Unshadowed" },
			{ GodrayMode::Shadowed, "Shadowed" } })
			.isVisible = [this] { return Read<PTCullMode>(CERT(ExperimentalSettings.PathTracingCull)) != PTCullMode::Disabled; };

		Group("gpu-driven-raster", "GPU Driven Renderer");
		Toggle("GPUDrivenRaster", "GPU Driven Renderer", "Experimental. Draws most of the game's opaque geometry on the GPU instead of the game's own draws. Only used while Path Tracing is off.", FIELD(raster));
		Toggle("GPUDrivenOcclusion", "Occlusion Culling", "Skips objects hidden behind others.", FIELD(rasterSettings.OcclusionCulling)).isVisible = When(FIELD(raster));

		Group("home-advanced", "Advanced");
		Toggle("ShaderExecutionReordering", "Shader Execution Reordering", "Groups similar rays for speed, on GPUs that support it.", CERT(AdvancedSettings.ShaderExecutionReordering));
		Toggle("UseRayQuery", "Use Ray Query", "Traces from compute shaders. Ignored while Shader Execution Reordering is active. Needs a restart.", FIELD(renderer.UseRayQuery));

		Group("debug", "Debug");
		Choice<TimingMode>("Timings", "Timings", "Writes the CPU and GPU time of each pass to CreationEngineRaytracing.log every frame. Extended adds the scene update.", CERT(DebugSettings.Timings), {
			{ TimingMode::Disabled, "Disabled" },
			{ TimingMode::Standard, "Standard" },
			{ TimingMode::Extended, "Extended" } });
		Toggle("ValidationLayer", "Validation Layer", "Checks rendering calls for errors, slow. Needs a restart.", FIELD(renderer.ValidationLayer));

		Group("path-tracing", "General");
		Integer("Bounces", "Bounces", "Maximum indirect bounces per path.", CERT(RaytracingSettings.Bounces), 1, 8);
		Integer("SamplesPerPixel", "Samples Per Pixel", "Paths traced per pixel each frame.", CERT(RaytracingSettings.SamplesPerPixel), 1, 16);
		Choice<RussianRoulette>("RussianRoulette", "Russian Roulette", "Ends unimportant paths early.", CERT(RaytracingSettings.RussianRoulette), {
			{ RussianRoulette::Disabled, "Disabled" },
			{ RussianRoulette::Standard, "Standard" },
			{ RussianRoulette::Enhanced, "Enhanced" } });
		Choice<Denoiser>("Denoiser", "Denoiser", "DLSS Ray Reconstruction needs an RTX GPU. Accumulation is for still screenshots.", CERT(GeneralSettings.Denoiser), {
			{ Denoiser::None, "None" },
			{ Denoiser::NRD_Reblur, "NRD Reblur" },
			{ Denoiser::NRD_Relax, "NRD Relax" },
			{ Denoiser::DLSS_RR, "DLSS Ray Reconstruction" },
			{ Denoiser::Accumulation, "Accumulation" } });
		Choice<Upscaling>("Upscaling", "Upscaling", "Path traces at a lower resolution, the rest of the game stays native.", FIELD(upscaling), {
			{ Upscaling::Native, "Native (DLAA)" },
			{ Upscaling::Quality, "Quality" },
			{ Upscaling::Balanced, "Balanced" },
			{ Upscaling::Performance, "Performance" },
			{ Upscaling::UltraPerformance, "Ultra Performance" } })
			.isVisible = [this] { return Read<Denoiser>(CERT(GeneralSettings.Denoiser)) == Denoiser::DLSS_RR; };
		Choice<ReconstructionModel>("ReconstructionModel", "DLSS Model", "Ray Reconstruction model. Default lets DLSS choose, the others differ in quality and speed.", FIELD(reconstructionModel), {
			{ ReconstructionModel::Default, "Default" },
			{ ReconstructionModel::D, "Preset D" },
			{ ReconstructionModel::E, "Preset E" },
			{ ReconstructionModel::F, "Preset F" } })
			.isVisible = [this] { return Read<Denoiser>(CERT(GeneralSettings.Denoiser)) == Denoiser::DLSS_RR; };

		Group("advanced", "Advanced");
		Toggle("StablePlanes", "Stable Planes", "Separates mirror reflections and refractions for the denoiser.", CERT(AdvancedSettings.StablePlanes));

		Group("material", "Material");
		Float("RoughnessMin", "Roughness Min", "", CERT(MaterialSettings.Roughness.x), 0.0f, 1.0f);
		Float("RoughnessMax", "Roughness Max", "", CERT(MaterialSettings.Roughness.y), 0.0f, 1.0f);
		Float("MetalnessMin", "Metalness Min", "", CERT(MaterialSettings.Metalness.x), 0.0f, 1.0f);
		Float("MetalnessMax", "Metalness Max", "", CERT(MaterialSettings.Metalness.y), 0.0f, 1.0f);
		Choice<DiffuseBRDF>("DiffuseBRDF", "Diffuse BRDF", "", CERT(AdvancedSettings.DiffuseBRDF), {
			{ DiffuseBRDF::Lambert, "Lambert" },
			{ DiffuseBRDF::Burley, "Burley" },
			{ DiffuseBRDF::OrenNayar, "Oren-Nayar" },
			{ DiffuseBRDF::Gotanda, "Gotanda" },
			{ DiffuseBRDF::Chan, "Chan" } });

		Group("lighting", "Lighting");
		Float("Directional", "Directional Strength", "Sun and moon light.", CERT(LightingSettings.Directional), 0.0f, 20.0f);
		Float("Point", "Point Strength", "Point and spot lights.", CERT(LightingSettings.Point), 0.0f, 20.0f);
		Toggle("LodDimmer", "LOD Dimmer", "Dims distant lights like the game does.", CERT(LightingSettings.LodDimmer));
		Float("Emissive", "Emissive Strength", "Glowing surfaces.", CERT(LightingSettings.Emissive), 0.0f, 20.0f);
		Float("Effect", "Effect Strength", "Effect meshes, such as fire.", CERT(LightingSettings.Effect), 0.0f, 20.0f);
		Float("Sky", "Sky Strength", "Light from the sky.", CERT(LightingSettings.Sky), 0.0f, 20.0f);

		Group("hair", "Hair");
		Choice<HairBSDF>("HairBSDF", "Hair BSDF", "", CERT(AdvancedSettings.HairBSDF), {
			{ HairBSDF::None, "None" },
			{ HairBSDF::ChiangBSDF, "Chiang BSDF" },
			{ HairBSDF::FarFieldBCSDF, "Far Field BCSDF" } });
		Float("HairAzimuthalRoughness", "Hair Azimuthal Roughness", "Highlight width across the strands.", CERT(AdvancedSettings.HairAzimuthalRoughness), 0.05f, 1.0f)
			.isVisible = [this] { return Read<HairBSDF>(CERT(AdvancedSettings.HairBSDF)) == HairBSDF::ChiangBSDF; };
		const auto hairBSDF = [this] { return Read<HairBSDF>(CERT(AdvancedSettings.HairBSDF)) != HairBSDF::None; };
		const auto hairOverride = [hairBSDF, enabled = When(FIELD(hairOverride.enabled))] { return hairBSDF() && enabled(); };
		Toggle("HairMaterialOverride", "Material Override", "Replaces the smoothness and scales the color of the game's hair materials.", FIELD(hairOverride.enabled)).isVisible = hairBSDF;
		Float("HairSmoothness", "Smoothness", "Higher values make sharper highlights.", FIELD(hairOverride.smoothness), 0.0f, 1.0f).isVisible = hairOverride;
		Float("HairBaseColorMult", "Hair Base Color Multiplier", "Brightens or darkens the hair color.", FIELD(hairOverride.baseColorMult), 0.0f, 10.0f).isVisible = hairOverride;

		Group("subsurface-scattering", "Subsurface Scattering");
		Toggle("SubsurfaceScattering", "Subsurface Scattering", "Traced subsurface scattering on skin.", CERT(AdvancedSettings.SSSSettings.Enabled));
		const auto sss = When(CERT(AdvancedSettings.SSSSettings.Enabled));
		const auto sssOverride = [sss, enabled = When(CERT(AdvancedSettings.SSSSettings.MaterialOverride))] { return sss() && enabled(); };
		Integer("SSSSampleCount", "Sample Count", "Higher values are less noisy but slower.", CERT(AdvancedSettings.SSSSettings.SampleCount), 1, 4).isVisible = sss;
		Float("SSSMaxSampleRadius", "Max Sample Radius", "How far light can spread under the skin.", CERT(AdvancedSettings.SSSSettings.MaxSampleRadius), 0.01f, 64.0f).isVisible = sss;
		Toggle("SSSTransmission", "Transmission", "Lets light through thin parts, such as ears.", CERT(AdvancedSettings.SSSSettings.EnableTransmission)).isVisible = sss;
		Toggle("SSSMaterialOverride", "Material Override", "Replaces each material's scattering with the values below.", CERT(AdvancedSettings.SSSSettings.MaterialOverride)).isVisible = sss;
		Float("SSSTransmissionColorR", "Transmission Color Red", "", CERT(AdvancedSettings.SSSSettings.OverrideTransmissionColor.x), 0.0f, 1.0f).isVisible = sssOverride;
		Float("SSSTransmissionColorG", "Transmission Color Green", "", CERT(AdvancedSettings.SSSSettings.OverrideTransmissionColor.y), 0.0f, 1.0f).isVisible = sssOverride;
		Float("SSSTransmissionColorB", "Transmission Color Blue", "", CERT(AdvancedSettings.SSSSettings.OverrideTransmissionColor.z), 0.0f, 1.0f).isVisible = sssOverride;
		Float("SSSScatteringColorR", "Scattering Color Red", "", CERT(AdvancedSettings.SSSSettings.OverrideScatteringColor.x), 0.0f, 1.0f).isVisible = sssOverride;
		Float("SSSScatteringColorG", "Scattering Color Green", "", CERT(AdvancedSettings.SSSSettings.OverrideScatteringColor.y), 0.0f, 1.0f).isVisible = sssOverride;
		Float("SSSScatteringColorB", "Scattering Color Blue", "", CERT(AdvancedSettings.SSSSettings.OverrideScatteringColor.z), 0.0f, 1.0f).isVisible = sssOverride;
		Float("SSSScale", "Scale", "Scattering distance multiplier.", CERT(AdvancedSettings.SSSSettings.OverrideScale), 0.01f, 1000.0f).isVisible = sssOverride;
		Float("SSSAnisotropy", "Anisotropy", "Negative values scatter light backward, positive values forward.", CERT(AdvancedSettings.SSSSettings.OverrideAnisotropy), -0.99f, 0.99f).isVisible = sssOverride;

		Group("sharc", "SHaRC");
		Toggle("SHaRC", "SHaRC", "Radiance cache for the later bounces.", CERT(SHaRCSettings.Enabled));

		Group("restir-di", "ReSTIR DI");
		Toggle("ReSTIRDI", "ReSTIR DI", "Reuses point and spot light samples across pixels and frames on directly visible surfaces.", CERT(ReSTIRDI.Enabled));
		const auto restirDI = When(CERT(ReSTIRDI.Enabled));
		Integer("ReSTIRDIMaxHistory", "Max History Length", "Higher values are smoother but react slower to lighting changes.", CERT(ReSTIRDI.MaxHistoryLength), 1, 64).isVisible = restirDI;
		Integer("ReSTIRDISpatialSamples", "Spatial Samples", "Neighboring pixels reused each frame.", CERT(ReSTIRDI.SpatialNumSamples), 0, 8).isVisible = restirDI;
		Float("ReSTIRDISpatialRadius", "Spatial Radius", "Reuse distance in pixels.", CERT(ReSTIRDI.SpatialSamplingRadius), 1.0f, 64.0f).isVisible = restirDI;
		Toggle("ReSTIRDIBoilingFilter", "Boiling Filter", "Removes overly bright samples before they spread.", CERT(ReSTIRDI.EnableBoilingFilter)).isVisible = restirDI;
		Float("ReSTIRDIBoilingFilterStrength", "Boiling Filter Strength", "", CERT(ReSTIRDI.BoilingFilterStrength), 0.0f, 1.0f).isVisible = restirDI;
		Toggle("ReSTIRDIDiscardInvisible", "Discard Shadowed Samples", "Less noise in shadows, but darkens around shadow edges.", CERT(ReSTIRDI.DiscardInvisibleSamples)).isVisible = restirDI;

		Group("restir-gi", "ReSTIR GI");
		Toggle("ReSTIRGI", "ReSTIR GI", "Reuses indirect light samples across pixels and frames.", CERT(ReSTIRGI.Enabled));
		const auto restirGI = When(CERT(ReSTIRGI.Enabled));
		Choice<ReSTIRGIResamplingMode>("ReSTIRGIResampling", "Resampling", "Where samples are reused from.", CERT(ReSTIRGI.ResamplingMode), {
			{ ReSTIRGIResamplingMode::None, "None" },
			{ ReSTIRGIResamplingMode::Temporal, "Temporal" },
			{ ReSTIRGIResamplingMode::Spatial, "Spatial" },
			{ ReSTIRGIResamplingMode::TemporalAndSpatial, "Temporal and Spatial" },
			{ ReSTIRGIResamplingMode::FusedSpatiotemporal, "Fused Spatiotemporal" } }).isVisible = restirGI;
		Integer("ReSTIRGIMaxHistory", "Max History Length", "Higher values are smoother but react slower to lighting changes.", CERT(ReSTIRGI.MaxHistoryLength), 1, 64).isVisible = restirGI;
		Integer("ReSTIRGIMaxAge", "Max Sample Age", "Frames a sample can be reused for before it is dropped.", CERT(ReSTIRGI.MaxReservoirAge), 1, 255).isVisible = restirGI;
		Choice<ReSTIRGIBiasCorrection>("ReSTIRGIBiasCorrection", "Bias Correction", "Ray Traced is the most accurate around corners, but costs extra rays.", CERT(ReSTIRGI.TemporalBiasCorrection), {
			{ ReSTIRGIBiasCorrection::Off, "Off" },
			{ ReSTIRGIBiasCorrection::Basic, "Basic" },
			{ ReSTIRGIBiasCorrection::Raytraced, "Ray Traced" } }).isVisible = restirGI;
		Integer("ReSTIRGISpatialSamples", "Spatial Samples", "Neighboring pixels reused each frame.", CERT(ReSTIRGI.SpatialNumSamples), 0, 8).isVisible = restirGI;
		Float("ReSTIRGISpatialRadius", "Spatial Radius", "Reuse distance in pixels.", CERT(ReSTIRGI.SpatialSamplingRadius), 1.0f, 64.0f).isVisible = restirGI;
		Toggle("ReSTIRGIBoilingFilter", "Boiling Filter", "Removes overly bright samples before they spread.", CERT(ReSTIRGI.EnableBoilingFilter)).isVisible = restirGI;
		Float("ReSTIRGIBoilingFilterStrength", "Boiling Filter Strength", "", CERT(ReSTIRGI.BoilingFilterStrength), 0.0f, 1.0f).isVisible = restirGI;
		Toggle("ReSTIRGIFinalVisibility", "Final Visibility", "Traces a ray to the selected sample. Without it, light leaks around corners.", CERT(ReSTIRGI.EnableFinalVisibility)).isVisible = restirGI;
		Toggle("ReSTIRGIFinalMIS", "Final MIS", "Sharper but noisier reflections on glossy surfaces.", CERT(ReSTIRGI.EnableFinalMIS)).isVisible = restirGI;
	}

#undef CERT
#undef FIELD

	void Config::Load()
	{
		nlohmann::json json = nlohmann::json::object();
		if (std::ifstream file(kPath); file) {
			json = nlohmann::json::parse(file, nullptr, false);
			if (!json.is_object()) {
				logger::error("[Standalone] {} is not valid JSON, using the defaults", kPath);
				json = nlohmann::json::object();
			}
		} else {
			logger::info("[Standalone] {} not found, using the defaults", kPath);
		}

		for (auto& group : m_Groups) {
			for (auto& setting : group.settings) {
				auto value = setting.defaultValue;
				if (const auto it = json.find(setting.id); it != json.end()) {
					if (auto loaded = FromJson(setting, *it))
						value = std::move(*loaded);
					else
						logger::warn("[Standalone] {} has an invalid value, using the default", setting.id);
				}
				setting.binding.set(std::move(value));
			}
		}
	}

	bool Config::SaveEdits()
	{
		if (!std::exchange(m_SavePending, false))
			return true;

		nlohmann::json json = nlohmann::json::object();
		for (const auto& group : m_Groups) {
			for (const auto& setting : group.settings)
				json[setting.id] = ToJson(setting.binding.get());
		}

		std::ofstream file(kPath, std::ios::trunc);
		file << json.dump(4) << '\n';
		file.close();
		if (!file) {
			logger::error("[Standalone] Could not write {}", kPath);
			return false;
		}

		return true;
	}

	Config::Values Config::Snapshot()
	{
		Values values;
		{
			std::scoped_lock lock(m_Mutex);
			values = m_Values;
		}

		auto& settings = values.settings;
		for (auto* range : { &settings.MaterialSettings.Roughness, &settings.MaterialSettings.Metalness }) {
			if (range->x > range->y)
				std::swap(range->x, range->y);
		}
		settings.ReSTIRGI.SpatialBiasCorrection = settings.ReSTIRGI.TemporalBiasCorrection;
		settings.ExperimentalSettings.GodrayShadows = values.godrays == GodrayMode::Shadowed;

		// Nothing may be culled from the raster scene while path tracing is off
		values.raster = values.raster && !values.enabled;
		values.rasterSettings.Enabled = values.raster;
		if (!values.enabled) {
			settings.Enabled = values.raster;
			settings.ExperimentalSettings.PathTracingCull = PTCullMode::Disabled;
		}
		if (values.raster) {
			settings.GeneralSettings.Mode = Mode::None;
			settings.GeneralSettings.Denoiser = Denoiser::None;
		}
		return values;
	}
}
