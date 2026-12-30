#include "SpecularHitDistanceFill.h"
#include "Renderer.h"
#include "Scene.h"

namespace Pass::Utility
{
	SpecularHitDistanceFill::SpecularHitDistanceFill(Renderer* renderer)
		: RenderPass(renderer)
	{
	}

	void SpecularHitDistanceFill::SettingsChanged(const Settings& settings)
	{
		m_Enabled = settings.GeneralSettings.Mode == Mode::PathTracing && settings.GeneralSettings.Denoiser == Denoiser::DLSS_RR;
	}

	void SpecularHitDistanceFill::CreatePipeline()
	{
		auto device = GetRenderer()->GetDevice();

		nvrhi::BindingLayoutDesc bindingLayoutDesc;
		bindingLayoutDesc.visibility = nvrhi::ShaderType::Compute;
		bindingLayoutDesc.bindings = {
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(0), // Camera
			nvrhi::BindingLayoutItem::Texture_SRV(0),            // HitDistance
			nvrhi::BindingLayoutItem::Texture_SRV(1),            // ClipDepth
			nvrhi::BindingLayoutItem::Texture_SRV(2),            // NormalRoughness
			nvrhi::BindingLayoutItem::Texture_UAV(0)             // Output
		};

		m_BindingLayout = device->createBindingLayout(bindingLayoutDesc);

		// The second step reaches further, between the pixels the first one filled
		static constexpr eastl::array<const wchar_t*, kSteps> stepSizes = { L"1", L"2" };

		for (size_t i = 0; i < kSteps; i++) {
			eastl::vector<DxcDefine> defines = { { L"STEP_SIZE", stepSizes[i] } };

			winrt::com_ptr<IDxcBlob> shaderBlob;
			ShaderUtils::CompileShader(shaderBlob, L"data/shaders/SpecularHitDistanceFill.hlsl", defines, ShaderStage::Compute);

			if (!shaderBlob)
				return;

			auto computeShader = device->createShader({ nvrhi::ShaderType::Compute, "", "Main" }, shaderBlob->GetBufferPointer(), shaderBlob->GetBufferSize());

			if (!computeShader)
				return;

			auto pipelineDesc = nvrhi::ComputePipelineDesc()
				.setComputeShader(computeShader)
				.addBindingLayout(m_BindingLayout);

			m_ComputePipelines[i] = device->createComputePipeline(pipelineDesc);
		}
	}

	void SpecularHitDistanceFill::ResolutionChanged([[maybe_unused]] uint2 resolution)
	{
		m_BindingSetDirty.fill(true);
	}

	void SpecularHitDistanceFill::CheckBindings()
	{
		auto* renderer = GetRenderer();

		uint32_t currentSlot = renderer->GetCurrentSlot();
		if (!m_BindingSetDirty[currentSlot] && m_BindingSets[currentSlot][0])
			return;

		auto& textureManager = renderer->RenderTargetManager();
		auto* renderTargets = renderer->GetRenderTargets();

		auto* hitDistance = textureManager.GetTexture(RenderTarget::RRSpecularHitDist);
		auto* scratch = textureManager.GetTexture(RenderTarget::RRSpecularHitDistScratch);

		for (size_t i = 0; i < kSteps; i++) {
			nvrhi::BindingSetDesc bindingSetDesc;
			bindingSetDesc.bindings = {
				nvrhi::BindingSetItem::ConstantBuffer(0, Scene::GetSingleton()->GetCameraBuffer()),
				nvrhi::BindingSetItem::Texture_SRV(0, i == 0 ? hitDistance : scratch),
				nvrhi::BindingSetItem::Texture_SRV(1, textureManager.GetTexture(RenderTarget::ClipDepth)),
				nvrhi::BindingSetItem::Texture_SRV(2, renderTargets ? renderTargets->normalRoughness.Get() : nullptr),
				nvrhi::BindingSetItem::Texture_UAV(0, i == 0 ? scratch : hitDistance)
			};

			m_BindingSets[currentSlot][i] = renderer->GetDevice()->createBindingSet(bindingSetDesc, m_BindingLayout);
		}

		m_BindingSetDirty[currentSlot] = false;
	}

	void SpecularHitDistanceFill::Execute(nvrhi::ICommandList* commandList)
	{
		if (!m_ComputePipelines[0] || !m_ComputePipelines[1])
			return;

		CheckBindings();

		uint32_t currentSlot = GetRenderer()->GetCurrentSlot();

		auto threadGroupSize = Util::Math::GetDispatchCount(GetRenderer()->GetDynamicResolution(), 8);

		for (size_t i = 0; i < kSteps; i++) {
			nvrhi::ComputeState state;
			state.pipeline = m_ComputePipelines[i];
			state.bindings = { m_BindingSets[currentSlot][i] };
			commandList->setComputeState(state);

			commandList->dispatch(threadGroupSize.x, threadGroupSize.y);
		}
	}
}
