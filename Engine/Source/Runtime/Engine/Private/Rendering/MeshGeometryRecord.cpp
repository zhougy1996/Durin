#include "Rendering/MeshGeometryRecord.h"
#include "Rendering/MeshBatch.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "Materials/MaterialProperties.h"

namespace Durin
{
	namespace
	{
		auto NextGeometryRecordId() -> uint64
		{
			static std::atomic<uint64> Next{1};
			const uint64 Id = Next.fetch_add(1, std::memory_order_relaxed);
			requiref(Id != 0, "Mesh geometry record identity exhausted.");
			return Id;
		}
	}

	// Water and sorted translucency consume individual rows in authored order.
	auto FMeshBatchElement::SupportsSceneInstanceRangeFor(const FVertexFactoryInput& Input, const FMaterialStaticProperties& Material) const -> bool
	{
		return SupportsSceneInstanceRange(Input) && Material.BlendMode != EMaterialBlendMode::Translucent
			&& Material.ShadingModel != EMaterialShadingModel::SingleLayerWater;
	}

	namespace
	{
		auto PrepareElements(std::vector<FMeshBatchElement>& Elements, EGeometryTopology Topology,
			const FVertexFactoryInput& Input) -> bool
		{
			std::unordered_set<uint64> Ids;
			size_t Written = 0;
			for (size_t Index = 0; Index < Elements.size(); ++Index)
			{
				auto& Element = Elements[Index];
				const auto& Draw = Element.Draw;
				const auto& Indices = Element.Indices;
				if (Draw.IsEmpty()) continue;
				if (!Draw.Validate(Topology, Input.NumVertices, Indices.Range)
					|| uint64(Draw.FirstInstance) + Draw.InstanceCount > Input.NumInstances
					|| Draw.FirstInstance > Input.MaxFirstInstance) return false;
				if (Draw.bIndexed && (Indices.Range.ByteOffset > UINT32_MAX || !Indices.IsValid()
					|| Indices.Buffer->GetStride() != Indices.Range.Stride
					|| !EnumHasAnyFlags(Indices.Buffer->GetUsage(), EBufferUsageFlags::IndexBuffer))) return false;
				if (Elements.size() > 1 && !Ids.insert(Element.ElementId).second) return false;
				if (Written != Index) Elements[Written] = std::move(Element);
				++Written;
			}
			Elements.resize(Written);
			return Written != 0;
		}
	}

	auto FMeshBatchCollector::Add(FDynamicMeshBatch Batch) -> void
	{
		const bool bDynamic = Batch.PrimitiveIdMode == EPrimitiveIdMode::PrimID_DynamicPrimitiveShaderData;
		if (bDynamic) Batch.Winding = GetMeshWinding(Batch.LocalToWorld);
		if ((Purpose == EMeshCollectionPurpose::Receiver && !Batch.bUseForMaterial)
			|| (Purpose == EMeshCollectionPurpose::Shadow && !Batch.CastShadow))
			return;
		if (Batch.SegmentIndex != INDEX_NONE_U32
			&& (!Batch.GeometryRecord || Batch.SegmentIndex >= Batch.GeometryRecord->GetElements().size()))
			return;
		if (Batch.GeometryRecord && (!Batch.Elements.empty() || Batch.Binding != Batch.GeometryRecord->GetBinding()))
			return;
		if (!ValidateMeshBatchValues(Batch.WorldBounds, Batch.CustomPrimitiveData, Batch.CustomInstanceData))
			return;
		if (Batch.PrimitiveId == InvalidPrimitiveComponentId
			|| !Batch.Winding
			|| Batch.LODCount == 0 || Batch.RequestedLOD >= Batch.LODCount
			|| Batch.SelectedLOD >= Batch.LODCount
			|| !Batch.Binding)
			return;
		if (std::ranges::any_of(Batches, [&](const FMeshBatch& Existing) {
			return Existing.PrimitiveId == Batch.PrimitiveId && Existing.BatchId == Batch.BatchId;
		})) return;
		if (!Batch.GeometryRecord && !PrepareElements(Batch.Elements, Batch.GetTopology(), Batch.Binding->GetInput())) return;
		if (Batch.GetNumElements() > FMeshBatch::MaxElements) return;
		NumDynamicPrimitives += bDynamic;
		Batches.push_back(std::move(Batch));
	}

	auto FMeshGeometryRecord::Publish(std::unique_ptr<FVertexFactoryInputBinding> InBinding,
		std::vector<FMeshBatchElement> InElements, EGeometryTopology InTopology) -> FRef
	{
		if (!InBinding || !PrepareElements(InElements, InTopology, InBinding->GetInput())) return {};
		auto Result = std::shared_ptr<FMeshGeometryRecord>(new FMeshGeometryRecord);
		Result->RecordId = Result->GeometryId = NextGeometryRecordId();
		for (auto& Element : InElements)
			if (!Element.Indices.ResourceGeneration) Element.Indices.ResourceGeneration = Result->GeometryId;
		Result->Topology = InTopology;
		Result->Binding = std::move(InBinding);
		Result->Elements = std::make_shared<const std::vector<FMeshBatchElement>>(std::move(InElements));
		return Result;
	}

	auto FMeshGeometryRecord::WithSplineUniform(TRefCountPtr<FRHIUniformBuffer> Uniform) const -> FRef
	{
		auto Result = std::shared_ptr<FMeshGeometryRecord>(new FMeshGeometryRecord);
		Result->RecordId = NextGeometryRecordId();
		Result->GeometryId = GeometryId;
		Result->Topology = Topology;
		Result->Binding = std::make_shared<FSplineMeshBatchBinding>(*Binding, std::move(Uniform));
		Result->Elements = Elements;
		return Result;
	}
}
