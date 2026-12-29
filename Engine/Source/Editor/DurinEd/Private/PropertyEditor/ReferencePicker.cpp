#include "PropertyEditor/ReferencePicker.h"
#include "Actors/SceneOutlinerDragDrop.h"
#include "Asset/MAssetDragDrop.h"

#include "DObject/SoftObjectPtr.h"
#include "EditorSupportDelegates.h"
#include "DObject/StrongObjectPtr.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Misc/StringHelper.h"

namespace Durin::PropertyEditor
{
	namespace
	{
		auto ActorWorld(AActor* Actor) -> DWorld*
		{
			if (!Actor || Actor->IsPendingKill() || Actor->IsBeingDestroyed()) return nullptr;
			auto* Level = Actor->GetLevel();
			return Level && Level->ContainsActor(Actor) ? Level->GetWorld() : nullptr;
		}
	}

	FReferencePicker::FReferencePicker(const DClass* Required, const FReferenceValue& Empty, TObjectKey<AActor> InContext,
		FReferenceAssetFilter Filter, std::function<void()> OnChanged)
		: PathPrefix(std::move(Filter.PathPrefix)), Context(InContext), bWeak(std::holds_alternative<FWeakObjectPtr>(Empty))
	{
		Config.RequiredClass = Required;
		Config.ClassPolicy = Filter.bExactClass ? EAssetClassPolicy::Exact : EAssetClassPolicy::Derived;
		Config.PathPrefixFilter = PathPrefix;
		Config.MaxSearchResults = 64;
		if (std::holds_alternative<FSoftObjectPath>(Empty)) Config.AssignmentMode = EAssetAssignmentMode::AssetPath;
		bActors = AssetPicker::MatchesClass(Required, AActor::StaticClass(), EAssetClassPolicy::Derived);
		if (!OnChanged) return;
		if (bActors)
			ActorChanged = FEditorSupportDelegates::ActorHierarchyChanged.AddLambda([OnChanged](DLevel&, FActorHierarchyChange) { OnChanged(); });
		else Assets = AssetPicker::CreateSearch(std::move(OnChanged));
	}

	FReferencePicker::~FReferencePicker()
	{
		if (ActorChanged.IsValid()) FEditorSupportDelegates::ActorHierarchyChanged.Remove(ActorChanged);
	}

	auto FReferencePicker::ResolveActor(AActor* Actor, DWorld* World, FSoftObjectPtr& Soft) const -> bool
	{
		if (!World || ActorWorld(Actor) != World || !Actor->IsA(Config.RequiredClass)) return false;
		return Config.AssignmentMode != EAssetAssignmentMode::AssetPath
			|| Soft.TrySetObject(Actor, Config.RequiredClass).has_value();
	}

	auto FReferencePicker::Update(std::string_view Text) -> bool
	{
		if (!bActors)
		{
			if (!Assets) Assets = AssetPicker::CreateSearch();
			return Assets->Update(Config, Text);
		}
		std::vector<FActorChoice> Next;
		bool Truncated = false;
		if (auto* World = ActorWorld(Context.ResolveObjectPtr()))
		{
			for (const auto& Level : World->GetLevels())
			{
				for (const auto& Entry : Level->GetActors())
				{
					auto* Actor = Entry.Get();
					FSoftObjectPtr Soft;
					if (!ResolveActor(Actor, World, Soft)) continue;
					FChoice Display{Actor->GetActorLabel(), Soft.IsNull() ? Actor->GetObjectPath() : Soft.ToSoftObjectPath().ToString()};
					if (!StringUtils::ContainsInsensitive(Display.Name, Text) && !StringUtils::ContainsInsensitive(Display.Path, Text)) continue;
					if (Next.size() == Config.MaxSearchResults) { Truncated = true; break; }
					Next.push_back({TObjectKey<AActor>(Actor), std::move(Display)});
				}
				if (Truncated) break;
			}
		}
		if (bInitialized && Truncated == bTruncated && Next == Actors) return false;
		bInitialized = true;
		bTruncated = Truncated;
		Actors = std::move(Next);
		return true;
	}

	auto FReferencePicker::Choices() const -> std::vector<FChoice>
	{
		std::vector<FChoice> Result;
		if (Assets)
		{
			for (const auto& Path : Assets->Matches()) Result.push_back({std::string(Path.GetAssetName()), Path.ToString()});
		}
		else for (const auto& Choice : Actors) Result.push_back(Choice.Display);
		return Result;
	}

	auto FReferencePicker::Choose(size_t Index, FReferenceAssignment& Request) const -> bool
	{
		if (Assets)
		{
			if (Index >= Assets->Matches().size()) return false;
			const auto Path = Assets->Matches()[Index];
			return SelectAsset(Path, &Request);
		}
		return Index < Actors.size() && SelectActor(Actors[Index].Actor.ResolveObjectPtr(), &Request);
	}

	auto FReferencePicker::SelectAsset(const FTopLevelAssetPath& Path, FReferenceAssignment* Request) const -> bool
	{
		if (bActors) return false;
		if (!Request) return AssetPicker::IsSelectable(Path, Config);
		return CommitAsset(&Path, *Request);
	}

	auto FReferencePicker::CommitAsset(const FTopLevelAssetPath* Path, FReferenceAssignment& Request) const -> bool
	{
		auto Binding = Config;
		Binding.AssignPathSelection = [&](std::string_view, std::string&) {
			return Request.Assign(Path ? FSoftObjectPath(*Path) : FSoftObjectPath{});
		};
		Binding.AssignSelection = [&](DObject* Object, std::string&) { return AssignObject(Object, Request); };
		return AssetPicker::Commit(Binding, Path, Request.Error);
	}

	auto FReferencePicker::Clear(FReferenceAssignment& Request) const -> bool
	{
		if (!bActors) return CommitAsset(nullptr, Request);
		if (Config.AssignmentMode == EAssetAssignmentMode::AssetPath) return Request.Assign(FSoftObjectPath{});
		return AssignObject(nullptr, Request);
	}

	auto FReferencePicker::AssignObject(DObject* Object, FReferenceAssignment& Request) const -> bool
	{
		TStrongObjectPtr<DObject> Pin(Object);
		if (bWeak) return Request.Assign(FWeakObjectPtr(Object));
		return Request.Assign(FObjectKey(Object));
	}

	auto FReferencePicker::SelectActor(AActor* Actor, FReferenceAssignment* Request) const -> bool
	{
		FSoftObjectPtr Soft;
		if (!bActors || !ResolveActor(Actor, ActorWorld(Context.ResolveObjectPtr()), Soft))
		{
			if (Request) Request->Error = "Select a compatible actor in the inspected world.";
			return false;
		}
		if (!Request) return true;
		if (!Soft.IsNull()) return Request->Assign(Soft.ToSoftObjectPath());
		return AssignObject(Actor, *Request);
	}

	auto FReferencePicker::FindActor(std::string_view Path) const -> AActor*
	{
		if (auto* World = ActorWorld(Context.ResolveObjectPtr()))
			for (const auto& Entry : World->GetActors())
				if (Entry->GetObjectPath() == Path) return Entry.Get();
		return nullptr;
	}

	auto FReferencePicker::Drop(const FMonaDragDropEvent& Event, FReferenceAssignment* Request) const -> bool
	{
		if (auto Asset = Event.GetOperationAs<FAssetDragDropOp>())
			return Asset->IsCurrent() && SelectAsset(Asset->Path, Request);
		auto Actors = Event.GetOperationAs<FActorDragDropOp>();
		if (!Actors || !Actors->IsCurrent() || Actors->Actors.size() != 1) return false;
		auto* Actor = Actors->Actors.front().ResolveObjectPtr();
		return Actor && Actor->GetLevel() == Actors->Level.ResolveObjectPtr() && SelectActor(Actor, Request);
	}

	static auto ObjectKey(const FReferenceValue& Value) -> FObjectKey
	{
		if (const auto* Weak = std::get_if<FWeakObjectPtr>(&Value)) return Weak->GetKey();
		return std::get<FObjectKey>(Value);
	}

	auto FReferencePicker::ObjectPath(const FReferenceValue& Value) -> std::string
	{
		if (const auto* Soft = std::get_if<FSoftObjectPath>(&Value)) return Soft->IsValid() ? Soft->ToString() : "None";
		const auto Key = ObjectKey(Value);
		if (auto* Object = Key.ResolveObjectPtr()) return Object->GetObjectPath();
		return Key.IsNull() ? "None" : "";
	}

	auto FReferencePicker::Execute(EReferenceAction Action, const FReferenceActions& Host,
		const FReferenceValue& Current, FReferenceAssignment& Request) const -> bool
	{
		if (Action == EReferenceAction::UseSelected)
		{
			if (bActors) return SelectActor(Host.SelectedActor ? Host.SelectedActor() : nullptr, &Request);
			if (Host.SelectedAssets)
				for (const auto& Path : Host.SelectedAssets())
					if (SelectAsset(Path, nullptr)) return SelectAsset(Path, &Request);
			Request.Error = "Select a compatible asset in the Content Browser.";
			return false;
		}
		if (Action == EReferenceAction::Paste)
		{
			const auto Text = Host.Paste ? Host.Paste() : std::nullopt;
			if (Text && *Text == "None") return Clear(Request);
			if (Text && bActors) return SelectActor(FindActor(*Text), &Request);
			FTopLevelAssetPath Path;
			if (Text && FTopLevelAssetPath::TryCreate(*Text, Path)) return SelectAsset(Path, &Request);
			Request.Error = "The clipboard does not contain a valid reference.";
			return false;
		}

		const auto Text = ObjectPath(Current);
		if (Action == EReferenceAction::Copy)
		{
			if (!Text.empty() && Host.Copy && Host.Copy(Text)) return true;
			Request.Error = "The reference could not be copied.";
			return false;
		}
		if (bActors)
		{
			auto* Actor = std::holds_alternative<FSoftObjectPath>(Current) ? FindActor(Text) : Cast<AActor>(ObjectKey(Current).ResolveObjectPtr());
			if (Host.FocusActor && SelectActor(Actor, nullptr))
			{
				Host.FocusActor(Actor);
				return true;
			}
		}
		else
		{
			FSoftObjectPath Path;
			if (Host.RevealAsset && FSoftObjectPath::TryCreate(Text, Path) && Path.GetAssetPath().IsValid()
				&& Host.RevealAsset(Path.GetAssetPath().ToString())) return true;
		}
		Request.Error = "The referenced object could not be located.";
		return false;
	}
}
