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

		void Create(ID3D11Device* a_device);

		// Trace extent, camera and the fog the game's deferred composite applied to the raster scene
		void UpdateConstants(ID3D11DeviceContext1* a_context, uint2 a_extent);

		void Color(ID3D11DeviceContext1* a_context, ID3DDeviceContextState* a_state, const Inputs& a_inputs);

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

		uint2 m_Extent{};

		winrt::com_ptr<ID3D11Device> m_Device;
		winrt::com_ptr<ID3D11ComputeShader> m_CompositeCS;
		winrt::com_ptr<ID3D11ComputeShader> m_SanitizeCS;
		winrt::com_ptr<ID3D11VertexShader> m_FullscreenVS;
		winrt::com_ptr<ID3D11PixelShader> m_DepthMotionVectorsPS;

		winrt::com_ptr<ID3D11Buffer> m_Constants;
		winrt::com_ptr<ID3D11DepthStencilState> m_DepthState;
		winrt::com_ptr<ID3D11BlendState> m_BlendState;
		winrt::com_ptr<ID3D11RasterizerState> m_RasterizerState;

		Scratch m_CompositeScratch;
		Scratch m_SanitizeScratch;
	};

	winrt::com_ptr<ID3DBlob> CompileShader(const wchar_t* a_file, const char* a_target);
}
