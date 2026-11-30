#pragma once

#include "CoreMinimal.h"

#include "Collision/CollisionTypes.h"
#include "DObject/StructOps.h"
#include "DObject/WeakObjectPtr.h"

#include "BodyInstance.gen.h"

namespace Durin
{
	// Persistent channel identity is independent of the physics filter index.
	DSTRUCT()
	struct FResponseChannel
	{
		GENERATED_BODY()

		DPROPERTY()
		FName Channel;
		DPROPERTY()
		ECollisionResponse Response = ECollisionResponse::Block;
	};

	DSTRUCT()
	struct FCollisionResponse
	{
		GENERATED_BODY()

		auto GetResponse(ECollisionChannel Channel) const -> ECollisionResponse { return ResponseToChannels.GetResponse(Channel); }
		auto GetResponseContainer() const -> const FCollisionResponseContainer& { return ResponseToChannels; }
		auto GetResponseArray() const -> const std::vector<FResponseChannel>& { return ResponseArray; }

		ENGINE_API auto SetResponse(ECollisionChannel Channel, ECollisionResponse Response) -> void;
		ENGINE_API auto SetCollisionResponseContainer(const FCollisionResponseContainer& Container) -> void;

	private:
		friend struct FBodyInstance;
		template<class> friend struct TDStructOpsTraits;

		DPROPERTY()
		std::vector<FResponseChannel> ResponseArray;

		DPROPERTY(Edit, Transient, NonTransactional)
		FCollisionResponseContainer ResponseToChannels = FCollisionResponseContainer::GetDefaultResponseContainer();
		bool bFromNamedProfile = false;

		ENGINE_API auto UpdateResponseArray() -> void;
		ENGINE_API auto UpdateResponseContainerFromArray(const FCollisionResponseContainer& Defaults = FCollisionResponseContainer::GetDefaultResponseContainer()) -> std::expected<void, FObjectValidationError>;
	};

	template<>
	struct TDStructOpsTraits<FCollisionResponse> : TDStructOpsTraitsBase<FCollisionResponse>
	{
		static constexpr bool bWithPostDeserialize = true;
		static ENGINE_API auto PostDeserialize(FCollisionResponse& Value, FDStructPostDeserializeContext& Context) -> std::expected<void, FObjectValidationError>;
	};

	// Owns editable per-component collision settings and the transient handle for one scene body.
	DSTRUCT()
	struct FBodyInstance
	{
		GENERATED_BODY()

		FBodyInstance() { LoadProfileData(); }

		DPROPERTY(Edit)
		ECollisionEnabled CollisionEnabled = ECollisionEnabled::NoCollision;

		DPROPERTY(Edit)
		ECollisionChannel ObjectChannel = ECollisionChannel::WorldDynamic;

		DPROPERTY(Edit, MetaData="DefaultCollapsed")
		FCollisionResponse CollisionResponses;

		DPROPERTY(Deprecated)
		FCollisionResponseContainer Responses_DEPRECATED;

		DPROPERTY(Edit)
		FName CollisionProfileName = CollisionProfile::NoCollision;

		auto GetResponseToChannels() const -> const FCollisionResponseContainer& { return CollisionResponses.GetResponseContainer(); }

		auto SetResponseToChannel(ECollisionChannel Channel, ECollisionResponse Response) -> bool
		{
			if (CollisionProfileName.IsNone() && CollisionResponses.GetResponse(Channel) == Response) return false;
			CollisionProfileName = NAME_None;
			CollisionResponses.SetResponse(Channel, Response);
			return true;
		}

		// Resolves named presets without dirtying an owner or publishing physics state.
		auto LoadProfileData() -> bool
		{
			if (CollisionProfileName.IsNone()) return true;
			CollisionProfile::FProfile Profile;
			if (!CollisionProfile::Resolve(CollisionProfileName, Profile)) return false;
			CollisionEnabled = Profile.Enabled;
			ObjectChannel = Profile.ObjectChannel;
			CollisionResponses.ResponseToChannels = Profile.Responses;
			CollisionResponses.ResponseArray.clear();
			CollisionResponses.bFromNamedProfile = true;
			return true;
		}

		// Capture the entire effective preset when the first per-instance edit makes it custom.
		auto UseCustomCollision() -> void
		{
			CollisionProfileName = NAME_None;
			CollisionResponses.UpdateResponseArray();
		}

		// Apply a single editor leaf to the effective filter before capturing its authored value.
		auto ApplyEditedProperty(FName LeafName) -> bool
		{
			if (LeafName.IsNone() || (LeafName == FName("CollisionProfileName") && !CollisionProfileName.IsNone()))
				return LoadProfileData();
			UseCustomCollision();
			return true;
		}

		// Optional runtime override for the source identity published in collision filters.
		TWeakObjectPtr<DObject> SourceObject;
		FPhysicsActorHandle ActorHandle;
		uint64 PublishedBodySetupRevision = 0;
		// Non-reflected spatial mutation policy published independently from collision filters.
		EPhysicsBodyMotionType MotionType = EPhysicsBodyMotionType::Kinematic;
	};

	class FBodyInstanceValidationCause final : public IObjectValidationCause
	{
	public:
		std::string CollisionProfileName;
		auto Format() const -> std::string override { return "Unknown collision profile."; }
	};

	// All archive consumers restore the same preset/custom semantics before publication.
	template<>
	struct TDStructOpsTraits<FBodyInstance> : TDStructOpsTraitsBase<FBodyInstance>
	{
		static constexpr bool bWithPostDeserialize = true;

		static ENGINE_API auto PostDeserialize(FBodyInstance& Value, FDStructPostDeserializeContext& Context) -> std::expected<void, FObjectValidationError>;
	};
}
