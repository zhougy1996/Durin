#pragma once

#include "Rendering/StaticMeshBatchBinding.h"
#include "CoreMinimal.h"

#include <gtest/gtest.h>

#include "Rendering/MeshBatch.h"
#include "Shader/GlobalShader.h"
#include "Resources/RenderTargetLayouts.h"
#include "Rendering/ParallelMeshBatchProvider.h"
#include "Renderers/MeshRendererShared.h"

namespace Durin::Tests
{
	class FProceduralBinding final : public FVertexFactoryInputBinding
	{
	public:
		using FVertexFactoryInputBinding::FVertexFactoryInputBinding;
		std::shared_ptr<const FUniformBuffer> DeformationUniform;
		bool bCustom = false;
		bool bForwardOnly = false;
		auto GetType() const -> const FVertexFactoryType& override;
	};

	enum class ETestTriangleLayout { SideBySide, ReversedWinding, DepthOverlap };

	// Independent interleaved geometry: no asset, LOD, section, or local factory.
	struct FProceduralGeometry
	{
		std::shared_ptr<FProceduralBinding> Binding;
		FGeometryBufferView Indices;
		struct FVertex
		{
			FVector3f Position;
			FVector4f Normal{0, 0, 1, 0};
			FVector4f Tangent{1, 0, 0, 1};
			FVector2f UV[4]{};
			FVector4f Color{1};
		};
		static constexpr uint8 PrimitiveIdStream = 2;
		static auto GetVertexElements() -> FVertexDeclarationElementList
		{
			FVertexDeclarationElementList Elements{};
			Elements[0] = FVertexElement(0, offsetof(FVertex, Position), EVertexElementType::Float3, 0, sizeof(FVertex));
			Elements[1] = FVertexElement(0, offsetof(FVertex, Normal), EVertexElementType::Float4, 1, sizeof(FVertex));
			Elements[2] = FVertexElement(0, offsetof(FVertex, Tangent), EVertexElementType::Float4, 2, sizeof(FVertex));
			for (uint8 I = 0; I < 4; ++I) Elements[3 + I] = FVertexElement(0, offsetof(FVertex, UV) + I * sizeof(FVector2f), EVertexElementType::Float2, 3 + I, sizeof(FVertex));
			Elements[7] = FVertexElement(0, offsetof(FVertex, Color), EVertexElementType::Float4, 7, sizeof(FVertex));
			Elements[8] = FVertexFactoryInputBinding::PrimitiveIdElement(PrimitiveIdStream);
			return Elements;
		}

		static auto Create(FRHICommandListImmediate& CommandList, uint64 Generation, bool bCustom,
			ETestTriangleLayout Layout = ETestTriangleLayout::SideBySide,
			FVector4f DisplacementScale = {0.0f, 0.0f, 0.0f, 1.0f}) -> FProceduralGeometry
		{
			std::array<FVertex, 6> Data{{
				{{-0.8f, -0.7f, 0.5f}}, {{-0.1f, -0.7f, 0.5f}}, {{-0.45f, 0.7f, 0.5f}},
				{{0.1f, -0.7f, 0.5f}}, {{0.8f, -0.7f, 0.5f}}, {{0.45f, 0.7f, 0.5f}}
			}};
			if (Layout == ETestTriangleLayout::DepthOverlap)
			{
				// Identity projection, reversed Z. The middle overlaps, while the outer edges remain exposed.
				Data[0].Position = {-0.75f, -0.7f, 0.75f};
				Data[1].Position = { 0.45f, -0.7f, 0.75f};
				Data[2].Position = {-0.15f,  0.7f, 0.75f};
				Data[3].Position = {-0.45f, -0.7f, 0.25f};
				Data[4].Position = { 0.75f, -0.7f, 0.25f};
				Data[5].Position = { 0.15f,  0.7f, 0.25f};
			}
			if (Layout == ETestTriangleLayout::ReversedWinding)
			{
				std::swap(Data[1], Data[2]);
				std::swap(Data[4], Data[5]);
			}
			auto Desc = FRHIBufferCreateDesc::Create("IndependentGeometry", sizeof(Data), sizeof(FVertex), EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::Static);
			Desc.InitialData = {Data.data(), sizeof(Data)};
			FProceduralGeometry Result;
			std::vector<FVertexInputStream> Streams{{0, GDynamicRHI->RHICreateBuffer(CommandList, Desc), 0, sizeof(FVertex)}};
			const std::array<uint32, 3> IndexData{0, 1, 2};
			auto IndexDesc = FRHIBufferCreateDesc::CreateIndex("IndependentIndices", sizeof(IndexData), sizeof(uint32));
			IndexDesc.Usage |= EBufferUsageFlags::Static;
			IndexDesc.InitialData = {IndexData.data(), sizeof(IndexData)};
			Result.Indices = {GDynamicRHI->RHICreateBuffer(CommandList, IndexDesc), {sizeof(IndexData), 0, sizeof(uint32)}, Generation};
			auto Elements = GetVertexElements();
			std::shared_ptr<FUniformBuffer> Deformation;
			if (bCustom)
			{
				Deformation = FUniformBuffer::Create();
				Deformation->Update(CommandList, std::as_bytes(std::span(&DisplacementScale, 1)));
				const std::array<FVector4f, 4> InstanceData{{{0.5f,0,0,0}, {0.5f,0,0,0}, {0,0,0,0}, {0,0,0,0}}};
				auto InstanceDesc = FRHIBufferCreateDesc::Create("IndependentInstances", sizeof(InstanceData), sizeof(FVector4f), EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::Static);
				InstanceDesc.InitialData = {InstanceData.data(), sizeof(InstanceData)};
				Streams.push_back({1, GDynamicRHI->RHICreateBuffer(CommandList, InstanceDesc), 0, sizeof(FVector4f),
					FRHIVertexElementIdentity::EInputRate::Instance});
				Elements[9] = FVertexElement(1, 0, EVertexElementType::Float4, 9, sizeof(FVector4f), FRHIVertexElementIdentity::EInputRate::Instance);
			}
			Result.Binding = std::make_shared<FProceduralBinding>(GDynamicRHI->RHICreateVertexDeclaration(Elements),
				std::move(Streams), PrimitiveIdStream);
			Result.Binding->bCustom = bCustom;
			Result.Binding->DeformationUniform = std::move(Deformation);
			return Result;
		}
	};

	class FProceduralProxy final : public FParallelMeshBatchProvider
	{
	public:
		FProceduralGeometry Geometry;
		std::array<FMaterialRenderProxy*, 2> Materials{};
		auto GetUsedMaterials() const -> std::span<FMaterialRenderProxy* const> override { return Materials; }
		bool bReverse = false;
		std::array<uint32, 2> ElementsPerBatch{1, 1};
		std::array<FMeshGeometryRecord::FRef, 2> Publications;
		auto PublishGeometry() -> bool
		{
			std::array<FMeshGeometryRecord::FRef, 2> Candidate;
			for (size_t I = 0; I < Candidate.size(); ++I)
			{
				auto Record = FMeshGeometryRecord::Publish(std::make_unique<FProceduralBinding>(*Geometry.Binding),
					MakeElements(I));
				if (!Record) return false;
				Candidate[I] = std::move(Record);
			}
			Publications = std::move(Candidate);
			return true;
		}
		auto GetLocalBounds() const -> FBox override { return FBox({-1,-1,0}, {1,1,1}); }
		auto CollectMeshBatches(const FMeshCollectionContext& Context, FMeshBatchCollector& Collector) const -> void override
		{
			for (uint64 I = 0; I < 2; ++I)
			{
				const uint64 Index = bReverse ? 1 - I : I;
				FDynamicMeshBatch Batch;
				Batch.PrimitiveId = Context.PrimitiveId;
				Batch.BatchId = (uint64{1} << 40) + Index;
				Batch.LocalToWorld = Context.LocalToWorld;
				Batch.WorldBounds = Context.WorldBounds;
				Batch.CastShadow = Index == 0;
				Batch.MaterialRenderProxy = Materials[Index];
				if (Publications[Index])
				{
					Batch.GeometryRecord = Publications[Index];
					Batch.Binding = Batch.GeometryRecord->GetBinding();
				}
				else
				{
					Batch.Binding = Geometry.Binding;
					Batch.Elements = MakeElements(Index);
				}
				Collector.Add(std::move(Batch));
			}
		}

	private:
		auto MakeElements(size_t Index) const -> std::vector<FMeshBatchElement>
		{
			FMeshBatchElement Element;
			Element.ElementId = (uint64{1} << 48) + Index;
			Element.Draw.bIndexed = Index == 0;
			Element.Draw.ElementCount = 3;
			Element.Draw.FirstElement = Index == 0 ? 0 : 3;
			Element.Draw.MaxVertexIndex = 2;
			Element.Draw.FirstInstance = 2;
			Element.Draw.InstanceCount = 2;
			Element.Indices = Geometry.Indices;
			Element.LocalBounds = GetLocalBounds();
			std::vector<FMeshBatchElement> Elements(ElementsPerBatch[Index], Element);
			for (size_t J = 0; J < Elements.size(); ++J) Elements[J].ElementId += 2ull * J;
			return Elements;
		}
	};

	class FQualificationVertexFactoryShaderParameters
	{
	public:
		BEGIN_SHADER_PARAMETERS(FQualificationVertexFactoryShaderParameters)
			MATERIAL_PARAMETER(VertexFactory, Deformation, ConstantBuffer<DeformationData>, UniformBuffer, false, Draw);
		END_SHADER_PARAMETERS();
		static auto GetParametersMetadata() -> const FShaderParametersMetadata*
		{ return GetShaderParametersMetadataOrNull<FQualificationVertexFactoryShaderParameters>(); }
		static auto GetElementShaderBindings(const FVertexFactoryBinding& Binding,
			FParameters& Out) -> bool
		{
			const auto* Element = dynamic_cast<const FProceduralBinding*>(&Binding);
			if (!Element || !Element->DeformationUniform) return false;
			Out.Deformation = Element->DeformationUniform->GetRange();
			return true;
		}
	};
}

namespace Durin
{
	DURIN_IMPLEMENT_VERTEX_FACTORY_PARAMETER_TYPE(Tests::FProceduralBinding, EShaderFrequency::Vertex,
		Tests::FQualificationVertexFactoryShaderParameters);
}

namespace Durin::Tests
{
	inline auto GetQualificationType() -> const FVertexFactoryType*
	{
		static const FVertexFactoryType Type("QualificationVertexFactory", EVertexFactoryFlags::None, nullptr,
			FVertexFactoryShaderDescription{
#if DURIN_WITH_EDITOR
				.ShaderModules = {"VertexFactory.LocalVertexFactory"},
				.MaterialEntryInclude = "Tests/QualificationMaterialEntry.slang",
#endif
			}
				.RegisterParameters<FProceduralBinding, EShaderFrequency::Vertex>());
		return &Type;
	}
	inline auto GetForwardQualificationType() -> const FVertexFactoryType*
	{
		static const FVertexFactoryType Type("ForwardOnlyQualification", EVertexFactoryFlags::None, nullptr,
			GetQualificationType()->GetShaderDescription());
		return &Type;
	}

	class FQualificationVertexShader : public FMeshMaterialShader
	{
	public:
		static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
		{
			return {.Entry = EMaterialShaderEntry::LocalVertex,
				.GetRequiredProperties = MaterialShaderInputs::WorldPositionOffset,
				.GeometryUsage = 1, .PassUsage = 15, .VertexFactory = GetQualificationType(), .AdditionalPermutationIds = {1}};
		}
		BEGIN_SHADER_PARAMETERS(FQualificationVertexShader)
			MATERIAL_PARAMETER(Material, Material, ConstantBuffer<MaterialUniform>, UniformBuffer, true, Draw);
#include "Material/ViewParameters.inl"
#include "Material/GPUSceneParameters.inl"
		END_SHADER_PARAMETERS();
#if DURIN_WITH_EDITOR
		static auto ModifyCompilationEnvironment(const FShaderPermutationParameters& Parameters, FShaderCompileOptions& Options) -> void
		{
			if (Parameters.PermutationId == 1) Options.Macros.emplace_back("QUALIFICATION_SHIFT_VERTEX", "1");
		}
#endif
		DURIN_DECLARE_MESH_MATERIAL_SHADER(FQualificationVertexShader, RendererPrivate::ResolveSurfaceStaticUniform,
			"/Engine/Tests/QualificationMaterialEntry", EShaderFrequency::Vertex, "VertexMain");
	};
	class FForwardQualificationVertexShader final : public FQualificationVertexShader
	{
	public:
		using FQualificationVertexShader::FQualificationVertexShader;
		static auto StaticType() -> FMeshMaterialShaderType&;
		static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
		{
			auto D = FQualificationVertexShader::GetMaterialCompilationDescription();
			D.PassUsage = 13;
			D.VertexFactory = GetForwardQualificationType();
			D.AdditionalPermutationIds.clear();
			return D;
		}
	};
	inline auto FProceduralBinding::GetType() const -> const FVertexFactoryType&
	{
		if (bForwardOnly) return *GetForwardQualificationType();
		return bCustom ? *GetQualificationType() : *FStaticMeshBatchBinding::StaticType();
	}
}

#include "GeometryDepthCaptureTestSupport.h"
