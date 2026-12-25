#pragma once

#include "PCH.h"

// Keeps the sky in the engine's reflection cube, which vanilla only fills around water.
namespace Standalone::SkyCube
{
	// Once the game data is loaded
	void Install();

	ID3D11ShaderResourceView* GetSRV();
}
