#pragma once

#include "CoreMinimal.h"
#include "RHIResources.h"

#include "RendererAPI.h"
#include "VertexFactory.h"
#include "GeometrySubmission.h"
#include "Renderers/SurfaceMaterial.h"
#include "Shader/MaterialShader.h"
#include "Shader/ShaderCompilerCore.h"

namespace Durin::RendererPrivate
{
	class FMeshVertexFactoryImplementation
	{
	public:
		virtual ~FMeshVertexFactoryImplementation() = default;
		virtual auto GetType() const -> const FVertexFactoryType& = 0;
		virtual auto GetLayoutKey() const -> FXxHash64 = 0;
		virtual auto SupportsGPUScene() const -> bool { return false; }
		// The published binding and draw arguments must be independent of the view.
		virtual auto SupportsCachingMeshDrawCommands() const -> bool { return false; }
		virtual auto GetShaderType(uint32 Pass) const -> FShaderType* = 0;
		virtual auto GetShaderPermutationId(uint32 Pass) const -> uint32 { return 0; }
		virtual auto Supports(uint32 Pass, const FGeometryDrawRange& Draw) const -> bool
		{
			return GetShaderType(Pass) != nullptr
				&& (Draw.Topology == EGeometryTopology::TriangleList || Draw.Topology == EGeometryTopology::LineList);
		}
	};

	// Implementations are retained for module lifetime.
	RENDERER_API auto RegisterMeshVertexFactory(
		std::shared_ptr<const FMeshVertexFactoryImplementation> Implementation) -> bool;
	RENDERER_API auto FindMeshVertexFactory(FXxHash64 FactoryKey)
		-> std::shared_ptr<const FMeshVertexFactoryImplementation>;
}
