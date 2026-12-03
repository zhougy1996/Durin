#pragma once

#include "Asset/Asset.h"
#include "Asset/Load.h"
#include "Misc/UnifiedError.h"
#include "Asset/AssetWriteErrors.h"
#include "Asset/PackageRemoval.h"
#include "Asset/PackageInspection.h"
#include "Asset/EditorBulkDataStorage.h"
#include "NativeTestSupport.h"
#include "Asset/Redirector.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"

namespace Durin::Testing
{
	// Runtime fixture cleanup exercises package primitives without editor deletion policy.
	// Every physical participant must belong to this process's test sandbox.
	inline auto RemoveAssetPackagesForTests(std::span<const FPackagePath> Paths) -> std::expected<void, UnifiedError::FError>
	{
		const uint64 Revision = GetAssetCatalogRevision();
		std::vector<FPackageData> Packages;
		std::vector<std::filesystem::path> Files;
		for (const FPackagePath& Path : Paths)
		{
			const FPackageCatalogEntry Data = FindPackageExact(Path);
			if (!Data) return std::unexpected(Durin::UnifiedError::FError{AssetWriteErrors::NotFound, "The fixture package is not registered."});
			FAssetPackageInspection Inspection;
			const auto Inspected = InspectAssetPackage(Data->PhysicalPath, Path, Inspection);
			if (!Inspected) return std::unexpected(Inspected.error());
			std::vector<std::filesystem::path> Companions;
			if (auto Storage = InspectEditorBulkDataCompanionPaths(Data->PhysicalPath, Inspection); !Storage)
				return std::unexpected(Durin::UnifiedError::FError{AssetWriteErrors::InvalidData, FormatEditorBulkDataStorageError(Storage.error())});
			else { Companions = std::move(*Storage); }
			Packages.push_back(*Data);
			Files.push_back(Data->PhysicalPath);
			Files.insert(Files.end(), Companions.begin(), Companions.end());
		}
		for (const auto& File : Files)
		{
			const auto Relative = std::filesystem::absolute(File).lexically_normal()
				.lexically_relative(GetTestWorkDirectory());
			if (Relative.empty() || Relative == "." || *Relative.begin() == "..")
				return std::unexpected(Durin::UnifiedError::FError{AssetWriteErrors::InvalidPath, "Fixture cleanup escaped the test sandbox."});
		}
		const auto Released = ReleasePackagesForRemoval(Packages, Revision);
		if (!Released) return std::unexpected(Released.error());
		for (const auto& File : Files)
		{
			std::error_code Ec;
			std::filesystem::remove(File, Ec);
			if (Ec) return std::unexpected(Durin::UnifiedError::FError{AssetWriteErrors::IoError, Ec.message()});
		}
		if (auto Published = PublishPackageRemoval(Packages, Revision); !Published) return std::unexpected(Published.error());
		return {};
	}

	inline auto RemoveAssetPackageForTests(const FPackagePath& Path) -> std::expected<void, UnifiedError::FError>
	{
		return RemoveAssetPackagesForTests(std::span{&Path, 1});
	}

	inline auto CreateAssetRedirectorForTests(
		const FPackagePath& RedirectorPath,
		const FPackagePath& DestinationPath,
		DAssetRedirector*& OutRedirector) -> std::expected<void, UnifiedError::FError>
	{
		std::optional<Durin::UnifiedError::FError> ResultError;
		OutRedirector = nullptr;
		if (!RedirectorPath.IsValid() || !DestinationPath.IsValid()
			|| RedirectorPath == DestinationPath)
			return std::unexpected(Durin::UnifiedError::FError{AssetWriteErrors::InvalidPath, "Redirector source and destination paths must be valid and distinct."});

		const FPackagePathResolveResult Resolution = ResolvePackagePath(DestinationPath);
		if (!Resolution)
		{
			switch (Resolution.State)
			{
			case EAssetPathResolveState::ProjectionPending:
				return std::unexpected(Durin::UnifiedError::FError{AssetLoadErrors::ProjectionPending, "Registry projection for the redirector destination is pending synchronization."});
			case EAssetPathResolveState::NotFound:
			case EAssetPathResolveState::MissingRedirectTarget:
				return std::unexpected(Durin::UnifiedError::FError{AssetWriteErrors::NotFound, "Redirector destination does not resolve to a registered asset."});
			case EAssetPathResolveState::RedirectCycle:
			case EAssetPathResolveState::RedirectDepthExceeded:
				return std::unexpected(Durin::UnifiedError::FError{AssetWriteErrors::InvalidData, "Redirector destination does not have a finite canonical target."});
			case EAssetPathResolveState::UnknownTargetClass:
				return std::unexpected(Durin::UnifiedError::FError{AssetWriteErrors::InvalidData, "Redirector destination has an unavailable reflected class."});
			case EAssetPathResolveState::RedirectTypeMismatch:
				return std::unexpected(Durin::UnifiedError::FError{AssetWriteErrors::InvalidData, "Redirector destination has an incompatible asset class."});
			case EAssetPathResolveState::CorruptRedirector:
				return std::unexpected(Durin::UnifiedError::FError{AssetWriteErrors::InvalidData, "Redirector destination traverses corrupt redirect metadata."});
			case EAssetPathResolveState::Resolved:
				break;
			}
		}
		if (!Resolution.FinalPackageData)
			return std::unexpected(Durin::UnifiedError::FError{AssetWriteErrors::InvalidData, "The redirect destination has no final asset data."});
		const FPackageData& DestinationData = *Resolution.FinalPackageData;
		if (DestinationData.TopLevelAssets.size() != 1)
			return std::unexpected(Durin::UnifiedError::FError{AssetWriteErrors::InvalidData, "The redirect destination has no exact top-level asset."});

		FSoftObjectPath DestinationObjectPath;
		if (!FSoftObjectPath::TryCreate(
			DestinationData.TopLevelAssets.front().AssetPath, std::span<const std::string>{},
			DestinationObjectPath))
			return std::unexpected(Durin::UnifiedError::FError{AssetWriteErrors::InvalidPath, "The redirect destination object path is invalid."});
		DObject* DestinationObject = nullptr;
		auto Result = LoadObject(DestinationObjectPath, nullptr, nullptr, &ResultError);
		DestinationObject = Result;
		if (!Result) return std::unexpected(*ResultError);

		// Build serialization fixtures through reflection without adding a runtime test API.
		FProperty* DestinationProperty =
			DAssetRedirector::StaticClass()->FindPropertyByName("DestinationObject");
		if (!DestinationProperty
			|| DestinationProperty->GetKind() != DurinCodeGen::EPropertyGenFlags::Object)
			return std::unexpected(Durin::UnifiedError::FError{AssetWriteErrors::InvalidData, "The redirector fixture requires a reflected destination object property."});

		DPackage* Package = FindPackage(RedirectorPath.GetView()) ? nullptr : CreatePackage(RedirectorPath);
		if (!Package)
			return std::unexpected(Durin::UnifiedError::FError{AssetWriteErrors::AlreadyExists, "The redirector fixture package could not be created."});
		FStaticConstructObjectParameters Parameters{
			DAssetRedirector::StaticClass(), Package,
			FName(RedirectorPath.GetPackageName()), sizeof(DAssetRedirector),
			EObjectFlags::Public};
		DObject* Object = StaticConstructObject(Parameters);
		DObjectForceRegistration(Object);
		OutRedirector = Cast<DAssetRedirector>(Object);
		if (!OutRedirector
			|| Package->FindTopLevelAsset(OutRedirector->GetFName()) != OutRedirector)
		{
			MarkObjectHierarchyAsGarbage(Package);
			CollectGarbage(Durin::EObjectFlags::Standalone);
			OutRedirector = nullptr;
			return std::unexpected(Durin::UnifiedError::FError{AssetWriteErrors::InvalidData, "The redirector fixture could not be registered as a top-level asset."});
		}
		static_cast<FObjectProperty*>(DestinationProperty)->SetObjectPropertyValue(
			OutRedirector, DestinationObject);
		Package->MarkDirty();
		Package->MarkAsNewlyCreated();
		return {};
	}
}
