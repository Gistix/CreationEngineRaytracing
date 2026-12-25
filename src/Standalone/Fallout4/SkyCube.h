#pragma once

#include "PCH.h"

// Renders the sky into the engine's reflection cube, which vanilla only fills around water.
namespace Standalone::SkyCube
{
	enum class State
	{
		Pending,  // Faces are missing, keep what was there
		NoSky,    // Interior or hidden sky
		Ready
	};

	// Render thread, before the world is set up. Draws up to two faces per frame.
	void Render(bool a_wanted);

	State GetState();

	ID3D11ShaderResourceView* GetSRV();
}
