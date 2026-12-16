#pragma once

#include "CoreMinimal.h"
#include "Renderers/MaterialShaderInputs.h"
#include "Renderers/RenderStageTimings.h"
#include "Materials/MaterialShaderMap.h"
#include "Renderers/MeshVertexFactory.h"

#include "Renderers/MeshRenderingCommon.h"
#include "Renderers/SurfaceMaterial.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "Renderers/ViewPreparationMath.h"
#include "Renderers/DirectionalShadowView.h"

#include "Renderers/RendererResourceDiagnostics.h"
#include "Resources/DefaultTextureResources.h"
#include "Resources/EnvironmentLightingResources.h"
#include "Resources/RendererResourceCoordinator.h"
#include "Resources/RenderTargetLayouts.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "Math/Operations.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "Scene.h"
#include "SceneView.h"
#include "Shader/Shader.h"
#include "Shader/MaterialShader.h"
#include "Shader/ShaderCompilerCore.h"
#include "StaticMesh/StaticMeshResources.h"
#include "StaticMesh/LocalVertexFactory.h"

namespace Durin::RendererPrivate
{
    class FLocalVFParameterOwner {
    public:
        BEGIN_SHADER_PARAMETERS(FLocalVFParameterOwner)
#include "Material/GPUSceneParameters.inl"
        END_SHADER_PARAMETERS();
        static auto GetParametersMetadata() -> const FShaderParametersMetadata*
        { return GetShaderParametersMetadataOrNull<FLocalVFParameterOwner>(); }
    };
    class FSplineVFParameterOwner {
    public:
        BEGIN_SHADER_PARAMETERS(FSplineVFParameterOwner)
#include "Material/GPUSceneParameters.inl"
#include "Material/SplineParameters.inl"
        END_SHADER_PARAMETERS();
        static auto GetParametersMetadata() -> const FShaderParametersMetadata*
        { return GetShaderParametersMetadataOrNull<FSplineVFParameterOwner>(); }
    };
	inline auto GetLocalVertexFactoryShaderType() -> const FVertexFactoryType&
	{
		static const FVertexFactoryType Type("LocalVertexFactory",
			EVertexFactoryFlags::SupportsPSOPrecaching | EVertexFactoryFlags::SupportsPositionOnly,
			&FLocalVertexFactory::GetPSOPrecacheVertexFetchElements,
			{.ShaderModules = {"VertexFactory.LocalVertexFactory"}, .MaterialEntryInclude = "VertexFactory/LocalMaterialEntry.slang",
             .ParametersMetadata = FLocalVFParameterOwner::GetParametersMetadata()});
		return Type;
	}

	inline auto GetSplineVertexFactoryShaderType() -> const FVertexFactoryType&
	{
		static const FVertexFactoryType Type("SplineVertexFactory",
			EVertexFactoryFlags::SupportsPSOPrecaching | EVertexFactoryFlags::SupportsPositionOnly,
			&FLocalVertexFactory::GetPSOPrecacheVertexFetchElements,
			{.ShaderModules = {"VertexFactory.LocalVertexFactory", "VertexFactory.SplineMeshVertexFactory"}, .MaterialEntryInclude = "VertexFactory/SplineMaterialEntry.slang",
			 .ModifyEnvironment = [](const FShaderPermutationParameters&, FShaderCompileOptions& O) {
				if (!std::ranges::any_of(O.Macros, [](const auto& M) { return M.Name == "DURIN_SPLINE_MESH"; })) O.Macros.emplace_back("DURIN_SPLINE_MESH", "1");
			 }, .ParametersMetadata = FSplineVFParameterOwner::GetParametersMetadata()});
		return Type;
	}


	inline constexpr uint32 MaterialMeshPassForward = 0;
	inline constexpr uint32 MaterialMeshPassGBuffer = 1;
	inline constexpr uint32 MaterialMeshPassShadow = 2;

	struct FMeshVertexBindingLayout
	{
		std::vector<FShaderParameterBinding> Factory;
		FCompiledSurfaceBindingLayout Surface;

		FMeshVertexBindingLayout() = default;
		FMeshVertexBindingLayout(std::span<const FShaderParameterBinding> Parameters,
			std::span<const FMaterialShaderBinding> Accepted)
		{
			for (const auto& Parameter : Parameters)
				if (Parameter.OwnerName == "VertexFactory" && Parameter.Scope == EShaderParameterBindingScope::Draw)
					Factory.push_back(Parameter);

			std::vector<FMaterialShaderBinding> Remaining;
			for (const auto& Binding : Accepted)
			{
				const auto Slot = std::ranges::find_if(Factory, [&](const auto& Field) {
					return Field.SetIndex == Binding.SetIndex && Field.BindingIndex == Binding.BindingIndex;
				});
				if (Slot == Factory.end())
				{
					if (Binding.OwnerName == "VertexFactory" && Binding.Scope == EShaderParameterBindingScope::Draw) return;
					Remaining.push_back(Binding);
				}
				else if (Binding.OwnerName != Slot->OwnerName || Binding.Scope != Slot->Scope
					|| Binding.Name != Slot->Name || Binding.RuntimeType != Slot->Type || Binding.ArraySize != Slot->ArraySize)
					return;
			}
			if (Factory.size() + Remaining.size() != Accepted.size()) return;
			Surface = FCompiledSurfaceBindingLayout(Remaining);
		}
	};

	class FCompiledMeshVertexShader : public FMeshMaterialShader
	{
	public:
		using FMeshMaterialShader::FMeshMaterialShader;
		auto GetVertexLayout() const -> const FMeshVertexBindingLayout& { return Layout; }
	private:
		auto OnAcceptedParameterBindings() -> void override
		{ Layout = FMeshVertexBindingLayout(GetParameterBindings(), GetAcceptedParameterBindings()); }
		FMeshVertexBindingLayout Layout;
	};

	template<typename TShader>
	auto PrepareMeshVertexFactoryParameters(const TMaterialShaderRef<TShader>& Shader,
		const FMeshVertexBindingLayout& Layout, const typename TShader::FParameters& Parameters) -> FMeshDrawShaderBindings
	{
		FMeshDrawShaderBindings Result;
		Result.Shader = Shader.GetRHIShader(false);
		if (!Result.Shader || !Layout.Surface.IsValid()) return {};
		Result.Parameters = ResolveShaderParameterResources(*TShader::GetParametersMetadata(), Layout.Factory, &Parameters);
		if (std::ranges::any_of(Result.Parameters, [](const auto& Parameter) { return !Parameter.Resource; })) return {};
		return Result;
	}

	inline auto PrepareMeshVertexMaterial(const FCompiledSurfaceBindingLayout& Layout,
		FMeshDrawShaderBindings Bindings,
		const FRHIUniformBufferRange& Uniform,
		std::span<const FRHIUniformBufferRange> Collections)
		-> FMeshDrawShaderBindings
	{
		if (!Bindings || !Layout.IsValid()) return {};
		if (Layout.GetEntries().empty()) return Bindings;
		FMeshDrawShaderBindings Additional;
		if (!PrepareCompiledSurfaceMaterial(Bindings.Shader, Layout, Uniform,
			{}, {}, {}, {}, Collections, Additional, ESurfaceBindingMode::MeshDrawCommand)) return {};
		Bindings.Parameters.insert(Bindings.Parameters.end(), Additional.Parameters.begin(), Additional.Parameters.end());
		Bindings.StaticBindings = std::move(Additional.StaticBindings);
		return Bindings;
	}

	class FStaticMeshVertexShader : public FCompiledMeshVertexShader
	{
	public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::LocalVertex,
				.GetRequiredProperties = MaterialShaderInputs::WorldPositionOffset, .GeometryUsage = 1, .PassUsage = 31, .VertexFactory = []() -> const FVertexFactoryType* { return &GetLocalVertexFactoryShaderType(); }}; }

		BEGIN_SHADER_PARAMETERS(FStaticMeshVertexShader)
				MATERIAL_PARAMETER(Material, Material, ConstantBuffer<MaterialUniform>, UniformBuffer, UniformBufferDynamic, true, Draw);
#include "Material/ViewParameters.inl"
#include "Material/GPUSceneParameters.inl"
			END_SHADER_PARAMETERS();

		DURIN_DECLARE_MESH_MATERIAL_SHADER(
			FStaticMeshVertexShader,
			FCompiledMeshVertexShader,
			"/Engine/StaticMeshBasePass",
			EShaderFrequency::Vertex,
			"VertexMain"
		);
	};

	class FSplineMeshVertexShader : public FCompiledMeshVertexShader
	{
	public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::SplineVertex,
				.GetRequiredProperties = MaterialShaderInputs::WorldPositionOffset, .GeometryUsage = 2, .PassUsage = 31, .VertexFactory = []() -> const FVertexFactoryType* { return &GetSplineVertexFactoryShaderType(); }}; }

		static auto ModifyCompilationEnvironment(const FShaderPermutationParameters& Parameters, FShaderCompileOptions& Options) -> void
		{
			GetSplineVertexFactoryShaderType().ModifyCompilationEnvironment(Parameters, Options);
		}
		BEGIN_SHADER_PARAMETERS(FSplineMeshVertexShader)
				MATERIAL_PARAMETER(Material, Material, ConstantBuffer<MaterialUniform>, UniformBuffer, UniformBufferDynamic, true, Draw);
#include "Material/ViewParameters.inl"
#include "Material/GPUSceneParameters.inl"
#include "Material/SplineParameters.inl"
			END_SHADER_PARAMETERS();
		DURIN_DECLARE_MESH_MATERIAL_SHADER(FSplineMeshVertexShader, FCompiledMeshVertexShader, "/Engine/StaticMeshBasePass", EShaderFrequency::Vertex, "SplineVertexMain");
	};


	inline auto MakeMeshDrawSortKey(
		EMeshBasePass Pass,
		const FEffectiveMeshPipelineKey& PipelineKey,
		const FMaterialRenderRepresentation& Representation,
		uint32 NumVertices,
		const FVertexDeclarationElementList& Elements,
		const std::array<uint32, 6>& Geometry,
		uint64 PrimitiveId,
		uint32 LODIndex,
		uint64 SectionIndex,
		uint64 BatchId = 0
	) -> FMeshDrawSortKey
	{
		FMeshDrawSortKey Result;
		const FMaterialPlanningPassIdentity& Material = PipelineKey.Material;
		const FMeshMaterialShaderMapIdentity& Shader = Material.ShaderMap;
		const FGuid& LayoutId = Shader.RenderLayout.Id;
		const FXxHash128& ProgramDigest = Shader.ProgramIdentity.Digest;
		Result.Pipeline = {
			static_cast<uint32>(Pass), Shader.RenderLayout.Version,
			LayoutId.A, LayoutId.B, LayoutId.C, LayoutId.D,
			static_cast<uint32>(ProgramDigest.HashLow),
			static_cast<uint32>(ProgramDigest.HashLow >> 32),
			static_cast<uint32>(ProgramDigest.HashHigh),
			static_cast<uint32>(ProgramDigest.HashHigh >> 32),
			static_cast<uint32>(Shader.BlendMode),
			static_cast<uint32>(Shader.ShadingModel),
			std::bit_cast<uint32>(Shader.OpacityMaskThreshold),
			Material.bTwoSided ? 1u : 0u,
			static_cast<uint32>(Material.DepthWritePolicy),
			static_cast<uint32>(PipelineKey.VertexDomain),
			static_cast<uint32>(PipelineKey.Rasterizer.PolygonMode),
			static_cast<uint32>(PipelineKey.Rasterizer.CullMode),
			static_cast<uint32>(PipelineKey.Rasterizer.FrontFace),
			PipelineKey.Depth.bEnableTest ? 1u : 0u,
			PipelineKey.Depth.bEnableWrite ? 1u : 0u,
			static_cast<uint32>(PipelineKey.Depth.CompareOp),
			PipelineKey.ColorBlend.bEnable ? 1u : 0u,
			static_cast<uint32>(PipelineKey.ColorBlend.SrcColorFactor),
			static_cast<uint32>(PipelineKey.ColorBlend.DstColorFactor),
			static_cast<uint32>(PipelineKey.ColorBlend.ColorOp),
			static_cast<uint32>(PipelineKey.ColorBlend.SrcAlphaFactor),
			static_cast<uint32>(PipelineKey.ColorBlend.DstAlphaFactor),
			static_cast<uint32>(PipelineKey.ColorBlend.AlphaOp),
			static_cast<uint32>(PipelineKey.ColorBlend.ColorWriteMask),
			static_cast<uint32>(PipelineKey.FactoryKey.HashValue), static_cast<uint32>(PipelineKey.FactoryKey.HashValue >> 32),
			static_cast<uint32>(PipelineKey.LayoutKey.HashValue), static_cast<uint32>(PipelineKey.LayoutKey.HashValue >> 32),
			static_cast<uint32>(PipelineKey.Topology)
		};
		Result.MaterialUniform.Representation = Representation;

		if (NumVertices != 0)
		{
			size_t LastElement = Elements.size();
			while (LastElement > 0 && Elements[LastElement - 1].Type == EVertexElementType::None) --LastElement;
			Result.VertexFactory.resize(1 + LastElement * 6);
			Result.VertexFactory[0] = NumVertices;
			for (size_t Index = 0; Index < LastElement; ++Index)
			{
				const FVertexElement& Element = Elements[Index];
				const size_t Base = 1 + Index * 6;
				if (Element.Type == EVertexElementType::None) continue;
				Result.VertexFactory[Base] = Element.StreamIndex;
				Result.VertexFactory[Base + 1] = Element.Offset;
				Result.VertexFactory[Base + 2] =
					static_cast<uint32>(Element.Type);
				Result.VertexFactory[Base + 3] = Element.AttributeIndex;
				Result.VertexFactory[Base + 4] = Element.Stride;
				Result.VertexFactory[Base + 5] = static_cast<uint32>(Element.InputRate);
			}
		}
		Result.Geometry = Geometry;
		Result.PrimitiveId = PrimitiveId;
		Result.BatchId = BatchId;
		Result.SelectedLODIndex = LODIndex;
		Result.SectionIndex = SectionIndex;
		return Result;
	}

	inline auto MakeStaticMeshDrawSortKey(
		const FPreparedStaticMeshPrimitive& Primitive,
		const FMeshDrawDescription& Draw
	) -> FMeshDrawSortKey
	{
		const auto Elements = Primitive.CollectedBinding != nullptr ? Primitive.CollectedBinding->DeclarationElements : FVertexDeclarationElementList{};
		const std::array<uint32, 6> Geometry{Draw.Geometry.FirstElement, Draw.Geometry.ElementCount,
			Draw.Geometry.MinVertexIndex, Draw.Geometry.MaxVertexIndex, Draw.MaterialSlotIndex,
			Draw.Indices.Range.Stride ? static_cast<uint32>(Draw.Indices.Range.BufferBytes / Draw.Indices.Range.Stride) : 0u};
		return MakeMeshDrawSortKey(Draw.Pass, Draw.PipelineKey, Draw.Material.Representation, Primitive.CollectedBinding != nullptr ? Primitive.CollectedBinding->NumVertices : 0u, Elements, Geometry, Primitive.PrimitiveId.Value, Primitive.SelectedLODIndex, Draw.SectionIndex, Primitive.BatchId);
	}

} // namespace Durin::RendererPrivate
