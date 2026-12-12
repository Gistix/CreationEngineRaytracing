#pragma once

#include <PCH.h>

#include "Pass/RenderPass.h"
#include "RasterContext.h"

namespace Pass::Raster::GPUDriven
{
	// The engine's deferred G-buffer (vanilla prepass layout) over the main view's prepass depth, depth EQUAL,
	// into the caller's shared targets; then the main depth is resolved into the caller's shared R32 depth.
	class DeferredGBuffer : public RenderPass
	{
		Context* m_Context;

	public:
		DeferredGBuffer(Renderer* renderer, Context* context) :
			RenderPass(renderer), m_Context(context) {}

		virtual void Execute(nvrhi::ICommandList* commandList) override;
	};
}
