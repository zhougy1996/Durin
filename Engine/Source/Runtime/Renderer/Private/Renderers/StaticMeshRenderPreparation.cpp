#include "Renderers/StaticMeshRenderPreparation.h"
#include "Renderers/SceneVisibility.h"
#include "Materials/MaterialRenderProxy.h"
#include "Rendering/StaticMeshBatchPublication.h"
#include "RenderingThread.h"
#include "Materials/MaterialInterface.h"
#include "Tasks/TaskScheduler.h"
#include "Rendering/ParallelMeshBatchProvider.h"
#include "Misc/Time.h"
#include "Renderers/MeshPipelineDescription.h"
#include "Renderers/MeshPassProcessor.h"
#include "Rendering/PrimitiveSceneProxy.h"
#include "Renderers/MeshRendererShared.h"
#include "SceneInfo.h"
#include "Rendering/MeshBatch.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "Renderers/MeshVertexFactory.h"
#include "Renderers/MeshSelectionDiagnostics.h"
#include "Profiling/Profiling.h"
#include "RHICommandList.h"
#include "Math/Operations.h"
#include "VertexFactory.h"

namespace Durin
{
	using namespace RendererPrivate;
	auto MeshPreparationPolicy() -> EStaticMeshPreparationPolicy
	{
		const char* Setting = std::getenv("DURIN_MESH_PREPARATION");
		return Setting && std::string_view(Setting) == "inline" ? EStaticMeshPreparationPolicy::Inline
			: Setting && std::string_view(Setting) == "tasks" ? EStaticMeshPreparationPolicy::Tasks : EStaticMeshPreparationPolicy::Auto;
	}

	static bool ShouldScheduleMeshPreparation(size_t Count, EStaticMeshPreparationPolicy Policy)
	{
		return Count && Policy != EStaticMeshPreparationPolicy::Inline
			&& (Policy == EStaticMeshPreparationPolicy::Tasks || Count >= 256) && IsTaskSchedulerRunning();
	}

	static void ResolveElementSupport(FStaticMeshSectionFact& Fact, const FMeshVertexFactoryImplementation& Factory,
		const FGeometryDrawRange& Draw, bool bShadow)
	{
		if (bShadow) Fact.bSupportsShadow = Factory.Supports(MaterialMeshPassShadow, Draw);
		else
		{
			Fact.bSupportsForward = Factory.Supports(MaterialMeshPassForward, Draw);
			Fact.bSupportsGBuffer = Factory.Supports(MaterialMeshPassGBuffer, Draw);
		}
	}


	namespace
	{
		auto DescriptionBytes(const FMeshDrawDescription& Value) -> size_t
		{ return sizeof(Value) + Value.SortKey.VertexFactory.capacity() * sizeof(uint32); }

	}

	auto FMeshDrawDescriptionCache::BeginSubmission(uint64 InFrame) -> void
	{
		if (InFrame < Frame) Reset();
		Frame = InFrame;
	}

	auto FMeshDrawDescriptionCache::EndSubmission() -> void
	{
		if (Frame - LastAgeSweep < MaxIdleFrames) return;
		EvictIdle(MaxIdleFrames);
		LastAgeSweep = Frame;
	}

	auto FMeshDrawDescriptionCache::EvictIdle(uint64 IdleFrames) -> void
	{
		const auto Trim = [&](auto& Table) {
			std::erase_if(Table, [&](const auto& Pair) {
				if (Frame - Pair.second.LastAccessFrame < IdleFrames) return false;
				BudgetedBytes -= Pair.second.Charge;
				return true;
			});
		};
		Trim(Entries);
		Trim(StaticSections);
		Trim(StaticFacts);
	}

	template<typename TTable, typename T>
	auto FMeshDrawDescriptionCache::StoreEntry(TTable& Table, const typename TTable::key_type& Key,
		std::shared_ptr<const T> Value, size_t Weight) -> void
	{
		if (const auto Existing = Table.find(Key); Existing != Table.end())
		{
			BudgetedBytes -= Existing->second.Charge;
			Table.erase(Existing);
		}
		if (Weight > MaxBytes - sizeof(typename TTable::value_type)) return;
		const size_t Charge = Weight + sizeof(typename TTable::value_type);
		const auto HasRoom = [&] {
			return Entries.size() + StaticFacts.size() + StaticSections.size() < MaxEntries
				&& Charge <= MaxBytes - BudgetedBytes;
		};
		if (!HasRoom() && LastPressureSweep != Frame)
		{
			// Preserve the two most recent frame working sets. Oversize views can
			// still prepare draws without admitting every result to the cache.
			EvictIdle(2);
			LastPressureSweep = Frame;
		}
		if (!HasRoom()) return;
		Table.emplace(Key, typename TTable::mapped_type{std::move(Value), Frame, Charge});
		BudgetedBytes += Charge;
	}

	auto FMeshDrawDescriptionCache::Reset() -> void
	{
		Entries.clear();
		StaticFacts.clear();
		StaticSections.clear();
		BudgetedBytes = 0;
		LastAgeSweep = Frame = 0;
		LastPressureSweep.reset();
	}

	auto FMeshDrawDescriptionCache::Find(const FKey& Key, const FMaterial* Material, const FMaterialRenderProxy* Proxy)
		-> std::shared_ptr<const FMeshDrawDescription>
	{
		const auto It = Entries.find(Key);
		if (It == Entries.end() || It->second.Value->Material.get() != Material
			|| It->second.Value->MaterialRenderProxy.GetReference() != Proxy) return {};
		It->second.LastAccessFrame = Frame;
		return It->second.Value;
	}

	auto FMeshDrawDescriptionCache::Store(const FKey& Key, std::shared_ptr<const FMeshDrawDescription> Command) -> void
	{
		const size_t Weight = DescriptionBytes(*Command);
		StoreEntry(Entries, Key, std::move(Command), Weight);
	}

	auto FMeshDrawDescriptionCache::CaptureStaticFacts(const std::shared_ptr<const FStaticMeshBatchInputs>& Inputs,
		bool bShadow) -> std::shared_ptr<const FStaticMeshSectionFacts>
	{
		check(IsInRenderingThread());
		if (!Inputs || !Inputs->Geometry) return {};
		const FStaticKey Key{reinterpret_cast<uintptr_t>(Inputs.get()), bShadow ? 1u : 0u};
		if (const auto Found = StaticFacts.find(Key); Found != StaticFacts.end())
		{
			if (auto* Counts = GetMeshWorkCounts()) ++Counts->FactHits;
			Found->second.LastAccessFrame = Frame;
			return Found->second.Value;
		}
		auto Binding = std::dynamic_pointer_cast<const FVertexFactoryInputBinding>(Inputs->Geometry->GetBinding());
		if (!Binding || !Binding->Declaration || Binding->Streams.empty()) return {};
		auto Factory = FindMeshVertexFactory(Binding->GetFactoryKey());
		// Missing registrations may arrive later; never retain a missing-factory result.
		if (!Factory || !Factory->SupportsCachingMeshDrawCommands()) return {};
		auto Facts = std::make_shared<FStaticMeshSectionFacts>();
		Facts->Inputs = Inputs;
		Facts->Binding = std::move(Binding);
		Facts->Factory = std::move(Factory);
		Facts->bFactoryCompatible = Facts->Factory->GetLayoutKey() == Facts->Binding->GetLayoutKey();
		if (Facts->bFactoryCompatible)
		{
			auto& Element = Facts->Element;
			const auto& Draw = Inputs->Geometry->GetElements()[Inputs->SegmentIndex].Draw;
			ResolveElementSupport(Element, *Facts->Factory, Draw, bShadow);
		}
		StoreEntry(StaticFacts, Key, std::shared_ptr<const FStaticMeshSectionFacts>(Facts), sizeof(*Facts));
		return Facts;
	}
	auto FMeshDrawDescriptionCache::FindStaticSections(const std::shared_ptr<const FStaticMeshBatchInputs>& Inputs,
		uint64 Policy) -> std::shared_ptr<const FStaticMeshPassSections>
	{
		check(IsInRenderingThread());
		const auto Found = StaticSections.find(FStaticKey{reinterpret_cast<uintptr_t>(Inputs.get()), Policy});
		if (Found == StaticSections.end()) return {};
		Found->second.LastAccessFrame = Frame;
		return Found->second.Value;
	}
	auto FMeshDrawDescriptionCache::StoreStaticSections(
		uint64 Policy, std::shared_ptr<const FStaticMeshPassSections> Sections) -> void
	{
		check(IsInRenderingThread());
		const FStaticKey Key{reinterpret_cast<uintptr_t>(Sections->Facts->Inputs.get()), Policy};
		// A section owns its facts and descriptions even when other table rows
		// are evicted. Charge the full graph conservatively on admission.
		size_t Weight = sizeof(*Sections) + sizeof(*Sections->Facts);
		if (Sections->Command) Weight += DescriptionBytes(*Sections->Command);
		StoreEntry(StaticSections, Key, std::move(Sections), Weight);
	}

	auto FMeshMaterialGroups::ResolveMaterial(const FMaterialRenderProxy* Proxy) -> std::optional<uint32>
	{
		if (!Proxy) return std::nullopt;
		// Each selected proxy owns exactly one uniform cache for this submission.
		return MaterialIndices.try_emplace(Proxy, static_cast<uint32>(MaterialIndices.size())).first->second;
	}

	static auto MeshSectionPolicy(ERasterMode Raster, ERenderPreparationMode Mode, bool bDeferred,
		bool bReverseCulling, bool bSpline, bool bChangesOrientation) -> uint64
	{
		return static_cast<uint64>(Raster) | (static_cast<uint64>(Mode) << 16)
			| (uint64(bReverseCulling) << 24) | (uint64(bSpline) << 25)
			| (uint64(bChangesOrientation) << 26) | (uint64(bDeferred) << 27);
	}

	static auto TryCollectRetainedReceiver(FStaticMeshPreparationCache& Cache,
		const FPrimitiveSceneInfo& Info, const FStaticMeshBatch& Mesh, bool bDeferred,
		FCollectedStaticMeshView::FPrimitive& Primitive) -> bool
	{
		if (!Mesh.bUseForMaterial || !Mesh.bSupportsCachingMeshDrawCommands || Primitive.bSplineMesh) return false;
		const auto& Proxy = Info.GetProxy();
		const auto& Transform = Proxy.GetPrimitiveSceneTransform();
		if (!Transform.bValid || !Transform.bAdmissible) return false;
		const auto& Inputs = Mesh.CaptureMaterialInputs(Cache.StaticCollection.Capture);
		const auto Policy = MeshSectionPolicy(ERasterMode::Solid, ERenderPreparationMode::Full,
			bDeferred, Transform.Determinant < 0, false, false);
		const auto Section = Cache.Commands->FindStaticSections(Inputs, Policy);
		if (!Section || !Section->Command || Section->Command->GeometryOwner != Mesh.GeometryRecord
			|| Section->Facts->Binding != Mesh.Binding || Section->Command->Material != Inputs->Material
			|| Section->Command->MaterialRenderProxy.GetReference() != Inputs->MaterialRenderProxy.GetReference())
			return false;
		// Geometry and factory support were validated when the immutable section was stored.
		// Bounds, custom values and transforms can change without a new mesh publication.
		if (!Cache.Admission.ValidateValues(Info.GetId(), Mesh.BatchId, Primitive.WorldBounds,
			Proxy.GetCustomPrimitiveData(), Proxy.GetDefaultInstanceCustomData())) return false;
		auto& Captured = Primitive.Batches.emplace_back();
		Captured.Source = FCollectedStaticMeshView::FBatch::FRetainedReceiver{
			&Mesh, {Section->Command, true}, Mesh.GPUSceneInstanceCount ? FRHIUniformBufferRange{} : Info.GetPrimitiveUniformBuffer(),
			Transform, Proxy.GetCustomPrimitiveData(), Proxy.GetDefaultInstanceCustomData()};
		Captured.StaticFacts = Section->Facts;
		Captured.InputBinding = Section->Facts->Binding;
		Captured.bFactoryCompatible = true;
		Captured.bSupportsGPUScene = Mesh.GPUSceneInstanceCount != 0;
		return true;
	}

	static auto GetAdmittedStaticBatch(FStaticMeshPreparationCache::FStaticCollection& Collection,
		FStaticMeshPreparationCache::FStaticPrimitive& Primitive,
		const FPrimitiveSceneInfo& SceneInfo, size_t MeshIndex, EMeshCollectionPurpose Purpose,
		FMeshBatchValidationCache* Validation) -> std::expected<FStaticMeshPreparationCache::FAdmittedBatch, EGeometrySubmissionOutcome>
	{
		const auto& StaticMesh = Primitive.Publication->Meshes[MeshIndex];
		if (Purpose == EMeshCollectionPurpose::Shadow ? !StaticMesh.CastShadow : !StaticMesh.bUseForMaterial)
			return std::unexpected(EGeometrySubmissionOutcome::Excluded);
		if (Primitive.AdmittedBatchIndices.empty())
			Primitive.AdmittedBatchIndices.resize(Primitive.Publication->Meshes.size(), SIZE_MAX);
		auto& AdmittedIndex = Primitive.AdmittedBatchIndices[MeshIndex];
		if (AdmittedIndex != SIZE_MAX)
			return FStaticMeshPreparationCache::FAdmittedBatch{Collection.Batches[AdmittedIndex].Snapshot, AdmittedIndex};
		FMeshBatch Batch = StaticMesh.CaptureMeshBatch(SceneInfo, Collection.Capture);
		if (auto* Counts = GetMeshWorkCounts())
		{
			++Counts->Captures;
			if (Purpose == EMeshCollectionPurpose::Receiver) ++Counts->ReceiverCaptures;
		}
		const FMeshBatchCollector Collector(Purpose, Validation);
		const auto& Transform = SceneInfo.GetProxy().GetPrimitiveSceneTransform();
		const auto Outcome = Collector.Validate(Batch, &Transform);
		if (auto* Counts = GetMeshWorkCounts()) ++Counts->Validations;
		if (Outcome != EGeometrySubmissionOutcome::Submitted) return std::unexpected(Outcome);
		const auto Index = Collection.Batches.size();
		auto& Entry = Collection.Batches.emplace_back();
		Entry.Snapshot = std::make_shared<const FStaticMeshPreparationCache::FStaticBatchSnapshot>(std::move(Batch), Transform);
		AdmittedIndex = Index;
		return FStaticMeshPreparationCache::FAdmittedBatch{Entry.Snapshot, Index};
	}

	static void CaptureInputFacts(FCollectedStaticMeshView::FPrimitive& Primitive,
		ERenderPreparationMode Mode, FStaticMeshPreparationCache* SharedCache)
	{
		for (auto& Captured : Primitive.Batches)
		{
			if (Captured.StaticFacts) continue;
			const auto& Batch = Captured.GetBatch();
			if (Batch.StaticInputs && SharedCache && SharedCache->Commands)
				Captured.StaticFacts = SharedCache->Commands->CaptureStaticFacts(
					Batch.StaticInputs, Mode == ERenderPreparationMode::ShadowDepth);
			if (Captured.StaticFacts)
			{
				Captured.InputBinding = Captured.StaticFacts->Binding;
				Captured.bFactoryCompatible = Captured.StaticFacts->bFactoryCompatible;
				Captured.bSupportsGPUScene = Captured.StaticFacts->Factory->SupportsGPUScene();
				continue;
			}
			Captured.InputBinding = std::dynamic_pointer_cast<const FVertexFactoryInputBinding>(Batch.Binding);
			if (!Captured.InputBinding || !Captured.InputBinding->Declaration || Captured.InputBinding->Streams.empty()) continue;
			const auto Factory = FindMeshVertexFactory(Batch.FactoryKey);
			Captured.bFactoryCompatible = Factory && Factory->GetLayoutKey() == Batch.LayoutKey;
			if (!Captured.bFactoryCompatible) continue;
			Captured.bSupportsGPUScene = Factory->SupportsGPUScene();
			Captured.Elements.resize(Batch.GetNumElements());
			if (!Batch.GeometryRecord)
			{
				if (auto* Counts = GetMeshWorkCounts()) Counts->InputChecks += Captured.Elements.size();
				for (size_t ElementIndex = 0; ElementIndex < Captured.Elements.size(); ++ElementIndex)
				{
					const auto Element = Batch.GetElement(ElementIndex);
					Captured.Elements[ElementIndex].InputOutcome = ValidateMeshGeometryInputs(*Captured.InputBinding,
						Element.Draw, Element.Vertices, Element.InstanceStreams);
				}
			}
			if (const auto* Spline = dynamic_cast<const FSplineMeshBatchBinding*>(Captured.InputBinding.get()))
			{
				const auto& Params = Spline->DynamicData.Params;
				bool bReverseWinding = false;
				bool bChangesOrientation = false;
				// A zero or sign change cannot be represented by one front face.
				for (size_t Axis = 0; Axis < 2; ++Axis)
				{
					const double Start = Params.StartScale[Axis];
					const double End = Params.EndScale[Axis];
					bChangesOrientation |= Start == 0.0 || End == 0.0 || (Start < 0.0) != (End < 0.0);
					bReverseWinding ^= Start < 0.0;
				}
				Captured.bReverseSplineWinding = bReverseWinding;
				Captured.bSplineChangesOrientation = bChangesOrientation;
			}
			for (size_t Index = 0; Index < Captured.Elements.size(); ++Index)
			{
				auto& Facts = Captured.Elements[Index];
				if (Facts.InputOutcome == EGeometrySubmissionOutcome::Submitted)
					ResolveElementSupport(Facts, *Factory, Batch.GetElement(Index).Draw, Mode == ERenderPreparationMode::ShadowDepth);
			}
		}
	}

	static void CollectDynamicPrimitive(const FPrimitiveSceneInfo* SceneInfo, const FSceneView& View,
		const FMeshViewPreparationFact* ViewFact, EMeshCollectionPurpose Purpose, bool bAllowInstanceRanges,
		FMeshBatchValidationCache* Validation, FCollectedStaticMeshView::FPrimitive& Primitive)
	{
		FMeshBatchCollector Collector(Purpose, Validation);
		FMeshCollectionContext Context;
		const auto& ProjectedSize = ViewFact->Projected;
		Context.PreparedLOD = ViewFact->LOD;
		Context.PrimitiveId = SceneInfo->GetId();
		Context.CustomPrimitiveData = SceneInfo->GetProxy().GetCustomPrimitiveData();
		Context.CustomInstanceData = SceneInfo->GetProxy().GetDefaultInstanceCustomData();
		Context.LocalToWorld = SceneInfo->GetProxy().GetLocalToWorld();
		Context.WorldBounds = SceneInfo->GetWorldBounds();
		Context.NormalizedScreenSize = ProjectedSize.NormalizedScreenSize;
		switch (ProjectedSize.Status)
		{
		case EProjectedScreenSizeStatus::Valid: Context.ProjectionStatus = EMeshCollectionProjectionStatus::Valid; break;
		case EProjectedScreenSizeStatus::NearPlaneOrCameraCrossing: Context.ProjectionStatus = EMeshCollectionProjectionStatus::NearPlaneOrCameraCrossing; break;
		case EProjectedScreenSizeStatus::InvalidBounds: Context.ProjectionStatus = EMeshCollectionProjectionStatus::InvalidBounds; break;
		case EProjectedScreenSizeStatus::InvalidView: Context.ProjectionStatus = EMeshCollectionProjectionStatus::InvalidView; break;
		}
		Context.bForceLOD0 = View.Settings.Mode.LODMode == EViewLODMode::ForceLOD0;
		Context.Purpose = Purpose;
		Context.bAllowInstanceRanges = bAllowInstanceRanges;
		SceneInfo->GetProxy().CollectMeshBatches(Context, Collector);
		for (size_t I = 0; I < Primitive.Outcomes.size(); ++I)
			Primitive.Outcomes[I] = Collector.GetOutcomeCount(static_cast<EGeometrySubmissionOutcome>(I));
		auto Batches = std::move(Collector).TakeBatches();
		Primitive.Batches.reserve(Batches.size());
		for (auto& Batch : Batches)
		{
			auto& Captured = Primitive.Batches.emplace_back();
			Captured.RequestedLOD = Batch.RequestedLOD;
			Captured.Source = std::move(Batch);
		}
	}

	struct FDynamicMeshElements
	{
		FCollectedStaticMeshView::FPrimitive Primitive;
	};

	auto GatherDynamicMeshElements(const FPrimitiveSceneInfo& Info, const FSceneView& View,
		FPrimitiveViewRelevance& Relevance, bool bAllowInstanceRanges, EMeshCollectionPurpose Purpose) -> void
	{
		auto Output = std::make_shared<FDynamicMeshElements>();
		CollectDynamicPrimitive(&Info, View, &Relevance.ViewFact, Purpose,
			bAllowInstanceRanges, nullptr, Output->Primitive);
		const auto Mode = Purpose == EMeshCollectionPurpose::Shadow
			? ERenderPreparationMode::ShadowDepth : ERenderPreparationMode::Full;
		CaptureInputFacts(Output->Primitive, Mode, nullptr);
		Relevance.Dynamic = std::move(Output);
	}

	FShadowCasterPacket::FShadowCasterPacket(const FSceneView& InView, std::vector<const FPrimitiveSceneInfo*>&& InInfos,
		EStaticMeshPreparationPolicy Policy, bool bMeasure)
		: View(InView), Infos(std::move(InInfos)), Relevance(Infos.size())
	{
		auto Gather = [this, bMeasure] {
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.GatherShadowPrimitives");
			if (bMeasure) Start = FTime::Nanoseconds();
			try
			{
				const FBoxScreenSizeProjection Projection(View);
				const bool Force = View.Settings.Mode.LODMode == EViewLODMode::ForceLOD0;
				for (size_t Index = 0; Index < Infos.size(); ++Index)
				{
					const auto& Info = *Infos[Index];
					auto& Item = Relevance[Index];
					if (const auto& Static = Info.GetStaticMeshes())
					{
						Item.ViewFact.Projected = Projection.Project(Info.GetWorldBounds());
						Item.ViewFact.SelectLOD(Static->LODs, Force);
					}
					else if (const auto* Provider = dynamic_cast<const FParallelMeshBatchProvider*>(&Info.GetProxy()))
					{
						Item.ViewFact.Projected = Projection.Project(Info.GetWorldBounds());
						if (auto LODs = Provider->GetParallelLODs(); !LODs.empty()) Item.ViewFact.SelectLOD(LODs, Force);
						GatherDynamicMeshElements(Info, View, Item, false, EMeshCollectionPurpose::Shadow);
					}
				}
				bSucceeded = true;
			}
			catch (...) { /* Admission rejects an incomplete packet. */ }
			if (bMeasure) End = FTime::Nanoseconds();
		};
		if (ShouldScheduleMeshPreparation(Infos.size(), Policy))
			Ready = Tasks::Launch("Renderer.GatherShadowPrimitives", std::move(Gather));
		else Gather();
	}

	void FShadowCasterPacket::GatherThreadBound()
	{
		check(IsInRenderingThread());
		if (ThreadBoundIndices.empty()) return;
		const FBoxScreenSizeProjection Projection(View);
		for (const auto Index : ThreadBoundIndices)
		{
			const auto& Info = *Infos[Index];
			check(!Info.GetStaticMeshes() && !dynamic_cast<const FParallelMeshBatchProvider*>(&Info.GetProxy()));
			auto& Item = Relevance[Index];
			Item.ViewFact.Projected = Projection.Project(Info.GetWorldBounds());
			if (const auto LODs = Info.GetProxy().CaptureLODSelection_RenderThread())
				Item.ViewFact.SelectLOD(*LODs, View.Settings.Mode.LODMode == EViewLODMode::ForceLOD0);
			GatherDynamicMeshElements(Info, View, Item, false, EMeshCollectionPurpose::Shadow);
		}
	}

	FShadowCasterPacket::~FShadowCasterPacket()
	{
		if (!Ready.IsCompleted()) require(Ready.Wait());
	}

	auto CollectStaticMeshView_RenderThread(
		const FRHICommandListImmediate& CommandList,
		std::span<const FPrimitiveSceneInfo* const> SceneInfos,
		const FSceneView& View, ERasterMode RasterMode, ERenderPreparationMode Mode,
		FStaticMeshPreparationCache* SharedCache, FSceneVisibilityResult* ReceiverVisibility, FShadowCasterPacket* ShadowPacket)
		-> std::shared_ptr<const FCollectedStaticMeshView>
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.CollectMeshView");

		check(IsInRenderingThread());
		checkf(!CommandList.IsInsideRenderPass(), "Mesh collection must precede scene render passes.");
		auto Collected = std::make_shared<FCollectedStaticMeshView>();
		// Only retain policy and matrices consumed by mesh preparation, not editor
		// overlays, temporal history, or unrelated per-view resources.
		Collected->View.ViewMatrix = View.ViewMatrix;
		Collected->View.ProjectionMatrix = View.ProjectionMatrix;
		Collected->View.ViewProjectionMatrix = View.ViewProjectionMatrix;
		Collected->View.ViewRect.Width = View.ViewRect.Width;
		Collected->View.ViewRect.Height = View.ViewRect.Height;
		Collected->View.ViewLocation = View.ViewLocation;
		Collected->View.FeatureLevel = View.FeatureLevel;
		Collected->View.Settings.Mode = View.Settings.Mode;
		Collected->RasterMode = RasterMode;
		Collected->Mode = Mode;
		if (ShadowPacket) Collected->RasterBias = ShadowPacket->RasterBias;
		const auto Purpose = Mode == ERenderPreparationMode::ShadowDepth
			? EMeshCollectionPurpose::Shadow : EMeshCollectionPurpose::Receiver;
		check(!ReceiverVisibility || (Purpose == EMeshCollectionPurpose::Receiver
			&& SceneInfos.data() == ReceiverVisibility->SceneInfos.data()));
		Collected->Primitives.reserve(SceneInfos.size());
		FStaticMeshPreparationCache::FStaticCollection LocalCollection;
		auto& Collection = SharedCache ? SharedCache->StaticCollection : LocalCollection;
		const bool bPackets = ReceiverVisibility && ReceiverVisibility->bHasReceiverPackets;
		const bool bDeferStatistics = !ShadowPacket && !bPackets
			&& SceneInfos.size() >= 256;
		check(!ShadowPacket || (Purpose == EMeshCollectionPurpose::Shadow && ShadowPacket->Ready.IsCompleted()
			&& ShadowPacket->bSucceeded && ShadowPacket->Infos.data() == SceneInfos.data()));
		const FBoxScreenSizeProjection Projection(View);
		for (size_t Index = 0; Index < SceneInfos.size(); ++Index)
		{
			const auto* SceneInfo = SceneInfos[Index];
			auto& Primitive = Collected->Primitives.emplace_back();
			if (!SceneInfo) continue;
			Primitive.bPresent = true;
			Primitive.FeatureLevel = SceneInfo->GetProxy().GetFeatureLevel();
			auto* Packet = bPackets ? &ReceiverVisibility->PrimitiveViewRelevanceMap[SceneInfo->GetIndex()] : nullptr;
			auto* Gathered = ShadowPacket ? &ShadowPacket->Relevance[Index] : Packet;
			const bool bRelevant = ShadowPacket || (ReceiverVisibility
				? ReceiverVisibility->PrimitiveViewRelevanceMap[SceneInfo->GetIndex()].bDrawRelevance
				: SceneInfo->GetProxy().GetRenderParticipation().IsRelevant(Purpose));
			Primitive.Id = SceneInfo->GetId();
			Primitive.SceneInfo = SceneInfo->GetSceneInfoRef();
			Primitive.PersistentPrimitiveIndex = SceneInfo->GetPersistentIndex();
			Primitive.bSplineMesh = SceneInfo->GetKind() == EPrimitiveSceneProxyKind::SplineMesh;
			Primitive.WorldBounds = SceneInfo->GetWorldBounds();
			if (!bRelevant)
			{
				Primitive.Outcomes[static_cast<size_t>(EGeometrySubmissionOutcome::Excluded)] = 1;
				continue;
			}
			FMeshViewPreparationFact LocalFact;
			const auto& Publication = SceneInfo->GetStaticMeshes();
			const bool bDeferProjection = bDeferStatistics && Publication
				&& (Publication->LODs.size() <= 1 || View.Settings.Mode.LODMode == EViewLODMode::ForceLOD0);
			if (bDeferProjection)
				LocalFact.LOD = FPreparedMeshLODSelection{0, ResolveAvailableStaticMeshLOD(0, Publication->LODs)};
			else if (!Gathered)
			{
				LocalFact.Projected = Projection.Project(Primitive.WorldBounds);
				const bool Force = View.Settings.Mode.LODMode == EViewLODMode::ForceLOD0;
				if (Publication) LocalFact.SelectLOD(Publication->LODs, Force);
				else if (const auto LODs = SceneInfo->GetProxy().CaptureLODSelection_RenderThread()) LocalFact.SelectLOD(*LODs, Force);
			}
			const auto* ViewFact = Gathered ? &Gathered->ViewFact : &LocalFact;
			if (bDeferProjection) Primitive.ProjectionStatus.reset();
			else Primitive.ProjectionStatus = ViewFact->Projected.Status;
			if (Gathered && Gathered->Dynamic)
			{
				Primitive.Outcomes = Gathered->Dynamic->Primitive.Outcomes;
				Primitive.Batches = std::move(Gathered->Dynamic->Primitive.Batches);
				Gathered->Dynamic.reset();
				continue;
			}
			Primitive.StaticMeshes = Publication;
			if (Primitive.StaticMeshes)
			{
				const bool bRetained = SharedCache && SharedCache->Commands
					&& Mode == ERenderPreparationMode::Full && RasterMode == ERasterMode::Solid;
				const auto AddMesh = [&](size_t MeshIndex, uint32 RequestedLOD) {
					const bool bHit = bRetained && TryCollectRetainedReceiver(*SharedCache, *SceneInfo,
						Publication->Meshes[MeshIndex], View.Settings.Mode.RenderMode == ERenderMode::Lit, Primitive);
					if (!bHit)
					{
						auto& Static = Collection.Primitives[SceneInfo];
						if (Static.Publication != Publication) Static = {.Publication = Publication};
						auto Batch = GetAdmittedStaticBatch(Collection, Static, *SceneInfo, MeshIndex, Purpose,
							SharedCache ? &SharedCache->Admission : nullptr);
						if (!Batch)
						{
							++Primitive.Outcomes[static_cast<size_t>(Batch.error())];
							return;
						}
						Primitive.Batches.emplace_back().Source = std::move(*Batch);
					}
					++Primitive.Outcomes[static_cast<size_t>(EGeometrySubmissionOutcome::Submitted)];
					if (ReceiverVisibility)
					{
						const auto& Relevance = ReceiverVisibility->PrimitiveViewRelevanceMap[SceneInfo->GetIndex()];
						const size_t Bit = Relevance.FirstStaticMesh + MeshIndex;
						check(Relevance.bStaticRelevance && Bit / 64 < ReceiverVisibility->StaticMeshVisibilityMap.size());
						ReceiverVisibility->StaticMeshVisibilityMap[Bit / 64] |= uint64{1} << (Bit % 64);
					}
					auto& Captured = Primitive.Batches.back();
					require(MeshIndex < INDEX_NONE_U32);
					Captured.StaticMeshIndex = static_cast<uint32>(MeshIndex);
					Captured.RequestedLOD = RequestedLOD;
				};
				const auto LOD = *ViewFact->LOD;
				bool bFound = false;
				if (Packet)
				{
					for (const auto MeshIndex : std::span(ReceiverVisibility->StaticReferences).subspan(Packet->FirstReference, Packet->NumReferences))
						AddMesh(MeshIndex, LOD.Requested);
					bFound = Packet->NumReferences != 0;
				}
				else for (const auto& Range : Publication->Sections)
				{
					if (Range.LOD != LOD.Selected) continue;
					for (uint32 Offset = 0; Offset < Range.Count; ++Offset) AddMesh(Range.First + Offset, LOD.Requested);
					bFound = true;
				}
				if (!bFound) ++Primitive.Outcomes[static_cast<size_t>(EGeometrySubmissionOutcome::ResourceFailure)];
			}
			else
			{
				CollectDynamicPrimitive(SceneInfo, View, ViewFact, Purpose,
					SharedCache && SharedCache->bAllowInstanceRanges && Mode == ERenderPreparationMode::Full,
					SharedCache ? &SharedCache->Admission : nullptr, Primitive);
			}
			CaptureInputFacts(Primitive, Mode, SharedCache);
		}
		return Collected;
	}

	auto PrepareStaticMeshView_RenderThread(
		FRHICommandListImmediate& CommandList,
		std::span<const FPrimitiveSceneInfo* const> SceneInfos,
		const FSceneView& View, ERasterMode RasterMode,
		ERenderPreparationMode Mode, FStaticMeshPreparationCache* SharedCache) -> FPreparedStaticMeshView
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareStaticMeshes");
		DURIN_PROFILE_CPU_ZONE_TEXT(std::format("candidates={} shadow={}", SceneInfos.size(), Mode == ERenderPreparationMode::ShadowDepth));
		return FinishStaticMeshView(BeginStaticMeshView_RenderThread(CommandList, SceneInfos, View, RasterMode, Mode, SharedCache));
	}

	auto ResolveCollectedStaticMeshView_RenderThread(
		FRHICommandListImmediate& CommandList,
		std::shared_ptr<const FCollectedStaticMeshView> Collected,
		FStaticMeshPreparationCache* SharedCache) -> std::shared_ptr<const FStaticMeshPreparationInputs>
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ResolveCollectedMeshes");

		check(IsInRenderingThread());
		check(Collected && !CommandList.IsInsideRenderPass());
		FStaticMeshPreparationCache LocalCache;
		auto& Cache = SharedCache ? *SharedCache : LocalCache;
		auto Resolved = std::make_shared<FStaticMeshPreparationInputs>();
		Resolved->Collected = std::move(Collected);
		if (Resolved->Collected->RenderFrame != GRenderFrameCounterRenderThread)
		{
			Resolved->Collected = std::make_shared<FCollectedStaticMeshView>();
			return Resolved;
		}
		const auto& View = Resolved->Collected->View;
		const auto RasterMode = Resolved->Collected->RasterMode;
		const bool bDeferred = View.Settings.Mode.RenderMode == ERenderMode::Lit && RasterMode == ERasterMode::Solid;
		const auto Mode = Resolved->Collected->Mode;
		auto* ReceiverCounts = Mode == ERenderPreparationMode::ShadowDepth ? nullptr : GetMeshWorkCounts();
		Resolved->Primitives.reserve(Resolved->Collected->Primitives.size());
		// Aliases refer to stable elements of this view's block, retained by every consuming view.
		std::shared_ptr<std::vector<FResolvedStaticMeshBatch>> ShadowStorage;
		FMaterialRenderProxy* Default = nullptr;
		FStaticMeshBatchCaptureContext CapturedMaterials;
		const FMaterial* Fallback = nullptr;
		std::optional<ERHIFeatureLevel> DefaultLevel;
		for (const auto& Primitive : Resolved->Collected->Primitives)
		{
			auto& FrozenPrimitive = Resolved->Primitives.emplace_back();
			const auto* Owner = Primitive.SceneInfo.Resolve();
			FrozenPrimitive.bSourceAvailable = !Primitive.SceneInfo.IsSceneBound()
				|| (Owner && (!Primitive.StaticMeshes || Owner->GetStaticMeshes() == Primitive.StaticMeshes));
			if (!FrozenPrimitive.bSourceAvailable) continue;
			const bool bShareShadow = SharedCache && Cache.Commands && Mode == ERenderPreparationMode::ShadowDepth
				&& Primitive.StaticMeshes && std::ranges::all_of(Primitive.Batches, [](const auto& B) { return B.StaticFacts != nullptr; });
			const bool bSplineMesh = Primitive.bSplineMesh;
			if (bShareShadow)
			{
				if (Resolved->SharedShadowBatches.empty())
					Resolved->SharedShadowBatches.reserve(Resolved->Collected->Primitives.size());
				FrozenPrimitive.FirstSharedShadowBatch = Resolved->SharedShadowBatches.size();
			}
			for (const auto& Captured : Primitive.Batches)
			{
				// Retained receivers already own their complete immutable input. Only
				// misses occupy a resolved batch slot, in the original submission order.
				if (std::holds_alternative<FCollectedStaticMeshView::FBatch::FRetainedReceiver>(Captured.Source)) continue;
				if (!bShareShadow && FrozenPrimitive.Batches.empty()) FrozenPrimitive.Batches.reserve(Primitive.Batches.size());
				FStaticMeshPreparationCache::FStaticBatchEntry* ShadowEntry = nullptr;
				FResolvedStaticMeshBatch* ShadowBatch = nullptr;
				if (bShareShadow)
				{
					const auto& Handle = std::get<FStaticMeshPreparationCache::FAdmittedBatch>(Captured.Source);
					auto& Entries = Cache.StaticCollection.Batches;
					if (Handle.Index < Entries.size() && Entries[Handle.Index].Snapshot == Handle.Snapshot)
						ShadowEntry = &Entries[Handle.Index];
					if (ShadowEntry && ShadowEntry->ResolvedShadow && ShadowEntry->RasterMode == RasterMode
						&& ShadowEntry->ShadowFacts == Captured.StaticFacts)
					{
						Resolved->SharedShadowBatches.push_back(ShadowEntry->ResolvedShadow);
						continue;
					}
					if (!ShadowStorage)
					{
						// Reserve an upper bound before publishing any alias. A primitive
						// may contribute multiple batches, including across LOD fallbacks.
						size_t Capacity = 0;
						for (const auto& Source : Resolved->Collected->Primitives)
							if (Source.StaticMeshes) Capacity += Source.Batches.size();
						ShadowStorage = std::make_shared<std::vector<FResolvedStaticMeshBatch>>();
						ShadowStorage->reserve(Capacity);
					}
					ShadowBatch = &ShadowStorage->emplace_back();
					Resolved->SharedShadowBatches.emplace_back(ShadowStorage, ShadowBatch);
				}
				auto& FrozenBatch = ShadowBatch ? *ShadowBatch : FrozenPrimitive.Batches.emplace_back();
				const auto& Batch = Captured.GetBatch();
				const auto& Binding = Captured.InputBinding;
				if (!Binding || !Binding->Declaration || Binding->Streams.empty() || !Captured.bFactoryCompatible) continue;
				if (const auto* Static = std::get_if<FStaticMeshPreparationCache::FAdmittedBatch>(&Captured.Source))
					FrozenBatch.Transform = Static->Snapshot->Transform;
				else
					FrozenBatch.Transform = Cache.Admission.ResolveTransform(Primitive.Id, Batch.BatchId, Batch.LocalToWorld);
				if (!FrozenBatch.Transform.bValid) continue;
				const bool bReverseCulling = (FrozenBatch.Transform.Determinant < 0.0) != Captured.bReverseSplineWinding;
				const bool bSplineChangesOrientation = Captured.bSplineChangesOrientation;
				const auto Policy = MeshSectionPolicy(RasterMode, Mode, bDeferred,
					bReverseCulling, bSplineMesh, bSplineChangesOrientation);

				const auto StableSections = Captured.StaticFacts && Cache.Commands
												? Cache.Commands->FindStaticSections(Batch.StaticInputs, Policy)
												: nullptr;
				if (StableSections)
				{
					FrozenBatch.StaticElement = {StableSections->Command, true};
					if (!Captured.bSupportsGPUScene && Owner) FrozenBatch.PrimitiveUniform = Owner->GetPrimitiveUniformBuffer();
					if (ShadowEntry)
					{
						ShadowEntry->RasterMode = RasterMode;
						ShadowEntry->ShadowFacts = Captured.StaticFacts;
						ShadowEntry->ResolvedShadow = Resolved->SharedShadowBatches.back();
					}
					continue;
				}
				const auto Factory = Captured.StaticFacts ? Captured.StaticFacts->Factory : FindMeshVertexFactory(Batch.FactoryKey);
				if (Factory && !Captured.bSupportsGPUScene)
				{
					if (Primitive.StaticMeshes)
					{
						if (Owner) FrozenBatch.PrimitiveUniform = Owner->GetPrimitiveUniformBuffer();
					}
					else
					{
						// Dynamic batches may override the proxy transform and custom data independently.
						const auto Uniform = BuildFallbackPrimitiveUniform({
							.CustomPrimitiveData = Batch.CustomPrimitiveData, .CustomInstanceData = Batch.CustomInstanceData,
							.LocalToWorld = Batch.LocalToWorld, .NormalToWorld = FrozenBatch.Transform.NormalToWorld,
							.WorldToLocal = FrozenBatch.Transform.WorldToLocal,
							.BoundsCenter = Batch.WorldBounds.bIsValid ? Batch.WorldBounds.GetCenter() : FVector3(Batch.LocalToWorld[3])});
						FrozenBatch.PrimitiveUniform = CommandList.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
					}
				}
				if (DefaultLevel != Primitive.FeatureLevel)
				{
					DefaultLevel = Primitive.FeatureLevel;
					Default = FMaterialRenderProxy::GetDefaultMaterial_RenderThread(*DefaultLevel);
					Fallback = Default && CapturedMaterials.ResolveMaterial(Default) ? Default->GetMaterialNoFallback(*DefaultLevel) : nullptr;
				}
				bool bStableMaterials = true;
				FrozenBatch.Elements.resize(Batch.GetNumElements());
				if (Primitive.StaticMeshes && !FrozenBatch.Elements.empty())
				{
					if (auto* Counts = GetMeshWorkCounts()) ++Counts->Sections;
					if (ReceiverCounts) ++ReceiverCounts->ReceiverSectionArrays;
				}
				for (size_t ElementIndex = 0; ElementIndex < Batch.GetNumElements(); ++ElementIndex)
				{
					const auto& Facts = Captured.GetElementFacts(ElementIndex);
					if (Facts.InputOutcome != EGeometrySubmissionOutcome::Submitted || !Facts.SupportsAnyPass()) continue;
					const auto Element = Batch.GetElement(ElementIndex);
					const auto SectionIndex = Element.ElementId;
					auto& Item = FrozenBatch.Elements[ElementIndex];
					auto Pass = EMeshPipelinePass::Forward;
					const auto* RequestedProxy = Batch.StaticInputs ? Element.MaterialRenderProxy :
						CapturedMaterials.ResolveMaterial(Batch.MaterialRenderProxy ? Batch.MaterialRenderProxy.GetReference() : Element.MaterialRenderProxy);
					const auto* Requested = Batch.StaticInputs ? Batch.StaticInputs->Material.get() :
						RequestedProxy ? RequestedProxy->GetMaterialNoFallback(Primitive.FeatureLevel) : nullptr;
					if (!Requested) { Item.bMaterialUnavailable = true; bStableMaterials = false; continue; }
					const auto& Identity = Requested->GetRenderingThreadProperties();
					if (Mode == ERenderPreparationMode::HitProxy) Pass = EMeshPipelinePass::HitProxy;
					else if (Mode == ERenderPreparationMode::ShadowDepth) Pass = EMeshPipelinePass::ShadowDepth;
					else if (Mode == ERenderPreparationMode::SkyCapture) Pass = EMeshPipelinePass::Sky;
					else if (Identity.bIsSky) Pass = bDeferred ? EMeshPipelinePass::HybridSky : EMeshPipelinePass::Sky;
					else if (Identity.BlendMode == EMaterialBlendMode::Translucent) Pass = EMeshPipelinePass::SortedTranslucency;
					else if (bDeferred && Identity.ShadingModel == EMaterialShadingModel::SingleLayerWater) Pass = EMeshPipelinePass::SingleLayerWater;
					else if (bDeferred) Pass = EMeshPipelinePass::GBuffer;
					const auto& Processor = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, Pass);
					if (Pass == EMeshPipelinePass::GBuffer ? !Facts.bSupportsGBuffer
						: Pass == EMeshPipelinePass::ShadowDepth ? !Facts.bSupportsShadow : !Facts.bSupportsForward) continue;
					const auto* Proxy = RequestedProxy;
					if (ReceiverCounts && Primitive.StaticMeshes) ++ReceiverCounts->ReceiverMaterialSelections;
					const auto* Selected = Processor.SelectMaterial(*Requested, Proxy, Fallback, Default,
						*Factory, Primitive.FeatureLevel, Facts.bSupportsGBuffer);
					if (!Selected) { bStableMaterials = false; continue; }
					bStableMaterials &= Proxy == Element.MaterialRenderProxy;

					const auto& Raster = Mode == ERenderPreparationMode::ShadowDepth ? Identity : Selected->GetRenderingThreadProperties();
					const uint64 DrawPolicy = Policy | (uint64(Raster.bTwoSided) << 28) | (uint64(Raster.DepthWritePolicy) << 29);
					const FMeshDrawDescriptionCache::FKey Key{
						Batch.GeometryRecord ? Batch.GeometryRecord->GetRecordId() : 0,
						SectionIndex, Proxy->GetUniformExpressionCache().Representation.GetRecordId(), DrawPolicy, reinterpret_cast<uint64>(Proxy)};
					if (Batch.GeometryRecord && Cache.Commands)
						Item.Command = Cache.Commands->Find(Key, Selected, Proxy);
					if (Item.Command) Item.bTemplateReused = true;
					else
					{
						auto Candidate = std::make_shared<FMeshDrawDescription>();
						Candidate->Material = Selected->shared_from_this();
						Candidate->MaterialRenderProxy = Proxy;
						// Forward views draw translucent sections in Forward after selecting a translucent-compatible material.
						Candidate->PipelinePass = !bDeferred && Pass == EMeshPipelinePass::SortedTranslucency
							? EMeshPipelinePass::Forward : Pass;
						Candidate->GeometryOwner = Batch.GeometryRecord;
						Candidate->SectionIndex = SectionIndex;
						Candidate->Geometry = Element.Draw;
						Candidate->bSupportsGBuffer = Captured.GetElementFacts(ElementIndex).bSupportsGBuffer;
						Candidate->Vertices = Element.Vertices;
						Candidate->Indices = Element.Indices;
						Candidate->MaterialSlotIndex = Element.MaterialSlotIndex;
						Candidate->PipelineKey.VertexDomain = bSplineMesh ? EVertexDeformationDomain::Spline : EVertexDeformationDomain::Local;
						Candidate->PipelineKey.FactoryKey = Batch.FactoryKey;
						Candidate->PipelineKey.LayoutKey = Batch.LayoutKey;
						Candidate->PipelineKey.VertexDeclaration = Binding->Declaration;
						Candidate->PipelineKey.Topology = Element.Draw.Topology;
						const auto PipelineState = MakeMeshPipelineState(Raster, {
							.bWireframe = RasterMode == ERasterMode::Wireframe,
							.bReverseCulling = bReverseCulling,
							.bOrientationChanging = bSplineChangesOrientation});
						Candidate->PipelineKey.Rasterizer = PipelineState.Rasterizer;
						Candidate->PipelineKey.Depth = PipelineState.Depth;
						Candidate->PipelineKey.ColorBlend = PipelineState.ColorBlend;
						const auto BlendMode = Selected->GetRenderingThreadProperties().BlendMode;
						Candidate->Pass = BlendMode == EMaterialBlendMode::Masked ? EMeshBasePass::Masked : BlendMode == EMaterialBlendMode::Translucent ? EMeshBasePass::Translucent :
																														   EMeshBasePass::Opaque;
						FPreparedStaticMeshPrimitive StablePrimitive;
						StablePrimitive.CollectedBinding = Binding;
						Candidate->SortKey = MakeStaticMeshDrawSortKey(StablePrimitive, *Candidate);
						Item.Command = std::move(Candidate);
						if (Batch.GeometryRecord && Cache.Commands) Cache.Commands->Store(Key, Item.Command);
					}
				}
				if (Captured.StaticFacts && Cache.Commands && bStableMaterials)
				{
					auto Sections = std::make_shared<FStaticMeshPassSections>();
					Sections->Facts = Captured.StaticFacts;
					check(FrozenBatch.Elements.size() == 1);
					Sections->Command = FrozenBatch.Elements.front().Command;
					Cache.Commands->StoreStaticSections(Policy, std::move(Sections));
				}
			}
		}
		return Resolved;
	}

	auto BeginStaticMeshView_RenderThread(
		FRHICommandListImmediate& CommandList,
		std::span<const FPrimitiveSceneInfo* const> SceneInfos,
		const FSceneView& View, ERasterMode RasterMode, ERenderPreparationMode Mode,
		FStaticMeshPreparationCache* SharedCache, FSceneVisibilityResult* ReceiverVisibility, FShadowCasterPacket* ShadowPacket,
		FPreparedStaticMeshView* Destination) -> FStaticMeshPreparationWork
	{
		auto Collected = CollectStaticMeshView_RenderThread(CommandList, SceneInfos, View, RasterMode, Mode, SharedCache, ReceiverVisibility, ShadowPacket);
		const auto Resolved = ResolveCollectedStaticMeshView_RenderThread(CommandList, std::move(Collected), SharedCache);
		return StartStaticMeshPreparation(Resolved, MeshPreparationPolicy(), {}, Destination);
	}

	auto FinishStaticMeshView(FStaticMeshPreparationWork Work) -> FPreparedStaticMeshView
	{

		auto Prepared = FinishStaticMeshPreparation(std::move(Work));
		if (Prepared) return std::move(*Prepared);
		DURIN_ERROR("Mesh preparation failed at chunk {} (reason {}).", Prepared.error().ChunkIndex, static_cast<uint32>(Prepared.error().Code));
		FPreparedStaticMeshView Failed;
		Failed.bPreparationFailed = true;
		return Failed;
	}

	static auto PrepareStaticMeshInputRange(const FStaticMeshPreparationInputs& Resolved,
		size_t FirstPrimitive, size_t PrimitiveCount) -> FPreparedStaticMeshView
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareCollectedMeshes");

		check(Resolved.Collected);
		const auto& Collected = *Resolved.Collected;
		const auto& View = Collected.View;
		const FBoxScreenSizeProjection Projection(View);
		FPreparedStaticMeshView Result;
		Result.RenderFrame = Collected.RenderFrame;
		Result.Primitives.reserve(PrimitiveCount);
		auto PreparePrimitive = [&](const FCollectedStaticMeshView::FPrimitive& Primitive) {
			if (!Resolved.Primitives[&Primitive - Collected.Primitives.data()].bSourceAvailable)
			{
				++Result.VisibleCandidates; ++Result.RejectedPrimitives;
				return;
			}
			if (!Primitive.bPresent)
			{
				++Result.RejectedPrimitives;
				return;
			}
			constexpr auto FailureIndex = static_cast<size_t>(EGeometrySubmissionOutcome::ResourceFailure);
			if (Primitive.Outcomes[FailureIndex])
				Result.UnavailableBatches.push_back({Primitive.Id, std::nullopt});
			const bool bSplineMesh = Primitive.bSplineMesh;
			++Result.VisibleCandidates;
			if (bSplineMesh) ++Result.VisibleSplineCandidates;
			else ++Result.VisibleLocalCandidates;
			++Result.SharedPrimitiveFactBuilds;
			const auto ProjectionStatus = Primitive.ProjectionStatus ? *Primitive.ProjectionStatus
				: Projection.Project(Primitive.WorldBounds).Status;
			if (ProjectionStatus != EProjectedScreenSizeStatus::Valid) ++Result.ProjectedSizeFallbacks;
			for (size_t I = 0; I < Result.SubmissionOutcomes.size(); ++I)
				Result.SubmissionOutcomes[I] += Primitive.Outcomes[I];
			if (Primitive.Batches.empty())
			{
				++Result.RejectedPrimitives;
				return;
			}
			const size_t FirstPrimitiveBatch = Result.Primitives.size();
			size_t NextResolvedBatch = 0;
			auto PrepareBatch = [&](const FCollectedStaticMeshView::FBatch& Captured) {
				const auto* Receiver = std::get_if<FCollectedStaticMeshView::FBatch::FRetainedReceiver>(&Captured.Source);
				const auto* FrozenBatch = Receiver ? nullptr :
					&Resolved.GetBatch(&Primitive - Collected.Primitives.data(), NextResolvedBatch++);
				const auto& Batch = Captured.GetBatch();
				const auto& Binding = Captured.InputBinding;
				if (!Binding || !Binding->Declaration || Binding->Streams.empty())
				{
					++Result.SubmissionOutcomes[static_cast<size_t>(EGeometrySubmissionOutcome::ResourceFailure)];
					return;
				}
				if (!Captured.bFactoryCompatible)
				{
					++Result.SubmissionOutcomes[static_cast<size_t>(EGeometrySubmissionOutcome::Unsupported)];
					return;
				}
				const uint32 RequestedLODIndex = Captured.RequestedLOD;
				const uint32 SelectedLODIndex = Batch.SelectedLOD;

				const auto& Transform = Receiver ? Receiver->Transform : FrozenBatch->Transform;
				const auto& LocalToWorld = Transform.LocalToWorld;
				const auto& Bounds = Receiver ? Primitive.WorldBounds : Batch.WorldBounds;
				if (!Transform.bValid) return;
				const auto& NormalToWorld = Transform.NormalToWorld;
				const auto& WorldToLocal = Transform.WorldToLocal;
				FVector3 BoundsCenter;
				if (Bounds.bIsValid && Math::IsFinite(Bounds.Min) && Math::IsFinite(Bounds.Max))
					BoundsCenter = Bounds.GetCenter();
				else
				{
					const FVector4 Origin = LocalToWorld * FVector4(0.0, 0.0, 0.0, 1.0);
					if (!Math::IsFinite(Origin)) return;
					BoundsCenter = FVector3(Origin);
				}
				const bool bReusePrimitive = Primitive.StaticMeshes && Result.Primitives.size() > FirstPrimitiveBatch
					&& Result.Primitives.back().GeometryRecord == Batch.GeometryRecord
					&& Result.Primitives.back().SelectedLODIndex == SelectedLODIndex;
				const uint32 PrimitiveIndex = static_cast<uint32>(Result.Primitives.size() - (bReusePrimitive ? 1 : 0));
				if (!bReusePrimitive)
				{
					Result.Primitives.push_back({.CustomPrimitiveData = Receiver ? Receiver->CustomPrimitiveData : Batch.CustomPrimitiveData,
						.CustomInstanceData = Receiver ? Receiver->CustomInstanceData : Batch.CustomInstanceData,
						.PrimitiveId = Primitive.Id,
						.BatchId = Batch.BatchId,
						.PrimitiveIdMode = Batch.PrimitiveIdMode,
						.PersistentPrimitiveIndex = Primitive.PersistentPrimitiveIndex,
						.InstanceSceneDataId = Batch.InstanceSceneDataId,
						.InstanceRuns = Batch.InstanceRuns,
						.RequestedLODIndex = RequestedLODIndex,
						.SelectedLODIndex = SelectedLODIndex,
						.VertexDomain = bSplineMesh ? EVertexDeformationDomain::Spline : EVertexDeformationDomain::Local,
						.CollectedBinding = Binding,
						.GeometryRecord = Batch.GeometryRecord,
						.WorldBounds = Bounds,
						.LocalToWorld = LocalToWorld,
						.NormalToWorld = NormalToWorld,
						.WorldToLocal = WorldToLocal,
						.BoundsCenter = BoundsCenter,
						.StaticMeshes = Primitive.StaticMeshes, .SceneInfo = Primitive.SceneInfo,
						.PrimitiveUniform = Receiver ? Receiver->PrimitiveUniform : FrozenBatch->PrimitiveUniform});
				}
				const size_t FirstSectionCount = Result.GetNumSections();
				const size_t FirstTriangleCount = Result.SelectedTriangles;

				for (size_t ElementIndex = 0; ElementIndex < Batch.GetNumElements(); ++ElementIndex)
				{
					const auto Element = Captured.GetElement(ElementIndex);
					if (!Batch.GeometryRecord)
					{
						++Result.DynamicGeometryInputValidations;
						const auto InputOutcome = Captured.GetElementFacts(ElementIndex).InputOutcome;
						if (InputOutcome != EGeometrySubmissionOutcome::Submitted)
						{
							++Result.SubmissionOutcomes[static_cast<size_t>(InputOutcome)];
							continue;
						}
					}
					else ++Result.PublishedGeometryElements;
					if (!Captured.GetElementFacts(ElementIndex).SupportsAnyPass())
					{
						++Result.SubmissionOutcomes[static_cast<size_t>(EGeometrySubmissionOutcome::Unsupported)];
						continue;
					}
					const size_t TriangleCount = Element.Draw.Topology == EGeometryTopology::TriangleList ? Element.Draw.ElementCount / 3 : 0;
					const uint64 SectionIndex = Element.ElementId;
					++Result.SharedSectionFactBuilds;
					FPreparedStaticMeshDraw Item;
					const auto& FrozenElement = Receiver ? Receiver->Section : FrozenBatch->GetElement(ElementIndex);
					if (!FrozenElement.Command)
					{
						if (FrozenElement.bMaterialUnavailable)
						{
							++Result.SubmissionOutcomes[static_cast<size_t>(EGeometrySubmissionOutcome::ResourceFailure)];
						}
						continue;
					}
					if (Collected.Mode == ERenderPreparationMode::SkyCapture && !FrozenElement.Command->Material->GetRenderingThreadProperties().bIsSky) continue;
					Item.Command = FrozenElement.Command;
					Item.RasterBias = Collected.RasterBias;
					Item.StaticMeshIndex = Captured.StaticMeshIndex;
					Item.BatchElementIndex = static_cast<uint32>(ElementIndex);
					if (FrozenElement.bTemplateReused) ++Result.DrawDescriptionReuses;
					else ++Result.DrawDescriptionBuilds;
					Item.SortKey.State = {Item.Command, &Item.Command->SortKey};
					Item.PrimitiveIndex = PrimitiveIndex;
					Item.SortKey.PrimitiveId = Primitive.Id.Value;
					Item.SortKey.BatchId = Batch.BatchId;
					Item.SortKey.SelectedLODIndex = SelectedLODIndex;

					switch (Item.Command->Pass)
					{
					case EMeshBasePass::Opaque:
						++Result.OpaqueSections;
						Result.OpaqueTriangles += TriangleCount;
						Result.Opaque.push_back(std::move(Item));
						break;
					case EMeshBasePass::Masked:
						++Result.MaskedSections;
						Result.MaskedTriangles += TriangleCount;
						Result.Masked.push_back(std::move(Item));
						break;
					case EMeshBasePass::Translucent:
					{
						FVector3 SortCenter = BoundsCenter;
						if (Element.LocalBounds.bIsValid && Math::IsFinite(Element.LocalBounds.Min) && Math::IsFinite(Element.LocalBounds.Max))
						{
							const FVector4 Center = LocalToWorld * FVector4(Element.LocalBounds.GetCenter(), 1.0);
							if (Math::IsFinite(Center)) SortCenter = FVector3(Center);
						}
						if (!Math::IsFinite(SortCenter)) SortCenter = FVector3(LocalToWorld[3]);
						Item.TranslucentSortDepth = ComputeTranslucentSortDepth(View, SortCenter);
						if (!std::isfinite(Item.TranslucentSortDepth)) continue;
						++Result.TranslucentSections;
						Result.TranslucentTriangles += TriangleCount;
						Result.Translucent.push_back(std::move(Item));
						break;
					}
					}
					auto& Demand = Result.Primitives[PrimitiveIndex].GPUSceneInstanceCount;
					if (Primitive.StaticMeshes && Captured.StaticMeshIndex < Primitive.StaticMeshes->Meshes.size())
						Demand = std::max(Demand, Primitive.StaticMeshes->Meshes[Captured.StaticMeshIndex].GPUSceneInstanceCount);
					else if (Captured.bSupportsGPUScene)
						Demand = std::max({Demand, 1u, Element.Draw.InstanceCount});
					Result.SelectedTriangles += TriangleCount;
				}

				const size_t PreparedSectionCount =
					Result.GetNumSections() - FirstSectionCount;
				if (PreparedSectionCount == 0)
				{
					if (!bReusePrimitive) Result.Primitives.pop_back();
					Result.SelectedTriangles = FirstTriangleCount;
					return;
				}
				if (bSplineMesh)
				{
					Result.PreparedSplineSections += PreparedSectionCount;
					Result.PreparedSplineTriangles += Result.SelectedTriangles - FirstTriangleCount;
					Result.RetainedSplineDeformationBytes += Batch.RetainedDeformationBytes;
					Result.AcceptedSplineDynamicUpdates += Batch.AcceptedDynamicUpdates;
				}
				Result.SelectedSections += PreparedSectionCount;
				if (bReusePrimitive) return;
				if (SelectedLODIndex != RequestedLODIndex) ++Result.ResourceFallbacks;
				++Result.SelectedLODFactBuilds;
			};
			for (const auto& Batch : Primitive.Batches)
			{
				const auto Before = Result.SubmissionOutcomes[FailureIndex];
				PrepareBatch(Batch);
				if (Result.SubmissionOutcomes[FailureIndex] != Before)
					Result.UnavailableBatches.push_back({Primitive.Id, Batch.GetBatch().BatchId});
			}
			if (Result.Primitives.size() == FirstPrimitiveBatch) ++Result.RejectedPrimitives;
			else if (bSplineMesh) ++Result.PreparedSplinePrimitives;
			else ++Result.PreparedLocalPrimitives;
		};
		std::ranges::for_each(std::span(Collected.Primitives).subspan(FirstPrimitive, PrimitiveCount), PreparePrimitive);
		return Result;
	}

	auto FResolvedStaticMeshView::GetInstanceCullingDrawParams(FRDGBuilder& Graph,
		TRDGUniformBufferRef<FGPUSceneResourceParameters> SceneUniformBuffer,
		FInstanceCullingDrawParams Parameters) const -> FInstanceCullingDrawParams
	{
		if (!GPUScenePrimitives.Context) return Parameters;
		require(SceneUniformBuffer.operator->());
		Parameters.Scene = SceneUniformBuffer;
		if (const auto Buffer = DirectInstanceIds)
			Parameters.InstanceIds[Parameters.Direct] = Graph.CreateUniformBuffer(FInstanceIdShaderParameters{Graph.CreateSRV(Buffer, 0, Buffer->Desc.Size)});
		return Parameters;
	}
	static auto ResolvePersistentInstances(FGPUScene& Scene, const FPreparedStaticMeshPrimitive& Primitive,
		FGPUScenePrimitiveData& Result) -> bool
	{
		const auto Index = Primitive.PersistentPrimitiveIndex;
		const auto* Info = Scene.GetPrimitiveSceneInfo(Index);
		if (!Info || (Primitive.SceneInfo.IsSceneBound() && Primitive.SceneInfo.Resolve() != Info)) return false;
		if (!Primitive.InstanceRuns)
		{
			const auto Id = Scene.FindInstanceId(Index, Primitive.InstanceSceneDataId);
			if (!Id) return false;
			Result.InstanceId = *Id;
			return true;
		}

		const auto& Runs = *Primitive.InstanceRuns;
		const uint64 End = uint64(Info->InstanceSceneDataOffset) + Info->NumInstanceSceneDataEntries;
		Result.InstanceRanges.reserve(Runs.Runs.size());
		uint64 Count = 0;
		for (const auto& Run : Runs.Runs)
		{
			const auto First = Scene.FindInstanceId(Index, Run.FirstInstance);
			if (!First || !Run.NumInstances || uint64(*First) + Run.NumInstances > End) return false;
			Result.InstanceRanges.push_back({*First, Run.NumInstances});
			Count += Run.NumInstances;
		}
		if (!Count || Count != Runs.NumInstances) return false;
		Result.RangeInstanceCount = Runs.NumInstances;
		Result.InstanceId = Result.InstanceRanges.front().FirstInstance;
		return true;
	}

	auto FGPUScenePrimitiveCollector::Collect(const FPreparedStaticMeshView& Prepared, FGPUSceneDynamicContext& InContext,
		std::vector<uint32>* DirectIds)
		-> FGPUScenePrimitiveCollector
	{
		CheckRenderingThread();
		if (InContext.CollectionState == FGPUSceneDynamicContext::ECollectionState::Frozen) return {};
		FGPUScenePrimitiveCollector Results;
		Results.Records.resize(Prepared.Primitives.size());
		uint64 NumIds = 0;
		for (uint32 Index = 0; Index < Prepared.Primitives.size(); ++Index)
		{
			const auto& Primitive = Prepared.Primitives[Index];
			if (!Primitive.GPUSceneInstanceCount) continue;
			NumIds += Primitive.GPUSceneInstanceCount;
			if (InContext.IsUsingPersistentGPUScene() && Primitive.PrimitiveIdMode == EPrimitiveIdMode::PrimID_FromPrimitiveSceneInfo)
			{
				if (!ResolvePersistentInstances(InContext.GetGPUScene(), Primitive, Results.Records[Index])) return {};
			}
			else Results.Add(Index);
		}
		if (!NumIds) return Results;
		if (DirectIds)
		{
			NumIds += DirectIds->size();
			if (NumIds > UINT32_MAX / sizeof(uint32)) return {};
			DirectIds->reserve(static_cast<size_t>(NumIds));
		}
		// Validate every persistent reference and the optional upload size before committing dynamic slots.
		if (!Results.Commit(Prepared, InContext)) return {};
		if (DirectIds)
		{
			for (size_t Index = 0; Index < Results.Records.size(); ++Index)
			{
				const auto Count = Prepared.Primitives[Index].GPUSceneInstanceCount;
				if (!Count) continue;
				auto& Result = Results.Records[Index];
				Result.InstanceIdOffset = static_cast<uint32>(DirectIds->size());
				DirectIds->insert(DirectIds->end(), Count, Result.InstanceId);
			}
		}
		return Results;
	}

	auto FGPUScenePrimitiveCollector::Commit(const FPreparedStaticMeshView& Prepared, FGPUSceneDynamicContext& InContext) -> bool
	{
		auto Dynamic = std::move(DynamicIndices);
		auto& GPUScene = InContext.GetGPUScene();
		if (!Dynamic.empty())
		{
			const auto Range = GPUScene.AllocateDynamicPrimitiveRange(static_cast<uint32>(Dynamic.size()));
			for (uint32 Offset = 0; Offset < Range.Count; ++Offset)
			{
				const auto Index = Dynamic[Offset];
				const auto& Primitive = Prepared.Primitives[Index];
				if (!GPUScene.WriteDynamicPrimitive(Range, Offset, Primitive.LocalToWorld, Primitive.WorldBounds,
					Primitive.CustomPrimitiveData, Primitive.CustomInstanceData))
				{
					GPUScene.ReleaseDynamicPrimitiveRange(Range);
					return false;
				}
				Records[Index].InstanceId = Range.InstanceOffset + Offset;
			}
			InContext.Allocations.push_back(Range);
		}
		InContext.CollectionState = FGPUSceneDynamicContext::ECollectionState::Collecting;
		Context = &InContext;
		return true;
	}

	auto AdmitStaticMeshDraws(FPreparedStaticMeshView& View, FResolvedStaticMeshView& Resources) -> size_t
	{
		// Joining here keeps the prepared draw spans stable through the last build.
		for (const auto& Pass : Resources.MeshDrawCommandPasses)
			if (Pass) Pass->FinishDynamicMeshDrawCommands(Resources);
		std::unordered_set<uint64> AffectedPrimitives;
		std::set<std::pair<uint64, uint64>> WithheldBatches;
		for (const auto& Failure : View.UnavailableBatches)
		{
			AffectedPrimitives.insert(Failure.PrimitiveId.Value);
			if (Failure.BatchId) WithheldBatches.emplace(Failure.PrimitiveId.Value, *Failure.BatchId);
		}
		for (const auto* Bucket : {&View.Opaque, &View.Masked, &View.Translucent})
			for (const auto& Draw : *Bucket)
				if (!Resources.IsReady(Draw))
					if (const auto* Primitive = View.GetPrimitive(Draw))
					{
						AffectedPrimitives.insert(Primitive->PrimitiveId.Value);
						WithheldBatches.emplace(Primitive->PrimitiveId.Value, Draw.SortKey.BatchId);
					}

		for (auto* Bucket : {&View.Opaque, &View.Masked, &View.Translucent})
			std::erase_if(*Bucket, [&](const auto& Draw) {
				const auto* Primitive = View.GetPrimitive(Draw);
				return !Primitive || WithheldBatches.contains({Primitive->PrimitiveId.Value, Draw.SortKey.BatchId});
			});
		return AffectedPrimitives.size();
	}

	static auto FinalizeStaticMeshPreparation(FPreparedStaticMeshView& Result) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.FinalizeMeshPreparation");

		Result.RejectedSplinePrimitives = Result.VisibleSplineCandidates
										  - std::min(Result.VisibleSplineCandidates, Result.PreparedSplinePrimitives);
		auto CountStateGroups = [](const auto& Bucket) -> size_t {
			if (Bucket.empty())
			{
				return 0;
			}
			size_t Groups = 1;
			for (size_t Index = 1; Index < Bucket.size(); ++Index)
			{
				const FMeshDrawSortKey& Previous =
					Bucket[Index - 1].SortKey.GetState();
				const FMeshDrawSortKey& Current = Bucket[Index].SortKey.GetState();
				const bool bStateChanged = Previous.Pipeline != Current.Pipeline
										   || Previous.MaterialUniform != Current.MaterialUniform
										   || Previous.VertexFactory != Current.VertexFactory;
				Groups += bStateChanged ? 1u : 0u;
			}
			return Groups;
		};
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.SortMeshDraws");
			Result.OpaqueInputStateGroups = CountStateGroups(Result.Opaque);
			Result.MaskedInputStateGroups = CountStateGroups(Result.Masked);
			auto StateSort = [](const FPreparedStaticMeshDraw& A,
								const FPreparedStaticMeshDraw& B) {
				return A.SortKey < B.SortKey;
			};
			std::ranges::sort(Result.Opaque, StateSort);
			std::ranges::sort(Result.Masked, StateSort);
			std::ranges::sort(
				Result.Translucent,
				[](const FPreparedStaticMeshDraw& A,
				   const FPreparedStaticMeshDraw& B) {
					if (A.TranslucentSortDepth
						!= B.TranslucentSortDepth)
					{
						return A.TranslucentSortDepth
							   > B.TranslucentSortDepth;
					}
					return A.SortKey < B.SortKey;
				}
			);
			AssignResolvedIndices(Result.Opaque, Result.Masked, Result.Translucent);
			// Build a separate group schedule without disturbing translucent draw order.
			FMeshMaterialGroups UniformGroups;
			for (auto* Bucket : {&Result.Opaque, &Result.Masked, &Result.Translucent})
				for (auto& Draw : *Bucket)
				{
					const auto Group = UniformGroups.ResolveMaterial(Draw.Command->MaterialRenderProxy.GetReference());
					require(Group.has_value());
					if (*Group == Result.MaterialUniformGroups.size())
						Result.MaterialUniformGroups.push_back({Draw.ResolvedIndex});
					Draw.MaterialUniformIndex = *Group;
				}
		}
		Result.OpaqueStateGroups = CountStateGroups(Result.Opaque);
		Result.MaskedStateGroups = CountStateGroups(Result.Masked);
		const bool bOpaqueGroupingDidNotRegress =
			Result.OpaqueStateGroups <= Result.OpaqueInputStateGroups;
		const bool bMaskedGroupingDidNotRegress =
			Result.MaskedStateGroups <= Result.MaskedInputStateGroups;
		check(bOpaqueGroupingDidNotRegress);
		check(bMaskedGroupingDidNotRegress);
		const size_t PreparedPrimitiveCount = Result.PreparedLocalPrimitives + Result.PreparedSplinePrimitives;
		const size_t PreparedDrawCount = Result.GetNumSections();
		const bool bPrimitiveCountersConserved = Result.VisibleCandidates
												 == PreparedPrimitiveCount + Result.RejectedPrimitives;
		const bool bSectionCountersConserved =
			Result.SelectedSections == PreparedDrawCount;
		const bool bPassSectionCountersConserved = Result.SelectedSections
												   == Result.OpaqueSections + Result.MaskedSections
														  + Result.TranslucentSections;
		const bool bPassTriangleCountersConserved = Result.SelectedTriangles
													== Result.OpaqueTriangles + Result.MaskedTriangles
														   + Result.TranslucentTriangles;
		check(bPrimitiveCountersConserved);
		check(bSectionCountersConserved);
		check(bPassSectionCountersConserved);
		check(bPassTriangleCountersConserved);
		DURIN_PROFILE_CPU_ZONE_TEXT(std::format("prepared_batches={} draws={} opaque={} masked={} translucent={}", Result.Primitives.size(), Result.GetNumSections(), Result.Opaque.size(), Result.Masked.size(), Result.Translucent.size()));
	}
	auto PrepareStaticMeshInputs(const FStaticMeshPreparationInputs& Inputs) -> FPreparedStaticMeshView
	{
		check(Inputs.Collected);
		auto Result = PrepareStaticMeshInputRange(Inputs, 0, Inputs.Collected->Primitives.size());
		FinalizeStaticMeshPreparation(Result);
		return Result;
	}

	auto PrepareStaticMeshInputChunk(std::shared_ptr<const FStaticMeshPreparationInputs> Inputs,
		size_t FirstPrimitive, size_t PrimitiveCount) -> FStaticMeshPreparationChunk
	{
		check(Inputs && Inputs->Collected);
		check(FirstPrimitive <= Inputs->Collected->Primitives.size()
			&& PrimitiveCount <= Inputs->Collected->Primitives.size() - FirstPrimitive);
		FStaticMeshPreparationChunk Chunk{std::move(Inputs), FirstPrimitive, PrimitiveCount};
		Chunk.Output = PrepareStaticMeshInputRange(*Chunk.Inputs, FirstPrimitive, PrimitiveCount);
		return Chunk;
	}

	auto MergeStaticMeshPreparationChunks(std::vector<FStaticMeshPreparationChunk> Chunks)
		-> std::expected<FPreparedStaticMeshView, EStaticMeshPreparationMergeError>
	{
		using EError = EStaticMeshPreparationMergeError;
		if (Chunks.empty()) return std::unexpected(EError::EmptyChunks);
		const auto Inputs = Chunks.front().Inputs;
		if (!Inputs || !Inputs->Collected) return std::unexpected(EError::MismatchedInputs);
		const size_t Total = Inputs->Collected->Primitives.size();
		for (const auto& Chunk : Chunks)
		{
			if (Chunk.Inputs != Inputs) return std::unexpected(EError::MismatchedInputs);
			if (Chunk.FirstPrimitive > Total || Chunk.PrimitiveCount > Total - Chunk.FirstPrimitive
				|| (Chunk.PrimitiveCount == 0 && (Total != 0 || Chunks.size() != 1)))
				return std::unexpected(EError::InvalidRange);
		}
		std::ranges::sort(Chunks, {}, &FStaticMeshPreparationChunk::FirstPrimitive);
		size_t Next = 0;
		size_t OutputPrimitives = 0;
		std::array<size_t, 3> DrawCounts{};
		for (const auto& Chunk : Chunks)
		{
			if (Chunk.FirstPrimitive != Next) return std::unexpected(EError::IncompleteCoverage);
			Next += Chunk.PrimitiveCount;
			if (Chunk.Output.Primitives.size() > UINT32_MAX - OutputPrimitives)
				return std::unexpected(EError::TooManyPrimitives);
			OutputPrimitives += Chunk.Output.Primitives.size();
			DrawCounts[0] += Chunk.Output.Opaque.size();
			DrawCounts[1] += Chunk.Output.Masked.size();
			DrawCounts[2] += Chunk.Output.Translucent.size();
		}
		if (Next != Total) return std::unexpected(EError::IncompleteCoverage);
		FPreparedStaticMeshView Result;
		Result.RenderFrame = Inputs->Collected->RenderFrame;
		Result.Primitives.reserve(OutputPrimitives);
		Result.Opaque.reserve(DrawCounts[0]);
		Result.Masked.reserve(DrawCounts[1]);
		Result.Translucent.reserve(DrawCounts[2]);
		auto AppendDraws = [](auto& Target, auto& Source, uint32 PrimitiveBase) {
			for (auto& Draw : Source)
			{
				Draw.PrimitiveIndex += PrimitiveBase;
				Target.push_back(std::move(Draw));
			}
		};
		for (auto& Chunk : Chunks)
		{
			const auto PrimitiveBase = static_cast<uint32>(Result.Primitives.size());
			Result.Primitives.insert(Result.Primitives.end(), std::make_move_iterator(Chunk.Output.Primitives.begin()),
				std::make_move_iterator(Chunk.Output.Primitives.end()));
			AppendDraws(Result.Opaque, Chunk.Output.Opaque, PrimitiveBase);
			AppendDraws(Result.Masked, Chunk.Output.Masked, PrimitiveBase);
			AppendDraws(Result.Translucent, Chunk.Output.Translucent, PrimitiveBase);
			for (size_t Index = 0; Index < Result.SubmissionOutcomes.size(); ++Index)
				Result.SubmissionOutcomes[Index] += Chunk.Output.SubmissionOutcomes[Index];
			Result.UnavailableBatches.insert(Result.UnavailableBatches.end(),
				Chunk.Output.UnavailableBatches.begin(), Chunk.Output.UnavailableBatches.end());
			Result.VisibleCandidates += Chunk.Output.VisibleCandidates;
			Result.VisibleLocalCandidates += Chunk.Output.VisibleLocalCandidates;
			Result.VisibleSplineCandidates += Chunk.Output.VisibleSplineCandidates;
			Result.PreparedLocalPrimitives += Chunk.Output.PreparedLocalPrimitives;
			Result.PreparedSplinePrimitives += Chunk.Output.PreparedSplinePrimitives;
			Result.PreparedSplineSections += Chunk.Output.PreparedSplineSections;
			Result.PreparedSplineTriangles += Chunk.Output.PreparedSplineTriangles;
			Result.RetainedSplineDeformationBytes += Chunk.Output.RetainedSplineDeformationBytes;
			Result.AcceptedSplineDynamicUpdates += Chunk.Output.AcceptedSplineDynamicUpdates;
			Result.RejectedPrimitives += Chunk.Output.RejectedPrimitives;
			Result.ProjectedSizeFallbacks += Chunk.Output.ProjectedSizeFallbacks;
			Result.ResourceFallbacks += Chunk.Output.ResourceFallbacks;
			Result.SelectedSections += Chunk.Output.SelectedSections;
			Result.SelectedTriangles += Chunk.Output.SelectedTriangles;
			Result.OpaqueSections += Chunk.Output.OpaqueSections;
			Result.MaskedSections += Chunk.Output.MaskedSections;
			Result.TranslucentSections += Chunk.Output.TranslucentSections;
			Result.OpaqueTriangles += Chunk.Output.OpaqueTriangles;
			Result.MaskedTriangles += Chunk.Output.MaskedTriangles;
			Result.TranslucentTriangles += Chunk.Output.TranslucentTriangles;
			Result.SharedPrimitiveFactBuilds += Chunk.Output.SharedPrimitiveFactBuilds;
			Result.SelectedLODFactBuilds += Chunk.Output.SelectedLODFactBuilds;
			Result.SharedSectionFactBuilds += Chunk.Output.SharedSectionFactBuilds;
			Result.DynamicGeometryInputValidations += Chunk.Output.DynamicGeometryInputValidations;
			Result.PublishedGeometryElements += Chunk.Output.PublishedGeometryElements;
			Result.DrawDescriptionBuilds += Chunk.Output.DrawDescriptionBuilds;
			Result.DrawDescriptionReuses += Chunk.Output.DrawDescriptionReuses;
		}
		FinalizeStaticMeshPreparation(Result);
		return Result;
	}
	FStaticMeshPreparationWork::~FStaticMeshPreparationWork()
	{
		if (Completion.IsValid())
		{
			if (!Completion.IsCompleted()) require(Completion.Wait());
		}
		else if (!Workers.empty()) require(Tasks::Wait(Workers));
	}

	auto StartStaticMeshPreparation(std::shared_ptr<const FStaticMeshPreparationInputs> Inputs,
		EStaticMeshPreparationPolicy Policy, std::function<bool()> IsCancellationRequested, FPreparedStaticMeshView* Destination) -> FStaticMeshPreparationWork
	{
		check(Inputs && Inputs->Collected);
		check(!Destination || !IsCancellationRequested);
		FStaticMeshPreparationWork Work;
		Work.IsCancellationRequested = std::move(IsCancellationRequested);
		Work.bCanceled = Work.IsCancellationRequested && Work.IsCancellationRequested();
		if (Work.bCanceled) return Work;
		const size_t Count = Inputs->Collected->Primitives.size();
		if (!ShouldScheduleMeshPreparation(Count, Policy))
		{
			if (Destination) *Destination = PrepareStaticMeshInputs(*Inputs);
			else Work.InlineOutput = PrepareStaticMeshInputs(*Inputs);
			return Work;
		}

		constexpr size_t ChunkSize = 128;
		constexpr size_t MaxWorkers = 8;
		// Independent receiver and cascade tasks can fill their final storage
		// without moving every prepared primitive through a chunk merge.
		if (Destination && Policy == EStaticMeshPreparationPolicy::Auto && Count <= ChunkSize * MaxWorkers)
		{
			Work.Completion = Tasks::Launch("Renderer.PrepareMeshView", [Inputs = std::move(Inputs), Destination] {
				*Destination = PrepareStaticMeshInputs(*Inputs);
				Destination->PreparationTaskCount = 1;
			});
			return Work;
		}
		const size_t ChunkCount = 1 + (Count - 1) / ChunkSize;
		const size_t WorkerCount = std::min(MaxWorkers, ChunkCount);
		auto Chunks = std::make_shared<std::vector<FStaticMeshPreparationChunk>>(ChunkCount);
		Work.Workers.reserve(WorkerCount);
		for (size_t WorkerIndex = 0; WorkerIndex < WorkerCount; ++WorkerIndex)
		{
			Work.Workers.push_back(Tasks::Launch("Renderer.PrepareMeshChunks",
				[Inputs, Chunks, Count, ChunkSize, WorkerIndex, WorkerCount] {
					for (size_t Index = WorkerIndex; Index < Chunks->size(); Index += WorkerCount)
					{
						const size_t First = Index * ChunkSize;
						(*Chunks)[Index] = PrepareStaticMeshInputChunk(Inputs, First, std::min(ChunkSize, Count - First));
					}
				}));
		}
		auto Finalize = [Chunks]() -> FStaticMeshPreparationWork::FResult {
			for (size_t Index = 0; Index < Chunks->size(); ++Index)
			{
				if (!(*Chunks)[Index].Inputs)
					return std::unexpected(FStaticMeshPreparationError{.Code = EStaticMeshPreparationFailure::MissingChunk, .ChunkIndex = Index});
			}
			const size_t PreparedChunks = Chunks->size();
			auto Merged = MergeStaticMeshPreparationChunks(std::move(*Chunks));
			if (!Merged) return std::unexpected(FStaticMeshPreparationError{.Code = EStaticMeshPreparationFailure::Merge, .MergeError = Merged.error()});
			Merged->PreparationTaskCount = PreparedChunks;
			return std::move(*Merged);
		};
		if (!Destination) Work.AsyncOutput = std::make_unique<FStaticMeshPreparationWork::FResult>();
		Work.Completion = Tasks::Launch("Renderer.FinalizeMeshPreparation",
			[Finalize = std::move(Finalize), Destination, Output = Work.AsyncOutput.get()] {
				auto Result = Finalize();
				if (Output) *Output = std::move(Result);
				else if (Result) *Destination = std::move(*Result);
				else Destination->bPreparationFailed = true;
			}, Work.Workers);
		return Work;
	}

	auto FinishStaticMeshPreparation(FStaticMeshPreparationWork Work)
		-> std::expected<FPreparedStaticMeshView, FStaticMeshPreparationError>
	{
		const auto IsCanceled = [&] {
			return Work.bCanceled || (Work.IsCancellationRequested && Work.IsCancellationRequested());
		};
		if (IsCanceled()) return std::unexpected(FStaticMeshPreparationError{.Code = EStaticMeshPreparationFailure::Canceled});
		if (Work.InlineOutput) return std::move(*Work.InlineOutput);
		if (!Work.Completion.IsCompleted()) require(Work.Completion.Wait());

		if (IsCanceled()) return std::unexpected(FStaticMeshPreparationError{.Code = EStaticMeshPreparationFailure::Canceled});
		require(Work.AsyncOutput);
		return std::move(*Work.AsyncOutput);
	}
} // namespace Durin

namespace Durin::RendererPrivate
{
	auto BuildFallbackPrimitiveUniform(
		const FPreparedStaticMeshPrimitive& Primitive) -> FMeshFallbackPrimitiveUniform
	{
		FMeshFallbackPrimitiveUniform TransformUniform;
		TransformUniform.CustomPrimitiveData = Primitive.CustomPrimitiveData;
		TransformUniform.CustomInstanceData = Primitive.CustomInstanceData;
		const FVector3 Origin(Primitive.LocalToWorld[3]);
		FMatrix LocalToWorld = Primitive.LocalToWorld;
		LocalToWorld[3] = FVector4(0.0, 0.0, 0.0, 1.0);
		TransformUniform.LocalToWorld = Math::TransposeToFloat(LocalToWorld);
		TransformUniform.NormalToWorld = Primitive.NormalToWorld;
		TransformUniform.WorldToLocal = Math::TransposeToFloat(
			Primitive.WorldToLocal * Math::TranslationMatrix(Origin));
		TransformUniform.BoundsCenter = FVector4f(FVector3f(Primitive.BoundsCenter - Origin), 1.0f);
		const FVector3f OriginHigh(Origin);
		TransformUniform.WorldOriginHigh = FVector4f(OriginHigh, 0.0f);
		TransformUniform.WorldOriginLow = FVector4f(FVector3f(Origin - FVector3(OriginHigh)), 0.0f);
		TransformUniform.TransformParams.x = Math::LinearDeterminant(Primitive.LocalToWorld) < 0.0 ? -1.0f : 1.0f;
		return TransformUniform;
	}

}
