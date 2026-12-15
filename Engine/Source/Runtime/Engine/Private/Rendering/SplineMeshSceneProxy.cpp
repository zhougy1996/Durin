#include "Rendering/SplineMeshSceneProxy.h"
#include "Rendering/StaticMeshBatchCollection.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "UniformBuffer.h"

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

		bool UpdateSplineUniform(FRHICommandListBase& Commands, FUniformBuffer& Buffer, const FSplineMeshParams& Params)
		{
			const auto Uniform = MakeSplineMeshUniform(Params);
			return Buffer.Update(Commands, std::as_bytes(std::span(&Uniform, 1)));
		}
	}

	void FSplineMeshSceneProxy::CreateRenderThreadResources(FRHICommandListBase& Commands)
	{
		CheckRenderingThread();
		if (!UniformBuffer) UniformBuffer = FUniformBuffer::Create();
		if (!UniformBuffer->GetRHI()) UpdateSplineUniform(Commands, *UniformBuffer, DynamicData.Params);
	}

	FSplineMeshSceneProxy::FSplineMeshSceneProxy(
		const FStaticMeshRenderData* InRenderData,
		std::vector<FMaterialRenderProxyRef> InMaterialProxies,
		FSplineMeshRenderDynamicData InDynamicData)
		: RenderData(InRenderData), Materials(std::move(InMaterialProxies)),
		  DynamicData(std::move(InDynamicData))
	{
	}

	auto FSplineMeshSceneProxy::GetMaterialRenderProxy(uint32 SlotIndex) const
		-> const FMaterialRenderProxyRef&
	{
		static const FMaterialRenderProxyRef EmptyProxy;
		return SlotIndex < Materials.size() ? Materials[SlotIndex] : EmptyProxy;
	}

	auto FSplineMeshSceneProxy::UpdateMaterialBinding_RenderThread(
		const FMaterialRenderProxyBindingUpdate& Update) -> bool
	{
		return Update.ApplyTo(Materials);
	}

	auto FSplineMeshSceneProxy::UpdateDynamicData_RenderThread(
		FRHICommandListBase& Commands, FSplineMeshRenderDynamicData InDynamicData) -> bool
	{
		CheckRenderingThread();
		if (!InDynamicData.LocalBounds.bIsValid
			|| !Math::IsFinite(InDynamicData.LocalBounds.Min)
			|| !Math::IsFinite(InDynamicData.LocalBounds.Max)) return false;
		if (!UniformBuffer || !UpdateSplineUniform(Commands, *UniformBuffer, InDynamicData.Params)) return false;
		DynamicData = std::move(InDynamicData);
		GeometryBindings.clear();
		++AcceptedDynamicUpdateCount;
		return true;
	}

	auto FSplineMeshSceneProxy::CollectMeshBatches(const FMeshCollectionContext& Context,
		FMeshBatchCollector& Collector) const -> void
	{
		CollectStaticMeshAssetBatches(*this, RenderData, Context, Collector);
	}

	auto FSplineMeshSceneProxy::CaptureLODSelection_RenderThread() const -> std::optional<FMeshLODSelectionSnapshot>
	{
		CheckRenderingThread();
		return CaptureStaticMeshLODSelection(RenderData ? std::span<const FStaticMeshLODResources>(RenderData->LODResources)
			: std::span<const FStaticMeshLODResources>{});
	}

	auto FSplineMeshSceneProxy::ResolveGeometryRecord_RenderThread(uint32 LODIndex,
		const FMeshGeometryRecord& Geometry) const
		-> std::shared_ptr<const FMeshGeometryRecord>
	{
		CheckRenderingThread();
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
		Binding->DynamicData = DynamicData;
		Binding->UniformBuffer = UniformBuffer;
		auto Record = Geometry.WithBinding(std::move(Binding));
		if (!Record) return {};
		Cached = {Geometry.GetRecordId(), std::move(*Record)};
		return Cached.Record;
	}
}
