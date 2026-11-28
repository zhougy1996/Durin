#pragma once

#include "CoreMinimal.h"
#include "DObject/Object.h"
#include "LevelEditorAPI.h"
#include "DObject/ObjectKey.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/WeakObjectPtr.h"
#include "Delegates/Delegate.h"
#include "Viewport/TransformGizmoTypes.h"
#include "TransformProxy.gen.h"

namespace Durin
{
	class FChange;
	class FTransformProxyChange;
	class ITransaction;

	// The binding is fixed for the lifetime of this proxy.
	DCLASS(NoClassDefaultObject)
	class DTransformProxy : public DObject
	{
		GENERATED_BODY()
	public:
		explicit DTransformProxy(const FObjectInitializer& Initializer) : Super(Initializer) {}
		LEVELEDITOR_API virtual void AddComponent(DSceneComponent* Component, bool bModifyComponentOnTransform = true);
		LEVELEDITOR_API virtual void AddComponentCustom(DSceneComponent* Component, TMoveOnlyFunction<FTransform()> Getter,
			TMoveOnlyFunction<void(const FTransform&)> Setter, int64 UserDefinedIndex = 0, bool bModifyComponentOnTransform = true);
		LEVELEDITOR_API virtual auto SetTransform(const FTransform& Frame) -> void;
		void AddReferencedObjects(FReferenceCollector& Collector) override;
		LEVELEDITOR_API virtual auto GetTransform() const -> FTransform;
		LEVELEDITOR_API virtual auto BeginTransformEditSequence() -> void;
		LEVELEDITOR_API virtual auto EndTransformEditSequence() -> void;
		LEVELEDITOR_API virtual auto BeginPivotEditSequence() -> void;
		LEVELEDITOR_API virtual auto EndPivotEditSequence() -> void;

		TMulticastDelegate<void(DTransformProxy*, FTransform)> OnTransformChanged;
		TMulticastDelegate<void(DTransformProxy*, FTransform)> OnTransformChangedUndoRedo;
		TMulticastDelegate<void(DTransformProxy*, FTransform)> OnPivotChanged;
		TMulticastDelegate<void(DTransformProxy*)> OnBeginTransformEdit;
		TMulticastDelegate<void(DTransformProxy*)> OnEndTransformEdit;
		TMulticastDelegate<void(DTransformProxy*)> OnBeginPivotEdit;
		TMulticastDelegate<void(DTransformProxy*)> OnEndPivotEdit;
		bool bRotatePerObject = false;
		bool bSetPivotMode = false;

	private:
		friend class DTransformGizmo;
		friend class DTransformGizmoStateTarget;
		friend class FTransformProxyChangeSource;
		friend class FTransformProxyChange;
		LevelEditor::FTransformGizmoTargetSet GetSelection() const;
		auto Initialize(const LevelEditor::FTransformGizmoTargetSet& Targets, const FVector3& Pivot, const FQuat& Basis, const FVector3& Scale = FVector3(1.0)) -> void;
		auto MatchesSelection(const LevelEditor::FTransformGizmoTargetSet& Targets) const -> bool;
		bool MatchesTargetTransforms() const;
		void Activate(const std::shared_ptr<TStrongObjectPtr<DTransformProxy>>& ActiveTarget);
		void SyncSelectionFrame(const FVector3& Center, const FQuat& Rotation);
		auto DescribeChange(std::string_view Action) const -> std::string;
		auto RecordsComponentState() const -> bool;
		bool HasValidTargets() const;
		auto GetRecordedComponentWrites(const ITransaction& Transaction) const -> std::unordered_set<size_t>;
		bool Restore(const std::optional<std::unordered_set<size_t>>& ReplayedComponentWrites);
		void ClearEditState();
		void PreserveInitialTransforms();

		struct FBoundTarget
		{
			std::shared_ptr<const LevelEditor::FTransformComponentBinding> Target;
			LevelEditor::FTransformGizmoTargetIdentity Identity;
			FObjectKey Owner;
			FTransform Relative;
		};
		std::vector<FBoundTarget> Targets;
		LevelEditor::FComponentTransformBatchSetter SetTransforms = nullptr;
		bool bSealed = false;
		void RebuildBinding(const LevelEditor::FTransformGizmoTargetSet& Selection);
		FTransform ReferenceFrame;
		void CollectTargetReferences(FReferenceCollector& Collector) const;
		using FEditStates = std::unordered_map<size_t, std::shared_ptr<const LevelEditor::FTransformGizmoEditState>>;
		FEditStates EditStates;
		bool ApplyTransform(const FTransform& Frame, const FEditStates& States, uint64 ReplayHistoryId);
		std::weak_ptr<TStrongObjectPtr<DTransformProxy>> ActiveSelection;
		FVector3 LastCenter{};
		FQuat LastRotation{1.0, 0.0, 0.0, 0.0};
		bool bObserveSelection = false;
		bool bRetainEditState = false;
		FTransform InitialFrame;
		FTransform SharedFrame;
		std::optional<FTransform> InitialReferenceFrame;
		bool bInitialRotatePerObject = false;
		std::unordered_map<size_t, FTransform> InitialTransformOverrides;
		FTransformProxyChange* RecordingChange = nullptr;
		std::unordered_set<size_t> WrittenTargets;
		std::string CollectionLabel = "Components";
	};

	class FTransformProxyChangeSource
	{
	public:
		LEVELEDITOR_API explicit FTransformProxyChangeSource(DTransformProxy* InProxy, uint64 HistoryId = 0,
			std::string Description = "Transform");
		LEVELEDITOR_API ~FTransformProxyChangeSource();
		LEVELEDITOR_API void BeginChange();
		LEVELEDITOR_API auto EndChange() -> std::unique_ptr<FChange>;
		LEVELEDITOR_API void CancelChange();
		auto GetChangeTarget() const -> DObject* { return Proxy.Get(); }
		auto GetChangeDescription() const -> std::string_view { return Description; }
		bool bOverrideSetPivotMode = false;

	private:
		auto FinishChange(bool bEmit) -> std::unique_ptr<FChange>;
		TWeakObjectPtr<DTransformProxy> Proxy;
		uint64 HistoryId;
		std::string Description;
		std::unique_ptr<FTransformProxyChange> Change;
	};
}
