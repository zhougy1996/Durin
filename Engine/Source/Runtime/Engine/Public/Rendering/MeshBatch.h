#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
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

	// Value snapshots and retained bindings survive provider updates. Borrowed
	// asset data inside a concrete binding still obeys its retirement fence.
	struct FMeshBatch
	{
		static constexpr size_t MaxElements = std::numeric_limits<uint64>::digits;
		FPrimitiveCustomData CustomPrimitiveData;
		FPrimitiveCustomData CustomInstanceData;
		FPrimitiveComponentId PrimitiveId = InvalidPrimitiveComponentId;
		uint64 BatchId = 0;
		// A record without a segment selection exposes all its elements.
		uint32 SegmentIndex = INDEX_NONE_U32;
		EPrimitiveIdMode PrimitiveIdMode = EPrimitiveIdMode::PrimID_DynamicPrimitiveShaderData;
		FPrimitiveInstanceId InstanceSceneDataId;
		int8 Winding = 1;
		FBox WorldBounds;
		std::shared_ptr<const FVertexFactoryInputBinding> Binding;
		FMeshGeometryRecord::FRef GeometryRecord;
		bool bUseForMaterial = true;
		bool CastShadow = true;
		// Producers must declare arguments or external resources outside scene invalidation.
		bool bViewDependentArguments = false;
		bool bHasExternalBindings = false;
		bool bFetchInstanceCountFromScene = false;
		// Inline geometry only. Published sections use their record's topology.
		EGeometryTopology TransientTopology = EGeometryTopology::TriangleList;
		std::vector<FMeshBatchElement> Elements;
		// All elements share one material binding. Providers split batches at material boundaries.
		const FMaterialRenderBinding* MaterialRenderBinding = nullptr;
		std::shared_ptr<const FMeshInstanceRuns> InstanceRuns;
		uint32 RequestedLOD = 0;
		uint32 SelectedLOD = 0;
		uint32 LODCount = 1;
		FMeshDeformationRasterState DeformationRaster;

		auto GetMaterialRenderBinding(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const -> const FMaterialRenderBinding*
		{
			return MaterialRenderBinding ? MaterialRenderBinding : FMaterialRenderProxy::GetDefaultMaterial_RenderThread(Level, Quality);
		}

		auto GetTopology() const -> EGeometryTopology
		{
			return GeometryRecord ? GeometryRecord->GetTopology() : TransientTopology;
		}
		auto GetNumElements() const -> size_t
		{
			if (!GeometryRecord) return Elements.size();
			return SegmentIndex == INDEX_NONE_U32 ? GeometryRecord->GetElements().size() : 1;
		}
		auto GetElement(size_t Index) const -> const FMeshBatchElement&
		{
			if (!GeometryRecord) return Elements[Index];
			return GeometryRecord->GetElements()[SegmentIndex == INDEX_NONE_U32 ? Index : SegmentIndex];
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
		virtual auto DrawMesh(const FMeshBatch& Mesh, float ScreenSize) -> void = 0;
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

		ENGINE_API auto Add(FDynamicMeshBatch Batch) -> void;
		auto GetNumDynamicPrimitives() const -> size_t { return NumDynamicPrimitives; }
		auto GetBatches() const -> const std::vector<FDynamicMeshBatch>& { return Batches; }

	private:
		size_t NumDynamicPrimitives = 0;
		EMeshCollectionPurpose Purpose;
		std::vector<FDynamicMeshBatch> Batches;
	};
}
