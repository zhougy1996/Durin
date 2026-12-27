#include "AssetPackageLinkerSchema.h"
#include "Misc/PackageFilePath.h"
#include "AssetPackageTaggedCodec.h"
#include "Asset/Cook.h"
#include "Asset/References.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Asset/Load.h"
#include "AssetObjectLoadTiming.h"
#include "AssetPackageByteSource.h"
#include "AssetPackageLinker.h"
#include "CookedArchiveTarget.h"

#include "AssetRegistry/Catalog.h"
#include "DObject/PackageFormat.h"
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
	}

	auto ReadCookSource(const FAssetPackageReadContext& Context, FCookSource& Out)
		-> std::expected<void, UnifiedError::FError>
	{
		ObjectPackage::FLinkerTables Linker;
		if (auto Result = ReadLinker(Context, Linker); !Result) return Result;
		const auto& Summary = Linker.Metadata.Summary;
		const FAssetPackageFingerprint Fingerprint{.FileSize = Summary.FileSize,
			.ContentHash = Summary.SavedHash, .ReaderVersion = ObjectPackage::DastFormatVersion};
		std::unordered_set<FPackagePath> RemovedImports;
		std::vector<FAssetReferenceEdge> Edges;
		if (auto Result = ExtractReferences(Linker, Fingerprint, Edges, true, &RemovedImports); !Result) return Result;
		FCookSource Source;
		Source.HardPackages = std::move(Linker.Metadata.HardPackageDependencies);
		Source.BuildPackages = std::move(Linker.Metadata.BuildPackageDependencies);
		Source.References.reserve(Edges.size());
		for (auto& Edge : Edges)
		{
			if (Edge.Kind != EAssetReferenceKind::SoftObject) RemovedImports.erase(Edge.TargetPath.GetPackagePath());
			Source.References.push_back({static_cast<uint32>(Edge.SourceObjectId), Edge.Kind, std::move(Edge.TargetPath),
				std::move(Edge.ExpectedClass), std::move(Edge.FieldName), std::move(Edge.DisplayRoute), Edge.bEditorOnly});
		}
		std::erase_if(Source.HardPackages, [&](const auto& Target) { return RemovedImports.contains(Target); });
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

	auto ReadLinker(const FAssetPackageReadContext& Context,
		ObjectPackage::FLinkerTables& Out, ObjectPackage::EExternalBulkPolicy Policy)
		-> std::expected<void, Durin::UnifiedError::FError>
	{
		if (!Context.PackagePath.IsValid())
			return Error(Durin::AssetLoadErrors::InvalidPath, "DAST requires the mounted package identity.");
		if (auto Read = DecodeLinker(Context, Out, Policy); !Read) return Read;
		if (!ValidateMapExports(Out.Metadata.Summary.PackageFlags, Out.Metadata.TopLevelAssets).value_or(true))
			return Error(PackageReadErrors::CorruptFile, "Invalid map exports.");
		return {};
	}

	auto DecodeLinker(const FAssetPackageReadContext& Context, ObjectPackage::FLinkerTables& Out,
		ObjectPackage::EExternalBulkPolicy Policy) -> std::expected<void, UnifiedError::FError>
	{
		const auto Diagnostic = Context.bResourceBackedBulk
			? ObjectPackage::ReadPackageMetadata(Context.PackageBytes,
				Context.PhysicalBulkBytes, Context.PackagePath, Out)
			: ObjectPackage::ReadPackage(Context.PackageBytes, Context.BulkBytes,
				Context.PackagePath, Out, Policy);
		if (!Diagnostic)
			return ReaderError(Diagnostic);
		if (!Context.PhysicalPath.empty() && ((!Context.bCooked && PackageFiles::CheckAlternate(Context.PhysicalPath))
			|| !MatchesPackageExtension(Context.PhysicalPath, Out.Metadata.Summary.PackageFlags)))
			return Error(PackageReadErrors::CorruptFile, "Conflicting package filename or package flags.");
		if (!ArePackageAssetsValid(Out.Metadata.TopLevelAssets, Context.PackagePath,
			Out.Exports.size(), Out.Metadata.HardPackageDependencies))
			return Error(PackageReadErrors::CorruptFile, "Invalid top-level package assets.");
		return {};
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
					const auto* Alias = Catalog.FindSerializedPropertyAlias(Tag.DeclaringType, Tag.FieldName);
					if (Alias)
						Record.CanonicalizationEvidence.push_back({Path, Tag.FieldName, Alias->CurrentName,
							EAssetReflectedIdentityKind::Property, EAssetSerializedIdentityLocation::Schema, FieldPath});
					const auto Type = CanonicalizeInspectionType(Tag.Type, Catalog, Path, FieldPath, Record.CanonicalizationEvidence);
					const auto& Name = Alias ? Alias->CurrentName : Tag.FieldName;
					if (const auto* Route = Catalog.FindDeprecatedPropertyRoute(Tag.DeclaringType, Name, TypeKind(Type), TypeSignature(Type)))
						Record.DeprecatedRouteEvidence.push_back({Path, ObjectPath, Tag.DeclaringType,
							Tag.FieldName, Route->DeprecatedPropertyName});
					Self(Self, Tag.Value, FieldPath);
				}
				for (size_t I = 0; I < Value.Elements.size(); ++I)
					Self(Self, Value.Elements[I], std::format("{}[{}]", Prefix, I));
			};
			for (const auto& Property : Export.Properties)
			{
				const auto Kind = TypeKind(Property.Type);
				const std::string Signature = TypeSignature(Property.Type);
				const auto CanonicalType = CanonicalizeInspectionType(Property.Type, Catalog, Path,
					std::format("{}.{}", ObjectPath, Property.FieldName),
					Record.CanonicalizationEvidence);
				if (CanonicalType.IsEmpty())
					return Error(Durin::PackageReadErrors::CorruptFile, "Cannot resolve stored type.");
				const std::string CanonicalSignature = TypeSignature(CanonicalType);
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
					if (const auto* Route = Catalog.FindDeprecatedPropertyRoute(Property.DeclaringType, FieldName, Kind, CanonicalSignature))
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
				if (!Expected || Expected->Kind != Kind
					|| Expected->TypeSignature != CanonicalSignature)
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
						.StoredKind = Kind,
						.StoredTypeSignature = Signature,
						.ExpectedKind = Expected ? Expected->Kind
							: DurinCodeGen::EPropertyGenFlags::None,
						.ExpectedTypeSignature = Expected ? Expected->TypeSignature : std::string{},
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

	namespace
	{
		auto CollectLoadBulkEntries(const ObjectPackage::FSerializedValue& Value,
			std::vector<FPackageBulkDataEntry>& Entries) -> void
		{
			if (Value.BulkStorage != ObjectPackage::EBulkStorageKind::Unset)
			{
				const uint64 Size = Value.bBulkPayloadAvailable ? Value.Bytes.size() : Value.BulkStoredSize;
				Entries.push_back({
					.FieldIndex = Entries.size() + 1,
					.Placement = Value.BulkStorage == ObjectPackage::EBulkStorageKind::External
						? EPackageBulkDataPlacement::External : EPackageBulkDataPlacement::Inline,
					.LogicalSize = Size,
					.StoredSize = Size,
					.SegmentOffset = Value.BulkStorage == ObjectPackage::EBulkStorageKind::External
						? Value.BulkOffset : 0,
					.Alignment = Value.BulkAlignment,
					.ContentId = Value.BulkContentHash});
			}
			for (const auto& Tag : Value.Properties) CollectLoadBulkEntries(Tag.Value, Entries);
			for (const auto& Element : Value.Elements) CollectLoadBulkEntries(Element, Entries);
		}
	}

	auto BulkPayloadId(FXxHash128 Hash) -> FGuid
	{
		FGuid Id{static_cast<uint32>(Hash.HashLow), static_cast<uint32>(Hash.HashLow >> 32),
			static_cast<uint32>(Hash.HashHigh), static_cast<uint32>(Hash.HashHigh >> 32)};
		if (!Id.IsValid()) Id.A = 1;
		return Id;
	}

	auto CollectBulkEntries(const ObjectPackage::FLinkerTables& Linker) -> std::vector<FPackageBulkDataEntry>
	{
		std::vector<FPackageBulkDataEntry> Entries;
		for (const auto& Export : Linker.Exports)
			for (const auto& Property : Export.Properties)
				CollectLoadBulkEntries(Property.Value, Entries);
		return Entries;
	}

	auto Load(const FAssetPackageReadContext& Context, DPackage*& OutPackage,
		const std::function<std::expected<void, Durin::UnifiedError::FError>(DPackage*)>& OnSkeletonReady,
		const std::function<void(DPackage*)>& OnSkeletonRollback) -> std::expected<void, Durin::UnifiedError::FError>
	{
		ObjectPackage::FLinkerTables Linker;
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Asset.DecodePackage");
			FScopedObjectLoadPhase Phase(Context.PackagePath, EObjectLoadPhase::DecodePackage);
			if (auto Result = ReadLinker(Context, Linker); !Result)
			{
				if (Context.ExistingPackage)
					return Error(AssetLoadErrors::StaleData, "Package closure changed. Reload the full package.");
				return Result;
			}
		}
		DURIN_PROFILE_CPU_ZONE_NAMED("Asset.ApplyPackage");
		FScopedObjectLoadPhase Phase(Context.PackagePath, EObjectLoadPhase::LinkerLoad);
		return ApplyLivePackageLinker(std::move(Linker), Context.PackagePath, OutPackage,
			{.OnSkeletonReady = OnSkeletonReady,
				.OnSkeletonRollback = OnSkeletonRollback,
				.MainDigest = Context.GetMainDigest(),
				.SourceFormatVersion = ObjectPackage::DastFormatVersion,
				.bCooked = Context.bCooked,
				.Target = Context.bCooked
					? CookedArchiveTarget(GetAssetRuntimeConfiguration())
					: FArchiveTarget{},
				.BulkResource = Context.BulkResource,
				.LooseBulkPath = Context.bResourceBackedBulk && Context.PhysicalBulkBytes && !Context.BulkResource
					&& !Context.bPrivateGraph ? Context.PhysicalPath : std::string_view{},
				.DependencyLoadPolicy = Context.DependencyLoadPolicy,
				.bPrivateGraph = Context.bPrivateGraph,
				.ExistingPackage = Context.ExistingPackage,
				.ExistingObjects = Context.ExistingObjects});
	}

	auto EncodeLinker(const ObjectPackage::FLinkerTables& Linker,
		FAssetPackageEncodedClosure& OutClosure) -> ObjectPackage::FPackageWriterResult
	{
		FAssetPackageEncodedClosure Closure;
		ObjectPackage::FPackageWriterResult Diagnostic;
		if (!(Diagnostic = ObjectPackage::WritePackage(Linker, Closure.PackageBytes,
			Closure.BulkBytes)))
			return Diagnostic;
		OutClosure = std::move(Closure);
		return {};
	}
}
