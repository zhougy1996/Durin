#include "Viewport/TransformProxy.h"
#include "Components/SceneComponent.h"

#include "DObject/ObjectLifecycle.h"
#include "Math/Operations.h"
#include "Math/TransformDecomposition.h"
#include "Misc/ITransaction.h"
#include "Templates/GuardValue.h"

namespace Durin
{
	using namespace LevelEditor;
	namespace
	{
		constexpr double Epsilon = 1.e-8;

		auto SameTransform(const FTransform& A, const FTransform& B) -> bool
		{
			return Math::Length(A.Translation - B.Translation) <= Epsilon
				&& Math::Length(A.Scale3D - B.Scale3D) <= Epsilon
				&& 1.0 - std::abs(Math::Dot(Math::Normalize(A.Rotation), Math::Normalize(B.Rotation))) <= Epsilon;
		}
		struct FFrameMapping
		{
			FTransform Basis;
			std::optional<FMatrix> Scale;
			const FTransform& Reference;
			FVector3 ScaleRatio{1.0};
			bool bRotatePerObject;

			FFrameMapping(const FTransform& Frame, const FTransform& Reference, bool bRotatePerObject)
				: Basis(Frame), Reference(Reference), bRotatePerObject(bRotatePerObject)
			{
				Basis.Scale3D = FVector3(1.0);
				if (Frame.Scale3D != Reference.Scale3D)
				{
					ScaleRatio = Frame.Scale3D / Reference.Scale3D;
					if (!bRotatePerObject) Scale = Math::ScaleMatrix(ScaleRatio);
				}
			}

			bool ToWorld(const FTransform& Relative, FTransform& World) const
			{
				auto Local = Relative;
				if (Scale && !TryMakeTransformFromMatrix(*Scale * Relative.ToMatrix(), Local)) return false;
				if (bRotatePerObject)
				{
					World = Local;
					World.Translation = Basis.Translation + Reference.Rotation * Relative.Translation;
					World.Rotation = Basis.Rotation * Relative.Rotation;
					World.Scale3D *= ScaleRatio;
				}
				else World = FTransform::Combine(Basis, Local);
				return true;
			}
		};
	}

	// The frames use the selection binding that was current during this gesture.
	class FTransformProxyChange final : public FCommandChange
	{
	public:
		struct FTopologyCheck
		{
			FTopologyRevisionReader ReadRevision;
			uint64 Revision;
		};
		FTransformProxyChange(DTransformProxy& Proxy, uint64 InHistoryId, std::string InDescription)
			: From(Proxy.GetTransform()), To(From), HistoryId(InHistoryId), ProxyKey(&Proxy), Description(std::move(InDescription)) {}

		void RegisterTarget(const DTransformProxy& Proxy, size_t Index)
		{
			if (Index < RegisteredCount) return;
			const auto& Bound = Proxy.Targets[Index];
			if (auto State = Proxy.EditStates.find(Index); State != Proxy.EditStates.end()) EditStates.emplace(*State);
			if (const auto Reader = Bound.Target->GetTopologyRevisionReader())
			{
				if (!TopologyChecks.contains(Bound.Owner))
				{
					auto* Owner = Bound.Owner.ResolveObjectPtr();
					if (!Owner) throw std::runtime_error("Transform data owner is unavailable.");
					TopologyChecks.emplace(Bound.Owner, FTopologyCheck{Reader, Reader(*Owner, HistoryId)});
				}
			}
			else ObjectBindings.push_back(Index);
			RegisteredCount = Index + 1;
		}
		FTransform From, To;
		bool bSetPivotMode = false;
		auto ToString() const -> std::string override { return Description; }
		auto GetOwningModule() const -> std::string_view override { return "LevelEditor"; }

		auto Apply(DObject* Owner) -> void override { Replay(*static_cast<DTransformProxy*>(Owner), To); }
		auto Revert(DObject* Owner) -> void override { Replay(*static_cast<DTransformProxy*>(Owner), From); }
		auto AddReferencedObjects(FReferenceCollector& Collector) -> void override
		{
			// Transaction package inspection visits direct references only.
			if (RegisteredCount)
				if (auto* Proxy = Cast<DTransformProxy>(ProxyKey.ResolveObjectPtr())) Proxy->CollectTargetReferences(Collector);
		}

	private:
		void Replay(DTransformProxy& Proxy, const FTransform& Frame) const
		{
			const bool bCancelReplay = GUndo && GIsTransacting;
			const TGuardValue PivotMode(Proxy.bSetPivotMode, bSetPivotMode);
			if (bSetPivotMode) Proxy.SetTransform(Frame);
			else if (RegisteredCount)
			{
				if (!Proxy.ApplyTransform(Frame, EditStates, HistoryId))
					throw std::runtime_error("The transform recording changed during replay.");
			}
			else Proxy.SharedFrame = Frame; // Empty gestures have no component writes to replay.
			if (bCancelReplay) return;
			Proxy.bObserveSelection = false;
			if (auto ActiveTarget = Proxy.ActiveSelection.lock()) *ActiveTarget = &Proxy;
			Proxy.OnTransformChangedUndoRedo.Broadcast(&Proxy, Frame);
		}

		auto HasExpired(const DObject* Owner) const noexcept -> bool override try
		{
			const auto* Proxy = Cast<DTransformProxy>(Owner);
			return !Proxy
				|| !std::ranges::all_of(TopologyChecks, [this](const auto& Pair) {
					auto* Component = Pair.first.ResolveObjectPtr();
					return Component && Pair.second.ReadRevision(*Component, HistoryId) == Pair.second.Revision;
				})
				|| !std::ranges::all_of(ObjectBindings, [Proxy](size_t Index) {
					const auto& Bound = Proxy->Targets[Index];
					return Bound.Target->IsValid() && FObjectKey(Bound.Target->GetDataOwner()) == Bound.Owner;
				});
		}
		catch (...) { return true; }

		uint64 HistoryId;
		FObjectKey ProxyKey;
		size_t RegisteredCount = 0;
		std::vector<size_t> ObjectBindings;
		std::string Description;
		DTransformProxy::FEditStates EditStates;
		std::unordered_map<FObjectKey, FTopologyCheck, FObjectKeyHash> TopologyChecks;
	};

	FTransformGizmoTargetSet DTransformProxy::GetSelection() const
	{
		FTransformGizmoTargetSet Selection;
		Selection.CollectionLabel = CollectionLabel;
		Selection.SetTransforms = SetTransforms;
		for (const auto& Bound : Targets) Selection.Targets.push_back(Bound.Target);
		return Selection;
	}

	void DTransformProxy::AddComponent(DSceneComponent* Component, bool bModifyComponentOnTransform)
	{
		auto Selection = GetSelection();
		Selection.AddComponent(Component, bModifyComponentOnTransform);
		RebuildBinding(Selection);
	}

	void DTransformProxy::AddComponentCustom(DSceneComponent* Component, TMoveOnlyFunction<FTransform()> Getter,
		TMoveOnlyFunction<void(const FTransform&)> Setter, int64 UserDefinedIndex, bool bModifyComponentOnTransform)
	{
		if (!Getter || !Setter) throw std::invalid_argument("Incomplete custom transform binding.");
		auto Selection = GetSelection();
		FTransformComponentOptions Options;
		Options.bModifyComponentOnTransform = bModifyComponentOnTransform;
		Options.UserDefinedIndex = UserDefinedIndex;
		Selection.AddComponentCustom(Component, [Read = std::make_shared<decltype(Getter)>(std::move(Getter))] { return (*Read)(); },
			[Write = std::make_shared<decltype(Setter)>(std::move(Setter))](const FTransform& Value, FTransformGizmoWriteContext) {
				(*Write)(Value);
			}, std::move(Options));
		RebuildBinding(Selection);
	}

	void DTransformProxy::RebuildBinding(const FTransformGizmoTargetSet& Selection)
	{
		FVector3 Center(0.0);
		for (const auto& Binding : Selection.Targets)
		{
			if (!Binding->IsValid()) throw std::invalid_argument("Invalid transform component.");
			Center += Binding->GetTransform().Translation;
		}
		const bool bSingleTarget = Selection.Targets.size() == 1;
		const auto First = Selection.Targets.front()->GetTransform();
		Initialize(Selection, Center / static_cast<double>(Selection.Targets.size()),
			bSingleTarget ? First.Rotation : FQuatConstants::Identity, bSingleTarget ? First.Scale3D : FVector3(1.0));
		OnPivotChanged.Broadcast(this, SharedFrame);
	}

	auto DTransformProxy::Initialize(const FTransformGizmoTargetSet& Selection, const FVector3& Pivot, const FQuat& Basis, const FVector3& Scale) -> void
	{
		if (bSealed) throw std::logic_error("A bound transform proxy cannot be rebound.");
		FTransform Frame;
		Frame.Translation = Pivot;
		Frame.Rotation = Basis;
		std::vector<FBoundTarget> BoundTargets;
		BoundTargets.reserve(Selection.Targets.size());
		for (const auto& Target : Selection.Targets)
		{
			if (!Target || !Target->IsValid()) throw std::invalid_argument("Invalid transform binding.");
			BoundTargets.push_back({Target, Target->GetIdentity(), FObjectKey(Target->GetDataOwner()),
				FTransform::MakeRelative(Target->GetTransform(), Frame)});
		}
		CollectionLabel = Selection.CollectionLabel;
		SetTransforms = Selection.SetTransforms;
		Targets = std::move(BoundTargets);
		SharedFrame = Frame;
		SharedFrame.Scale3D = Scale;
		ReferenceFrame = SharedFrame;
	}

	void DTransformProxy::Activate(const std::shared_ptr<TStrongObjectPtr<DTransformProxy>>& ActiveTarget)
	{
		bSealed = true;
		ActiveSelection = ActiveTarget;
		*ActiveTarget = this;
	}

	void DTransformProxy::SyncSelectionFrame(const FVector3& Center, const FQuat& Rotation)
	{
		// Follow edits made outside the gizmo. After history replay the restored frame takes precedence.
		if (bObserveSelection)
		{
			SharedFrame.Translation += Center - LastCenter;
			if (Rotation != LastRotation)
				SharedFrame.Rotation = Math::Normalize(Rotation * Math::Inverse(LastRotation) * SharedFrame.Rotation);
		}
		LastCenter = Center;
		LastRotation = Rotation;
		bObserveSelection = true;
	}

	bool DTransformProxy::MatchesTargetTransforms() const
	{
		const FFrameMapping Mapping(SharedFrame, ReferenceFrame, bRotatePerObject && Targets.size() > 1);
		return std::ranges::all_of(Targets, [&](const auto& Bound) {
			FTransform Expected;
			return Bound.Target->IsValid() && FObjectKey(Bound.Target->GetDataOwner()) == Bound.Owner
				&& Mapping.ToWorld(Bound.Relative, Expected) && SameTransform(Expected, Bound.Target->GetTransform());
		});
	}

	void DTransformProxy::BeginTransformEditSequence()
	{
		bSealed = true;
		const bool bRotateIndividually = bRotatePerObject && Targets.size() > 1;
		const FFrameMapping Mapping(SharedFrame, ReferenceFrame, bRotateIndividually);
		std::unordered_map<size_t, FTransform> Overrides;
		FEditStates States;
		for (size_t Index = 0; Index < Targets.size(); ++Index)
		{
			const auto& Bound = Targets[Index];
			if (!Bound.Target->IsValid()) throw std::runtime_error("Transform binding expired before the edit sequence.");
			if (auto State = Bound.Target->CaptureEditState()) States.emplace(Index, std::move(State));
			const auto Actual = Bound.Target->Options.bRecordComponentState && Bound.Target->Options.GetRestoreTransform
				? Bound.Target->Options.GetRestoreTransform() : Bound.Target->GetTransform();
			FTransform Mapped;
			if (!Mapping.ToWorld(Bound.Relative, Mapped) || Mapped.Translation != Actual.Translation
				|| Mapped.Rotation != Actual.Rotation || Mapped.Scale3D != Actual.Scale3D)
				Overrides.emplace(Index, Actual);
		}
		InitialFrame = SharedFrame;
		InitialReferenceFrame = ReferenceFrame;
		bInitialRotatePerObject = bRotateIndividually;
		InitialTransformOverrides = std::move(Overrides);
		EditStates = std::move(States);
		OnBeginTransformEdit.Broadcast(this);
	}

	void DTransformProxy::PreserveInitialTransforms()
	{
		if (!InitialReferenceFrame || InitialTransformOverrides.size() == Targets.size()) return;
		// Pivot edits replace the relative transforms used to reconstruct the original values.
		const FFrameMapping Mapping(InitialFrame, *InitialReferenceFrame, bInitialRotatePerObject);
		for (size_t Index = 0; Index < Targets.size(); ++Index)
		{
			if (InitialTransformOverrides.contains(Index)) continue;
			FTransform Initial;
			if (Mapping.ToWorld(Targets[Index].Relative, Initial)) InitialTransformOverrides.emplace(Index, Initial);
		}
	}

	void DTransformProxy::CollectTargetReferences(FReferenceCollector& Collector) const
	{
		for (const auto& Bound : Targets) Bound.Target->AddReferencedObjects(Collector);
	}

	void DTransformProxy::AddReferencedObjects(FReferenceCollector& Collector)
	{
		Super::AddReferencedObjects(Collector);
		CollectTargetReferences(Collector);
	}

	auto DTransformProxy::GetTransform() const -> FTransform
	{
		return SharedFrame;
	}

	auto DTransformProxy::SetTransform(const FTransform& Frame) -> void
	{
		if (bSetPivotMode)
		{
			PreserveInitialTransforms();
			FTransform Basis = Frame;
			Basis.Scale3D = FVector3(1.0);
			for (auto& Bound : Targets)
				if (Bound.Target->IsValid())
					Bound.Relative = FTransform::MakeRelative(Bound.Target->GetTransform(), Basis);
			SharedFrame = ReferenceFrame = Frame;
			OnPivotChanged.Broadcast(this, SharedFrame);
		}
		else if (!ApplyTransform(Frame, EditStates, 0) && !bRetainEditState)
			throw std::runtime_error("The transform recording changed during a write.");
	}

	void DTransformProxy::BeginPivotEditSequence()
	{
		InitialFrame = SharedFrame;
		OnBeginPivotEdit.Broadcast(this);
	}

	void DTransformProxy::EndPivotEditSequence()
	{
		OnEndPivotEdit.Broadcast(this);
	}

	auto DTransformProxy::RecordsComponentState() const -> bool
	{
		return !Targets.empty() && std::ranges::all_of(Targets, [](const auto& Bound) {
			return Bound.Target->Options.bRecordComponentState;
		});
	}

	bool DTransformProxy::ApplyTransform(const FTransform& Frame, const FEditStates& States, uint64 ReplayHistoryId)
	{
		const FFrameMapping Mapping(Frame, ReferenceFrame, bRotatePerObject && Targets.size() > 1);
		auto* const Recording = GUndo;
		const auto Operation = Recording ? Recording->GetContext().OperationId : 0;
		const auto OwnsRecording = [&] {
			return GUndo == Recording && (!Recording || Recording->GetContext().OperationId == Operation);
		};
		std::vector<FTransformGizmoWrite> Writes;
		if (SetTransforms) Writes.reserve(Targets.size());
		for (size_t Index = 0; Index < Targets.size(); ++Index)
		{
			const auto& Bound = Targets[Index];
			if (ReplayHistoryId && Bound.Target->Options.bRecordComponentState) continue;
			auto* Owner = Bound.Target->GetDataOwner();
			const bool bValid = Bound.Target->IsValid(ReplayHistoryId) && FObjectKey(Owner) == Bound.Owner;
			if (!OwnsRecording()) return false;
			if (!bValid)
				throw std::runtime_error("A transform target is no longer available.");
			FTransform World;
			if (!Mapping.ToWorld(Bound.Relative, World))
				throw std::runtime_error("The transform cannot be represented by the target.");
			if (Bound.Target->Options.bRecordComponentState)
			{
				if (!Owner) throw std::runtime_error("The transform component is no longer available.");
				const bool bUnchanged = SameTransform(World, Bound.Target->GetTransform());
				if (!OwnsRecording()) return false;
				if (bUnchanged) continue;
				// A binding may start requiring extra restore state only after it has changed modes.
				if (InitialReferenceFrame && Bound.Target->Options.CaptureEditState && !EditStates.contains(Index))
				{
					if (auto State = Bound.Target->CaptureEditState()) EditStates.emplace(Index, std::move(State));
					if (!OwnsRecording()) return false;
				}
				if (GUndo && !Owner->IsTemplateObject()) Owner->SetFlags(EObjectFlags::Transactional);
				WrittenTargets.insert(Index);
			}
			if (Owner && Bound.Target->Options.bModifyComponentOnTransform)
			{
				Owner->Modify();
				if (!OwnsRecording()) return false;
				const bool bStillValid = Bound.Target->IsValid(ReplayHistoryId) && Bound.Target->GetDataOwner() == Owner;
				if (!OwnsRecording()) return false;
				if (!bStillValid)
					throw std::runtime_error("The transform target changed during Modify.");
			}
			if (RecordingChange && !Bound.Target->Options.bRecordComponentState)
			{
				RecordingChange->RegisterTarget(*this, Index);
				if (!OwnsRecording()) return false;
			}
			const auto State = States.find(Index);
			const FTransformGizmoWriteContext Context{State == States.end() ? nullptr : State->second.get(), ReplayHistoryId};
			if (SetTransforms) Writes.push_back({*Bound.Target, World, Context});
			else
			{
				Bound.Target->SetTransform(World, Context);
				if (!OwnsRecording()) return false;
			}
		}
		if (SetTransforms && !Writes.empty()) SetTransforms(Writes);
		if (!OwnsRecording()) return false;
		SharedFrame = Frame;
		OnTransformChanged.Broadcast(this, SharedFrame);
		return OwnsRecording();
	}

	auto DTransformProxy::MatchesSelection(const FTransformGizmoTargetSet& Selection) const -> bool
	{
		if (Targets.empty() || Selection.Targets.size() != Targets.size() || Selection.SetTransforms != SetTransforms) return false;
		for (size_t Index = 0; Index < Targets.size(); ++Index)
		{
			const auto& Target = Selection.Targets[Index];
			if (!Target || !Target->IsValid()) return false;
			const auto Matches = [&](const FBoundTarget& Bound) {
				return Bound.Identity == Target->GetIdentity() && Bound.Owner == FObjectKey(Target->GetDataOwner());
			};
			if (!Matches(Targets[Index]) && (Index == 0 || !std::ranges::any_of(Targets, Matches))) return false;
		}
		return true;
	}

	bool DTransformProxy::HasValidTargets() const
	{
		return std::ranges::all_of(Targets, [](const FBoundTarget& Bound) {
			return Bound.Target->IsValid() && FObjectKey(Bound.Target->GetDataOwner()) == Bound.Owner;
		});
	}

	auto DTransformProxy::GetRecordedComponentWrites(const ITransaction& Transaction) const -> std::unordered_set<size_t>
	{
		std::unordered_set<size_t> Recorded;
		for (const auto Index : WrittenTargets)
			if (Transaction.ContainsObject(Targets[Index].Target->GetDataOwner(), /*bWholeObjectOnly=*/true))
				Recorded.insert(Index);
		return Recorded;
	}

	bool DTransformProxy::Restore(const std::optional<std::unordered_set<size_t>>& ReplayedComponentWrites)
	{
		if (!InitialReferenceFrame) return true;
		const FFrameMapping Mapping(InitialFrame, *InitialReferenceFrame, bInitialRotatePerObject);
		std::vector<FTransformGizmoWrite> Writes;
		for (size_t Index = 0; Index < Targets.size(); ++Index)
		{
			if (ReplayedComponentWrites && ReplayedComponentWrites->contains(Index)) continue;
			const auto& Snapshot = Targets[Index];
			if (!Snapshot.Target->IsValid() || FObjectKey(Snapshot.Target->GetDataOwner()) != Snapshot.Owner) continue;
			if (GUndo) return false;
			const bool bRestoreState = Snapshot.Target->Options.bRecordComponentState;
			if (bRestoreState && !WrittenTargets.contains(Index)) continue;
			FTransform Initial;
			const auto Override = InitialTransformOverrides.find(Index);
			if (Override != InitialTransformOverrides.end()) Initial = Override->second;
			else if (!Mapping.ToWorld(Snapshot.Relative, Initial))
				throw std::runtime_error("Unable to reconstruct the initial transform.");
			if (!bRestoreState && ReplayedComponentWrites && SameTransform(Snapshot.Target->GetTransform(), Initial)) continue;
			if (GUndo) return false;
			const auto State = EditStates.find(Index);
			const FTransformGizmoWriteContext Context{State == EditStates.end() ? nullptr : State->second.get(), 0, bRestoreState};
			if (SetTransforms) Writes.push_back({*Snapshot.Target, Initial, Context});
			else Snapshot.Target->SetTransform(Initial, Context);
		}
		if (GUndo) return false;
		if (SetTransforms && !Writes.empty()) SetTransforms(Writes);
		SharedFrame = InitialFrame;
		return true;
	}

	auto DTransformProxy::DescribeChange(std::string_view Action) const -> std::string
	{
		return Targets.size() == 1 ? std::format("{} '{}'", Action, Targets.front().Target->GetLabel())
			: std::format("{} {} {}", Action, Targets.size(), CollectionLabel);
	}

	FTransformProxyChangeSource::FTransformProxyChangeSource(DTransformProxy* InProxy, uint64 HistoryId, std::string Description)
		: Proxy(InProxy), HistoryId(HistoryId), Description(std::move(Description))
	{
	}

	FTransformProxyChangeSource::~FTransformProxyChangeSource()
	{
		if (auto* Owner = Proxy.Get(); Owner && Owner->RecordingChange == Change.get()) Owner->RecordingChange = nullptr;
	}

	void FTransformProxyChangeSource::BeginChange()
	{
		auto* Owner = Proxy.Get();
		if (!Owner) return;
		if (Change || Owner->RecordingChange) throw std::logic_error("A transform proxy change is already active.");
		Change = std::make_unique<FTransformProxyChange>(*Owner, HistoryId, Description);
		Change->bSetPivotMode = bOverrideSetPivotMode || Owner->bSetPivotMode;
		Owner->RecordingChange = Change.get();
		if (Change->bSetPivotMode) Owner->BeginPivotEditSequence();
		else Owner->BeginTransformEditSequence();
	}

	auto FTransformProxyChangeSource::EndChange() -> std::unique_ptr<FChange>
	{
		return FinishChange(true);
	}

	void FTransformProxyChangeSource::CancelChange()
	{
		(void)FinishChange(false);
	}

	auto FTransformProxyChangeSource::FinishChange(bool bEmit) -> std::unique_ptr<FChange>
	{
		auto Finished = std::move(Change);
		const auto ClosingProxy = Proxy;
		auto* Owner = ClosingProxy.Get();
		if (!Finished || !Owner) return {};
		Owner->RecordingChange = nullptr;
		if (Finished->bSetPivotMode) Owner->EndPivotEditSequence();
		else Owner->EndTransformEditSequence();
		Owner = ClosingProxy.Get();
		if (!bEmit || !Owner) return {};
		Finished->To = Owner->GetTransform();
		return Finished;
	}

	void DTransformProxy::ClearEditState()
	{
		bObserveSelection = false;
		WrittenTargets.clear();
		InitialReferenceFrame.reset();
		InitialTransformOverrides.clear();
		EditStates.clear();
	}

	auto DTransformProxy::EndTransformEditSequence() -> void
	{
		if (!bRetainEditState) ClearEditState();
		OnEndTransformEdit.Broadcast(this);
	}
}
