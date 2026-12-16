#pragma once

#include "CoreMinimal.h"

#include <gtest/gtest.h>

#include "Rendering/MeshBatch.h"
#include "Shader/GlobalShader.h"
#include "Resources/RenderTargetLayouts.h"
#include "Rendering/PrimitiveSceneProxy.h"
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
		auto GetFactoryKey() const -> FXxHash64 override
		{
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
		static auto Create(FRHICommandListImmediate& CommandList, uint64 Generation, bool bCustom,
			ETestTriangleLayout Layout = ETestTriangleLayout::SideBySide,
			FVector4f DisplacementScale = {0.0f, 0.0f, 0.0f, 1.0f}) -> FProceduralGeometry
		{
			struct FVertex
			{
				FVector3f Position;
				FVector4f Normal{0, 0, 1, 0};
				FVector4f Tangent{1, 0, 0, 1};
				FVector2f UV[4]{};
				FVector4f Color{1};
			};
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
			Elements[0] = FVertexElement(0, offsetof(FVertex, Position), EVertexElementType::Float3, 0, sizeof(FVertex));
			Elements[1] = FVertexElement(0, offsetof(FVertex, Normal), EVertexElementType::Float4, 1, sizeof(FVertex));
			Elements[2] = FVertexElement(0, offsetof(FVertex, Tangent), EVertexElementType::Float4, 2, sizeof(FVertex));
			for (uint8 I = 0; I < 4; ++I) Elements[3 + I] = FVertexElement(0, offsetof(FVertex, UV) + I * sizeof(FVector2f), EVertexElementType::Float2, 3 + I, sizeof(FVertex));
			Elements[7] = FVertexElement(0, offsetof(FVertex, Color), EVertexElementType::Float4, 7, sizeof(FVertex));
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

	class FProceduralProxy final : public FPrimitiveSceneProxy
	{
	public:
		FProceduralGeometry Geometry;
		std::array<FMaterialRenderData, 2> Materials;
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
				Element.Material = Materials[Index];
				Element.LocalBounds = GetLocalBounds();
				Batch.Elements.push_back(std::move(Element));
				Collector.Add(std::move(Batch));
			}
		}
	};

	class FQualificationVertexShader final : public FMeshMaterialShader
	{
	public:
		BEGIN_SHADER_PARAMETERS(FQualificationVertexShader)
			MATERIAL_PARAMETER(VertexFactory, Transform, ConstantBuffer<MaterialPrimitiveUniform>, UniformBuffer, UniformBufferDynamic, false, Draw);
			MATERIAL_PARAMETER(View, MaterialView, ConstantBuffer<MaterialViewUniform>, UniformBuffer, UniformBufferDynamic, false, Pass);
			MATERIAL_PARAMETER(VertexFactory, Deformation, ConstantBuffer<DeformationData>, UniformBuffer, UniformBufferDynamic, false, Draw);
		END_SHADER_PARAMETERS();
		static auto ModifyCompilationEnvironment(const FShaderPermutationParameters& Parameters, FShaderCompileOptions& Options) -> void
		{
			if (Parameters.PermutationId == 1) Options.Macros.emplace_back("QUALIFICATION_SHIFT_VERTEX", "1");
		}
		DURIN_DECLARE_MESH_MATERIAL_SHADER(FQualificationVertexShader, FMeshMaterialShader,
			"/GeometryQualification/Vertex", EShaderFrequency::Vertex, "VertexMain");
	};

	class FQualificationShaderBinding final : public RendererPrivate::FMeshVertexShaderBinding
	{
	public:
		explicit FQualificationShaderBinding(const FMaterialShaders& Map) {
			if (!Map.TryGetShader(EShaderFrequency::Vertex, Shader)) return;
			auto Accepted = ValidateMaterialShaderBindings(Shader.GetShader()->GetReflection(),
				FQualificationVertexShader::StaticType().GetName(), EShaderFrequency::Vertex, {}, {});
			require(Accepted.has_value());
			Layout = RendererPrivate::FMeshVertexBindingLayout(Shader.GetShader()->GetParameterBindings(), *Accepted);
		}
		auto GetSurfaceLayout() const -> const RendererPrivate::FCompiledSurfaceBindingLayout& override { return Layout.Surface; }
		auto GetReflection() const -> const FShaderReflectionData* override { return Shader ? &Shader.GetShader()->GetReflection() : nullptr; }

		auto Prepare(const FRHIUniformBufferRange& Transform,
			const FVertexFactoryBinding& Binding) const -> RendererPrivate::FMeshDrawShaderBindings override
		{
			const auto* Typed = dynamic_cast<const FProceduralBinding*>(&Binding);
			if (!Typed || !Typed->DeformationUniform) return {};
			FQualificationVertexShader::FParameters Parameters;
			Parameters.Transform = Transform;
			Parameters.Deformation = Typed->DeformationUniform->GetRange();
			return RendererPrivate::PrepareMeshVertexFactoryParameters(Shader, Layout, Parameters);
		}
	private:
		TMaterialShaderRef<FQualificationVertexShader> Shader;
		RendererPrivate::FMeshVertexBindingLayout Layout;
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
			static FVertexFactoryType Type("QualificationVertexFactory");
			static FVertexFactoryType Forward("ForwardOnlyQualification");
			return bForwardOnly ? Forward : Type;
		}
		auto GetLayoutKey() const -> FXxHash64 override { FProceduralBinding Binding; Binding.bCustom = true; Binding.bForwardOnly = bForwardOnly; return Binding.GetLayoutKey(); }
		auto GetShaderType(uint32 Pass) const -> FShaderType* override { return Pass <= RendererPrivate::MaterialMeshPassShadow && !(bForwardOnly && Pass == RendererPrivate::MaterialMeshPassGBuffer) ? &FQualificationVertexShader::StaticType() : nullptr; }
		auto Resolve(const FMaterialShaders& Map, uint32 Pass) const -> std::shared_ptr<const RendererPrivate::FMeshVertexShaderBinding> override
		{
			return GetShaderType(Pass) ? std::make_shared<FQualificationShaderBinding>(Map) : nullptr;
		}
	};
}

namespace Durin::Tests
{
	inline constexpr std::string_view QualificationVertexSource = R"SLANG(
module GeometryQualification;
struct MaterialViewUniform
{
    float4 Parameters;
    float4 CameraWorldPosition;
    float4 Viewport;
    float4 ReciprocalViewport;
    float4x4 WorldToView;
    float4x4 ViewToWorld;
    float4x4 WorldToClip;
    float4 WorldOriginHigh;
    float4 WorldOriginLow;
    float4x4 ViewToClip;
    float4 ClearColor;
};

struct MaterialPrimitiveUniform
{
    float4x4 LocalToWorld;
    float4x4 NormalToWorld;
    float4x4 WorldToLocal;
    float4 BoundsCenter;
    float4 TransformParams;
    float4 WorldOriginHigh;
    float4 WorldOriginLow;
};

// Keep the stable primitive origin independent of every camera and cascade.
// Subtract the high parts before adding the low parts to preserve local detail.
MaterialPrimitiveUniform TranslateMaterialPrimitive(
    MaterialPrimitiveUniform primitive, MaterialViewUniform view)
{
    float3 origin = (primitive.WorldOriginHigh.xyz - view.WorldOriginHigh.xyz)
        + (primitive.WorldOriginLow.xyz - view.WorldOriginLow.xyz);
    primitive.LocalToWorld[0][3] = origin.x;
    primitive.LocalToWorld[1][3] = origin.y;
    primitive.LocalToWorld[2][3] = origin.z;
    float3 inverseOrigin = -mul((float3x3)primitive.WorldToLocal, origin);
    primitive.WorldToLocal[0][3] = inverseOrigin.x;
    primitive.WorldToLocal[1][3] = inverseOrigin.y;
    primitive.WorldToLocal[2][3] = inverseOrigin.z;
    primitive.BoundsCenter.xyz += origin;
    return primitive;
}
struct Input {
 float3 position: POSITION; float4 normal: NORMAL; float4 tangent: TANGENT;
 float2 uv0:TEXCOORD0; float2 uv1:TEXCOORD1; float2 uv2:TEXCOORD2; float2 uv3:TEXCOORD3; float4 color:COLOR; float4 instanceOffset:TEXCOORD4;
};
struct Output {
 float4 pos:SV_Position; float4 color:COLOR; float3 worldPosition:TEXCOORD0;
 float3 worldNormal:TEXCOORD1; float4 worldTangent:TEXCOORD2;
 float2 uv0:TEXCOORD3; float2 uv1:TEXCOORD4; float2 uv2:TEXCOORD5; float2 uv3:TEXCOORD6;
};
struct DeformationData { float4 displacementScale; };
ConstantBuffer<MaterialPrimitiveUniform> Transform;
ConstantBuffer<MaterialViewUniform> MaterialView;
ConstantBuffer<DeformationData> Deformation;
[shader("vertex")]
Output VertexMain(Input input) {
 float3 p = input.position * Deformation.displacementScale.w + Deformation.displacementScale.xyz + input.instanceOffset.xyz;
#ifdef QUALIFICATION_SHIFT_VERTEX
 p.x += 0.25;
#endif
 MaterialPrimitiveUniform primitive = TranslateMaterialPrimitive(Transform, MaterialView);
 Output o; o.pos=mul(MaterialView.WorldToClip,mul(primitive.LocalToWorld,float4(p,1))); o.color=input.color;
 o.worldPosition=mul(primitive.LocalToWorld,float4(p,1)).xyz;
 o.worldNormal=mul(Transform.NormalToWorld,float4(input.normal.xyz,0)).xyz;
 o.worldTangent=float4(mul(Transform.LocalToWorld,float4(input.tangent.xyz,0)).xyz,input.tangent.w*Transform.TransformParams.x);
 o.uv0=input.uv0; o.uv1=input.uv1; o.uv2=input.uv2; o.uv3=input.uv3; return o;
}
)SLANG";
}

#include "GeometryDepthCaptureTestSupport.h"
