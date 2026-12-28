#pragma once

#include "CoreMinimal.h"

#include "DurinEdAPI.h"

namespace Durin
{
	class DClass;
	class DObject;
	class FTopLevelAssetPath;
	struct FAssetData;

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

	// Catalog filters and synchronous assignment callbacks for a picker session.
	struct FAssetPickerConfig
	{
		const DClass* RequiredClass = nullptr;
		EAssetClassPolicy ClassPolicy = EAssetClassPolicy::Derived;
		EAssetAssignmentMode AssignmentMode = EAssetAssignmentMode::LoadedObject;
		bool bAllowNone = true;
		std::function<bool(DObject*, std::string&)> AssignSelection;
		std::function<bool(std::string_view, std::string&)> AssignPathSelection;
		// When non-empty, only paths that start with this prefix are shown.
		std::string_view PathPrefixFilter;
		// Bounds the cached matches for one search.
		uint32 MaxSearchResults = 10000;
		// Optional catalog-only predicate. Revalidate the loaded object on assignment.
		bool (*AcceptsAsset)(const FAssetData&) = nullptr;
	};

	namespace AssetPicker
	{
		// One catalog subscription per open picker. Returned paths last until the next search.
		class ISearch
		{
		public:
			virtual ~ISearch() = default;
			virtual auto Update(const FAssetPickerConfig& Config, std::string_view Text) -> bool = 0;
			virtual auto Matches() const -> const std::vector<FTopLevelAssetPath>& = 0;
			// A menu may outlive the catalog revision from which it was built.
			virtual auto IsSelectable(const FTopLevelAssetPath& Path) const -> bool = 0;
			virtual auto IsTruncated() const -> bool = 0;
		};
		DURINED_API auto CreateSearch(std::function<void()> OnChanged = {}) -> std::unique_ptr<ISearch>;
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
		DURINED_API auto GetAssetPathDisplayName(std::string_view ObjectPath) -> std::string;
	}
}
