#include "Data/ContentBrowserAssetSave.h"
#include "Misc/PackageFilePath.h"
#include "Misc/ContentMountPaths.h"
#include "FileHelpers.h"
#include "Misc/EnumClassFlags.h"
#include "Misc/FeedbackContext.h"
#include "AssetRegistry/Catalog.h"
#include "Asset/Load.h"
#include "Asset/PackageSerialization.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Misc/MountPaths.h"

namespace Durin::ContentBrowser::AssetDataSource::Private
{
	namespace
	{
		auto SetQueryError(std::string* Error, std::string_view Message) -> bool
		{ if (Error) *Error = Message; return false; }
	}
	auto CanSaveAsset(const FContentBrowserNativeItem& Item, EContentBrowserItemSaveFlags Flags,
		const FContentBrowserOperationContext& Host, std::string* OutErrorMsg) -> bool
	{
		if (OutErrorMsg) OutErrorMsg->clear();
		if (Host.CanMutateContent && !Host.CanMutateContent()) return SetQueryError(OutErrorMsg, "Content mutation is currently disabled.");
		if (Item.Kind != EContentBrowserItemKind::Asset || !Item.PackagePath.IsValid())
			return SetQueryError(OutErrorMsg, "Save requires an asset item.");
		const auto Mount = FMountPaths::FindMountForVirtualPath(Item.PackagePath.GetView());
		if (!Mount || !Mount->Mount->bContentWritable)
			return SetQueryError(OutErrorMsg, "Save requires a writable content mount.");
		if (IsPackageLoading(Item.PackagePath))
			return SetQueryError(OutErrorMsg, "An incomplete package cannot be saved.");
		auto* Package = FindResidentPackage(Item.PackagePath);
		if (!Package && EnumHasAnyFlags(Flags, EContentBrowserItemSaveFlags::SaveOnlyIfLoaded))
			return SetQueryError(OutErrorMsg, "Save requires a loaded package.");
		if (!EnumHasAnyFlags(Flags, EContentBrowserItemSaveFlags::SaveOnlyIfDirty))
		{
			return Package || FindPackageExact(Item.PackagePath) ? true
				: SetQueryError(OutErrorMsg, "Save requires an available package.");
		}
		return Package && Package->IsDirty() ? true : SetQueryError(OutErrorMsg, "Save requires a resident dirty package.");
	}
	auto SaveAssets(std::span<const FContentBrowserNativeItem> Items, EContentBrowserItemSaveFlags Flags,
		const FContentBrowserOperationContext& Host) -> bool
	{
		bool Success = false;
		auto& FallbackFeedback = FFeedbackContext::Get();
		auto Report = [&](ELogLevel Level, std::string_view Message) {
			if (Host.ReportDiagnostic) Host.ReportDiagnostic(Level, Message);
			else FallbackFeedback.Serialize(Level, Message);
		};
		std::vector<FContentBrowserNativeItem> Packages;
		std::unordered_set<FPackagePath> Seen;
		for (const auto& Item : Items)
		{
			if (Item.Kind != EContentBrowserItemKind::Asset || !Item.PackagePath.IsValid())
			{
				Report(ELogLevel::Error, "Save requires asset items.");
				return false;
			}
			if (Seen.insert(Item.PackagePath).second) Packages.push_back(Item);
		}
		std::ranges::sort(Packages, {}, [](const auto& Item) { return Item.PackagePath.GetView(); });
		FContentChangeBatch Changes;
		std::vector<DPackage*> Selected;
		std::vector<TStrongObjectPtr<DObject>> Owners;
		FFeedbackContext Feedback({}, Report);
		FScopedFeedbackContext Scope(Feedback);
		bool Stopped = false;
		for (const auto& Item : Packages)
		{
			if (Stopped) break;
			if (Host.CanMutateContent && !Host.CanMutateContent())
			{
				Report(ELogLevel::Error, "Save stopped because mutation admission was lost.");
				break;
			}
			std::string Error;
			if (!CanSaveAsset(Item, Flags, Host, &Error))
			{
				// Policy callbacks may withdraw admission while capabilities are queried.
				Stopped = Host.CanMutateContent && !Host.CanMutateContent();
				Report(ELogLevel::Error, Item.PackagePath.ToString() + ": " + Error);
				continue;
			}
			auto* Package = FindResidentPackage(Item.PackagePath);
			std::optional<UnifiedError::FError> LoadError;
			if (!Package && Flags == EContentBrowserItemSaveFlags::None) Package = LoadPackage(Item.PackagePath, &LoadError);
			if (!Package)
			{
				Feedback.Error(LoadError ? LoadError->ToString() : "Package unavailable: " + Item.PackagePath.ToString());
				continue;
			}
			Owners.emplace_back(Package);
			for (auto* Asset : Package->GetTopLevelAssets()) Owners.emplace_back(Asset);
			if (Host.CanMutateContent && !Host.CanMutateContent()) { Report(ELogLevel::Error, "Save admission was withdrawn during loading."); break; }
			if (Package->GetPackagePathIdentity() != Item.PackagePath) continue;
			if (EnumHasAnyFlags(Flags, EContentBrowserItemSaveFlags::SaveOnlyIfDirty) && !Package->IsDirty()) continue;
			Selected.push_back(Package);
		}
		const auto Batch = DEditorLoadingAndSavingUtils::SavePackagesDetailed(Selected, Host.CanMutateContent);
		for (size_t Index = 0; Index < Batch.Outcomes.size(); ++Index)
		{
			const auto& [Identity, Written] = Batch.Outcomes[Index];
			auto* Package = Selected[Index];
			if (IsPackageSaveCommitted(Written))
			{
				Success = true;
				const auto Path = Identity.ToString();
				const auto Physical = PackageFiles::Destination(ContentStorage::FContentMountPaths::VirtualToPhysical(Path), Package->GetPreferredExtension()).generic_string();
				Changes.Changes.push_back({EContentChangeKind::Modified, Physical, Physical, Path, Path});
			}
			if (!Written)
			{
				Feedback.Error(Identity.ToString() + ": " + Written.Error->ToString());
				Changes.bFullRefresh = true;
			}
		}
		if (Changes.bFullRefresh || !Changes.Changes.empty())
		{
			if (Host.NotifyContentMutation) Host.NotifyContentMutation(std::move(Changes));
		}
		return Success;
	}

}
