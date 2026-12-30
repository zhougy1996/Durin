#include "AssetPackageLinkerSchema.h"
#include "Misc/PackageFilePath.h"
#include "AssetPackageTaggedCodec.h"
#include "Asset/Cook.h"
#include "Asset/References.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Asset/Load.h"
#include "AssetPackageByteSource.h"

#include "AssetRegistry/Catalog.h"
#include "DObject/PackageLoadImage.h"
#include "Hash/XxHash.h"
#include "Misc/FileHelper.h"
#include "Misc/MountPaths.h"

namespace Durin::AssetPrivate::TaggedPackage
{
	namespace
	{
		auto Error(Durin::UnifiedError::FErrorId Id, std::string Message) -> std::expected<void, Durin::UnifiedError::FError>
		{
			return std::unexpected(Durin::UnifiedError::FError{Id, std::move(Message)});
		}

		auto ReaderError(const ObjectPackage::FPackageReaderResult& Diagnostic)
			-> std::expected<void, Durin::UnifiedError::FError>
		{
			return Error(Diagnostic.Reason == ObjectPackage::EPackageReaderReason::UnsupportedVersion
				? PackageReadErrors::UnsupportedVersion : PackageReadErrors::CorruptFile,
				std::format("DAST package validation failed: {}", ObjectPackage::FormatPackageError(Diagnostic)));
		}

		auto CheckAssets(const FAssetPackageReadContext& Context, const ObjectPackage::FPackageMetadata& Metadata)
			-> std::expected<void, UnifiedError::FError>
		{
			if (!Context.PhysicalPath.empty() && ((!Metadata.Summary.bCooked && PackageFiles::CheckAlternate(Context.PhysicalPath))
				|| !MatchesPackageExtension(Context.PhysicalPath, Metadata.Summary.PackageFlags)))
				return Error(PackageReadErrors::CorruptFile, "Conflicting package filename or package flags.");
			if (!ArePackageAssetsValid(Metadata.TopLevelAssets, Context.PackagePath,
				Metadata.Summary.ExportCount, Metadata.HardPackageDependencies))
				return Error(PackageReadErrors::CorruptFile, "Invalid top-level package assets.");
			return {};
		}

		auto CheckMapExports(const ObjectPackage::FPackageMetadata& Metadata) -> std::expected<void, UnifiedError::FError>
		{
			if (!ValidateMapExports(Metadata.Summary.PackageFlags, Metadata.TopLevelAssets).value_or(true))
				return Error(PackageReadErrors::CorruptFile, "Invalid map exports.");
			return {};
		}
	}

	auto ReadCookSource(const FAssetPackageReadContext& Context, FCookSource& Out)
		-> std::expected<void, UnifiedError::FError>
	{
		ObjectPackage::FLinkerTables Linker;
		if (auto Result = ReadLinker(Context, Linker); !Result) return Result;
		const auto& Summary = Linker.Metadata.Summary;
		const FAssetPackageFingerprint Fingerprint{.FileSize = Summary.FileSize,
			.ContentHash = Summary.SavedHash, .ReaderVersion = ObjectPackage::DastFormatVersion};
		std::vector<FAssetReferenceEdge> Edges;
		if (auto Result = ExtractReferences(Linker, Fingerprint, Edges, true); !Result) return Result;
		FCookSource Source;
		Source.BuildPackages = std::move(Linker.Metadata.BuildPackageDependencies);
		Source.References.reserve(Edges.size());
		for (auto& Edge : Edges)
		{
			Source.References.push_back({static_cast<uint32>(Edge.SourceObjectId), Edge.Kind, std::move(Edge.TargetPath),
				std::move(Edge.ExpectedClass), std::move(Edge.FieldName), std::move(Edge.DisplayRoute), Edge.bEditorOnly});
		}
		Source.Exports.reserve(Linker.Exports.size());
		for (size_t Index = 0; Index < Linker.Exports.size(); ++Index)
		{
			ObjectPackage::FPackageIndex Export;
			if (!ObjectPackage::FPackageIndex::TryExport(Index, Export)
				|| !Linker.TryResolvePath(Export, Source.Exports.emplace_back().Path))
				return Error(PackageReadErrors::CorruptFile, std::format("Invalid export path at index {}.", Index));
			Source.Exports.back().bTopLevel = Linker.Exports[Index].Outer.IsNull();
		}
		Out = std::move(Source);
		return {};
	}

	auto ValidateBytes(const FAssetPackageReadContext& Context) -> std::expected<void, UnifiedError::FError>
	{
		if (!Context.PackagePath.IsValid())
			return Error(Durin::AssetLoadErrors::InvalidPath, "DAST requires the mounted package identity.");
		ObjectPackage::FPackageMetadata Metadata;
		if (auto Read = ObjectPackage::ValidatePackage(Context.PackageBytes, Context.BulkBytes, Context.PackagePath, Metadata); !Read)
			return ReaderError(Read);
		if (auto Check = CheckAssets(Context, Metadata); !Check) return Check;
		return CheckMapExports(Metadata);
	}

	auto ReadLinker(const FAssetPackageReadContext& Context,
		ObjectPackage::FLinkerTables& Out, ObjectPackage::EExternalBulkPolicy Policy)
		-> std::expected<void, Durin::UnifiedError::FError>
	{
		if (!Context.PackagePath.IsValid())
			return Error(Durin::AssetLoadErrors::InvalidPath, "DAST requires the mounted package identity.");
		const auto Diagnostic = Context.bResourceBackedBulk
			? ObjectPackage::ReadPackageMetadata(Context.PackageBytes,
				Context.PhysicalBulkBytes, Context.PackagePath, Out, Context.OutBulkEntries, Context.OutRetainedBytes)
			: ObjectPackage::ReadPackage(Context.PackageBytes, Context.BulkBytes,
				Context.PackagePath, Out, Policy, Context.OutBulkEntries);
		if (!Diagnostic)
			return ReaderError(Diagnostic);
		if (auto Check = CheckAssets(Context, Out.Metadata); !Check) return Check;
		return CheckMapExports(Out.Metadata);
	}

	auto ReadLoadImage(const FSharedByteBuffer& Bytes, const FAssetPackageReadContext& Context, ObjectPackage::FPackageLoadImage& Out)
		-> std::expected<void, UnifiedError::FError>
	{
		if (auto Read = Out.Read(Bytes, Context.PhysicalBulkBytes, Context.PackagePath,
			Context.OutBulkEntries, Context.OutRetainedBytes); !Read) return ReaderError(Read);
		return CheckAssets(Context, Out.Tables.Metadata);
	}

	namespace
	{
		using LinkerSchema::TypeKind;
		using LinkerSchema::TypeSignature;

		auto CanonicalizeInspectionType(ObjectPackage::FPropertyTypeName Type,
			const FReflectionSchemaCatalog& Catalog, const FPackagePath& Path,
			std::string_view LogicalPath, std::vector<FAssetCanonicalizationEvidence>& Evidence)
			-> ObjectPackage::FPropertyTypeName
		{
			using K = ObjectPackage::EValueKind;
			return LinkerSchema::RemapType(Type, [&](K ValueKind, std::string& Name)
			{
				EAssetReflectedIdentityKind Kind;
				if (ValueKind == K::Struct) Kind = EAssetReflectedIdentityKind::Struct;
				else if (ValueKind == K::Enum) Kind = EAssetReflectedIdentityKind::Enum;
				else if (ValueKind == K::HardReference || ValueKind == K::SoftReference)
					Kind = EAssetReflectedIdentityKind::Class;
				else return;
				if (const auto* Alias = Catalog.FindSerializedAlias(Name); Alias && Alias->Kind == Kind)
				{
					Evidence.push_back({Path, Name, Alias->CurrentIdentity, Kind,
						EAssetSerializedIdentityLocation::TypeDescriptor, std::string(LogicalPath)});
					Name = Alias->CurrentIdentity;
				}
			});
		}
	}

	auto InspectSchema(IAssetPackageByteSource& Source,
		const FPackagePath& Path, const FReflectionSchemaCatalog& Catalog,
		FPackageSchemaInspection& OutRecord, FPackageSchemaReadStats* OutStats,
		bool bIncludeNestedMigrationEvidence, const FPackageReadCancellationCheck& IsCancelled) -> std::expected<void, Durin::UnifiedError::FError>
	{
		if (IsCancelled && IsCancelled())
			return Error(Durin::AssetLoadErrors::Cancelled, "Asset schema inspection was cancelled.");
		if (Source.GetSize() > ObjectPackage::DastMaximumPackageBytes
			|| Source.GetSize() > std::numeric_limits<size_t>::max())
			return Error(Durin::PackageReadErrors::CorruptFile, "DAST package exceeds the byte bound.");
		FByteBuffer Main(static_cast<size_t>(Source.GetSize()));
		std::optional<UnifiedError::FError> ReadError;
		if (!Source.ReadAt(0, Main, &ReadError))
			return std::unexpected(std::move(*ReadError));
		if (IsCancelled && IsCancelled())
			return Error(Durin::AssetLoadErrors::Cancelled, "Asset schema inspection was cancelled.");
		FByteBuffer Bulk;
		const auto Resolved = FMountPaths::ResolveAssetPath(
			Path.GetView(), EMountPathExistence::AllowMissing);
		if (Resolved)
		{
			auto BulkPath = PackageFiles::Bulk(Resolved->PhysicalPath);
			std::error_code Ec;
			if (std::filesystem::is_regular_file(BulkPath, Ec))
			{
				auto Loaded = FFileHelper::LoadFileToArray(BulkPath);
				if (!Loaded) { if (OutStats) OutStats->bReadFailed = true; return std::unexpected(Durin::ToError(Loaded.error())); }
				Bulk = std::move(*Loaded);
			}
		}
		ObjectPackage::FLinkerTables Linker;
		if (auto Result = ReadLinker({Main, Bulk, Path}, Linker); !Result)
		{
			if (Result.error().Is(PackageReadErrors::UnsupportedVersion))
				OutRecord.Status = EPackageSchemaStatus::Unsupported;
			return Result;
		}
		FPackageSchemaInspection Record{.FormatVersion = ObjectPackage::DastFormatVersion, .PackageFlags = Linker.Metadata.Summary.PackageFlags};
		for (const auto& Asset : Linker.Metadata.TopLevelAssets)
			Record.TopLevelAssets.push_back({Asset.AssetPath, Asset.AssetClassName, Asset.RedirectDestination, Asset.PrimaryAssetId, Asset.AssetBundleData, Asset.TagsAndValues});
		Record.Dependencies.assign(Linker.Metadata.HardPackageDependencies.begin(),
			Linker.Metadata.HardPackageDependencies.end());
		for (size_t Index = 0; Index < Linker.Exports.size(); ++Index)
		{
			const auto& Export = Linker.Exports[Index];
			const auto* Class = Catalog.FindClass(Export.ClassName);
			ObjectPackage::FPackageIndex ExportIndex;
			std::string ObjectPath;
			if (!ObjectPackage::FPackageIndex::TryExport(Index, ExportIndex)
				|| !Linker.TryResolvePath(ExportIndex, ObjectPath))
				return Error(Durin::PackageReadErrors::CorruptFile, "DAST export topology cannot resolve an object path.");
			if (!Class)
			{
				Record.Status = EPackageSchemaStatus::Unsupported;
				Record.Issues.push_back({
					.Code = EPackageSchemaIssueCode::UnavailableClass,
					.ObjectPath = ObjectPath,
					.ClassIdentity = Export.ClassName,
					.Diagnostic = "Serialized class is unavailable."});
				continue;
			}
			auto InspectTags = [&](auto& Self, const auto& Value, const std::string& Prefix) -> void {
				for (const auto& Tag : Value.Properties)
				{
					const auto FieldPath = Prefix + "." + Tag.FieldName;
					if (Tag.bNative)
					{
						Self(Self, Tag.Value, FieldPath);
						continue;
					}
					const auto* Alias = Catalog.FindSerializedPropertyAlias(Tag.DeclaringType, Tag.FieldName);
					if (Alias)
						Record.CanonicalizationEvidence.push_back({Path, Tag.FieldName, Alias->CurrentName,
							EAssetReflectedIdentityKind::Property, EAssetSerializedIdentityLocation::Schema, FieldPath});
					const auto Type = CanonicalizeInspectionType(Tag.Type, Catalog, Path, FieldPath, Record.CanonicalizationEvidence);
					const auto& Name = Alias ? Alias->CurrentName : Tag.FieldName;
					if (const auto* Route = Catalog.FindDeprecatedPropertyRoute(Tag.DeclaringType, Name, Type))
						Record.DeprecatedRouteEvidence.push_back({Path, ObjectPath, Tag.DeclaringType,
							Tag.FieldName, Route->DeprecatedPropertyName});
					Self(Self, Tag.Value, FieldPath);
				}
				for (size_t I = 0; I < Value.Elements.size(); ++I)
					Self(Self, Value.Elements[I], std::format("{}[{}]", Prefix, I));
			};
			for (const auto& Property : Export.Properties)
			{
				if (Property.bNative)
				{
					if (bIncludeNestedMigrationEvidence) InspectTags(InspectTags, Property.Value, ObjectPath + "." + Property.FieldName);
					continue;
				}
				const auto CanonicalType = CanonicalizeInspectionType(Property.Type, Catalog, Path,
					std::format("{}.{}", ObjectPath, Property.FieldName),
					Record.CanonicalizationEvidence);
				if (CanonicalType.IsEmpty())
					return Error(Durin::PackageReadErrors::CorruptFile, "Cannot resolve stored type.");
				const auto* Alias = Catalog.FindSerializedPropertyAlias(Property.DeclaringType, Property.FieldName);
				const std::string& FieldName = Alias ? Alias->CurrentName : Property.FieldName;
				if (Alias)
					Record.CanonicalizationEvidence.push_back({Path, Property.FieldName, FieldName,
						EAssetReflectedIdentityKind::Property, EAssetSerializedIdentityLocation::Schema,
						ObjectPath + "." + Property.FieldName});
				if (bIncludeNestedMigrationEvidence)
					InspectTags(InspectTags, Property.Value, ObjectPath + "." + Property.FieldName);
				const auto* Expected = Catalog.FindField(
					*Class, Property.DeclaringType, FieldName);
				const bool bKnownOwner = std::ranges::binary_search(Class->Ancestry, Property.DeclaringType);
				if (bKnownOwner)
					if (const auto* Route = Catalog.FindDeprecatedPropertyRoute(Property.DeclaringType, FieldName, CanonicalType))
					{
						Record.DeprecatedRouteEvidence.push_back({Path, ObjectPath, Property.DeclaringType,
							Property.FieldName, Route->DeprecatedPropertyName});
						continue;
					}
				const bool bKnownHistoricalName = std::ranges::any_of(Catalog.GetDeprecatedPropertyRoutes(),
					[&](const auto& Route) { return Route.DeclaringType == Property.DeclaringType
						&& (Route.StoredName == FieldName || Route.DeprecatedPropertyName == FieldName); });
				const bool bRemoved = !Expected && !bKnownHistoricalName
					&& !Alias && bKnownOwner;
				if (!Expected || !LinkerSchema::MatchesType(Expected->Type, CanonicalType))
				{
					if (!bRemoved && Record.Status == EPackageSchemaStatus::Compatible)
						Record.Status = EPackageSchemaStatus::Incompatible;
					Record.Issues.push_back({
						.Code = Expected
							? EPackageSchemaIssueCode::IncompatibleFieldSignature
							: EPackageSchemaIssueCode::UnknownField,
						.ObjectPath = ObjectPath,
						.ClassIdentity = Export.ClassName,
						.DeclaringType = Property.DeclaringType,
						.FieldName = Property.FieldName,
						.StoredKind = TypeKind(Property.Type),
						.StoredTypeSignature = TypeSignature(Property.Type),
						.ExpectedKind = Expected ? TypeKind(Expected->Type)
							: DurinCodeGen::EPropertyGenFlags::None,
						.ExpectedTypeSignature = Expected ? TypeSignature(Expected->Type) : std::string{},
						.Diagnostic = Expected
							? "Serialized field signature differs from the current reflection catalog."
							: bRemoved ? "Removed authored field will be discarded on load and omitted on save."
							: "Serialized field is not present in the current reflection catalog."});
				}
			}
		}
		if (OutStats)
		{
			OutStats->MetadataBytesRead = Main.size();
			OutStats->PeakMetadataBytes = Main.size() + Bulk.size();
		}
		OutRecord = std::move(Record);
		return {};
	}

	auto BulkPayloadId(FXxHash128 Hash) -> FGuid
	{
		FGuid Id{static_cast<uint32>(Hash.HashLow), static_cast<uint32>(Hash.HashLow >> 32),
			static_cast<uint32>(Hash.HashHigh), static_cast<uint32>(Hash.HashHigh >> 32)};
		if (!Id.IsValid()) Id.A = 1;
		return Id;
	}
}
