#pragma once

#include "Pass/RenderPass.h"
#include "Constants.h"

// A frame can be split into up to three submissions so the host gets each result in time:
//   Early      - Scene::ExecuteEarly, after the game's shadow maps, before volumetric lighting
//                (scene geometry, TLAS, volumetric visibility)
//   ShadowMask - Scene::ExecuteShadowMask, after the z-prepass, before opaque geometry
//   PostOpaque - Scene::Execute, the rest (lighting)
// When the host only calls Execute, all phases run there in node order.
enum class RenderPhase
{
	Early,
	ShadowMask,
	PostOpaque
};

struct RenderNode
{
	RenderNode(bool enabled, const char* name, RenderPhase phase = RenderPhase::PostOpaque) :
		m_Enabled(enabled), m_Name(name), m_Phase(phase) {
	}

	RenderNode(bool enabled, const char* name, eastl::unique_ptr<RenderPass> renderPass, RenderPhase phase = RenderPhase::PostOpaque) :
		m_Enabled(enabled), m_Name(name), m_Phase(phase), m_RenderPass(eastl::move(renderPass)) {
	}

	template<typename T>
	T* GetPass()
	{
		static_assert(eastl::is_base_of_v<RenderPass, T>,
			"T must derive from RenderPass");

		if (!m_RenderPass)
			return nullptr;

		return dynamic_cast<T*>(m_RenderPass.get());
	}

	bool IsActive() const
	{
		return m_Enabled && m_RenderPass && m_RenderPass->IsEnabled();
	}

	void SetEnabled(bool enabled) { 
		m_Enabled = enabled; 
		if (m_RenderPass)
			m_RenderPass->SetEnabled(enabled);
	}

	void ResolutionChanged(uint2 resolution);

	void SettingsChanged(const Settings& settings);

	void Execute(nvrhi::ICommandList* commandList);

	bool m_Enabled = true;
	eastl::string m_Name;
	RenderPhase m_Phase = RenderPhase::PostOpaque;
	eastl::unique_ptr<RenderPass> m_RenderPass;
	eastl::array<bool, Constants::MAX_FRAMES_IN_FLIGHT> m_ExecutedThisFrame = {};
	eastl::array<nvrhi::TimerQueryHandle, Constants::MAX_FRAMES_IN_FLIGHT> m_TimerQueries = {};
	eastl::array<float, Constants::MAX_FRAMES_IN_FLIGHT> m_CpuTimes = {};
};
