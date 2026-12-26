#pragma once

#include "PCH.h"

#include "Standalone/RayReconstruction.h"
#include "Types/Settings.h"

namespace Standalone
{
	// Settings of standalone Skyrim. The menu belongs to MCM Helper, which keeps them in an ini.
	// tools/skyrim_mcm.py generates the menu and its defaults.
	class Config
	{
	public:
		struct HairOverride
		{
			bool enabled = true;
			float smoothness = 0.7f;
			float baseColorMult = 1.0f;
		};

		struct Values
		{
			bool enabled = true;
			// Follows Community Shaders' linear lighting
			bool linearLighting = false;
			Upscaling upscaling = Upscaling::Native;
			ReconstructionModel reconstructionModel = ReconstructionModel::Default;
			HairOverride hairOverride;
			Settings settings;
			// Only read when the game starts
			RendererSettings renderer;
		};

		static Config& Get();

		void Load();

		// True if the file changed since the last call, checks it once a second
		bool Update();

		const Values& GetValues() const { return m_Values; }

	private:
		void Read();

		Values m_Values;
		std::filesystem::file_time_type m_WriteTime{};
		std::chrono::steady_clock::time_point m_NextCheck{};
	};
}
