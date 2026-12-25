#include "Rendering/SplineMeshSceneProxy.h"
#include "Rendering/MeshBatch.h"
#include "StaticMesh/StaticMeshResources.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "UniformBuffer.h"
#include "Spline/SplineMeshDeformer.h"

#include "Math/Operations.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		struct FSplineMeshUniform
		{
			FVector4f StartPosition{0.0f};
			FVector4f StartTangent{0.0f};
			FVector4f EndPosition{0.0f};
			FVector4f EndTangent{0.0f};
			FVector4f StartEndScale{1.0f};
			FVector4f StartEndOffset{0.0f};
			FVector4f RollUpAxis{0.0f};
			FVector4f SourceRangePolicy{0.0f};
		};

		inline auto MakeSplineMeshUniform(const FSplineMeshParams& Params) -> FSplineMeshUniform
		{
			FSplineMeshUniform Result;
			Result.StartPosition = FVector4f(FVector3f(Params.StartPosition), static_cast<float>(Params.StartRollRadians));
			Result.StartTangent = FVector4f(FVector3f(Params.StartTangent), static_cast<float>(Params.EndRollRadians));
			Result.EndPosition = FVector4f(FVector3f(Params.EndPosition), 0.0f);
			Result.EndTangent = FVector4f(FVector3f(Params.EndTangent), 0.0f);
			Result.StartEndScale = FVector4f(FVector2f(Params.StartScale), FVector2f(Params.EndScale));
			Result.StartEndOffset = FVector4f(FVector2f(Params.StartOffset), FVector2f(Params.EndOffset));
			Result.RollUpAxis = FVector4f(FVector3f(Params.SplineUpDirection), static_cast<float>(Params.ForwardAxis));
			Result.SourceRangePolicy = FVector4f(static_cast<float>(Params.SourceForwardMin), static_cast<float>(Params.SourceForwardMax), Params.Interpolation == ESplineMeshInterpolation::SmoothStep ? 1.0f : 0.0f, 0.0f);
			return Result;
		}

		void UpdateSplineUniform(FRHICommandListBase& Commands, FUniformBuffer& Buffer, const FSplineMeshParams& Params)
		{
			const auto Uniform = MakeSplineMeshUniform(Params);
			Buffer.Update(Commands, std::as_bytes(std::span(&Uniform, 1)));
		}
	}

	auto FSplineMeshSceneProxy::ComputeDeformationRaster(const FSplineMeshParams& Params) -> FMeshDeformationRasterState
	{
		FMeshDeformationRasterState State;
		for (size_t Axis = 0; Axis < 2; ++Axis)
		{
			// Classify the actual scales sent to the vertex shader.
			const float Start = static_cast<float>(Params.StartScale[Axis]);
			const float End = static_cast<float>(Params.EndScale[Axis]);
			State.bReverseCulling ^= Start < 0;
			State.bOrientationChanging |= Start == 0 || End == 0 || (Start < 0) != (End < 0);
		}
		return State;
	}

	void FSplineMeshSceneProxy::CreateRenderThreadResources(FRHICommandListBase& Commands)
	{
		CheckRenderingThread();
		if (!UniformBuffer) UniformBuffer = FUniformBuffer::Create();
		if (!UniformBuffer->GetRHI()) UpdateSplineUniform(Commands, *UniformBuffer, DynamicData.Params);
	}

	FSplineMeshSceneProxy::FSplineMeshSceneProxy(
		const FStaticMeshRenderData* InRenderData,
		std::vector<FMaterialRenderProxy*> InMaterialProxies,
		FSplineMeshRenderDynamicData InDynamicData)
		: FStaticMeshSceneProxy(InRenderData, std::move(InMaterialProxies)),
		  DynamicData(std::move(InDynamicData)),
		  DeformationRaster(ComputeDeformationRaster(DynamicData.Params))
	{
	}

	auto FSplineMeshSceneProxy::UpdateDynamicData_RenderThread(
		FRHICommandListBase& Commands, FSplineMeshRenderDynamicData InDynamicData) -> ESplineMeshUpdate
	{
		CheckRenderingThread();
		if (!UniformBuffer || !InDynamicData.LocalBounds.bIsValid
			|| !Math::IsFinite(InDynamicData.LocalBounds.Min)
			|| !Math::IsFinite(InDynamicData.LocalBounds.Max)
			|| !FSplineMeshDeformer::Normalize(InDynamicData.Params, InDynamicData.Params))
			return ESplineMeshUpdate::Rejected;

		const auto* Previous = UniformBuffer->GetRHI();
		UpdateSplineUniform(Commands, *UniformBuffer, InDynamicData.Params);
		DynamicData = std::move(InDynamicData);
		++AcceptedDynamicUpdateCount;
		const auto Before = std::exchange(DeformationRaster, ComputeDeformationRaster(DynamicData.Params));
		if (Previous != UniformBuffer->GetRHI())
		{
			GeometryBindings.clear();
			return ESplineMeshUpdate::Binding;
		}
		return Before == DeformationRaster ? ESplineMeshUpdate::Parameters : ESplineMeshUpdate::Raster;
	}

	auto FSplineMeshSceneProxy::DrawStaticElements(FStaticPrimitiveDrawInterface* PDI) const -> void
	{
		GeometryBindings.clear();
		FStaticMeshSceneProxy::DrawStaticElements(PDI);
	}

	auto FSplineMeshSceneProxy::BindSpline(uint32 LODIndex, FMeshBatch& Out) const -> bool
	{
		Out.GeometryRecord = ResolveGeometryRecord_RenderThread(LODIndex, *Out.GeometryRecord);
		if (!Out.GeometryRecord) return false;
		Out.Binding = Out.GeometryRecord->GetBinding();
		Out.FactoryKey = Out.Binding->GetFactoryKey();
		Out.LayoutKey = Out.Binding->GetLayoutKey();
		Out.DeformationRaster = DeformationRaster;
		return true;
	}

	auto FSplineMeshSceneProxy::GetMeshElement(uint32 LODIndex, uint32 SectionIndex, FMeshBatch& Out) const -> bool
	{
		return FStaticMeshSceneProxy::GetMeshElement(LODIndex, SectionIndex, Out) && BindSpline(LODIndex, Out);
	}

	auto FSplineMeshSceneProxy::GetShadowMeshElement(uint32 LODIndex, FMeshBatch& Out) const -> bool
	{
		return FStaticMeshSceneProxy::GetShadowMeshElement(LODIndex, Out) && BindSpline(LODIndex, Out);
	}

	auto FSplineMeshSceneProxy::ResolveGeometryRecord_RenderThread(uint32 LODIndex,
		const FMeshGeometryRecord& Geometry) const
		-> std::shared_ptr<const FMeshGeometryRecord>
	{
		CheckRenderingThread();
		const auto* RenderData = GetRenderData();
		check(RenderData && LODIndex < RenderData->LODResources.size());
		GeometryBindings.resize(RenderData->LODResources.size());
		auto& Cached = GeometryBindings[LODIndex];
		if (Cached.GeometryRecordId == Geometry.GetRecordId() && Cached.Record)
			return Cached.Record;
		auto Binding = std::make_unique<FSplineMeshBatchBinding>();
		Binding->Declaration = Geometry.GetBinding()->Declaration;
		Binding->DeclarationElements = Geometry.GetBinding()->DeclarationElements;
		Binding->Streams = Geometry.GetBinding()->Streams;
		Binding->NumVertices = Geometry.GetBinding()->NumVertices;
		if (!UniformBuffer || !UniformBuffer->GetRHI()) return {};
		Binding->UniformBuffer = UniformBuffer->GetRHI();
		auto Record = Geometry.WithBinding(std::move(Binding));
		if (!Record) return {};
		Cached = {Geometry.GetRecordId(), std::move(*Record)};
		return Cached.Record;
	}
}
