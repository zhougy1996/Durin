#include "AssetPackageLinkerSchema.h"
#include "AssetPackageTaggedCodec.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Asset/Load.h"
#include "AssetObjectLoadTiming.h"
#include "AssetPackageByteSource.h"
#include "AssetPackageLinker.h"
#include "CookedArchiveTarget.h"

#include "Asset/PackageInspection.h"
#include "Asset/PackageEditing.h"
#include "AssetRegistry/PackageHeader.h"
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

	auto ReadLinker(const FAssetPackageReadContext& Context,
		ObjectPackage::FLinkerTables& Out)
		-> std::expected<void, Durin::UnifiedError::FError>
	{
		if (!Context.PackagePath.IsValid())
			return Error(Durin::AssetLoadErrors::InvalidPath, "DAST requires the mounted package identity.");
		const auto Diagnostic = Context.bResourceBackedBulk
			? ObjectPackage::ReadPackageMetadata(Context.PackageBytes,
				Context.PhysicalBulkBytes, Context.PackagePath, Out)
			: ObjectPackage::ReadPackage(Context.PackageBytes, Context.BulkBytes,
				Context.PackagePath, Out);
		if (!Diagnostic)
			return ReaderError(Diagnostic);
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

		template<typename T>
		auto AppendNative(FByteBuffer& Out, const T& Value) -> void
		{
			const auto Bytes = std::as_bytes(std::span(&Value, 1));
			Out.insert(Out.end(), Bytes.begin(), Bytes.end());
		}

		auto AppendString(FByteBuffer& Out, std::string_view Value) -> void
		{
			AppendNative(Out, static_cast<uint64>(Value.size()));
			const auto Bytes = std::as_bytes(std::span(Value.data(), Value.size()));
			Out.insert(Out.end(), Bytes.begin(), Bytes.end());
		}

		struct FInspectionEncodeState
		{
			uint64 BulkFieldIndex = 0;
			uint64 NextExternalOffset = 0;
		};

		auto EncodeInspectionPayload(ObjectPackage::FPropertyTypeName Type,
			const ObjectPackage::FSerializedValue& Value,
			const ObjectPackage::FLinkerTables& Linker,
			FByteBuffer& Out,
			FInspectionEncodeState& State) -> bool
		{
			using K = ObjectPackage::EValueKind;
			switch (Type.GetKind())
			{
			case K::Bool: AppendNative(Out, Value.Bool); return true;
			case K::I8: AppendNative(Out, static_cast<int8>(Value.Signed)); return true;
			case K::I16: AppendNative(Out, static_cast<int16>(Value.Signed)); return true;
			case K::I32: AppendNative(Out, static_cast<int32>(Value.Signed)); return true;
			case K::I64: AppendNative(Out, Value.Signed); return true;
			case K::U8: case K::Byte: AppendNative(Out, static_cast<uint8>(Value.Unsigned)); return true;
			case K::U16: AppendNative(Out, static_cast<uint16>(Value.Unsigned)); return true;
			case K::U32: AppendNative(Out, static_cast<uint32>(Value.Unsigned)); return true;
			case K::U64: AppendNative(Out, Value.Unsigned); return true;
			case K::F32: AppendNative(Out, static_cast<uint32>(Value.FloatingBits)); return true;
			case K::F64: AppendNative(Out, Value.FloatingBits); return true;
			case K::String: case K::Name: AppendString(Out, Value.Text); return true;
			case K::Guid: AppendNative(Out, Value.Guid); return true;
			case K::Enum:
			{
				const uint32 Bytes = static_cast<uint32>(LinkerSchema::TypeWidth(static_cast<K>(Type.GetNumericParameter())));
				const uint64 Bits = Type.GetNumericParameter() <= uint64(K::I64) ? uint64(Value.Signed) : Value.Unsigned;
				for (uint32 Index = 0; Index < Bytes; ++Index)
					Out.push_back(static_cast<std::byte>((Bits >> (Index * 8)) & 0xff));
				return Bytes != 0;
			}
			case K::HardReference:
			{
				if (Value.Reference.IsNull()) { AppendNative(Out, uint8{0}); return true; }
				if (Value.Reference.IsExport())
				{
					AppendNative(Out, uint8{1});
					AppendNative(Out, uint64(Value.Reference.GetTableIndex() + 1));
					return true;
				}
				if (Value.Reference.GetTableIndex() >= Linker.Imports.size()) return false;
				AppendNative(Out, uint8{2});
				AppendString(Out, Linker.Imports[Value.Reference.GetTableIndex()].ObjectPath.ToString());
				return true;
			}
			case K::SoftReference:
				AppendNative(Out, static_cast<uint8>(Value.Text.empty() ? 0 : 1));
				if (!Value.Text.empty()) AppendString(Out, Value.Text);
				return true;
			case K::Bytes:
				AppendNative(Out, static_cast<uint64>(Value.Bytes.size()));
				Out.insert(Out.end(), Value.Bytes.begin(), Value.Bytes.end());
				return true;
			case K::FixedArray:
			{
				for (const auto& Element : Value.Elements)
					if (!EncodeInspectionPayload(
						Type.GetParameter(0), Element, Linker, Out, State)) return false;
				return true;
			}
			case K::Array:
			{
				AppendNative(Out, static_cast<uint64>(Value.Elements.size()));
				for (const auto& Element : Value.Elements)
					if (!EncodeInspectionPayload(
						Type.GetParameter(0), Element, Linker, Out, State)) return false;
				return true;
			}
			case K::Map:
			{
				if (Value.Elements.size() % 2 != 0)
					return false;
				AppendNative(Out, static_cast<uint64>(Value.Elements.size() / 2));
				for (size_t Index = 0; Index < Value.Elements.size(); ++Index)
					if (!EncodeInspectionPayload(Type.GetParameters()[Index % 2],
						Value.Elements[Index], Linker, Out, State)) return false;
				return true;
			}
			case K::Struct:
			{
				AppendString(Out, Type.GetQualifiedName());
				AppendNative(Out, static_cast<uint64>(Value.Properties.size()));
				for (const auto& Tag : Value.Properties)
				{
					FByteBuffer Payload;
					if (!EncodeInspectionPayload(Tag.Type, Tag.Value, Linker, Payload, State)) return false;
					AppendString(Out, Tag.DeclaringType);
					AppendString(Out, Tag.FieldName);
					AppendNative(Out, static_cast<uint8>(TypeKind(Tag.Type)));
					AppendString(Out, TypeSignature(Tag.Type));
					AppendNative(Out, static_cast<uint64>(Payload.size()));
					Out.insert(Out.end(), Payload.begin(), Payload.end());
				}
				return true;
			}
			case K::BulkData:
			{
				if (Value.BulkElementSize == 0 || Value.BulkAlignment == 0
					|| Value.BulkStorage == ObjectPackage::EBulkStorageKind::Unset)
					return false;
				const bool bExternal = Value.BulkStorage
					== ObjectPackage::EBulkStorageKind::External;
				const uint64 StoredSize = Value.bBulkPayloadAvailable
					? Value.Bytes.size() : Value.BulkStoredSize;
				const uint64 Offset = bExternal
					? (State.NextExternalOffset + Value.BulkAlignment - 1)
						& ~uint64(Value.BulkAlignment - 1)
					: 0;
				if (bExternal) State.NextExternalOffset = Offset + StoredSize;
				const FXxHash128 Hash = Value.BulkContentHash;
				const auto PayloadId = BulkPayloadId(Hash);
				AppendNative(Out, uint32{1});
				AppendNative(Out, static_cast<uint8>(bExternal ? 1 : 0));
				AppendNative(Out, uint8{0});
				AppendNative(Out, static_cast<uint16>(Value.BulkAlignment));
				AppendNative(Out, Value.BulkElementSize);
				AppendNative(Out, ++State.BulkFieldIndex);
				AppendNative(Out, PayloadId);
				AppendNative(Out, Hash);
				AppendNative(Out, StoredSize);
				AppendNative(Out, StoredSize);
				AppendNative(Out, Offset);
				if (!bExternal)
					Out.insert(Out.end(), Value.Bytes.begin(), Value.Bytes.end());
				return true;
			}
			default:
				return false;
			}
		}
	}

	auto Inspect(const FAssetPackageReadContext& Context,
		FAssetPackageInspection& OutInspection) -> std::expected<void, Durin::UnifiedError::FError>
	{
		ObjectPackage::FLinkerTables Linker;
		if (auto Result = ReadLinker(Context, Linker); !Result) return Result;
		return Inspect(std::move(Linker), Context.GetMainDigest(), OutInspection);
	}

	auto Inspect(ObjectPackage::FLinkerTables Linker, const FXxHash128& Digest,
		FAssetPackageInspection& OutInspection) -> std::expected<void, UnifiedError::FError>
	{
		FAssetPackageInspection Inspection;
		Inspection.CustomVersions = std::move(Linker.CustomVersions);
		Inspection.Fingerprint = {
			.FileSize = Linker.Metadata.Summary.FileSize,
			.ContentHash = Digest,
			.ReaderVersion = ObjectPackage::DastFormatVersion};
		FInspectionEncodeState EncodeState;
		for (size_t Index = 0; Index < Linker.Exports.size(); ++Index)
		{
			const auto& Export = Linker.Exports[Index];
			ObjectPackage::FPackageIndex ExportIndex;
			std::string Path;
			if (!ObjectPackage::FPackageIndex::TryExport(Index, ExportIndex)
				|| !Linker.TryResolvePath(ExportIndex, Path))
				return Error(Durin::PackageReadErrors::CorruptFile, "DAST export topology cannot resolve an object path.");
			FAssetPackageObjectInspection Object{
				.Id = Index + 1,
				.OuterId = Export.Outer.IsExport()
					? uint64(Export.Outer.GetTableIndex() + 1) : 0,
				.ClassName = Export.ClassName,
				.ObjectName = Export.ObjectName,
				.ObjectPath = std::move(Path)};
			for (const auto& Property : Export.Properties)
			{
				FAssetPackageField Field{
					.DeclaringClass = Property.DeclaringType,
					.Name = Property.FieldName,
					.Kind = TypeKind(Property.Type),
					.TypeSignature = TypeSignature(Property.Type),
					.SourceFormatVersion = ObjectPackage::DastFormatVersion};
				if (!EncodeInspectionPayload(Property.Type, Property.Value, Linker,
					Field.Payload, EncodeState))
					return Error(Durin::PackageReadErrors::CorruptFile, std::format("DAST inspection cannot project {}::{}.",
							Property.DeclaringType, Property.FieldName));
				Object.Fields.push_back(std::move(Field));
			}
			Inspection.Objects.push_back(std::move(Object));
		}
		Inspection.Header = FAssetPackageHeader::FromMetadata(std::move(Linker.Metadata));
		OutInspection = std::move(Inspection);
		return {};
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
			std::filesystem::path BulkPath = Resolved->PhysicalPath;
			BulkPath.replace_extension(".dbulk");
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
		FPackageSchemaInspection Record{.FormatVersion = ObjectPackage::DastFormatVersion};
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
		FAssetLoadReport* OutReport,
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
		FPackageResourceHandle BulkResource = Context.BulkResource;
		if (Context.BindBulkResource)
		{
			FScopedObjectLoadPhase BulkPhase(Context.PackagePath, EObjectLoadPhase::InspectBulk);
			const auto Entries = CollectBulkEntries(Linker);
			if (auto Result = Context.BindBulkResource(
				{Linker.Metadata.Summary.BulkDataSize, Linker.Metadata.Summary.BulkDataHash}, Entries, BulkResource); !Result) return Result;
		}
		DURIN_PROFILE_CPU_ZONE_NAMED("Asset.ApplyPackage");
		FScopedObjectLoadPhase Phase(Context.PackagePath, EObjectLoadPhase::LinkerLoad);
		return ApplyLivePackageLinker(std::move(Linker), Context.PackagePath, OutPackage,
			OutReport, {.OnSkeletonReady = OnSkeletonReady,
				.OnSkeletonRollback = OnSkeletonRollback,
				.MainDigest = Context.GetMainDigest(),
				.SourceFormatVersion = ObjectPackage::DastFormatVersion,
				.bCooked = Context.bCooked,
				.Target = Context.bCooked
					? CookedArchiveTarget(GetAssetRuntimeConfiguration())
					: FArchiveTarget{},
				.BulkResource = std::move(BulkResource),
				.DependencyLoadPolicy = Context.DependencyLoadPolicy,
				.bPrivateGraph = Context.bPrivateGraph,
				.ExistingPackage = Context.ExistingPackage,
				.ExistingObjects = Context.ExistingObjects,
				.DeferCompletion = Context.DeferCompletion});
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

	auto RewriteReferences(ObjectPackage::FLinkerTables& Linker,
		std::span<const FAssetPackageReferenceMapping> Mappings,
		uint64 ExpectedCount) -> std::expected<void, UnifiedError::FError>
	{
		auto FindDestination = [&](std::string_view Source) -> const FPackagePath* {
			const auto It = std::ranges::find_if(Mappings, [&](const auto& Mapping) {
				return Mapping.SourcePath.GetView() == Source;
			});
			return It == Mappings.end() ? nullptr : &It->DestinationPath;
		};
		auto RemapObjectPath = [&](const FSoftObjectPath& Source,
			std::string_view DestinationAssetName, FSoftObjectPath& Out) -> bool {
			for (const auto& Mapping : Mappings)
				for (const auto& [Old, New] : Mapping.Objects)
					if (Source.GetAssetPath() == Old) return FSoftObjectPath::TryCreate(New, Source.GetSubobjectNames(), Out);
			const FPackagePath* Destination = FindDestination(
				Source.GetPackagePath().GetView());
			if (!Destination) return false;
			FTopLevelAssetPath AssetPath;
			if (!FTopLevelAssetPath::TryCreate(*Destination,
				DestinationAssetName, AssetPath)) return false;
			return FSoftObjectPath::TryCreate(
				AssetPath, Source.GetSubobjectNames(), Out);
		};
		uint64 RewriteCount = 0;
		std::function<bool(ObjectPackage::FPropertyTypeName,
			ObjectPackage::FSerializedValue&)> RewriteValue;
		RewriteValue = [&](ObjectPackage::FPropertyTypeName Type,
			ObjectPackage::FSerializedValue& Value) -> bool {
			using K = ObjectPackage::EValueKind;
			if (Type.GetKind() == K::HardReference && Value.Reference.IsImport())
			{
				if (Value.Reference.GetTableIndex() >= Linker.Imports.size()) return false;
				const auto& Import = Linker.Imports[Value.Reference.GetTableIndex()];
				if (FindDestination(Import.ObjectPath.GetPackagePath().GetView())) ++RewriteCount;
				return true;
			}
			if (Type.GetKind() == K::SoftReference && !Value.Text.empty())
			{
				FSoftObjectPath Source;
				FSoftObjectPath Destination;
				if (!FSoftObjectPath::TryCreate(Value.Text, Source)) return false;
				if (const FPackagePath* Remapped = FindDestination(
					Source.GetPackagePath().GetView());
					Remapped && RemapObjectPath(
						Source, Remapped->GetPackageName(), Destination))
				{
					Value.Text = Destination.ToString();
					++RewriteCount;
				}
				return true;
			}
			if (Type.GetKind() == K::Struct)
			{
				for (auto& Tag : Value.Properties)
					if (!RewriteValue(Tag.Type, Tag.Value)) return false;
			}
			else if (Type.GetKind() == K::Array || Type.GetKind() == K::FixedArray)
			{
				for (auto& Element : Value.Elements)
					if (!RewriteValue(Type.GetParameter(0), Element)) return false;
			}
			else if (Type.GetKind() == K::Map)
			{
				if (Value.Elements.size() % 2 != 0) return false;
				for (size_t Index = 0; Index < Value.Elements.size(); ++Index)
					if (!RewriteValue(Type.GetParameters()[Index % 2], Value.Elements[Index])) return false;
			}
			return true;
		};
		for (auto& Export : Linker.Exports)
			for (auto& Property : Export.Properties)
				if (!RewriteValue(Property.Type, Property.Value))
					return Error(PackageReadErrors::CorruptFile, "DAST reference value has an invalid shape.");
		if (ExpectedCount != std::numeric_limits<uint64>::max()
			&& RewriteCount != ExpectedCount)
			return Error(AssetLoadErrors::StaleData, std::format(
				"AssetReferenceFixupStaleIndex: expected {} occurrence(s), parsed {}.",
				ExpectedCount, RewriteCount));

		std::vector<ObjectPackage::FPackageImport> Imports;
		std::vector<uint32> ImportRemap(Linker.Imports.size());
		for (size_t Index = 0; Index < Linker.Imports.size(); ++Index)
		{
			auto Import = Linker.Imports[Index];
			FSoftObjectPath DestinationObject;
			if (RemapObjectPath(Import.ObjectPath,
				Import.ObjectPath.GetAssetPath().GetAssetName(), DestinationObject))
				Import.ObjectPath = std::move(DestinationObject);
			const auto Existing = std::ranges::find(Imports, Import);
			if (Existing == Imports.end())
			{
				ImportRemap[Index] = Imports.size();
				Imports.push_back(std::move(Import));
			}
			else ImportRemap[Index] = std::distance(Imports.begin(), Existing);
		}
		auto RemapValue = [&](this auto&& Self, ObjectPackage::FSerializedValue& Value) -> void {
			if (Value.Reference.IsImport())
			{
				ObjectPackage::FPackageIndex Remapped;
				ObjectPackage::FPackageIndex::TryImport(
					ImportRemap[Value.Reference.GetTableIndex()], Remapped);
				Value.Reference = Remapped;
			}
			for (auto& Tag : Value.Properties) Self(Tag.Value);
			for (auto& Element : Value.Elements) Self(Element);
		};
		for (auto& Export : Linker.Exports)
			for (auto& Property : Export.Properties) RemapValue(Property.Value);
		Linker.Imports = std::move(Imports);
		for (FPackagePath& Reference : Linker.Metadata.HardPackageDependencies)
			if (const FPackagePath* Destination = FindDestination(Reference.GetView()))
				Reference = *Destination;
		for (FPackagePath& Reference : Linker.Metadata.SoftPackageDependencies)
			if (const FPackagePath* Destination = FindDestination(Reference.GetView()))
				Reference = *Destination;
		for (auto* References : {&Linker.Metadata.HardPackageDependencies,
			&Linker.Metadata.SoftPackageDependencies})
		{
			std::ranges::sort(*References);
			References->erase(std::ranges::unique(*References).begin(), References->end());
		}
		for (auto& Asset : Linker.Metadata.TopLevelAssets)
			if (Asset.RedirectDestination.IsValid())
			{
				FSoftObjectPath Destination;
				if (const FPackagePath* Remapped = FindDestination(
					Asset.RedirectDestination.GetPackagePath().GetView());
					Remapped && RemapObjectPath(Asset.RedirectDestination,
						Remapped->GetPackageName(), Destination))
					Asset.RedirectDestination = std::move(Destination);
			}
		return {};
	}
}
