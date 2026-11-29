#pragma once

#include "CoreMinimal.h"

#include "Actors/CameraActor.h"
#include "Actors/Controller.h"
#include "Actors/DirectionalLightActor.h"
#include "Actors/PointLightActor.h"
#include "Actors/SpotLightActor.h"
#include "Actors/GameMode.h"
#include "Actors/Pawn.h"
#include "Actors/PlayerController.h"
#include "Actors/PlayerStart.h"
#include "Asset/PackageSerialization.h"
#include "Asset/Mutation.h"
#include "Asset/AssetCook.h"
#include "Actors/StaticMeshActor.h"
#include "Components/ActorComponent.h"
#include "Components/CameraComponent.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/PointLightComponent.h"
#include "Components/SpotLightComponent.h"
#include "Components/PhysicsComponent.h"
#include "Components/PawnMovementComponent.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "CoreGlobals.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/Archive.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Property.h"
#include "DObject/DurinPropertyTypes.h"
#include "Transactions/Transaction.h"
#include "PropertyEditor/PropertyView.h"
#include "Engine/Engine.h"
#include "Engine/GameEngine.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "EngineTestSupport.h"
#include "Rendering/SceneInterface.h"
#include "Math/Color.h"
#include "Misc/Paths.h"
#include "NativeTestSupport.h"
#include "StaticMesh/StaticMesh.h"
#include "Threading/RunnableThread.h"

#include <gtest/gtest.h>

namespace
{
	auto CreateEmptyWorld(Durin::DObject* Outer = nullptr, Durin::EWorldType Type = Durin::EWorldType::Game) -> Durin::DWorld*
	{
		InitializeDObjectSystem();
		auto* World = Outer ? Durin::NewObject<Durin::DWorld>(Outer, "TestWorld") : Durin::NewObject<Durin::DWorld>();
		World->SetWorldType(Type);
		EXPECT_NO_THROW(World->InitializeSubsystems());
		return World;
	}

	auto CreateWorld(Durin::DObject* Outer = nullptr, Durin::EWorldType Type = Durin::EWorldType::Game) -> Durin::DWorld*
	{
		Durin::DWorld* World = CreateEmptyWorld(Outer, Type);
		EXPECT_TRUE(World->SetCurrentLevel(Durin::NewObject<Durin::DLevel>(World, "TestLevel")));
		return World;
	}

	auto ExpectVectorNear(const Durin::FVector3& Actual, const Durin::FVector3& Expected, double Tolerance = 1.e-8) -> void
	{
		EXPECT_NEAR(Actual.x, Expected.x, Tolerance);
		EXPECT_NEAR(Actual.y, Expected.y, Tolerance);
		EXPECT_NEAR(Actual.z, Expected.z, Tolerance);
	}
} // namespace
