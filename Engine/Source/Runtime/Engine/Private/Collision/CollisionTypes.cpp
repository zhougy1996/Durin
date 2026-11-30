#include "Collision/CollisionTypes.h"

#include "Components/PrimitiveComponent.h"
#include "DObject/Class.h"
#include "Physics/BodyInstance.h"
#include "Engine/Actor.h"
#include "Physics/PhysicsObjectID.h"

namespace Durin
{
	auto FHitResult::SetFromPhysicsHit(const FPhysicsQueryHit& Source) -> bool
	{
		auto* HitComponent = Cast<DPrimitiveComponent>(PhysicsPrivate::ResolveObjectID(Source.ComponentID));
		if (!HitComponent) { Reset(); return false; }
		bBlockingHit = Source.Response == EPhysicsQueryResponse::Block;
		bStartPenetrating = Source.bStartPenetrating;
		Time = Source.Time;
		Distance = Source.Distance;
		Location = Source.Location;
		ImpactPoint = Source.ImpactPoint;
		ImpactNormal = Source.ImpactNormal;
		PenetrationDepth = Source.PenetrationDepth;
		Component = HitComponent;
		Actor = Component->GetOwner();
		return true;
	}

	FCollisionResponseContainer::FCollisionResponseContainer()
		: FCollisionResponseContainer(ECollisionResponse::Block)
	{
	}

	FCollisionResponseContainer::FCollisionResponseContainer(ECollisionResponse DefaultResponse)
	{
		std::ranges::fill(Responses, DefaultResponse);
	}

	auto FCollisionResponseContainer::SetResponse(
		ECollisionChannel Channel, ECollisionResponse Response) -> void
	{
		Responses[static_cast<uint8>(Channel)] = Response;
	}

	namespace
	{
		auto CollisionChannelNames() -> const std::array<FName, MaximumPhysicsChannels>&
		{
			static const auto Names = [] {
				std::array<FName, MaximumPhysicsChannels> Result;
				const auto* Channels = Z_Construct_DEnum_ECollisionChannel();
				for (size_t Index = 0; Index < Result.size(); ++Index)
				{
					// Profiles also affect unused filter slots. Give those slots stable identities.
					if (!Channels->FindNameByValue(Index, Result[Index]))
						Result[Index] = FName(std::format("Channel_{}", Index));
				}
				return Result;
			}();
			return Names;
		}
	}

	auto FCollisionResponse::SetResponse(ECollisionChannel Channel, ECollisionResponse Response) -> void
	{
		ResponseToChannels.SetResponse(Channel, Response);
		UpdateResponseArray();
	}

	auto FCollisionResponse::SetCollisionResponseContainer(const FCollisionResponseContainer& Container) -> void
	{
		ResponseToChannels = Container;
		UpdateResponseArray();
	}

	auto FCollisionResponse::UpdateResponseArray() -> void
	{
		const FCollisionResponseContainer Defaults;
		ResponseArray.clear();
		for (size_t Index = 0; Index < MaximumPhysicsChannels; ++Index)
			if (ResponseToChannels.Responses[Index] != Defaults.Responses[Index])
				ResponseArray.push_back({CollisionChannelNames()[Index], ResponseToChannels.Responses[Index]});
	}

	auto FCollisionResponse::UpdateResponseContainerFromArray() -> std::expected<void, FObjectValidationError>
	{
		FCollisionResponseContainer Resolved;
		std::array<bool, MaximumPhysicsChannels> Seen{};
		for (const auto& Entry : ResponseArray)
		{
			const auto& Names = CollisionChannelNames();
			const auto It = std::ranges::find(Names, Entry.Channel);
			const size_t Index = static_cast<size_t>(It - Names.begin());
			if (It == Names.end() || Seen[Index] || Entry.Response > ECollisionResponse::Block)
				return std::unexpected(FObjectValidationError{.Code = EObjectValidationError::StructRejected,
					.Message = std::format("Invalid or duplicate collision response for channel '{}'.", Entry.Channel.ToString())});
			Seen[Index] = true;
			Resolved.Responses[Index] = Entry.Response;
		}
		ResponseToChannels = Resolved;
		return {};
	}

	namespace
	{
		auto AddIgnoredObject(std::vector<uint64>& IDs, const DObject* Object) -> void
		{
			const uint64 ID = PhysicsPrivate::MakeObjectID(Object);
			if (ID && !std::ranges::contains(IDs, ID)) IDs.push_back(ID);
		}
	}

	auto FCollisionQueryParams::AddIgnoredSourceObject(const DObject* SourceObject) -> void
	{
		AddIgnoredObject(IgnoredSourceObjectIDs, SourceObject);
	}

	auto FCollisionQueryParams::AddIgnoredActor(const AActor* Actor) -> void
	{
		AddIgnoredSourceObject(Actor);
	}

	auto FCollisionQueryParams::AddIgnoredComponent(const DPrimitiveComponent* Component) -> void
	{
		AddIgnoredObject(IgnoredComponentIDs, Component);
	}

	auto FCollisionObjectQueryParams::AddObjectType(ECollisionChannel Channel) -> void
	{
		ObjectChannels[static_cast<uint8>(Channel)] = true;
	}

	auto ToPhysicsResponse(ECollisionResponse Response) -> EPhysicsQueryResponse
	{
		switch (Response)
		{
		case ECollisionResponse::Ignore: return EPhysicsQueryResponse::Ignore;
		case ECollisionResponse::Overlap: return EPhysicsQueryResponse::Overlap;
		case ECollisionResponse::Block: return EPhysicsQueryResponse::Block;
		}
		return EPhysicsQueryResponse::Ignore;
	}

	namespace CollisionProfile
	{
		auto Resolve(FName ProfileName, FProfile& OutProfile) -> bool
		{
			OutProfile = {};
			if (ProfileName == NoCollision) return true;
			if (ProfileName == BlockAll)
			{
				OutProfile.Enabled = ECollisionEnabled::QueryAndPhysics;
				return true;
			}
			if (ProfileName == WorldStatic)
			{
				OutProfile.Enabled = ECollisionEnabled::QueryAndPhysics;
				OutProfile.ObjectChannel = ECollisionChannel::WorldStatic;
				return true;
			}
			if (ProfileName == Pawn)
			{
				OutProfile.Enabled = ECollisionEnabled::QueryOnly;
				OutProfile.ObjectChannel = ECollisionChannel::Pawn;
				return true;
			}
			if (ProfileName == Trigger)
			{
				OutProfile.Enabled = ECollisionEnabled::QueryOnly;
				OutProfile.Responses = FCollisionResponseContainer(ECollisionResponse::Overlap);
				return true;
			}
			return false;
		}
	}
}
