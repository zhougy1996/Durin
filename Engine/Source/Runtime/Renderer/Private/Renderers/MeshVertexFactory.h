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
	// Vertex operations only; material policy and pass recording stay with passes.
	class FMeshVertexShaderBinding
	{
	public:
		virtual ~FMeshVertexShaderBinding() = default;
		virtual auto GetRHIShader(bool bRequired = true) const -> FRHIShader* = 0;
		virtual auto GetReflection() const -> const FShaderReflectionData* = 0;
		virtual auto GetAcceptedParameterBindings() const -> std::span<const FMaterialShaderBinding> { return {}; }
		// Runs before recording. Prepare primitive/factory data and return borrowed
		// parameters without binding a pipeline or emitting draw commands. Factory
		// sources own every resource referenced by the returned parameters; the result
		// itself is only a preparation temporary and cannot extend resource lifetime.
		// One primitive/shader pair may share the result across its sections.
		virtual auto Prepare(FRHICommandListImmediate& CommandList,
			const FRHIUniformBufferRange& Transform,
			const FVertexFactoryBinding& Binding) const -> FMeshDrawShaderBindings = 0;

	};

	class FMeshVertexFactoryImplementation
	{
	public:
		virtual ~FMeshVertexFactoryImplementation() = default;
		virtual auto GetType() const -> const FVertexFactoryType& = 0;
		virtual auto GetLayoutKey() const -> FXxHash64 = 0;
		virtual auto SupportsGPUScene() const -> bool { return false; }
		virtual auto GetShaderType(uint32 Pass) const -> FShaderType* = 0;
		virtual auto GetShaderPermutationId(uint32 Pass) const -> uint32 { return 0; }
		// Generated material vertex stages implement only an opted-in factory
		// contract. An equal entry-point name does not establish compatibility.
		virtual auto UsesGeneratedMaterialVertexStage(uint32 Pass) const -> bool
		{ return false; }
		auto GetRuntimeRequestName(uint32 Pass) const -> std::string
		{
			return std::format("MeshVertex.{}.{}.{}", GetType().GetName(), GetLayoutKey().HashValue, Pass);
		}
		virtual auto Supports(uint32 Pass, const FGeometryDrawRange& Draw) const -> bool
		{
			return GetShaderType(Pass) != nullptr
				&& (Draw.Topology == EGeometryTopology::TriangleList || Draw.Topology == EGeometryTopology::LineList);
		}
		virtual auto Resolve(const FMaterialShaders& Shaders, uint32 Pass) const
			-> std::shared_ptr<const FMeshVertexShaderBinding> = 0;
	};

	// Implementations are retained for module lifetime. Contributions must be
	// registered during initialization, before runtime shader inventory freezes.
	RENDERER_API auto RegisterMeshVertexFactory(
		std::shared_ptr<const FMeshVertexFactoryImplementation> Implementation) -> bool;
	RENDERER_API auto FindMeshVertexFactory(FXxHash64 FactoryKey)
		-> std::shared_ptr<const FMeshVertexFactoryImplementation>;
}
