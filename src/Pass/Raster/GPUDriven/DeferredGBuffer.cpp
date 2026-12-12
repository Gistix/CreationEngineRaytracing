#include "DeferredGBuffer.h"

namespace Pass::Raster::GPUDriven
{
	void DeferredGBuffer::Execute(nvrhi::ICommandList* commandList)
	{
		if (!m_Context->IsFrameActive())
			return;

		// No clears: the caller merges only where CERT's depth wins against the engine's, every such pixel is written
		m_Context->DrawGBuffer(commandList, false);

		if (m_Context->UsesRecovery())
			m_Context->DrawGBuffer(commandList, true);

		m_Context->ResolveDepth(commandList, m_Context->GetMainDepth(), m_Context->GetSharedDepth(), 1);
	}
}
