#pragma once

#include "CoreMinimal.h"
#include "Serialization/StructuredArchive.h"

#include "Components/ActorComponent.h"
#include "DObject/ObjectPtr.h"
#include "Math/Box.h"

#include "SceneComponent.gen.h"

namespace Durin
{
	struct FHitResult;
	class DPrimitiveComponent;
	class DLevel;
	class FSceneInterface;

	// Selects which transform is preserved or snapped while attaching a component.
	DENUM(ScriptType)
	enum class EAttachmentTransformRule : uint8
	{
		KeepWorld,
		KeepRelative,
		SnapToTarget
	};

	// Selects whether detachment preserves world or relative transform values.
	DENUM(ScriptType)
	enum class EDetachmentTransformRule : uint8
	{
		KeepWorld,
		KeepRelative
	};

	// Maintains relative/world transforms and an acyclic attachment hierarchy.
	DCLASS()
	class DSceneComponent : public DActorComponent
	{
		GENERATED_BODY()
	public:
		auto IsTransformModifiedByConstructionScript() const -> bool { return bConstructionTransformModified; }
		auto ClearConstructionModifiedProperties() -> void { bConstructionTransformModified = false; }

		ENGINE_API explicit DSceneComponent(const FObjectInitializer& ObjectInitializer);
		ENGINE_API auto GetComponentInstanceData() const -> std::shared_ptr<FActorComponentInstanceData> override;
		ENGINE_API auto Serialize(FStructuredArchive::FRecord& Record) -> void override;
		ENGINE_API auto OnComponentPendingKill() -> void override;
		ENGINE_API auto OnRegister() -> void override;
		ENGINE_API auto OnUnregister() -> void override;
		ENGINE_API auto PreEditChangeProperty(FPropertyEditProposal& Proposal) -> std::expected<void, FObjectValidationError> override;
		ENGINE_API auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void override;
		ENGINE_API auto PostEditUndo() -> void override;
		using Super::PostEditUndo;

		ENGINE_API static auto IsRelativeTransformProperty(FName Name) -> bool;
		ENGINE_API auto GetRelativeTransform() const -> FTransform;
		// Runtime transform setters leave package dirtying to the authoring operation.
		ENGINE_API auto SetRelativeTransform(const FTransform& InTransform) -> void;

		// Empty means this component contributes no world-space streaming bounds.
		virtual auto GetStreamingBounds() const -> FBox { return {}; }
		ENGINE_API auto GetWorldTransform() const -> const FTransform&;
		ENGINE_API auto SetWorldTransform(const FTransform& InTransform) -> void;

		ENGINE_API auto GetRelativeLocation() const -> const FVector3&;
		ENGINE_API auto SetRelativeLocation(const FVector3& InLocation) -> void;
		ENGINE_API auto SetRelativeLocationAndRotation(const FVector3& InLocation, const FQuat& InRotation) -> void;

		ENGINE_API auto GetRelativeRotation() const -> const FQuat&;
		ENGINE_API auto SetRelativeRotation(const FQuat& InRotation) -> void;

		ENGINE_API auto GetRelativeScale3D() const -> const FVector3&;
		ENGINE_API auto SetRelativeScale3D(const FVector3& InScale) -> void;

		// Delta and NewRotation are in world space. Only the moved primitive sweeps its translation.
		ENGINE_API auto MoveComponent(const FVector3& Delta, const FQuat& NewRotation,
			bool bSweep, FHitResult* OutHit = nullptr, const DPrimitiveComponent* IgnoredComponent = nullptr) -> bool;
		ENGINE_API auto GetWorldLocation() const -> const FVector3&;
		ENGINE_API auto SetWorldLocation(const FVector3& InLocation, bool bSweep = false, FHitResult* OutHit = nullptr) -> void;
		ENGINE_API auto AddWorldOffset(const FVector3& Delta, bool bSweep = false, FHitResult* OutHit = nullptr) -> void;

		ENGINE_API auto GetWorldRotation() const -> const FQuat&;
		ENGINE_API auto SetWorldRotation(const FQuat& InRotation) -> void;

		ENGINE_API auto GetWorldScale3D() const -> const FVector3&;
		ENGINE_API auto SetWorldScale3D(const FVector3& InScale) -> void;

		ENGINE_API auto SetupAttachment(DSceneComponent* Parent) -> bool;
		ENGINE_API auto AttachToComponent(DSceneComponent* Parent, EAttachmentTransformRule Rule = EAttachmentTransformRule::KeepWorld) -> bool;
		ENGINE_API auto DetachFromComponent(EDetachmentTransformRule Rule = EDetachmentTransformRule::KeepWorld) -> bool;

		auto GetAttachParent() const -> DSceneComponent* { return AttachParent.Get(); }
		auto GetAttachChildren() const -> const std::vector<TObjectPtr<DSceneComponent>>& { return AttachChildren; }
		ENGINE_API auto IsAttachedTo(const DSceneComponent* Component) const -> bool;

		ENGINE_API auto UpdateComponentToWorld() -> void;
		ENGINE_API auto GetComponentToWorldMatrix() const -> FMatrix;

protected:
		ENGINE_API virtual auto MoveComponentImpl(const FVector3& Delta, const FQuat& NewRotation,
			bool bSweep, FHitResult* OutHit, const DPrimitiveComponent* IgnoredComponent) -> bool;
		ENGINE_API virtual auto OnUpdateTransform() -> void;
		auto GetRenderScene() const -> FSceneInterface* { return RenderScene; }

private:
		// Authored transform relative to AttachParent, or world-relative when unattached.
		DPROPERTY(Category = "Transform", Edit)
		FVector3 RelativeLocation = FVector3(0.0);
		DPROPERTY(Category = "Transform", Edit)
		FQuat RelativeRotation = FQuatConstants::Identity;
		DPROPERTY(Category = "Transform", Edit)
		FVector3 RelativeScale3D = FVector3(1.0);

		auto StoreRelativeTransform(const FTransform& Transform) -> void;

		// Derived world transform rebuilt from RelativeTransform and the attachment chain.
		DPROPERTY(ReadOnly, Transient, NonTransactional)
		FTransform ComponentToWorld;

		auto UpdateSubtreeToWorld() -> void;
		auto CanAttachTo(const DSceneComponent* Parent) const -> bool;
		auto RemoveAttachChild(DSceneComponent* Child) -> void;

		DPROPERTY()
		TObjectPtr<DSceneComponent> AttachParent;

		DPROPERTY(Transient, NonTransactional)
		std::vector<TObjectPtr<DSceneComponent>> AttachChildren;

		FSceneInterface* RenderScene = nullptr;

		friend class DLevel;
		friend class FScene;
		bool bConstructionTransformModified = false;

	};
}
