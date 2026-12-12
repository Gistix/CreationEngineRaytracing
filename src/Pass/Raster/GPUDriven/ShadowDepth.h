#pragma once

#include <PCH.h>

#include "Pass/RenderPass.h"
#include "RasterContext.h"

namespace Pass::Raster::GPUDriven
{
	// Sun cascades and spot light shadow maps from the phase 0 culling, resolved into the caller's shadow depth array.
	// The caller copies each RasterShadowView into the engine's shadow target during that light's shadow render.
	class ShadowDepth : public RenderPass
	{
		Context* m_Context;

	public:
		ShadowDepth(Renderer* renderer, Context* context) :
			RenderPass(renderer), m_Context(context) {}

		virtual void Execute(nvrhi::ICommandList* commandList) override;
	};
}
