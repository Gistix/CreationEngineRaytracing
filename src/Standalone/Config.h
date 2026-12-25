#pragma once

#include "PCH.h"

#include "Types/Settings.h"

#include <DearModdingUI/Client.h>

#include <map>

namespace Standalone
{
	// Volumetric lighting while the raster scene is culled, which would otherwise empty its shadow cascades
	enum class GodrayMode
	{
		Disabled,
		Unshadowed,
		Shadowed
	};

	// Trace resolution of DLSS Ray Reconstruction, which upscales to the game's
	enum class Upscaling
	{
		Native,
		Quality,
		Balanced,
		Performance,
		UltraPerformance
	};

	// Ray Reconstruction model, named after NVIDIA's presets
	enum class ReconstructionModel
	{
		Default,
		D,
		E,
		F
	};

	// Settings of the standalone host. One table of descriptors drives both the file and the menu.
	class Config
	{
	public:
		// The part of Community Shaders' Hair Specular that path tracing reads
		struct HairOverride
		{
			bool enabled = true;
			float smoothness = 0.7f;
			float baseColorMult = 1.0f;
		};

		struct Values
		{
			bool enabled = true;
			GodrayMode godrays = GodrayMode::Shadowed;
			Upscaling upscaling = Upscaling::Native;
			ReconstructionModel reconstructionModel = ReconstructionModel::Default;
			HairOverride hairOverride;
			RendererSettings renderer;  // Only read at launch
			Settings settings = DefaultSettings();
		};

		static Config& Get();

		void Load();

		// Writes the file if an edit finished in the menu since the last call
		bool SaveEdits();

		// Copy for the render thread, with everything the menu can't leave inconsistent resolved
		Values Snapshot();

		// True once after every change
		bool ConsumeChanges() { return m_Changed.exchange(false); }

		std::vector<dmui::SettingGroup>& Groups() { return m_Groups; }

	private:
		Config();

		static Settings DefaultSettings();

		template <class T>
		using Accessor = T& (*)(Values&);

		template <class E>
		struct Option
		{
			E value;
			const char* label;
		};

		void Group(const char* a_id, const char* a_label);

		dmui::SettingDescriptor& Add(const char* a_id, const char* a_label, const char* a_description, dmui::SettingControl a_control, dmui::SettingBinding a_binding);

		dmui::SettingDescriptor& Toggle(const char* a_id, const char* a_label, const char* a_description, Accessor<bool> a_access);
		dmui::SettingDescriptor& Integer(const char* a_id, const char* a_label, const char* a_description, Accessor<int> a_access, int a_min, int a_max);
		dmui::SettingDescriptor& Float(const char* a_id, const char* a_label, const char* a_description, Accessor<float> a_access, float a_min, float a_max);

		template <class E>
		dmui::SettingDescriptor& Choice(const char* a_id, const char* a_label, const char* a_description, Accessor<E> a_access, std::vector<Option<E>> a_options);

		template <class T>
		T Read(Accessor<T> a_access);

		template <class T>
		void Write(Accessor<T> a_access, T a_value);

		std::function<bool()> When(Accessor<bool> a_access);

		std::mutex m_Mutex;
		Values m_Values;
		std::atomic<bool> m_Changed = true;

		std::vector<dmui::SettingGroup> m_Groups;
		bool m_SavePending = false;
	};
}
