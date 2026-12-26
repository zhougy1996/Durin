#pragma once

#include "CoreMinimal.h"

#include "Actors/PlayerController.h"
#include "Actors/PlayerStart.h"
#include "DObject/Class.h"
#include "Engine/World.h"

namespace GameplayTestSupport
{
	template<typename TObject>
	auto ConstructTestObject(const Durin::FObjectInitializer& Initializer) -> void
	{
		new (Initializer.GetObj()) TObject(Initializer);
	}

	template<typename TObject, typename TBase>
	auto GetTestClass(std::string_view Name) -> Durin::DClass*
	{
		static Durin::DClass Class(
			Durin::EC_StaticConstructor,
			Durin::FName(Name),
			sizeof(TObject),
			alignof(TObject),
			Durin::EObjectFlags::Transient,
			Durin::EClassFlags::None,
			Durin::EClassCastFlags::DClass,
			&ConstructTestObject<TObject>);
		static bool bInitialized = [] {
			Class.SetSuperStructBase(TBase::StaticClass());
			return true;
		}();
		(void)bInitialized;
		return &Class;
	}

	class FIntentPlayerController final : public Durin::APlayerController
	{
	public:
		explicit FIntentPlayerController(const Durin::FObjectInitializer& Initializer)
			: Durin::APlayerController(Initializer)
		{
			GetInputActions().DefineAction("Move", Durin::EInputActionType::Axis2D);
			GetInputActions().DefineAction("Jump", Durin::EInputActionType::Button);
			Durin::FInputMappingContext Mapping;
			Mapping.Name = "Test";
			Mapping.Bindings = {{"Forward", "Move", Durin::FInputSource::Key(Durin::EKey::W), {0.0, 1.0}},
				{"Jump", "Jump", Durin::FInputSource::Key(Durin::EKey::Space)}};
			GetInputActions().AddContext(std::move(Mapping));
		}

		auto SetNextIntent(Durin::FPawnControlIntent Intent) -> void { NextIntent = std::move(Intent); }
		auto SetUseRawMapping(bool bEnabled) -> void { bUseRawMapping = bEnabled; }
		auto SetBuildCallback(std::function<void()> InCallback) -> void { BuildCallback = std::move(InCallback); }
		auto GetBuildCount() const -> uint32 { return BuildCount; }
		auto SubmitDirect(const Durin::FPawnControlIntent& Intent) -> bool { return SubmitControlIntent(Intent); }

	protected:
		auto BuildControlIntent(const Durin::FInputActionSnapshot& Input) const -> Durin::FPawnControlIntent override
		{
			++BuildCount;
			if (BuildCallback) BuildCallback();
			if (bUseRawMapping)
			{
				Durin::FPawnControlIntent Intent;
				Intent.Move = Input.Get("Move").Value;
				Intent.bJumpHeld = Input.Get("Jump").bActive;
				Intent.bJumpPressed = Input.Get("Jump").bStarted;
				Intent.bJumpReleased = Input.Get("Jump").bCompleted || Input.Get("Jump").bCancelled;
				return Intent;
			}
			return NextIntent;
		}

	private:
		Durin::FPawnControlIntent NextIntent;
		std::function<void()> BuildCallback;
		mutable uint32 BuildCount = 0;
		bool bUseRawMapping = false;
	};

	inline auto IntentControllerClass() -> Durin::DClass*
	{
		return GetTestClass<FIntentPlayerController, Durin::APlayerController>("Durin::Tests::FIntentPlayerController");
	}

	inline auto SpawnPlayerStart(Durin::DWorld& World, Durin::FName Name, const Durin::FVector3& Location) -> Durin::APlayerStart*
	{
		auto* Start = World.SpawnActor<Durin::APlayerStart>(Name);
		if (Start)
		{
			Durin::FTransform Transform;
			Transform.Translation = Location;
			Start->SetActorTransform(Transform);
		}
		return Start;
	}
}
