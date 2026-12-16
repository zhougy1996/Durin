#include "Asset/PackageSerialization.h"
#include "CookOutputInternal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Asset/RegistryOperations.h"
#include "DObject/PackageLinker.h"
#include "AssetPackageTaggedCodec.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"

namespace Durin
{
	namespace
	{
		auto Error(Durin::UnifiedError::FErrorId Id, std::string Message) -> std::expected<void, Durin::UnifiedError::FError> { return std::unexpected(Durin::UnifiedError::FError{Id, std::move(Message)}); }
		auto AssetPathResolutionError(
			const FPackagePathResolveResult& Resolution) -> std::expected<void, Durin::UnifiedError::FError>
		{
			switch (Resolution.State)
			{
			case EAssetPathResolveState::Resolved:
				return {};
			case EAssetPathResolveState::ProjectionPending:
				return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::ProjectionPending, std::format("Registry projection for package {} is pending synchronization.",
						Resolution.FinalPath.ToString())});
			case EAssetPathResolveState::NotFound:
				return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::NotFound, std::format(
					"Asset {} is not present in the registry.",
					Resolution.RequestedPath.ToString())});
			case EAssetPathResolveState::MissingRedirectTarget:
				return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::NotFound, std::format(
					"Asset redirect {} has a missing target {}.",
					Resolution.RequestedPath.ToString(), Resolution.FinalPath.ToString())});
			case EAssetPathResolveState::RedirectCycle:
				return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::CircularDependency, std::format(
					"Asset redirect {} contains a cycle at {}.",
					Resolution.RequestedPath.ToString(), Resolution.FinalPath.ToString())});
			case EAssetPathResolveState::RedirectDepthExceeded:
				return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::CircularDependency, std::format(
					"Asset redirect {} exceeds the maximum redirect depth at {}.",
					Resolution.RequestedPath.ToString(), Resolution.FinalPath.ToString())});
			case EAssetPathResolveState::UnknownTargetClass:
				return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::UnknownClass, std::format(
					"Asset {} resolves to a target with an unavailable reflected class.",
					Resolution.RequestedPath.ToString())});
			case EAssetPathResolveState::RedirectTypeMismatch:
				return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::TypeMismatch, std::format(
					"Asset {} resolves to a target with an incompatible class.",
					Resolution.RequestedPath.ToString())});
			case EAssetPathResolveState::CorruptRedirector:
				return std::unexpected(Durin::UnifiedError::FError{Durin::PackageReadErrors::CorruptFile, std::format(
					"CorruptRedirector: asset {} traverses invalid redirect metadata at {}.",
					Resolution.RequestedPath.ToString(), Resolution.FinalPath.ToString())});
			}
			return std::unexpected(Durin::UnifiedError::FError{Durin::PackageReadErrors::CorruptFile, "Asset resolution returned an unknown state."});
		}
	}

	auto CanonicalizeAssetPackageForCook(
		FByteView Bytes,
		FByteView BulkBytes,
		const FPackagePath& PackagePath,
		FByteBuffer& OutBytes,
		FByteBuffer& OutBulkBytes) -> std::expected<void, UnifiedError::FError>
	{
		return CanonicalizeAssetPackageForCook(
			Bytes, BulkBytes, PackagePath, PackagePath, OutBytes, OutBulkBytes);
	}

	auto CanonicalizeAssetPackageForCook(
		FByteView Bytes,
		FByteView BulkBytes,
		const FPackagePath& SourcePackagePath,
		const FPackagePath& OutputPackagePath,
		FByteBuffer& OutBytes,
		FByteBuffer& OutBulkBytes) -> std::expected<void, UnifiedError::FError>
	{
		return AssetPrivate::CanonicalizeCookOutput(Bytes, BulkBytes, SourcePackagePath, OutputPackagePath, OutBytes, OutBulkBytes, {});
	}

	auto AssetPrivate::CanonicalizeCookOutput(FByteView Bytes, FByteView BulkBytes, const FPackagePath& SourcePackagePath,
		const FPackagePath& OutputPackagePath, FByteBuffer& OutBytes, FByteBuffer& OutBulkBytes,
		const std::map<FPackagePath, std::pair<FSoftObjectPath, const DClass*>>& GeneratedExports)
		-> std::expected<void, UnifiedError::FError>
	{
		OutBytes.clear();
		OutBulkBytes.clear();
		ObjectPackage::FLinkerTables Linker;
		if (auto Read = TaggedPackage::ReadLinker({Bytes, BulkBytes, SourcePackagePath}, Linker); !Read)
			return Read;
		const bool bRelocate = SourcePackagePath != OutputPackagePath;
		auto& Assets = Linker.Metadata.TopLevelAssets;
		const bool bHasTags = std::ranges::any_of(Assets, [](const auto& Asset) {
			return !Asset.TagsAndValues.empty();
		});
		auto IsRedirector = [](const auto& Asset) { return Asset.RedirectDestination.IsValid(); };
		if (!Assets.empty() && std::ranges::all_of(Assets, IsRedirector))
			return Error(PackageReadErrors::CorruptFile,
				"CookCanonicalizationRedirectorPackage: redirector packages are uncooked-only.");
		if (bRelocate)
		{
			if (Assets.empty() || std::ranges::any_of(Assets, IsRedirector))
				return Error(AssetLoadErrors::InvalidPackageType, "Only a real DAST asset package can be relocated.");
			Linker.Metadata.PackagePath = OutputPackagePath;
			for (auto& Asset : Assets)
			{
				FTopLevelAssetPath Relocated;
				if (!FTopLevelAssetPath::TryCreate(OutputPackagePath, Asset.AssetPath.GetAssetName(), Relocated))
					return Error(AssetLoadErrors::InvalidPath, "Relocated top-level asset identity is invalid.");
				Asset.AssetPath = std::move(Relocated);
			}
		}

		std::vector<FAssetPackageReferenceMapping> Mappings;
		auto ResolveReference = [&](const FPackagePath& Path,
			std::string_view ExpectedClassName, std::string_view Route, const FSoftObjectPath* ObjectPath = nullptr) -> std::expected<void, Durin::UnifiedError::FError> {
			DClass* ExpectedClass = nullptr;
			if (!ExpectedClassName.empty())
			{
				ExpectedClass = FindClassByQualifiedName(FName(ExpectedClassName));
				if (!ExpectedClass)
					return Error(Durin::AssetLoadErrors::UnknownClass, std::format(
						"CookCanonicalizationUnknownExpectedClass: {} expects unavailable class {}.",
						Route, ExpectedClassName));
			}
			if (const auto Export = GeneratedExports.find(Path); Export != GeneratedExports.end())
			{
				const auto& [Target, Class] = Export->second;
				if ((ObjectPath && *ObjectPath != Target) || (ExpectedClass && !Class->IsChildOf(ExpectedClass)))
					return Error(AssetLoadErrors::TypeMismatch, "Invalid generated export at " + std::string(Route));
				return {};
			}
			const FPackagePathResolveResult Resolution = Durin::ResolvePackagePathForOperation(
				Path, {.ExpectedClass = ExpectedClass});
			if (!Resolution)
			{
				auto ResolutionError = AssetPathResolutionError(Resolution);
				ResolutionError.error().PushContext("operation", std::format("CookCanonicalizationUnresolvedReference: {} at {}", Path.ToString(), Route));
				return ResolutionError;
			}
			if (!Resolution.FinalPackageData
				|| (!Resolution.FinalPackageData->TopLevelAssets.empty() && std::ranges::all_of(Resolution.FinalPackageData->TopLevelAssets, &FAssetData::IsRedirector)))
				return Error(Durin::AssetLoadErrors::InvalidPackageType, "Cook canonicalization resolved a reference to a non-asset package.");
			if (Resolution.FinalPath == Path) return {};
			const auto Existing = std::ranges::find(
				Mappings, Path, &FAssetPackageReferenceMapping::SourcePath);
			if (Existing == Mappings.end())
				Mappings.push_back({.SourcePath = Path, .DestinationPath = Resolution.FinalPath});
			else if (Existing->DestinationPath != Resolution.FinalPath)
				return Error(Durin::AssetLoadErrors::StaleData, "Cook canonicalization observed inconsistent redirect resolution.");
			return {};
		};
		for (const FPackagePath& Dependency : Linker.Metadata.HardPackageDependencies)
			if (auto Result = ResolveReference(Dependency, {}, "package dependency table"); !Result) return Result;

		// Cook needs the target and expected class, not an index of reference occurrences.
		auto ResolveValue = [&](auto&& Self, ObjectPackage::FPropertyTypeName Type,
			const ObjectPackage::FSerializedValue& Value, const std::string& Route)
			-> std::expected<void, UnifiedError::FError>
		{
			using K = ObjectPackage::EValueKind;
			if (Type.GetKind() == K::HardReference && Value.Reference.IsImport())
			{
				const auto& Target = Linker.Imports[Value.Reference.GetTableIndex()].ObjectPath;
				return ResolveReference(Target.GetPackagePath(), Type.GetQualifiedName(), Route, &Target);
			}
			if (Type.GetKind() == K::SoftReference && !Value.Text.empty())
			{
				FSoftObjectPath Target;
				if (!FSoftObjectPath::TryCreate(Value.Text, Target))
					return Error(PackageReadErrors::CorruptFile, "Invalid soft reference at " + Route);
				return ResolveReference(Target.GetPackagePath(), Type.GetQualifiedName(), Route, &Target);
			}
			for (const auto& Field : Value.Properties)
				if (auto Result = Self(Self, Field.Type, Field.Value, Route + "." + Field.FieldName); !Result)
					return Result;
			const bool bMap = Type.GetKind() == K::Map;
			for (size_t Index = bMap ? 1 : 0; Index < Value.Elements.size(); Index += bMap ? 2 : 1)
				if (auto Result = Self(Self, Type.GetParameter(bMap ? 1 : 0), Value.Elements[Index],
					bMap ? Route + "{value}" : std::format("{}[{}]", Route, Index)); !Result)
					return Result;
			return {};
		};
		for (const auto& Export : Linker.Exports)
			for (const auto& Tag : Export.Properties)
				if (auto Result = ResolveValue(ResolveValue, Tag.Type, Tag.Value,
					Tag.DeclaringType + "::" + Tag.FieldName); !Result) return Result;

		if (!bRelocate && Mappings.empty() && !bHasTags)
		{
			OutBytes.assign(Bytes.begin(), Bytes.end());
			OutBulkBytes.assign(BulkBytes.begin(), BulkBytes.end());
			return {};
		}
		if (!Mappings.empty())
		{
			if (auto Result = TaggedPackage::RewriteReferences(Linker, Mappings,
				std::numeric_limits<uint64>::max()); !Result) return Result;
		}
		for (auto& Asset : Assets) Asset.TagsAndValues.clear();
		if (auto Result = ObjectPackage::WritePackage(Linker, OutBytes, OutBulkBytes); !Result)
			return std::unexpected(ObjectPackage::ToError(Result));
		if (!Mappings.empty() && !std::ranges::equal(OutBulkBytes, BulkBytes))
			return Error(PackageReadErrors::CorruptFile, "Reference rewrite unexpectedly changed the package bulk closure.");
		return {};
	}
}
