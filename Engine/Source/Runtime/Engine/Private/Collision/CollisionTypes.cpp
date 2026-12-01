#include "Collision/CollisionTypes.h"

#include "Components/PrimitiveComponent.h"
#include "Engine/ProjectGameSettings.h"
#include "Plugins/PluginResources.h"
#include "Yaml/Yaml.h"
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
				// Project configuration is loaded before reflected enum registration.
				Result[static_cast<size_t>(ECollisionChannel::WorldStatic)] = FName("WorldStatic");
				Result[static_cast<size_t>(ECollisionChannel::WorldDynamic)] = FName("WorldDynamic");
				Result[static_cast<size_t>(ECollisionChannel::Pawn)] = FName("Pawn");
				Result[static_cast<size_t>(ECollisionChannel::Visibility)] = FName("Visibility");
				Result[static_cast<size_t>(ECollisionChannel::Camera)] = FName("Camera");
				for (size_t Index = 0; Index < Result.size(); ++Index)
					if (Result[Index].IsNone()) Result[Index] = FName(std::format("Channel_{}", Index));
				return Result;
			}();
			return Names;
		}

		auto ProjectResponseDefaults() -> FCollisionResponseContainer&
		{
			static FCollisionResponseContainer Defaults;
			return Defaults;
		}
	}

	auto FCollisionResponseContainer::GetDefaultResponseContainer() -> const FCollisionResponseContainer&
	{
		return ProjectResponseDefaults();
	}

	auto CollisionProfile::LoadDefaultResponses(const FProjectInfo* Project, std::string& Error) -> bool
	{
		FCollisionResponseContainer Defaults;
		if (Project)
		{
			FYamlDocument Document;
			const auto File = FProjectGameSettingsStore::ForProject(*Project).GetSettingsFile();
			if (!LoadProjectConfig(File, Document, Error)) return false;
			const auto Collision = Document.GetRootView().GetView("Collision");
			const auto Channels = Collision.GetView("DefaultResponses");
			if ((Collision.IsValid() && !Collision.IsMap()) || (Channels.IsValid() && !Channels.IsMap()))
			{
				Error = "Project.yaml Collision and Collision.DefaultResponses must be maps.";
				return false;
			}
			const auto& Names = CollisionChannelNames();
			for (size_t Index = 0; Index < Channels.Num(); ++Index)
			{
				const auto Node = Channels.GetView(Index);
				const auto Key = Node.GetKey();
				const auto Channel = std::ranges::find(Names, FName(Key));
				const auto Value = Node.GetString();
				if (Channel == Names.end() || (Value != "Ignore" && Value != "Overlap" && Value != "Block"))
				{
					Error = std::format("Invalid Collision.DefaultResponses entry '{}: {}' in '{}'.", Key, Value, File.generic_string());
					return false;
				}
				Defaults.Responses[Channel - Names.begin()] = Value == "Ignore" ? ECollisionResponse::Ignore
					: Value == "Overlap" ? ECollisionResponse::Overlap : ECollisionResponse::Block;
			}
		}
		ProjectResponseDefaults() = Defaults;
		return true;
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
		const auto& Defaults = FCollisionResponseContainer::GetDefaultResponseContainer();
		bFromNamedProfile = false;
		ResponseArray.clear();
		for (size_t Index = 0; Index < MaximumPhysicsChannels; ++Index)
			if (ResponseToChannels.Responses[Index] != Defaults.Responses[Index])
				ResponseArray.push_back({CollisionChannelNames()[Index], ResponseToChannels.Responses[Index]});
	}

	auto FCollisionResponse::UpdateResponseContainerFromArray(const FCollisionResponseContainer& Defaults) -> std::expected<void, FObjectValidationError>
	{
		FCollisionResponseContainer Resolved = Defaults;
		const auto& Names = CollisionChannelNames();
		for (const auto& Entry : ResponseArray)
		{
			const auto It = std::ranges::find(Names, Entry.Channel);
			if (It == Names.end()) continue;
			if (Entry.Response > ECollisionResponse::Block)
				return std::unexpected(FObjectValidationError{.Code = EObjectValidationError::StructRejected,
					.Message = std::format("Invalid collision response for channel '{}'.", Entry.Channel.ToString())});
			Resolved.Responses[static_cast<size_t>(It - Names.begin())] = Entry.Response;
		}
		std::erase_if(ResponseArray, [&](const FResponseChannel& Entry) { return !std::ranges::contains(Names, Entry.Channel); });
		ResponseToChannels = Resolved;
		bFromNamedProfile = false;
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
