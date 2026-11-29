#include "KeepSimulationChanges.h"
#include "Components/SceneComponent.h"
#include "DObject/Archive.h"
#include "DObject/Package.h"
#include "DObject/Property.h"
#include "Editor/EditorEngine.h"
#include "Engine/Actor.h"
#include "Engine/World.h"
#include "Transactions/Transactor.h"

namespace Durin::LevelEditor
{
	auto KeepSimulationChanges(DEditorEngine& Host, EKeepSimulationScope Scope, std::span<AActor* const> Selection)
		-> std::expected<uint32, std::string>
	{
		if (Scope == EKeepSimulationScope::SelectedActors && Selection.empty()) return 0;
		auto* History = Host.GetTransactor();
		if (!History || !History->CanTransact() || History->IsActive())
			return std::unexpected("Transaction history is busy.");

		std::expected<uint32, std::string> Result = 0;
		const bool bVisited = Host.WithPlaySessionObjects([&](const DEditorEngine::FPlayToEditorObjectMap& Counterparts) {
			auto* World = Host.GetPlayWorld();
			std::unordered_set<AActor*> Selected;
			if (Scope == EKeepSimulationScope::AllActors)
			{
				for (const auto& Actor : World->GetActors())
					if (Counterparts.contains(Actor.Get())) Selected.insert(Actor.Get());
			}
			else
			{
				for (AActor* Actor : Selection)
					if (Counterparts.contains(Actor) && World->ContainsActor(Actor)) Selected.insert(Actor);
			}

			if (Selected.empty()) return;
			FScopedTransaction Transaction(*History, "LevelEditor", "Keep Simulation Changes");
			if (!Transaction.IsRecording())
			{
				Result = std::unexpected("Unable to start Keep Simulation Changes.");
				return;
			}

			std::unordered_set<AActor*> ChangedActors;
			for (const auto& [PlayObject, EditorObject] : Counterparts)
			{
				AActor* Owner = nullptr;
				for (auto* Outer = PlayObject; Outer && !Owner; Outer = Outer->GetOuter()) Owner = Cast<AActor>(Outer);
				if (!Selected.contains(Owner)) continue;
				bool bModified = false;
				const auto Copy = CopyChangedEditableObjectProperties(PlayObject, EditorObject, Counterparts,
					[&](FProperty& Property, std::span<DObject* const> References) {
						if (Property.HasAnyPropertyFlags(EPropertyFlags::NonTransactional | EPropertyFlags::Deprecated)) return false;
						for (auto* Reference : References)
							if (auto* Package = Reference ? Reference->GetPackage() : nullptr; Package && Package->IsPlayInEditor()) return false;
						if (!bModified)
						{
							EditorObject->SetFlags(EObjectFlags::Transactional);
							bModified = EditorObject->Modify(false);
						}
						return bModified;
					});
				if (!Copy)
				{
					Result = std::unexpected(ToString(Copy.error()));
					break;
				}
				if (bModified) ChangedActors.insert(Cast<AActor>(Counterparts.at(Owner)));
			}
			for (AActor* Actor : ChangedActors)
				if (auto* Root = Actor->GetRootComponent()) Root->UpdateComponentToWorld();
			if (Result) Result = static_cast<uint32>(ChangedActors.size());
		});
		if (!bVisited) return std::unexpected("Keep Simulation Changes requires an available Play session.");
		return Result;
	}
}
