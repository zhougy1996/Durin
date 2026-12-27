#include "Renderers/MeshRendererShared.h"

namespace Durin::RendererPrivate
{
	DURIN_IMPLEMENT_MESH_MATERIAL_SHADER(FStaticMeshVertexShader);
	DURIN_IMPLEMENT_MESH_MATERIAL_SHADER(FSplineMeshVertexShader);

	static const FMeshMaterialShaderPass LocalPasses(*FStaticMeshBatchBinding::StaticType(), FStaticMeshVertexShader::StaticType(), 31);
	static const FMeshMaterialShaderPass SplinePasses(*FSplineMeshBatchBinding::StaticType(), FSplineMeshVertexShader::StaticType(), 31);
}
