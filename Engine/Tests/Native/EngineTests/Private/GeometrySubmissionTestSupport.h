#pragma once

#include "CoreMinimal.h"

#include <gtest/gtest.h>

#include "Rendering/MeshBatch.h"
#include "Shader/GlobalShader.h"
#include "Resources/RenderTargetLayouts.h"
#include "Rendering/ParallelMeshBatchProvider.h"
#include "Renderers/MeshVertexFactory.h"
#include "Renderers/MeshRendererShared.h"

namespace Durin::Tests
{
	class FProceduralBinding final : public FVertexFactoryInputBinding
	{
	public:
		std::shared_ptr<const FUniformBuffer> DeformationUniform;
		bool bCustom = false;
		bool bForwardOnly = false;
		bool bGBufferOnly = false;
		auto GetFactoryKey() const -> FXxHash64 override
		{
			if (bGBufferOnly) return FXxHash64::HashBuffer("GBufferOnlyQualification", sizeof("GBufferOnlyQualification") - 1);
			if (bForwardOnly) return FXxHash64::HashBuffer("ForwardOnlyQualification", sizeof("ForwardOnlyQualification") - 1);
			return FXxHash64::HashBuffer(bCustom ? "QualificationVertexFactory" : "LocalVertexFactory",
				bCustom ? sizeof("QualificationVertexFactory") - 1 : sizeof("LocalVertexFactory") - 1);
		}
		auto GetLayoutKey() const -> FXxHash64 override
		{
			if (bForwardOnly) return FXxHash64::HashBuffer("ForwardOnlyBinding.v1", sizeof("ForwardOnlyBinding.v1") - 1);
			return FXxHash64::HashBuffer(bCustom ? "QualificationBinding.v1" : "LocalMeshBinding.v1",
				bCustom ? sizeof("QualificationBinding.v1") - 1 : sizeof("LocalMeshBinding.v1") - 1);
		}
	};

	enum class ETestTriangleLayout { SideBySide, ReversedWinding, DepthOverlap };

	// Independent interleaved geometry: no asset, LOD, section, or local factory.
	struct FProceduralGeometry
	{
		std::shared_ptr<FProceduralBinding> Binding;
		FGeometryBufferView Vertices;
		FGeometryBufferView Indices;
		FGeometryBufferView Instances;
		struct FVertex
		{
			FVector3f Position;
			FVector4f Normal{0, 0, 1, 0};
			FVector4f Tangent{1, 0, 0, 1};
			FVector2f UV[4]{};
			FVector4f Color{1};
		};
		static auto GetVertexElements() -> FVertexDeclarationElementList
		{
			FVertexDeclarationElementList Elements{};
			Elements[0] = FVertexElement(0, offsetof(FVertex, Position), EVertexElementType::Float3, 0, sizeof(FVertex));
			Elements[1] = FVertexElement(0, offsetof(FVertex, Normal), EVertexElementType::Float4, 1, sizeof(FVertex));
			Elements[2] = FVertexElement(0, offsetof(FVertex, Tangent), EVertexElementType::Float4, 2, sizeof(FVertex));
			for (uint8 I = 0; I < 4; ++I) Elements[3 + I] = FVertexElement(0, offsetof(FVertex, UV) + I * sizeof(FVector2f), EVertexElementType::Float2, 3 + I, sizeof(FVertex));
			Elements[7] = FVertexElement(0, offsetof(FVertex, Color), EVertexElementType::Float4, 7, sizeof(FVertex));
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
				// Identity projection, forward Z. The middle overlaps, while the outer edges remain exposed.
				Data[0].Position = {-0.75f, -0.7f, 0.25f};
				Data[1].Position = { 0.45f, -0.7f, 0.25f};
				Data[2].Position = {-0.15f,  0.7f, 0.25f};
				Data[3].Position = {-0.45f, -0.7f, 0.75f};
				Data[4].Position = { 0.75f, -0.7f, 0.75f};
				Data[5].Position = { 0.15f,  0.7f, 0.75f};
			}
			if (Layout == ETestTriangleLayout::ReversedWinding)
			{
				std::swap(Data[1], Data[2]);
				std::swap(Data[4], Data[5]);
			}
			auto Desc = FRHIBufferCreateDesc::Create("IndependentGeometry", sizeof(Data), sizeof(FVertex), EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::Static);
			Desc.InitialData = {Data.data(), sizeof(Data)};
			FProceduralGeometry Result;
			Result.Vertices = {GDynamicRHI->RHICreateBuffer(CommandList, Desc), {sizeof(Data), 0, sizeof(FVertex), sizeof(FVector3f)}, Generation};
			const std::array<uint32, 3> IndexData{0, 1, 2};
			auto IndexDesc = FRHIBufferCreateDesc::CreateIndex("IndependentIndices", sizeof(IndexData), sizeof(uint32));
			IndexDesc.Usage |= EBufferUsageFlags::Static;
			IndexDesc.InitialData = {IndexData.data(), sizeof(IndexData)};
			Result.Indices = {GDynamicRHI->RHICreateBuffer(CommandList, IndexDesc), {sizeof(IndexData), 0, sizeof(uint32), sizeof(uint32)}, Generation};
			Result.Binding = std::make_shared<FProceduralBinding>();
			auto& Binding = *Result.Binding;
			Binding.bCustom = bCustom;
			Binding.NumVertices = Data.size();
			auto& Elements = Binding.DeclarationElements;
			Elements = GetVertexElements();
			Binding.Streams = {{0, Result.Vertices.Buffer, 0, sizeof(FVertex)}};
			if (bCustom)
			{
				auto Deformation = FUniformBuffer::Create();
				require(Deformation->Update(CommandList, std::as_bytes(std::span(&DisplacementScale, 1))));
				Binding.DeformationUniform = std::move(Deformation);
				const std::array<FVector4f, 4> InstanceData{{{0.5f,0,0,0}, {0.5f,0,0,0}, {0,0,0,0}, {0,0,0,0}}};
				auto InstanceDesc = FRHIBufferCreateDesc::Create("IndependentInstances", sizeof(InstanceData), sizeof(FVector4f), EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::Static);
				InstanceDesc.InitialData = {InstanceData.data(), sizeof(InstanceData)};
				Result.Instances = {GDynamicRHI->RHICreateBuffer(CommandList, InstanceDesc), {sizeof(InstanceData), 0, sizeof(FVector4f), sizeof(FVector4f)}, Generation};
				Binding.Streams.push_back({1, Result.Instances.Buffer, 0, sizeof(FVector4f)});
				Elements[8] = FVertexElement(1, 0, EVertexElementType::Float4, 8, sizeof(FVector4f), FRHIVertexElementIdentity::EInputRate::Instance);
			}
			Binding.Declaration = GDynamicRHI->RHICreateVertexDeclaration(Elements);
			return Result;
		}
	};

	class FProceduralProxy final : public FParallelMeshBatchProvider
	{
	public:
		FProceduralGeometry Geometry;
		std::array<FMaterialRenderProxyRef, 2> Materials;
		bool bReverse = false;
		std::optional<EMeshCollectionPurpose> FailedPurpose;
		std::array<FMeshGeometryRecord::FRef, 2> Publications;
		auto PublishGeometry() -> bool
		{
			FProceduralProxy Source;
			Source.Geometry = Geometry;
			FMeshCollectionContext Context;
			Context.PrimitiveId = FPrimitiveComponentId(1);
			Context.WorldBounds = GetLocalBounds();
			FMeshBatchCollector Collector(EMeshCollectionPurpose::Receiver);
			Source.CollectMeshBatches(Context, Collector);
			if (Collector.GetBatches().size() != Publications.size()) return false;
			std::array<FMeshGeometryRecord::FRef, 2> Candidate;
			for (size_t I = 0; I < Candidate.size(); ++I)
			{
				const auto& Element = Collector.GetBatches()[I].Elements[0];
				FMeshGeometryElement GeometryElement;
				GeometryElement.ElementId = Element.ElementId;
				GeometryElement.Draw = Element.Draw;
				GeometryElement.Vertices = Element.Vertices;
				GeometryElement.Indices = Element.Indices;
				GeometryElement.InstanceStreams = Element.InstanceStreams;
				GeometryElement.LocalBounds = Element.LocalBounds;
				auto Record = FMeshGeometryRecord::Publish(std::make_unique<FProceduralBinding>(*Geometry.Binding),
					{std::move(GeometryElement)});
				if (!Record) return false;
				Candidate[I] = std::move(*Record);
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
				if (Index == 0 && FailedPurpose == Context.Purpose)
				{
					Collector.RecordOutcome(EGeometrySubmissionOutcome::ResourceFailure);
					continue;
				}
				FMeshBatch Batch;
				Batch.PrimitiveId = Context.PrimitiveId;
				Batch.BatchId = (uint64{1} << 40) + Index;
				Batch.LocalToWorld = Context.LocalToWorld;
				Batch.WorldBounds = Context.WorldBounds;
				Batch.Binding = Geometry.Binding;
				Batch.FactoryKey = Geometry.Binding->GetFactoryKey();
				Batch.LayoutKey = Geometry.Binding->GetLayoutKey();
				Batch.CastShadow = Index == 0;
				if (Publications[Index])
				{
					Batch.GeometryRecord = Publications[Index];
					Batch.Binding = Batch.GeometryRecord->GetBinding();
					Batch.FactoryKey = Batch.Binding->GetFactoryKey();
					Batch.LayoutKey = Batch.Binding->GetLayoutKey();
					Batch.PublishedMaterials = {Materials[Index]};
					Collector.Add(std::move(Batch));
					continue;
				}
				FMeshBatchElement Element;
				Element.ElementId = (uint64{1} << 48) + Index;
				Element.Draw.bIndexed = Index == 0;
				Element.Draw.ElementCount = 3;
				Element.Draw.FirstElement = Index == 0 ? 0 : 3;
				Element.Draw.MaxVertexIndex = 2;
				Element.Draw.FirstInstance = 2;
				Element.Draw.InstanceCount = 2;
				Element.Vertices = Geometry.Vertices;
				Element.Indices = Geometry.Indices;
				if (Geometry.Instances.Buffer) Element.InstanceStreams.push_back(Geometry.Instances);
				Element.MaterialRenderProxy = Materials[Index];
				Element.LocalBounds = GetLocalBounds();
				Batch.Elements.push_back(std::move(Element));
				Collector.Add(std::move(Batch));
			}
		}
	};

	class FQualificationVertexFactoryShaderParameters
	{
	public:
		BEGIN_SHADER_PARAMETERS(FQualificationVertexFactoryShaderParameters)
			MATERIAL_PARAMETER(VertexFactory, Transform, ConstantBuffer<MaterialPrimitiveUniform>, UniformBuffer, UniformBufferDynamic, false, Draw);
			MATERIAL_PARAMETER(VertexFactory, Deformation, ConstantBuffer<DeformationData>, UniformBuffer, UniformBufferDynamic, false, Draw);
		END_SHADER_PARAMETERS();
		static auto GetParametersMetadata() -> const FShaderParametersMetadata*
		{ return GetShaderParametersMetadataOrNull<FQualificationVertexFactoryShaderParameters>(); }
		static auto GetElementShaderBindings(const FRHIUniformBufferRange& Primitive, const FVertexFactoryBinding& Binding,
			FParameters& Out) -> bool
		{
			const auto* Element = dynamic_cast<const FProceduralBinding*>(&Binding);
			if (!Element || !Element->DeformationUniform) return false;
			Out.Transform = Primitive;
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
			FVertexFactoryShaderDescription{.ShaderModules = {"VertexFactory.LocalVertexFactory"},
				.MaterialEntryInclude = "Tests/QualificationMaterialEntry.slang"}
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
				.GeometryUsage = 1, .PassUsage = 15, .VertexFactory = GetQualificationType, .AdditionalPermutationIds = {1}};
		}
		BEGIN_SHADER_PARAMETERS(FQualificationVertexShader)
			MATERIAL_PARAMETER(Material, Material, ConstantBuffer<MaterialUniform>, UniformBuffer, UniformBufferDynamic, true, Draw);
#include "Material/ViewParameters.inl"
		END_SHADER_PARAMETERS();
		static auto ModifyCompilationEnvironment(const FShaderPermutationParameters& Parameters, FShaderCompileOptions& Options) -> void
		{
			if (Parameters.PermutationId == 1) Options.Macros.emplace_back("QUALIFICATION_SHIFT_VERTEX", "1");
		}
		DURIN_DECLARE_MESH_MATERIAL_SHADER(FQualificationVertexShader, RendererPrivate::ResolveSurfaceBinding,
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
			D.VertexFactory = GetForwardQualificationType;
			D.AdditionalPermutationIds.clear();
			return D;
		}
	};

	class FQualificationFactory final : public RendererPrivate::FMeshVertexFactoryImplementation
	{
		bool bForwardOnly;
		uint32 Permutation;
	public:
		explicit FQualificationFactory(bool InForwardOnly = false, uint32 InPermutation = 0)
			: bForwardOnly(InForwardOnly), Permutation(InPermutation) {}
		auto GetShaderPermutationId(uint32 Pass) const -> uint32 override { return Permutation; }
		inline static std::atomic<uint64> SupportQueries = 0;
		inline static std::atomic<uint64> GBufferQueries = 0;
		auto Supports(uint32 Pass, const FGeometryDrawRange& Draw) const -> bool override
		{
			SupportQueries.fetch_add(1, std::memory_order_relaxed);
			if (Pass == RendererPrivate::MaterialMeshPassGBuffer) GBufferQueries.fetch_add(1, std::memory_order_relaxed);
			return FMeshVertexFactoryImplementation::Supports(Pass, Draw);
		}
		auto GetType() const -> const FVertexFactoryType& override
		{
			return bForwardOnly ? *GetForwardQualificationType() : *GetQualificationType();
		}
		auto GetLayoutKey() const -> FXxHash64 override { FProceduralBinding Binding; Binding.bCustom = true; Binding.bForwardOnly = bForwardOnly; return Binding.GetLayoutKey(); }
		auto GetShaderType(uint32 Pass) const -> FShaderType* override
		{
			if (Pass > RendererPrivate::MaterialMeshPassShadow || (bForwardOnly && Pass == RendererPrivate::MaterialMeshPassGBuffer)) return nullptr;
			return bForwardOnly ? &FForwardQualificationVertexShader::StaticType() : &FQualificationVertexShader::StaticType();
		}
	};
}

#include "GeometryDepthCaptureTestSupport.h"
