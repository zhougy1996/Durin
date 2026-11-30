#include "Components/PrimitiveComponent.h"
#include "Components/ScopedTransformOverlapUpdate.h"

#include "Engine/Actor.h"
#include "DObject/Property.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Physics/PhysicsObjectID.h"
#include "Rendering/SceneInterface.h"
#include "Serialization/Archive.h"

namespace Durin
{
	namespace
	{
		constexpr FGuid CollisionResponseVersion{0xf12bd261, 0xaa5d4db3, 0xb187072c, 0xf587fccc};
		const FCustomVersionRegistration CollisionResponseRegistration{CollisionResponseVersion, 2, "CollisionResponseArray"};
		std::atomic<uint64> GNextPrimitiveComponentId = 1;
	}

	auto DPrimitiveComponent::Serialize(FArchive& Ar) -> void
	{
		const auto Purpose = Ar.GetPurpose();
		if (Ar.IsSaving() && (Purpose == EArchivePurpose::Discovery || Purpose == EArchivePurpose::AuthoredPackage
			|| Purpose == EArchivePurpose::CookedPackage) && !Ar.GetVersionContext().FindCustom(CollisionResponseVersion))
			Ar.UsingCustomVersion(CollisionResponseVersion);
		Super::Serialize(Ar);
	}

	auto TDStructOpsTraits<FCollisionResponse>::PostDeserialize(FCollisionResponse& Value, FDStructPostDeserializeContext& Context) -> std::expected<void, FObjectValidationError>
	{
		const auto* Version = Context.VersionContext ? Context.VersionContext->FindCustom(CollisionResponseVersion) : nullptr;
		const FCollisionResponseContainer LegacyDefaults;
		const auto& Defaults = Version && Version->Version == 1 ? LegacyDefaults
			: FCollisionResponseContainer::GetDefaultResponseContainer();
		auto Result = Value.UpdateResponseContainerFromArray(Defaults);
		// Recanonicalize entries that now equal a changed project default, including v1 data.
		if (Result) Value.UpdateResponseArray();
		return Result;
	}

	auto TDStructOpsTraits<FBodyInstance>::PostDeserialize(FBodyInstance& Value, FDStructPostDeserializeContext& Context) -> std::expected<void, FObjectValidationError>
	{
		if (Value.CollisionProfileName.IsNone())
		{
			if (Context.WasDeprecatedPropertyLoaded(FName("Responses_DEPRECATED")))
			{
				Value.CollisionResponses.SetCollisionResponseContainer(Value.Responses_DEPRECATED);
				return {};
			}
			const auto* Version = Context.VersionContext ? Context.VersionContext->FindCustom(CollisionResponseVersion) : nullptr;
			if (Version && Version->Version == 1 && Value.CollisionResponses.bFromNamedProfile)
			{
				// An omitted v1 array inherited from a named preset represents all Block.
				Value.CollisionResponses.SetCollisionResponseContainer(FCollisionResponseContainer{});
				return {};
			}
			if (Context.VersionContext && !Version
				&& (Context.Source == EDStructDeserializeSource::AuthoredAsset || Context.SourceVersion != 0))
			{
				// An omitted legacy table inherits the resolved parent filter, even when
				// this delta clears the parent's preset name.
				Value.UseCustomCollision();
				return {};
			}
			// A sparse body delta can inherit its response field from a named preset.
			// Resolve the custom cache even when the nested field was omitted.
			return Value.CollisionResponses.UpdateResponseContainerFromArray();
		}
		if (Value.LoadProfileData()) return {};
		auto Cause = std::make_shared<FBodyInstanceValidationCause>();
		Cause->CollisionProfileName = Value.CollisionProfileName.ToString();
		return std::unexpected(FObjectValidationError{.Code = EObjectValidationError::StructRejected, .Cause = std::move(Cause)});
	}

	thread_local FScopedTransformOverlapUpdate* FScopedTransformOverlapUpdate::Active = nullptr;

	FScopedTransformOverlapUpdate::FScopedTransformOverlapUpdate()
	{
		if (!Active) Active = this;
	}

	FScopedTransformOverlapUpdate::~FScopedTransformOverlapUpdate()
	{
		if (Active != this) return;
		Active = nullptr;
		for (const auto& Key : Pending)
			if (auto* Component = Key.ResolveObjectPtr()) Component->RefreshOverlaps();
	}

	auto FScopedTransformOverlapUpdate::Defer(DPrimitiveComponent& Component) -> bool
	{
		if (!Active) return false;
		Active->Pending.emplace_back(&Component);
		return true;
	}

	auto DPrimitiveComponent::SetCustomPrimitiveData(uint32 First, std::span<const float> Values) -> bool
	{
		auto Candidate = CustomPrimitiveData;
		if (!Candidate.Set(First, Values)) return false;
		if (Candidate == CustomPrimitiveData) return true;
		CustomPrimitiveData = Candidate;
		if (SceneProxy && GetRenderScene())
			GetRenderScene()->UpdatePrimitiveCustomData(PrimitiveComponentId, Candidate);
		return true;
	}

	DPrimitiveComponent::DPrimitiveComponent(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
	}

	auto DPrimitiveComponent::OnRegister() -> void
	{
		Super::OnRegister();
		EnsurePrimitiveComponentId();
		CreateRenderState();
		ApplyPhysicsStateCreationPolicy();
	}

	auto DPrimitiveComponent::OnUnregister() -> void
	{
		PSOPrecacheComponentData.Reset();
		DestroyPhysicsState();
		DestroyRenderState();
		Super::OnUnregister();
	}

	auto DPrimitiveComponent::SetCollisionProfileName(FName ProfileName) -> bool
	{
		const FName PreviousName = BodyInstance.CollisionProfileName;
		BodyInstance.CollisionProfileName = ProfileName;
		if (ProfileName.IsNone() || !BodyInstance.LoadProfileData())
		{
			BodyInstance.CollisionProfileName = PreviousName;
			return false;
		}
		MarkPackageDirty();
		OnCollisionSettingsChanged();
		return true;
	}

	auto DPrimitiveComponent::SetCollisionEnabled(ECollisionEnabled Enabled) -> void
	{
		if (BodyInstance.CollisionEnabled == Enabled) return;
		BodyInstance.CollisionEnabled = Enabled;
		BodyInstance.UseCustomCollision();
		MarkPackageDirty();
		OnCollisionSettingsChanged();
	}

	auto DPrimitiveComponent::SetCollisionObjectType(ECollisionChannel Channel) -> void
	{
		if (BodyInstance.CollisionProfileName.IsNone() && BodyInstance.ObjectChannel == Channel) return;
		BodyInstance.ObjectChannel = Channel;
		BodyInstance.UseCustomCollision();
		MarkPackageDirty();
		UpdatePhysicsState();
	}

	auto DPrimitiveComponent::SetCollisionResponseToChannel(
		ECollisionChannel Channel, ECollisionResponse Response
	) -> void
	{
		if (!BodyInstance.SetResponseToChannel(Channel, Response)) return;
		MarkPackageDirty();
		UpdatePhysicsState();
	}

	auto DPrimitiveComponent::SetPhysicsSourceObject(DObject* SourceObject) -> void
	{
		const TWeakObjectPtr<DObject> NewSource(SourceObject);
		if (BodyInstance.SourceObject.GetKey() == NewSource.GetKey()) return;
		BodyInstance.SourceObject = NewSource;
		if (BodyInstance.ActorHandle.IsValid()) UpdatePhysicsState();
	}

	auto DPrimitiveComponent::SetPhysicsBodyMotionType(EPhysicsBodyMotionType MotionType) -> void
	{
		if (BodyInstance.MotionType == MotionType) return;
		BodyInstance.MotionType = MotionType;
		UpdatePhysicsState();
	}

	auto DPrimitiveComponent::BuildCollisionShape(FCollisionShape&, FTransform&) const -> bool
	{
		return false;
	}

	auto DPrimitiveComponent::PopulateCollisionGeometry(FPhysicsBodyDesc& Desc) const -> bool
	{
		FCollisionShape Shape;
		if (!BuildCollisionShape(Shape, Desc.SimpleTransform)) return false;
		const FCollisionGeometryChild* Existing = CachedCollisionGeometry.GetChild(0);
		bool bSameShape = Existing && Existing->Shape.GetType() == Shape.GetType();
		if (bSameShape)
		{
			switch (Shape.GetType())
			{
			case ECollisionShapeType::Box:
				bSameShape = Existing->Shape.GetBoxHalfExtent() == Shape.GetBoxHalfExtent();
				break;
			case ECollisionShapeType::Sphere:
				bSameShape = Existing->Shape.GetSphereRadius() == Shape.GetSphereRadius();
				break;
			case ECollisionShapeType::Capsule:
				bSameShape = Existing->Shape.GetCapsuleRadius() == Shape.GetCapsuleRadius()
							 && Existing->Shape.GetCapsuleHalfHeight() == Shape.GetCapsuleHalfHeight();
				break;
			}
		}
		if (!bSameShape) CachedCollisionGeometry = FCollisionGeometryRef::MakePrimitive(Shape);
		Desc.SimpleGeometry = CachedCollisionGeometry;
		return Desc.SimpleGeometry.IsValid();
	}

	auto DPrimitiveComponent::BeginPlay() -> void
	{
		Super::BeginPlay();
		RefreshOverlaps();
	}

	auto DPrimitiveComponent::EndPlay() -> void
	{
		RefreshOverlaps();
		Super::EndPlay();
	}

	auto DPrimitiveComponent::SetGenerateOverlapEvents(bool bEnabled) -> void
	{
		if (bGenerateOverlapEvents == bEnabled) return;
		bGenerateOverlapEvents = bEnabled;
		MarkPackageDirty();
		if (BodyInstance.ActorHandle.IsValid()) UpdatePhysicsState();
	}

	auto DPrimitiveComponent::SweepForBlockingHit(const FVector3& StartOffset, const FVector3& Delta, FHitResult& OutHit) const -> bool
	{
		OutHit.Reset();
		const auto* World = GetPhysicsWorld();
		FPhysicsQueryHit Block;
		return World && World->GetPhysicsScene().SweepBody(GetPhysicsActorHandle(), Delta, PhysicsPrivate::MakeObjectID(GetOwner()),
			nullptr, Block, StartOffset) && Block.IsHit() && OutHit.SetFromPhysicsHit(Block);
	}

	auto DPrimitiveComponent::MoveComponentImpl(const FVector3& Delta, const FQuat& NewRotation,
		bool bSweep, FHitResult* OutHit) -> bool
	{
		auto* World = GetPhysicsWorld();
		if (!bSweep || !World || !GetPhysicsActorHandle().IsValid() || Delta == FVector3(0.0))
			return Super::MoveComponentImpl(Delta, NewRotation, false, nullptr);
		std::vector<FPhysicsQueryHit> Touches;
		FPhysicsQueryHit Block;
		if (!World->GetPhysicsScene().SweepBody(GetPhysicsActorHandle(), Delta, PhysicsPrivate::MakeObjectID(GetOwner()), &Touches, Block))
			return false;
		if (Block.IsHit() && OutHit) OutHit->SetFromPhysicsHit(Block);
		if (World->HasBegunPlay() && CanGenerateOverlaps())
		{
			for (const auto& Touch : Touches)
			{
				auto* Other = Cast<DPrimitiveComponent>(PhysicsPrivate::ResolveObjectID(Touch.ComponentID));
				if (Other && Other->CanGenerateOverlaps() && Other->GetPhysicsWorld() == World)
					BeginOverlap(*World, *Other);
			}
		}
		// Publishing the final pose reconciles all pending touches against actual end overlaps.
		const bool bMoved = Super::MoveComponentImpl(Delta * Block.Time, NewRotation, false, nullptr);
		if (!bMoved && !Touches.empty()) RefreshOverlaps();
		return bMoved;
	}

	auto DPrimitiveComponent::QueueOverlapTransition(DWorld& World, TObjectKey<DPrimitiveComponent> Peer,
		DPrimitiveComponent* Other, bool bBegin) -> void
	{
		DWorld::FComponentOverlapNotification Event{TObjectKey<DPrimitiveComponent>(this), Peer, bBegin, {}, {}};
		AActor* Owner = GetOwner();
		AActor* PeerOwner = Other ? Other->GetOwner() : nullptr;
		if (Owner && PeerOwner && Owner != PeerOwner)
		{
			// Called before linking a new pair and after unlinking a retired pair.
			const bool bHasOtherPair = Owner->GetComponents().size() <= PeerOwner->GetComponents().size()
				? Owner->IsOverlappingActor(PeerOwner) : PeerOwner->IsOverlappingActor(Owner);
			if (!bHasOtherPair)
			{
				Event.FirstActor = TObjectKey<AActor>(Owner);
				Event.SecondActor = TObjectKey<AActor>(PeerOwner);
			}
		}
		World.PendingOverlapNotifications.push_back(Event);
	}

	auto DPrimitiveComponent::BeginOverlap(DWorld& World, DPrimitiveComponent& Other) -> void
	{
		const TObjectKey<DPrimitiveComponent> Peer(&Other);
		if (OverlappingComponents.contains(Peer)) return;
		QueueOverlapTransition(World, Peer, &Other, true);
		OverlappingComponents.insert(Peer);
		Other.OverlappingComponents.emplace(this);
	}

	auto DPrimitiveComponent::CanGenerateOverlaps() const -> bool
	{
		return bGenerateOverlapEvents && IsRegistered() && HasBegunPlay() && !IsEndingPlay()
			&& !IsBeingDestroyed() && !IsPendingKill() && BodyInstance.ActorHandle.IsValid();
	}

	auto DPrimitiveComponent::RefreshOverlaps() -> void
	{
		const bool bParticipating = CanGenerateOverlaps();
		if (!bParticipating && OverlappingComponents.empty()) return;
		DWorld* World = GetPhysicsWorld();
		const bool bWorldPlaying = World && World->HasBegunPlay();
		if (bWorldPlaying && bParticipating && FScopedTransformOverlapUpdate::Defer(*this)) return;
		std::set<TObjectKey<DPrimitiveComponent>> Current;
		if (bWorldPlaying && bParticipating)
		{
			for (const uint64 ComponentID : World->GetPhysicsScene().FindBodyOverlaps(BodyInstance.ActorHandle))
			{
				auto* Other = Cast<DPrimitiveComponent>(PhysicsPrivate::ResolveObjectID(ComponentID));
				if (Other && Other != this && Other->CanGenerateOverlaps() && Other->GetPhysicsWorld() == World)
					Current.emplace(Other);
			}
		}
		if (Current == OverlappingComponents) return;
		const TObjectKey<DPrimitiveComponent> Self(this);

		for (auto It = OverlappingComponents.begin(); It != OverlappingComponents.end();)
		{
			if (Current.contains(*It)) { ++It; continue; }
			const auto Old = *It;
			It = OverlappingComponents.erase(It);
			auto* Other = Old.ResolveObjectPtr();
			if (Other) Other->OverlappingComponents.erase(Self);
			if (bWorldPlaying) QueueOverlapTransition(*World, Old, Other, false);
		}
		for (const auto& New : Current)
		{
			if (!OverlappingComponents.contains(New)) BeginOverlap(*World, *New.ResolveObjectPtr());
		}
	}

	auto DPrimitiveComponent::RecreatePhysicsState() -> void
	{
		RemovePublishedBody();
		DWorld* World = GetPhysicsWorld();
		FPhysicsBodyDesc Desc;
		if (World && IsRegistered() && BodyInstance.CollisionEnabled != ECollisionEnabled::NoCollision && BuildPhysicsBodyDesc(Desc))
		{
			BodyInstance.ActorHandle = World->GetPhysicsScene().AddBody(Desc);
			BodyInstance.PublishedBodySetupRevision = BodyInstance.ActorHandle.IsValid() ? GetCollisionStateRevision() : 0;
		}
		RefreshOverlaps();
	}

	auto DPrimitiveComponent::RequestPhysicsStateCreation(bool) -> bool
	{
		RecreatePhysicsState();
		return BodyInstance.CollisionEnabled == ECollisionEnabled::NoCollision
			   || BodyInstance.ActorHandle.IsValid();
	}

	auto DPrimitiveComponent::GetPhysicsStateCreationPolicy() const -> EPhysicsStateCreationPolicy
	{
		return EPhysicsStateCreationPolicy::Eager;
	}

	auto DPrimitiveComponent::OnCollisionSettingsChanged() -> void
	{
		if (BodyInstance.ActorHandle.IsValid() && GetPhysicsStateCreationPolicy() == EPhysicsStateCreationPolicy::Eager)
			UpdatePhysicsState();
		else
			ApplyPhysicsStateCreationPolicy();
	}

	auto DPrimitiveComponent::ApplyPhysicsStateCreationPolicy() -> void
	{
		switch (GetPhysicsStateCreationPolicy())
		{
		case EPhysicsStateCreationPolicy::Eager:
			RecreatePhysicsState();
			break;
		case EPhysicsStateCreationPolicy::OnDemand:
			DestroyPhysicsState();
			break;
		case EPhysicsStateCreationPolicy::DeferredRequired:
			(void)RequestPhysicsStateCreation(false);
			break;
		}
	}

	auto DPrimitiveComponent::DestroyPhysicsState() -> void
	{
		RemovePublishedBody();
		RefreshOverlaps();
	}

	auto DPrimitiveComponent::RemovePublishedBody() -> void
	{
		if (!BodyInstance.ActorHandle.IsValid()) return;
		if (DWorld* World = GetPhysicsWorld()) World->GetPhysicsScene().RemoveBody(BodyInstance.ActorHandle);
		BodyInstance.ActorHandle = {};
		BodyInstance.PublishedBodySetupRevision = 0;
	}

	auto DPrimitiveComponent::UpdatePhysicsState() -> void
	{
		if (BodyInstance.CollisionEnabled == ECollisionEnabled::NoCollision)
		{
			if (BodyInstance.ActorHandle.IsValid()) DestroyPhysicsState();
			return;
		}
		if (!BodyInstance.ActorHandle.IsValid())
		{
			ApplyPhysicsStateCreationPolicy();
			return;
		}
		DWorld* World = GetPhysicsWorld();
		FPhysicsBodyDesc Desc;
		if (!World || !BuildPhysicsBodyDesc(Desc))
		{
			DestroyPhysicsState();
			return;
		}
		if (!World->GetPhysicsScene().UpdateBody(BodyInstance.ActorHandle, Desc))
			RecreatePhysicsState();
		else
		{
			BodyInstance.PublishedBodySetupRevision = GetCollisionStateRevision();
			RefreshOverlaps();
		}
	}

	auto DPrimitiveComponent::BuildPhysicsBodyDesc(FPhysicsBodyDesc& Desc) const -> bool
	{
		Desc = {};
		if (!PopulateCollisionGeometry(Desc)) return false;
		if ((Desc.SimpleGeometry && !IsValidPhysicsTransform(Desc.SimpleTransform))
			|| (Desc.ComplexGeometry && !IsValidPhysicsTransform(Desc.ComplexTransform))) return false;
		Desc.Filter.ObjectChannel = static_cast<uint8>(BodyInstance.ObjectChannel);
		for (uint8 Index = 0; Index < MaximumPhysicsChannels; ++Index)
			Desc.Filter.Responses[Index] =
				ToPhysicsResponse(BodyInstance.GetResponseToChannels().Responses[Index]);
		Desc.ComponentID = PhysicsPrivate::MakeObjectID(this);
		Desc.bGenerateOverlapEvents = bGenerateOverlapEvents;
		const DObject* SourceObject = BodyInstance.SourceObject.Get();
		Desc.OwnerID = PhysicsPrivate::MakeObjectID(SourceObject ? SourceObject : GetOwner());
		Desc.MotionType = BodyInstance.MotionType;
		return true;
	}

	auto DPrimitiveComponent::GetPhysicsWorld() const -> DWorld*
	{
		const AActor* Owner = GetOwner();
		auto* Level = Owner ? Cast<DLevel>(Owner->GetOuter()) : nullptr;
		return Level ? Level->GetWorld() : nullptr;
	}

	auto DPrimitiveComponent::OnOwnerVisibilityChanged() -> void
	{
		MarkRenderStateDirty(EPrimitiveRenderStateDirtyFlags::Visibility);
	}

	auto DPrimitiveComponent::SetSelectable(bool bInSelectable) -> void
	{
		if (bSelectable == bInSelectable) return;
		bSelectable = bInSelectable;
		MarkPackageDirty();
	}

	auto DPrimitiveComponent::SetVisible(bool bInVisible) -> void
	{
		if (bVisible == bInVisible) return;
		bVisible = bInVisible;
		MarkPackageDirty();
		MarkRenderStateDirty(EPrimitiveRenderStateDirtyFlags::Visibility);
	}

	auto DPrimitiveComponent::SetCastShadow(bool bValue) -> void
	{
		if (bCastShadow == bValue) return;
		bCastShadow = bValue;
		MarkPackageDirty();
		MarkRenderStateDirty();
	}

	auto DPrimitiveComponent::SetRenderInMainPass(bool bValue) -> void
	{
		if (bRenderInMainPass == bValue) return;
		bRenderInMainPass = bValue;
		MarkPackageDirty();
		MarkRenderStateDirty();
	}

	auto DPrimitiveComponent::SetupPrecachePSOParams(FPSOPrecacheParams& Params) const -> void
	{
		Params.Participation = GetRenderParticipation();
	}

	auto DPrimitiveComponent::PreEditChangeProperty(FPropertyEditProposal& Proposal) -> std::expected<void, FObjectValidationError>
	{
		if (auto Result = Super::PreEditChangeProperty(Proposal); !Result) return Result;
		if (Proposal.MemberProperty && Proposal.MemberProperty->NamePrivate == FName("BodyInstance")
			&& Proposal.DraftRootProperty == Proposal.MemberProperty && Proposal.DraftRootContainer)
		{
			// The editor edits the effective filter. Publish its sparse authored value with the draft
			// so the snapshot and its undo record include the transition from a preset to Custom.
			Proposal.bPreserveOmittedFields = true; // Keep the published physics handle and motion policy.
			if (!Proposal.LeafProperty || Proposal.LeafProperty == Proposal.MemberProperty) return {};
			auto* Draft = Proposal.DraftRootProperty->ContainerPtrToValuePtr<FBodyInstance>(
				Proposal.DraftRootContainer, Proposal.DraftRootArrayIndex);
			Draft->ApplyEditedProperty(Proposal.LeafProperty->NamePrivate);
		}
		return {};
	}

	auto DPrimitiveComponent::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		Super::PostEditChangeProperty(Event);
		if (Event.Origin != EPropertyChangeOrigin::Edit) return;
		if (!Event.MemberProperty)
		{
			MarkRenderStateDirty(EPrimitiveRenderStateDirtyFlags::Proxy | EPrimitiveRenderStateDirtyFlags::Visibility);
			return;
		}
		if (Event.MemberProperty->NamePrivate == FName("bCastShadow")
			|| Event.MemberProperty->NamePrivate == FName("bRenderInMainPass"))
		{
			MarkRenderStateDirty();
			return;
		}
		if (Event.MemberProperty->NamePrivate == FName("bVisible"))
		{
			MarkRenderStateDirty(EPrimitiveRenderStateDirtyFlags::Visibility);
			return;
		}
		if (Event.MemberProperty->NamePrivate == FName("bGenerateOverlapEvents"))
		{
			if (BodyInstance.ActorHandle.IsValid()) UpdatePhysicsState();
			return;
		}
		if (Event.MemberProperty->NamePrivate != FName("BodyInstance")) return;
		const FName Leaf = Event.LeafProperty && Event.LeafProperty != Event.MemberProperty
			? Event.LeafProperty->NamePrivate : NAME_None;
		// Native property notifications may arrive without a detached draft.
		if (!BodyInstance.ApplyEditedProperty(Leaf)) BodyInstance.UseCustomCollision();
		if (Leaf == FName("Responses") || Leaf == FName("ObjectChannel"))
		{
			UpdatePhysicsState();
			return;
		}
		OnCollisionSettingsChanged();
	}

	auto DPrimitiveComponent::CreateSceneProxy() -> std::unique_ptr<FPrimitiveSceneProxy>
	{
		return nullptr;
	}

	auto DPrimitiveComponent::GetRenderMatrix() const -> FMatrix
	{
		return GetComponentToWorldMatrix();
	}

	auto DPrimitiveComponent::CreateRenderState() -> void
	{
		if (!IsRegistered()) return;
		if (FSceneInterface* Scene = GetRenderScene(); Scene && IsPSOPrecacheReadyForProxyCreation()) Scene->AddPrimitive(this);
	}

	auto DPrimitiveComponent::DestroyRenderState() -> void
	{
		UntrackPSOPrecache();
		PSOPrecacheComponentData.Reset();
		bPSOPrecacheSubmissionPending = false;
		if (!IsRegistered()) return;
		if (FSceneInterface* Scene = GetRenderScene()) Scene->RemovePrimitive(this);
	}

	auto DPrimitiveComponent::RecreateRenderState() -> void
	{
		if (!IsRegistered()) return;
		DestroyRenderState();
		CreateRenderState();
	}

	auto DPrimitiveComponent::MarkRenderStateDirty(EPrimitiveRenderStateDirtyFlags DirtyFlags) -> void
	{
		const bool bPrecacheChanged = EnumHasAnyFlags(DirtyFlags, EPrimitiveRenderStateDirtyFlags::Proxy | EPrimitiveRenderStateDirtyFlags::MaterialBinding);
		if (bPrecacheChanged) { PSOPrecacheComponentData.Reset(); PrecachePSOs(); }
		if (!IsRegistered()) return;
		FSceneInterface* Scene = GetRenderScene();
		if (Scene == nullptr) return;
		if (EnumHasAnyFlags(DirtyFlags, EPrimitiveRenderStateDirtyFlags::Proxy))
		{
			RecreateRenderState();
			return;
		}
		if (bPrecacheChanged && !IsPSOPrecacheReadyForProxyCreation())
		{
			Scene->RemovePrimitive(this);
			return;
		}
		if (SceneProxy == nullptr && bPrecacheChanged) { CreateRenderState(); return; }
		if (SceneProxy == nullptr) return;

		const FPrimitiveComponentId SceneId = EnsurePrimitiveComponentId();
		const AActor* Owner = GetOwner();
		const bool bPrimitiveVisible = bVisible && (Owner == nullptr || !Owner->IsHidden());
		if (EnumHasAnyFlags(DirtyFlags, EPrimitiveRenderStateDirtyFlags::Visibility))
		{
			Scene->UpdatePrimitiveVisibility(SceneId, bPrimitiveVisible);
		}

		if (EnumHasAnyFlags(DirtyFlags, EPrimitiveRenderStateDirtyFlags::Transform))
		{
			Scene->UpdatePrimitiveTransform(SceneId, GetRenderMatrix());
		}
		if (EnumHasAnyFlags(DirtyFlags, EPrimitiveRenderStateDirtyFlags::MaterialBinding))
		{
			FMaterialRenderProxyBindingUpdate Update;
			if (BuildMaterialRenderProxyBindingUpdate(Update))
			{
				Scene->UpdatePrimitiveMaterialBinding(SceneId, Update);
			}
		}
	}

	auto DPrimitiveComponent::OnComponentPendingKill() -> void
	{
		UntrackPSOPrecache();
		PSOPrecacheComponentData.Reset();
		bPSOPrecacheSubmissionPending = false;
		Super::OnComponentPendingKill();
	}

	auto DPrimitiveComponent::BuildMaterialRenderProxyBindingUpdate(
		FMaterialRenderProxyBindingUpdate& OutUpdate
	) -> bool
	{
		return false;
	}

	auto DPrimitiveComponent::EnsurePrimitiveComponentId() -> FPrimitiveComponentId
	{
		if (!PrimitiveComponentId.IsValid())
		{
			PrimitiveComponentId = FPrimitiveComponentId(GNextPrimitiveComponentId.fetch_add(1, std::memory_order_relaxed));
		}
		return PrimitiveComponentId;
	}

	auto DPrimitiveComponent::OnUpdateTransform() -> void
	{
		Super::OnUpdateTransform();
		MarkRenderStateDirty(EPrimitiveRenderStateDirtyFlags::Transform);
		UpdatePhysicsState();
	}

} // namespace Durin
