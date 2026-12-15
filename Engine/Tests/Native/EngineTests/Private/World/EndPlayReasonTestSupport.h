#pragma once

#include "CoreMinimal.h"
#include "Engine/Actor.h"
#include "Components/ActorComponent.h"

namespace Durin
{
	struct FEndPlayHistory
	{
		bool HadOwner = false;
		std::vector<EEndPlayReason> Actor;
		std::vector<EEndPlayReason> Component;
	};

	class FEndPlayTestComponent : public DActorComponent
	{
		static auto GetPrivateStaticClass() -> DClass*;
		DECLARE_CLASS(FEndPlayTestComponent, DActorComponent, FEndPlayTestComponent::GetPrivateStaticClass)
		DEFINE_DEFAULT_OBJECT_INITIALIZER_CONSTRUCTOR_CALL(FEndPlayTestComponent)
	public:
		explicit FEndPlayTestComponent(const FObjectInitializer& Initializer) : Super(Initializer) {}
		auto EndPlay(EEndPlayReason Reason) -> void override;
	};

	class FEndPlayTestActor : public AActor
	{
		static auto GetPrivateStaticClass() -> DClass*;
		DECLARE_CLASS(FEndPlayTestActor, AActor, FEndPlayTestActor::GetPrivateStaticClass)
		DEFINE_DEFAULT_OBJECT_INITIALIZER_CONSTRUCTOR_CALL(FEndPlayTestActor)
	public:
		explicit FEndPlayTestActor(const FObjectInitializer& Initializer) : Super(Initializer)
		{
			CreateDefaultComponent<FEndPlayTestComponent>("Observer");
		}
		auto EndPlay(EEndPlayReason Reason) -> void override
		{
			History->Actor.push_back(Reason);
			History->HadOwner = GetOwner() != nullptr;
			Super::EndPlay(Reason);
			if (AfterEndPlay) AfterEndPlay();
		}
		std::function<void()> AfterEndPlay;
		std::shared_ptr<FEndPlayHistory> History = std::make_shared<FEndPlayHistory>();
	};
}
