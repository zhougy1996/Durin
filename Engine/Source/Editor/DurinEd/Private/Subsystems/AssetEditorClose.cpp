#include "Subsystems/AssetEditorSubsystem.h"

#include "DObject/AssetPath.h"
#include "DObject/Package.h"
#include "Editor/EditorEngine.h"
#include "FileHelpers.h"
#include "Framework/EditorDecision.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Toolkits/ToolkitManager.h"
#include "Transactions/Transactor.h"

namespace Durin
{
	namespace
	{
		using FToolkits = std::vector<std::shared_ptr<FAssetEditorToolkit>>;

		auto PrepareToolkits(const FToolkits& Toolkits) -> bool
		{
			for (const auto& Toolkit : Toolkits)
				if (!Toolkit->IsEditorOpen() || !Toolkit->PrepareForExit()) return false;
			return true;
		}

		// Compare resource identities across modal dispatch. Activation order can change.
		auto GatherChanges(const FToolkits& Toolkits) -> std::map<std::string, std::string>
		{
			std::map<std::string, std::string> Changes;
			std::unordered_set<std::string> ListedPackages;
			for (const auto& Toolkit : Toolkits)
			{
				if (!Toolkit->IsEditorOpen()) continue;
				for (const auto& Change : Toolkit->GetUnsavedChanges())
				{
					Changes.emplace(Change.ResourcePath, Change.Label);
					FSoftObjectPath Path;
					ListedPackages.insert(FSoftObjectPath::TryCreate(Change.ResourcePath, Path)
						? Path.GetPackagePath().ToString() : Change.ResourcePath);
				}
			}
			// Closing the last view does not release a dirty package.
			for (auto* Package : FEditorFileUtils::GetDirtyPackages(true, true))
			{
				const auto& Path = Package->GetPackagePath();
				if (!ListedPackages.contains(Path)) Changes.emplace(Path, Path);
			}
			return Changes;
		}
	}

	auto DAssetEditorSubsystem::SaveAllEditedAssets() -> bool
	{
		if (!CanCall() || GetEditor()->IsSaveAllInProgress()) return false;
		const FScopedEditorTransactionContext Context(GetEditor());
		const auto Toolkits = FToolkitManager::Get().GetToolkits(this);
		if (!PrepareToolkits(Toolkits)) return false;
		for (const auto& Toolkit : Toolkits)
			if (!Toolkit->IsEditorOpen() || !Toolkit->SaveEditedAssets()) return false;

		if (!CanCall() || !DEditorLoadingAndSavingUtils::SaveDirtyPackages(true, true)) return false;
		return GatherChanges(FToolkitManager::Get().GetToolkits(this)).empty() && CanCall();
	}

	auto DAssetEditorSubsystem::PromptToSaveChanges(std::string Message) -> bool
	{
		if (!CanCall() || GetEditor()->IsSaveAllInProgress()) return false;
		const FScopedEditorTransactionContext Context(GetEditor());
		const auto Toolkits = FToolkitManager::Get().GetToolkits(this);
		if (!PrepareToolkits(Toolkits))
		{
			if (CanCall()) ShowEditorDecision("Exit Editor", "Finish the pending editor operation before exiting.", "", "");
			return false;
		}
		const auto Changes = GatherChanges(Toolkits);
		if (!CanCall()) return false;
		if (Changes.empty()) return true;
		for (const auto& [Path, Label] : Changes) Message += "\n" + Label;

		const auto Choice = ShowEditorDecision("Exit Editor", Message, "Save All", "Don't Save");
		if (Choice == EEditorDecision::Cancel || !CanCall() || GetEditor()->IsSaveAllInProgress()) return false;
		if (Choice == EEditorDecision::Secondary)
		{
			const auto Current = FToolkitManager::Get().GetToolkits(this);
			return PrepareToolkits(Current) && GatherChanges(Current) == Changes && CanCall();
		}
		if (SaveAllEditedAssets()) return true;
		if (CanCall()) ShowEditorDecision("Exit Editor", "Some changes could not be saved. Resolve the error and retry.", "", "");
		return false;
	}
}
