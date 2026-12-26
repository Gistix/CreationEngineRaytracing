#pragma once

#include "PCH.h"

namespace Standalone
{
	// Merges the path traced image, depth and motion vectors into the game's targets.
	class Composite
	{
	public:
		struct Inputs
		{
			ID3D11ShaderResourceView* main = nullptr;
			ID3D11ShaderResourceView* depth = nullptr;
			ID3D11ShaderResourceView* motionVectors = nullptr;
		};

		// The color constants are the host's, see GameColor.hlsli
		void Create(ID3D11Device* a_device, ID3D11Buffer* a_colorConstants);

		// Extents, camera and the fog the game's deferred composite applied to the raster scene.
		// While upscaling the traced extent is smaller and has its own jitter.
		void UpdateConstants(ID3D11DeviceContext1* a_context, uint2 a_traceExtent, uint2 a_outputExtent, float2 a_traceJitter);

		void Color(ID3D11DeviceContext1* a_context, ID3DDeviceContextState* a_state, const Inputs& a_inputs);

		// Scene color and motion vectors at the traced extent, for Ray Reconstruction. False if the game's targets are missing.
		bool UpscaleInputs(ID3D11DeviceContext1* a_context, ID3DDeviceContextState* a_state, const Inputs& a_inputs,
			ID3D11UnorderedAccessView* a_color, ID3D11UnorderedAccessView* a_motionVectors);

		// Color for an already upscaled scene
		void UpscaledColor(ID3D11DeviceContext1* a_context, ID3DDeviceContextState* a_state, ID3D11ShaderResourceView* a_upscaled);

		// Without motion vectors only the main depth is written
		void DepthMotionVectors(ID3D11DeviceContext1* a_context, ID3DDeviceContextState* a_state, const Inputs& a_inputs, bool a_motionVectors);

		// Removes non-finite pixels from the final scene, they would stay in the game's auto exposure
		void Sanitize(ID3D11DeviceContext1* a_context, ID3DDeviceContextState* a_state);

	private:
		// The game's targets have no UAV, results are written here and copied back
		struct Scratch
		{
			winrt::com_ptr<ID3D11Texture2D> texture;
			winrt::com_ptr<ID3D11UnorderedAccessView> uav;
		};

		void EnsureScratch(Scratch& a_scratch, ID3D11Texture2D* a_target);

		void Replace(ID3D11DeviceContext1* a_context, ID3DDeviceContextState* a_state, ID3D11ComputeShader* a_shader,
			std::initializer_list<ID3D11ShaderResourceView*> a_srvs, Scratch& a_scratch, ID3D11Texture2D* a_target);

		uint2 m_TraceExtent{};
		uint2 m_OutputExtent{};

		winrt::com_ptr<ID3D11Device> m_Device;
		winrt::com_ptr<ID3D11ComputeShader> m_CompositeCS;
		winrt::com_ptr<ID3D11ComputeShader> m_SanitizeCS;
		winrt::com_ptr<ID3D11ComputeShader> m_UpscaleInputsCS;
		winrt::com_ptr<ID3D11ComputeShader> m_UpscaledColorCS;
		winrt::com_ptr<ID3D11VertexShader> m_FullscreenVS;
		winrt::com_ptr<ID3D11PixelShader> m_DepthMotionVectorsPS;

		winrt::com_ptr<ID3D11Buffer> m_Constants;
		winrt::com_ptr<ID3D11Buffer> m_ColorConstants;
		winrt::com_ptr<ID3D11DepthStencilState> m_DepthState;
		winrt::com_ptr<ID3D11BlendState> m_BlendState;
		winrt::com_ptr<ID3D11RasterizerState> m_RasterizerState;

		Scratch m_CompositeScratch;
		Scratch m_SanitizeScratch;
	};

	winrt::com_ptr<ID3DBlob> CompileShader(const wchar_t* a_file, const char* a_target);
}
