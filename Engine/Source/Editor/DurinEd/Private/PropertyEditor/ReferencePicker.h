#pragma once

#include "CoreMinimal.h"
#include "Asset/AssetPicker.h"
#include "Delegates/Delegate.h"
#include "PropertyEditor/ReferenceActions.h"
#include "PropertyEditor/RetainedPropertyLayout.h"

namespace Durin
{
	class AActor;
	class DWorld;
	class FSoftObjectPtr;
	struct FMonaDragDropEvent;
}

namespace Durin::PropertyEditor
{
	struct FReferenceAssignment
	{
		std::function<bool(FReferenceValue)> Assign;
		std::string Error;
	};

	// All input methods resolve identities again on commit. Only open searches observe the catalog.
	class FReferencePicker
	{
	public:
		FReferencePicker(const DClass* Required, const FReferenceValue& Empty, TObjectKey<AActor> Context,
			FReferenceAssetFilter Filter = {}, std::function<void()> OnChanged = {});
		~FReferencePicker();
		auto Update(std::string_view Text) -> bool;
		struct FChoice
		{
			std::string Name, Path;
			auto operator==(const FChoice&) const -> bool = default;
		};
		auto Choices() const -> std::vector<FChoice>;
		static auto ObjectPath(const FReferenceValue& Value) -> std::string;
		auto IsActorPicker() const -> bool { return bActors; }
		auto IsTruncated() const -> bool { return Assets ? Assets->IsTruncated() : bTruncated; }
		auto Clear(FReferenceAssignment& Request) const -> bool;
		auto Choose(size_t Index, FReferenceAssignment& Request) const -> bool;
		auto Execute(EReferenceAction Action, const FReferenceActions& Host, const FReferenceValue& Current,
			FReferenceAssignment& Request) const -> bool;
		auto Drop(const FMonaDragDropEvent& Event, FReferenceAssignment* Request) const -> bool;

	private:
		struct FActorChoice
		{
			TObjectKey<AActor> Actor;
			FChoice Display;
			auto operator==(const FActorChoice&) const -> bool = default;
		};
		auto ResolveActor(AActor* Actor, DWorld* World, FSoftObjectPtr& Soft) const -> bool;
		auto FindActor(std::string_view Path) const -> AActor*;
		auto SelectActor(AActor* Actor, FReferenceAssignment* Request) const -> bool;
		auto CommitAsset(const FTopLevelAssetPath* Path, FReferenceAssignment& Request) const -> bool;
		auto SelectAsset(const FTopLevelAssetPath& Path, FReferenceAssignment* Request) const -> bool;
		auto AssignObject(DObject* Object, FReferenceAssignment& Request) const -> bool;
		std::string PathPrefix;
		FAssetPickerConfig Config;
		std::unique_ptr<AssetPicker::ISearch> Assets;
		FDelegateHandle ActorChanged;
		TObjectKey<AActor> Context;
		std::vector<FActorChoice> Actors;
		bool bWeak = false;
		bool bActors = false;
		bool bTruncated = false;
		bool bInitialized = false;
	};
}
