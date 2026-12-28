#include "Asset/AssetPicker.h"
#include "Asset/Load.h"
#include "Misc/UnifiedError.h"

#include "Asset/Asset.h"
#include "DObject/Class.h"
#include "AssetRegistry/Catalog.h"
#include "Misc/StringHelper.h"

namespace Durin::AssetPicker
{
	namespace
	{
		auto Accepts(const FAssetData& Asset, const DClass* RequiredClass, EAssetClassPolicy ClassPolicy,
			std::string_view PathPrefix, decltype(FAssetPickerConfig::AcceptsAsset) AcceptsAsset) -> bool
		{
			return !Asset.IsRedirector() && MatchesPathPrefix(Asset.AssetPath.ToString(), PathPrefix)
				&& MatchesClass(FindClassByQualifiedName(Asset.AssetClassName), RequiredClass, ClassPolicy)
				&& (!AcceptsAsset || AcceptsAsset(Asset));
		}

		struct FPickerSearch final : ISearch
		{
			const DClass* RequiredClass = nullptr;
			EAssetClassPolicy ClassPolicy = EAssetClassPolicy::Derived;
			std::string PathPrefix;
			decltype(FAssetPickerConfig::AcceptsAsset) AcceptsAsset = nullptr;
			std::set<FTopLevelAssetPath> Candidates;
			std::string SearchText;
			uint32 Limit = 0;
			std::vector<FTopLevelAssetPath> MatchingPaths;
			bool bTruncated = false;

			bool bFullRefresh = true;
			std::unordered_set<FTopLevelAssetPath> PendingPaths;
			FDelegateHandle QueryChanged;
			explicit FPickerSearch(std::function<void()> OnChanged)
			{
				QueryChanged = OnAssetQueryChanged().AddLambda([this, Changed = std::move(OnChanged)](const FContentChangeBatch& Batch) {
					QueueChanges(Batch);
					if (Changed && (bFullRefresh || !PendingPaths.empty())) Changed();
				});
			}
			~FPickerSearch() override { OnAssetQueryChanged().Remove(QueryChanged); }
			auto Matches() const -> const std::vector<FTopLevelAssetPath>& override { return MatchingPaths; }
			auto IsTruncated() const -> bool override { return bTruncated; }

			void QueueChanges(const FContentChangeBatch& Batch)
			{
				bFullRefresh |= Batch.bFullRefresh;
				if (bFullRefresh) return;
				for (const auto& Change : Batch.Changes)
				{
					for (const auto* Name : {&Change.OldAssetPath, &Change.NewAssetPath})
					{
						FTopLevelAssetPath Path;
						if (MatchesPathPrefix(*Name, PathPrefix) && FTopLevelAssetPath::TryCreate(*Name, Path))
							PendingPaths.insert(std::move(Path));
					}
				}
			}

			auto IsSelectable(const FTopLevelAssetPath& Path) const -> bool override
			{
				const auto Entry = FindAssetExact(Path);
				return Entry && Accepts(*Entry.Asset, RequiredClass, ClassPolicy, PathPrefix, AcceptsAsset);
			}

			auto Update(const FAssetPickerConfig& Config, std::string_view Text) -> bool override
			{
				bool bResetSearch = Text != SearchText || Limit != Config.MaxSearchResults;
				std::optional<FTopLevelAssetPath> FirstChangedMatch;
				if (bFullRefresh || RequiredClass != Config.RequiredClass || AcceptsAsset != Config.AcceptsAsset
					|| ClassPolicy != Config.ClassPolicy || PathPrefix != Config.PathPrefixFilter)
				{
					RequiredClass = Config.RequiredClass;
					AcceptsAsset = Config.AcceptsAsset;
					ClassPolicy = Config.ClassPolicy;
					PathPrefix = Config.PathPrefixFilter;
					const auto Snapshot = CaptureAssetQuerySnapshot();
					// The snapshot includes changes dispatched synchronously by the query.
					bFullRefresh = false;
					PendingPaths.clear();
					Candidates.clear();
					for (const auto& [Path, Asset] : Snapshot.Assets)
						if (Accepts(Asset, RequiredClass, ClassPolicy, PathPrefix, AcceptsAsset)) Candidates.insert(Path);
					bResetSearch = true;
				}
				else
				{
					// Resolving a path may deliver another batch. Leave it for the next update.
					for (const auto& Path : std::exchange(PendingPaths, {}))
					{
						const bool bChanged = IsSelectable(Path)
							? Candidates.insert(Path).second : Candidates.erase(Path) != 0;
						if (bChanged && !bResetSearch && (!FirstChangedMatch || Path < *FirstChangedMatch)
							&& StringUtils::ContainsInsensitive(Path.ToString(), Text))
							FirstChangedMatch = Path;
					}
				}
				if (!bResetSearch && !FirstChangedMatch) return false;
				SearchText = Text;
				Limit = Config.MaxSearchResults;
				if (bResetSearch) MatchingPaths.clear();
				else MatchingPaths.erase(std::ranges::lower_bound(MatchingPaths, *FirstChangedMatch), MatchingPaths.end());
				bTruncated = false;
				// Preserve the unaffected prefix and refill up to the visible result limit.
				auto Next = MatchingPaths.empty() ? Candidates.begin() : Candidates.upper_bound(MatchingPaths.back());
				for (; Next != Candidates.end(); ++Next)
				{
					if (!StringUtils::ContainsInsensitive(Next->ToString(), Text)) continue;
					if (MatchingPaths.size() == Limit)
					{
						bTruncated = true;
						break;
					}
					MatchingPaths.push_back(*Next);
				}
				return true;
			}
		};
	}

	auto IsSelectable(const FTopLevelAssetPath& Path, const FAssetPickerConfig& Config) -> bool
	{
		const auto Entry = FindAssetExact(Path);
		return Entry && Accepts(*Entry.Asset, Config.RequiredClass, Config.ClassPolicy, Config.PathPrefixFilter, Config.AcceptsAsset);
	}

	auto MatchesPathPrefix(std::string_view AssetPath, std::string_view PathPrefix) -> bool
	{
		return PathPrefix.empty() || AssetPath.starts_with(PathPrefix);
	}

	auto MatchesClass(const DClass* Candidate, const DClass* Required, EAssetClassPolicy Policy) -> bool
	{
		if (!Candidate || !Required) return false;
		if (Policy == EAssetClassPolicy::Exact) return Candidate == Required;
		// DClass::IsChildOf is intentionally not exported across runtime modules, so follow
		// the public superclass chain here rather than coupling the picker to its implementation.
		for (const DClass* Current = Candidate; Current != nullptr; Current = Current->GetSuperClass())
		{
			if (Current == Required) return true;
		}
		return false;
	}

	auto GetAssetPathOrNone(const DObject* Object, std::string_view NoneLabel) -> std::string
	{
		return Object && Object->GetPackage() ? Object->GetObjectPath() : std::string(NoneLabel);
	}

	auto GetAssetPathDisplayName(std::string_view ObjectPath) -> std::string
	{
		const auto Separator = ObjectPath.find_last_of("/.");
		return std::string(Separator == std::string_view::npos ? ObjectPath : ObjectPath.substr(Separator + 1));
	}

	auto CreateSearch(std::function<void()> OnChanged) -> std::unique_ptr<ISearch>
	{
		return std::make_unique<FPickerSearch>(std::move(OnChanged));
	}

	auto Commit(const FAssetPickerConfig& Config, const FTopLevelAssetPath* Path, std::string& Error) -> bool
	{
		Error.clear();
		const bool Soft = Config.AssignmentMode == EAssetAssignmentMode::AssetPath;
		if (!Config.RequiredClass || (Soft ? !Config.AssignPathSelection : !Config.AssignSelection))
			Error = "The asset picker configuration is incomplete.";
		else if (!Path && !Config.bAllowNone) Error = "This reference cannot be cleared.";
		else if (Path && !IsSelectable(*Path, Config)) Error = "The selected asset is no longer available or compatible.";
		else if (Soft)
		{
			if (Config.AssignPathSelection(Path ? Path->ToString() : std::string{}, Error)) return true;
			if (Error.empty()) Error = "The selected asset path was rejected.";
		}
		else
		{
			DObject* Object = nullptr;
			if (Path)
			{
				std::optional<Durin::UnifiedError::FError> Failure;
				Object = LoadObject<DObject>(*Path, &Failure);
				if (!Object) Error = Failure ? Failure->ToString() : "The selected asset could not be loaded.";
				else if (!MatchesClass(Object->GetClass(), Config.RequiredClass, Config.ClassPolicy))
					Error = "The loaded asset does not match the required class.";
				if (!Error.empty()) return false;
			}
			if (Config.AssignSelection(Object, Error)) return true;
			if (Error.empty()) Error = "The selected asset was rejected.";
		}
		return false;
	}
}
