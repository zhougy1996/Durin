#pragma once

#include "CoreMinimal.h"

#include "DurinEdAPI.h"

namespace Durin
{
	class DClass;
	class DObject;
	class FTopLevelAssetPath;
	struct FAssetData;
}

namespace Durin
{
	// Selects exact-class or derived-class filtering for asset candidates.
	enum class EAssetClassPolicy : uint8
	{
		Exact,
		Derived,
	};

	// Selects whether a picker commits a loaded object or only its canonical asset path.
	enum class EAssetAssignmentMode : uint8
	{
		LoadedObject,
		AssetPath,
	};

	// Selects how an exact path-backed asset identity is presented to the user.
	enum class EAssetPathDisplayMode : uint8
	{
		ExactAssetPath,
		PackagePath,
		AssetName,
	};

	// Defines an optional trailing action rendered beside the asset picker.
	struct FAssetPickerAction
	{
		const char* Icon = nullptr;
		const char* ButtonId = nullptr;
		const char* Tooltip = nullptr;
		bool bEnabled = true;
		std::function<bool(std::string&)> Execute;
	};

	// Configures asset filtering, assignment, and retained search storage.
	struct FAssetPickerConfig
	{
		const char* ComboId = "##Asset";
		const char* SearchId = "##AssetSearch";
		const char* SearchHint = "Search assets...";
		const DClass* RequiredClass = nullptr;
		EAssetClassPolicy ClassPolicy = EAssetClassPolicy::Derived;
		EAssetAssignmentMode AssignmentMode = EAssetAssignmentMode::LoadedObject;
		EAssetPathDisplayMode PathDisplayMode = EAssetPathDisplayMode::AssetName;
		DObject* CurrentSelection = nullptr;
		// Supplies the current asset identity when the owner stores a soft path
		// instead of keeping the asset loaded.
		std::string_view CurrentSelectionPath;
		// Optional state suffix such as "Unloaded" or "Missing" for path-backed previews.
		std::string_view CurrentSelectionStatus;
		std::span<char> SearchText;
		bool bAllowNone = true;
		const char* NoneLabel = "None";
		std::function<bool(DObject*, std::string&)> AssignSelection;
		std::function<bool(std::string_view, std::string&)> AssignPathSelection;
		// When present, the picker reserves stable trailing width and always draws
		// the action, including its disabled state.
		std::optional<FAssetPickerAction> TrailingAction;
		std::span<const FAssetPickerAction> AdditionalTrailingActions;
		// When non-empty, only paths that start with this prefix are shown.
		std::string_view PathPrefixFilter;
		// Bounds the cached matches for one search. ImGui virtualizes row submission,
		// so every cached match remains scrollable without per-frame traversal.
		uint32 MaxSearchResults = 10000;
		// Optional catalog-only predicate. Revalidate the loaded object on assignment.
		bool (*AcceptsAsset)(const FAssetData&) = nullptr;
	};

	// Reports selection, trailing-action, and assignment-error outcomes.
	struct FAssetPickerResult
	{
		bool bSelectionChanged = false;
		bool bTrailingActionTriggered = false;
		std::string Error;
	};

	namespace AssetPicker
	{
		// One catalog subscription per open picker. Returned paths last until the next search.
		class ISearch
		{
		public:
			virtual ~ISearch() = default;
			virtual auto Update(const FAssetPickerConfig& Config, std::string_view Text) -> bool = 0;
			virtual auto Matches() const -> std::span<const FTopLevelAssetPath> = 0;
			// A menu may outlive the catalog revision from which it was built.
			virtual auto IsSelectable(const FTopLevelAssetPath& Path) const -> bool = 0;
			virtual auto IsTruncated() const -> bool = 0;
		};
		DURINED_API auto CreateSearch() -> std::unique_ptr<ISearch>;
		DURINED_API auto IsSelectable(const FTopLevelAssetPath& Path, const FAssetPickerConfig& Config) -> bool;
		// Commit is synchronous. Null explicitly clears the binding. Cancellation never calls Commit.
		DURINED_API auto Commit(const FAssetPickerConfig& Config, const FTopLevelAssetPath* Path, std::string& Error) -> bool;
		// Returns whether an asset path passes an optional literal path-prefix filter.
		DURINED_API auto MatchesPathPrefix(std::string_view AssetPath, std::string_view PathPrefix) -> bool;
		DURINED_API auto MatchesClass(
			const DClass* Candidate,
			const DClass* Required,
			EAssetClassPolicy Policy
		) -> bool;
		DURINED_API auto GetAssetPathOrNone(const DObject* Object, std::string_view NoneLabel = "None") -> std::string;
		DURINED_API auto GetAssetPathOrNone(
			const DObject* Object,
			std::string_view ObjectPath,
			std::string_view NoneLabel
		) -> std::string;
		DURINED_API auto GetAssetPathDisplayName(
			std::string_view ObjectPath,
			EAssetPathDisplayMode DisplayMode
		) -> std::string;
		DURINED_API auto Draw(const FAssetPickerConfig& Config) -> FAssetPickerResult;
	}
}
