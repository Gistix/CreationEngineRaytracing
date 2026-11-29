#include "RenderGraph.h"
#include "Renderer.h"

RenderGraph::RenderGraph(Renderer* renderer)
{
	m_Renderer = renderer;
}

void RenderGraph::ResolutionChanged(uint2 resolution)
{
	for (auto& node : m_Nodes)
	{
		node.ResolutionChanged(resolution);
	}
}

void RenderGraph::SettingsChanged(const Settings& settings)
{
	for (auto& node : m_Nodes)
	{
		node.SettingsChanged(settings);
		if (node.IsActive() && node.m_RenderPass)
		{
			node.m_RenderPass->EnsureInitialized();
		}
	}
}

void RenderGraph::Execute(nvrhi::ICommandList* commandList)
{
	for (auto& node : m_Nodes)
	{
		node.Execute(commandList);
	}
}

void RenderGraph::Execute(nvrhi::ICommandList* commandList, RenderPhase phase)
{
	for (auto& node : m_Nodes)
	{
		if (node.m_Phase == phase)
			node.Execute(commandList);
	}
}

bool RenderGraph::HasActiveNodes(RenderPhase phase) const
{
	for (const auto& node : m_Nodes)
	{
		if (node.m_Phase == phase && node.IsActive())
			return true;
	}
	return false;
}

void RenderGraph::ResumeExecution(nvrhi::ICommandList* commandList, uint32_t slot)
{
	for (auto& node : m_Nodes)
	{
		if (node.m_Phase == RenderPhase::Early && node.m_ExecutedThisFrame[slot] && node.m_RenderPass)
			node.m_RenderPass->ResumeExecution(commandList);
	}
}
