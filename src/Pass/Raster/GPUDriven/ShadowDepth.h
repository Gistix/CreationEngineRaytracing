#pragma once

#include <PCH.h>

#include "Pass/RenderPass.h"
#include "RasterContext.h"

namespace Pass::Raster::GPUDriven
{
	// Sun cascades and spot light shadow maps from the phase 0 culling
	class ShadowDepth : public RenderPass
	{
		Context* m_Context;

	public:
		ShadowDepth(Renderer* renderer, Context* context) :
			RenderPass(renderer), m_Context(context) {}

		virtual void Execute(nvrhi::ICommandList* commandList) override;
	};

	// Copies the maps drawn into CERT's shadow depth to the caller's shared array. The caller copies each
	// RasterShadowView into the engine's shadow target during that light's shadow render. The sun's cascades skip both
	// when they go into the engine's array, a plain copy.
	class ShadowResolve : public RenderPass
	{
		Context* m_Context;

	public:
		ShadowResolve(Renderer* renderer, Context* context) :
			RenderPass(renderer), m_Context(context) {}

		virtual void Execute(nvrhi::ICommandList* commandList) override;
	};
}
