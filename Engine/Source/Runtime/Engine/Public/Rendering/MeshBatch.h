#pragma once

#include "CoreMinimal.h"

#include "GeometrySubmission.h"
#include "InstanceUniformShaderParameters.h"
#include "Materials/MaterialRenderProxy.h"
#include "Math/Operations.h"
#include "Rendering/PrimitiveComponentId.h"
#include "PrimitiveSceneShaderData.h"
#include "Rendering/PrimitiveRenderParticipation.h"
#include "Rendering/PrimitiveCustomData.h"
#include "VertexFactory.h"
#include "Rendering/MeshGeometryRecord.h"
#include "Rendering/StaticMeshBatchPublication.h"

namespace Durin
{
	// Providers explicitly select the scene-info record or submission-owned data.
	enum class EPrimitiveIdMode : uint8
	{
		PrimID_FromPrimitiveSceneInfo,
		PrimID_DynamicPrimitiveShaderData,
	};

	// Renderer supplies scalar view facts; providers never depend on scene views.
	enum class EMeshCollectionProjectionStatus : uint8
	{
		Valid,
		NearPlaneOrCameraCrossing,
		InvalidBounds,
		InvalidView,
	};

	// Render-thread input whose lifetime is restricted to the collection call.
	struct FPreparedMeshLODSelection
	{
		uint32 Requested = 0;
		uint32 Selected = std::numeric_limits<uint32>::max();
	};
	struct FMeshInstanceRun
	{
		// Inclusive endpoints in the published primitive's GPUScene order.
		uint32 FirstRelativeInstance;
		uint32 LastRelativeInstance;

		auto GetNumInstances() const -> uint32 { return LastRelativeInstance - FirstRelativeInstance + 1; }
	};

	// One allocation per page, forward runs followed by reversed runs.
	// Sharing the payload never retains a previous snapshot or its other pages.
	class FMeshInstanceRunPage
	{
	public:
		FMeshInstanceRunPage() = default;
		FMeshInstanceRunPage(std::array<uint32, 2> Counts, auto&& Fill) : RunCounts(Counts)
		{
			const size_t Total = size_t(Counts[0]) + Counts[1];
			if (!Total) return;
			auto Data = std::make_shared_for_overwrite<FMeshInstanceRun[]>(Total);
			for (uint32 Sign = 0; Sign < 2; ++Sign)
				if (Counts[Sign]) Fill(Sign, std::span(Data.get() + (Sign ? Counts[0] : 0), Counts[Sign]));
			Storage = std::move(Data);
		}

		auto GetRuns(uint32 Sign) const -> std::span<const FMeshInstanceRun>
		{
			if (!RunCounts[Sign]) return {};
			return {Storage.get() + (Sign ? RunCounts[0] : 0), RunCounts[Sign]};
		}

	private:
		std::shared_ptr<const FMeshInstanceRun[]> Storage;
		std::array<uint32, 2> RunCounts{};
	};

	struct FMeshInstanceRuns
	{
		std::span<const FMeshInstanceRunPage> Pages;
		uint32 Sign;
		uint32 NumInstances;
		uint32 NumRuns = 0;
		uint32 FirstRelativeInstance = INDEX_NONE_U32;

		auto GetPageRuns(size_t Index) const -> std::span<const FMeshInstanceRun> { return Pages[Index].GetRuns(Sign); }

		auto ForEachRun(auto&& Visit) const -> void
		{
			for (const auto& Page : Pages)
				for (const auto& Run : Page.GetRuns(Sign)) Visit(Run);
		}

		FMeshInstanceRuns(const FMeshInstanceRuns&) = delete;
		auto operator=(const FMeshInstanceRuns&) -> FMeshInstanceRuns& = delete;

	private:
		friend class FMeshInstanceGroups;
		FMeshInstanceRuns(std::span<const FMeshInstanceRunPage> InPages, uint32 InSign, uint32 Count)
			: Pages(InPages), Sign(InSign), NumInstances(Count) {}
	};

	// Batches alias a winding view. The page table is fixed before publication.
	class FMeshInstanceGroups
	{
	public:
		// Coallocate the directory and both views. Each payload has its own lifetime.
		template<size_t Capacity>
		static auto Create(uint32 NumPages, std::array<uint32, 2> InstanceCounts, auto&& BuildPage)
			-> std::shared_ptr<const FMeshInstanceGroups>
		{
			require(NumPages && NumPages <= Capacity);
			struct FSnapshot
			{
				std::array<FMeshInstanceRunPage, Capacity> Pages;
				FMeshInstanceGroups Views;

				FSnapshot(uint32 Count, std::array<uint32, 2> Instances)
					: Views(std::span(Pages).first(Count), Instances) {}
			};
			auto Owner = std::make_shared<FSnapshot>(NumPages, InstanceCounts);
			for (uint32 Index = 0; Index < NumPages; ++Index)
			{
				Owner->Pages[Index] = BuildPage(Index);
				for (auto& Group : Owner->Views.Groups)
				{
					const auto Runs = Group.GetPageRuns(Index);
					if (Runs.empty()) continue;
					if (!Group.NumRuns) Group.FirstRelativeInstance = Runs.front().FirstRelativeInstance;
					Group.NumRuns += static_cast<uint32>(Runs.size());
				}
			}
			return {Owner, &Owner->Views};
		}

		auto begin() const { return Groups.begin(); }
		auto end() const { return Groups.end(); }
		auto operator[](size_t Index) const -> const FMeshInstanceRuns& { return Groups[Index]; }
		auto GetPages() const -> std::span<const FMeshInstanceRunPage> { return Groups[0].Pages; }

	private:
		FMeshInstanceGroups(std::span<const FMeshInstanceRunPage> Pages, std::array<uint32, 2> Counts)
			: Groups{FMeshInstanceRuns(Pages, 0, Counts[0]), FMeshInstanceRuns(Pages, 1, Counts[1])} {}

		std::array<FMeshInstanceRuns, 2> Groups;
	};

	struct FMeshCollectionContext
	{
		uint64 BatchId = 0;
		FPrimitiveInstanceId InstanceSceneDataId;
		FPrimitiveCustomData CustomPrimitiveData;
		FPrimitiveCustomData CustomInstanceData;
		FPrimitiveComponentId PrimitiveId = InvalidPrimitiveComponentId;
		FMatrix LocalToWorld{1.0};
		int8 Winding = 1;
		FBox WorldBounds;
		float NormalizedScreenSize = 1.0f;
		EMeshCollectionProjectionStatus ProjectionStatus = EMeshCollectionProjectionStatus::InvalidView;
		bool bForceLOD0 = false;
		EMeshCollectionPurpose Purpose = EMeshCollectionPurpose::Receiver;
		std::optional<FPreparedMeshLODSelection> PreparedLOD;
		std::shared_ptr<const FMeshInstanceGroups> InstanceGroups;
		bool bAllowInstanceRanges = false;
		bool bFetchInstanceCountFromScene = false;
	};

	// One materialized element with explicit direct draw and stream ranges.
	struct FMeshBatchElement
	{
		uint64 ElementId = 0;
		FGeometryDrawRange Draw;
		FGeometryBufferView Vertices;
		FGeometryBufferView Indices;
		std::vector<FGeometryBufferView> InstanceStreams;
		FMaterialRenderProxy* MaterialRenderProxy = nullptr;
		FBox LocalBounds;
		uint32 MaterialSlotIndex = 0;
	};

	struct FMeshBatchElementView
	{
		uint64 ElementId;
		const FGeometryDrawRange& Draw;
		const FGeometryBufferView& Vertices;
		const FGeometryBufferView& Indices;
		std::span<const FGeometryBufferView> InstanceStreams;
		const FMaterialRenderProxy* MaterialRenderProxy;
		const FBox& LocalBounds;
		uint32 MaterialSlotIndex;
	};

	// Value snapshots and retained bindings survive provider updates. Borrowed
	// asset data inside a concrete binding still obeys its retirement fence.
	struct FMeshBatch
	{
		FPrimitiveCustomData CustomPrimitiveData;
		FPrimitiveCustomData CustomInstanceData;
		FPrimitiveComponentId PrimitiveId = InvalidPrimitiveComponentId;
		uint64 BatchId = 0;
		uint32 SegmentIndex = INDEX_NONE_U32;
		EPrimitiveIdMode PrimitiveIdMode = EPrimitiveIdMode::PrimID_DynamicPrimitiveShaderData;
		FPrimitiveInstanceId InstanceSceneDataId;
		int8 Winding = 1;
		FBox WorldBounds;
		FXxHash64 FactoryKey;
		FXxHash64 LayoutKey;
		std::shared_ptr<const FVertexFactoryBinding> Binding;
		FMeshGeometryRecord::FRef GeometryRecord;
		bool bUseForMaterial = true;
		bool CastShadow = true;
		// Producers must declare arguments or external resources outside scene invalidation.
		bool bViewDependentArguments = false;
		bool bHasExternalBindings = false;
		bool bFetchInstanceCountFromScene = false;
		std::vector<FMeshBatchElement> Elements;
		// Proxy borrows expire after collection and recording. Replay retains resolved resources.
		// Exactly one material per published element. Dynamic batches use Elements.
		std::vector<FMaterialRenderProxy*> PublishedMaterials;
		std::shared_ptr<const FMeshInstanceRuns> InstanceRuns;
		// Retained static batches share one geometry segment and one captured material across views.
		std::shared_ptr<const FStaticMeshBatchInputs> StaticInputs;
		// Optional provider diagnostics; execution never dereferences an asset LOD.
		uint32 RequestedLOD = 0;
		uint32 SelectedLOD = 0;
		uint32 LODCount = 1;
		uint64 AcceptedDynamicUpdates = 0;
		uint64 RetainedDeformationBytes = 0;

		auto GetNumElements() const -> size_t
		{
			if (!GeometryRecord) return Elements.size();
			return SegmentIndex == INDEX_NONE_U32 ? GeometryRecord->GetElements().size() : 1;
		}
		auto GetElement(size_t Index) const -> FMeshBatchElementView
		{
			if (GeometryRecord)
			{
				const auto& Element = GeometryRecord->GetElements()[SegmentIndex == INDEX_NONE_U32 ? Index : SegmentIndex];
				return {Element.ElementId, Element.Draw, Element.Vertices, Element.Indices,
					Element.InstanceStreams, StaticInputs ? StaticInputs->MaterialRenderProxy : PublishedMaterials[Index], Element.LocalBounds, Element.MaterialSlotIndex};
			}
			const auto& Element = Elements[Index];
			return {Element.ElementId, Element.Draw, Element.Vertices, Element.Indices,
				Element.InstanceStreams, Element.MaterialRenderProxy, Element.LocalBounds, Element.MaterialSlotIndex};
		}
	};

	// Only dynamic submissions need their own matrix. Static sections share their primitive's capture.
	struct FDynamicMeshBatch : FMeshBatch
	{
		FMatrix LocalToWorld{1.0};
	};

	// Static elements must reference the owning scene primitive. Submit frame-local
	// shader data through CollectMeshBatches instead.
	class FStaticPrimitiveDrawInterface
	{
	public:
		virtual ~FStaticPrimitiveDrawInterface() = default;
		virtual auto DrawMesh(const FMeshBatch& Mesh, float ScreenSize, const FMaterialRenderProxy* Material) -> void = 0;
	};

	inline auto ValidateMeshBatchValues(const FBox& Bounds, const FPrimitiveCustomData& PrimitiveData,
		const FPrimitiveCustomData& InstanceData) -> bool
	{
		return Bounds.bIsValid && Math::IsFinite(Bounds.Min) && Math::IsFinite(Bounds.Max)
			&& Bounds.Min.x <= Bounds.Max.x && Bounds.Min.y <= Bounds.Max.y && Bounds.Min.z <= Bounds.Max.z
			&& PrimitiveData.IsValid() && InstanceData.IsValid();
	}

	// Owns admitted snapshots. A rejected batch cannot partially enter the frame.
	class FMeshBatchCollector
	{
	public:
		explicit FMeshBatchCollector(EMeshCollectionPurpose InPurpose) : Purpose(InPurpose) {}

		auto Add(FDynamicMeshBatch Batch) -> EGeometrySubmissionOutcome
		{
			if (Batch.PrimitiveIdMode == EPrimitiveIdMode::PrimID_DynamicPrimitiveShaderData)
				Batch.Winding = GetMeshWinding(Batch.LocalToWorld);
			const auto Outcome = Validate(Batch);
			if (Outcome == EGeometrySubmissionOutcome::Submitted)
			{
				NumDynamicPrimitives += Batch.PrimitiveIdMode == EPrimitiveIdMode::PrimID_DynamicPrimitiveShaderData;
				Batches.push_back(std::move(Batch));
			}
			RecordOutcome(Outcome);
			return Outcome;
		}

		auto RecordOutcome(EGeometrySubmissionOutcome Outcome) -> void
		{
			++OutcomeCounts[static_cast<size_t>(Outcome)];
		}
		auto GetOutcomeCount(EGeometrySubmissionOutcome Outcome) const -> size_t
		{
			return OutcomeCounts[static_cast<size_t>(Outcome)];
		}
		auto GetNumDynamicPrimitives() const -> size_t { return NumDynamicPrimitives; }
		auto GetBatches() const -> std::span<const FDynamicMeshBatch> { return Batches; }
		// Transfers checked snapshots to the frame builder without copying materials.
		auto TakeBatches() && -> std::vector<FDynamicMeshBatch> { return std::move(Batches); }

		// Check admission against the collected batches without taking ownership.
		auto Validate(const FMeshBatch& Batch) const -> EGeometrySubmissionOutcome
		{
			if ((Purpose == EMeshCollectionPurpose::Receiver && !Batch.bUseForMaterial)
				|| (Purpose == EMeshCollectionPurpose::Shadow && !Batch.CastShadow))
				return EGeometrySubmissionOutcome::Excluded;
			if (Batch.SegmentIndex != INDEX_NONE_U32 && (!Batch.GeometryRecord || Batch.SegmentIndex >= Batch.GeometryRecord->GetElements().size()))
				return EGeometrySubmissionOutcome::InvalidSubmission;
			if ((Batch.StaticInputs && (!Batch.GeometryRecord || !Batch.PublishedMaterials.empty()
					|| Batch.SegmentIndex == INDEX_NONE_U32 || Batch.StaticInputs->SegmentIndex != Batch.SegmentIndex
					|| Batch.StaticInputs->Geometry != Batch.GeometryRecord))
				|| (Batch.GeometryRecord && (!Batch.Elements.empty()
				|| (!Batch.StaticInputs && Batch.PublishedMaterials.size() != Batch.GetNumElements())
				|| Batch.Binding != Batch.GeometryRecord->GetBinding()))
				|| (!Batch.GeometryRecord && !Batch.PublishedMaterials.empty()))
				return EGeometrySubmissionOutcome::InvalidSubmission;
			if (Batch.GetNumElements() == 0) return EGeometrySubmissionOutcome::Empty;
			if (!ValidateMeshBatchValues(Batch.WorldBounds, Batch.CustomPrimitiveData, Batch.CustomInstanceData))
				return EGeometrySubmissionOutcome::InvalidSubmission;
			if (Batch.PrimitiveId == InvalidPrimitiveComponentId
				|| !Batch.Winding
				|| Batch.LODCount == 0 || Batch.RequestedLOD >= Batch.LODCount
				|| Batch.SelectedLOD >= Batch.LODCount
				|| !Batch.Binding || Batch.FactoryKey.IsZero() || Batch.LayoutKey.IsZero()
				|| Batch.FactoryKey != Batch.Binding->GetFactoryKey()
				|| Batch.LayoutKey != Batch.Binding->GetLayoutKey())
				return EGeometrySubmissionOutcome::InvalidSubmission;
			if (std::ranges::any_of(Batches, [&](const FMeshBatch& Existing) {
				return Existing.PrimitiveId == Batch.PrimitiveId && Existing.BatchId == Batch.BatchId;
			})) return EGeometrySubmissionOutcome::InvalidSubmission;
			if (Batch.GeometryRecord) return EGeometrySubmissionOutcome::Submitted;
			bool bHasDraws = false;
			for (size_t Index = 0; Index < Batch.Elements.size(); ++Index)
			{
				const auto& Element = Batch.Elements[Index];
				for (size_t Previous = 0; Previous < Index; ++Previous)
					if (Batch.Elements[Previous].ElementId == Element.ElementId)
						return EGeometrySubmissionOutcome::InvalidSubmission;
				const auto Outcome = ValidateMeshGeometryElement(Element.Draw, Element.Vertices,
					Element.Indices, Element.InstanceStreams);
				if (Outcome == EGeometrySubmissionOutcome::Empty) continue;
				if (Outcome != EGeometrySubmissionOutcome::Submitted) return Outcome;
				bHasDraws = true;
			}
			return bHasDraws ? EGeometrySubmissionOutcome::Submitted : EGeometrySubmissionOutcome::Empty;
		}

	private:
		size_t NumDynamicPrimitives = 0;
		std::array<size_t, 6> OutcomeCounts{};
		EMeshCollectionPurpose Purpose;
		std::vector<FDynamicMeshBatch> Batches;
	};
}
