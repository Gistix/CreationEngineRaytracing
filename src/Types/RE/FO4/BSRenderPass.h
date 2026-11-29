#pragma once

namespace RE
{
	// Not defined by CommonLibF4, only the leading members are mapped
	class BSRenderPass
	{
	public:
		// members
		void*             unk00;           // 00
		BSShader*         shader;          // 08
		BSShaderProperty* shaderProperty;  // 10
		BSGeometry*       geometry;        // 18
	};
}