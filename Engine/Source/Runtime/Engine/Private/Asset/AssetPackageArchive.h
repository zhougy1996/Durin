#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "EngineAPI.h"

#include "AssetRegistry/Catalog.h"
#include "Asset/PackageResource.h"
#include "AssetPackageLinkerSchema.h"
#include "DObject/Archive.h"
#include "DObject/PackageLinker.h"
#include "DObject/PackageLoadImage.h"
#include "DObject/DObjectGlobals.h"

namespace Durin::AssetPrivate
{
	// Per-package sources shared by all object reads, for authored or cooked data.
	// The loader owns dependency admission/lifetime and keeps these bindings alive
	// during each read. Missing bindings fail instead of falling back to live state.
	struct FPackageLoadBindings
	{
		FPackageResourceHandle BulkResource;
		std::function<std::expected<void, Durin::UnifiedError::FError>(const FSoftObjectPath&, DObject*&)> ResolveExternalObject;
	};
	// Each occurrence borrows its immutable schema from the load context.
	// Offsets and replacement intent belong to this instance alone.
	struct FLoadField
	{
		const LinkerSchema::FBoundTag* Schema;
		uint32 Offset;
		ObjectPackage::EPropertyProvenance Provenance;

		auto Key() const -> std::pair<std::string_view, std::string_view> { return {Schema->DeclaringType, Schema->FieldName}; }
	};

	struct FExportFields
	{
		ObjectPackage::FExportData Data;
		std::vector<FLoadField> Fields;
		std::vector<uint32> RecordStarts;

		auto Root() const -> std::span<const FLoadField> { return std::span(Fields).first(Data.PropertyCount); }
		auto Members(uint32 Offset) const -> std::span<const FLoadField>
		{
			const auto It = std::ranges::lower_bound(Data.Records, Offset, {}, &ObjectPackage::FExportData::FRecord::Offset);
			if (It == Data.Records.end() || It->Offset != Offset) return {};
			return std::span(Fields).subspan(RecordStarts[It - Data.Records.begin()], It->Count);
		}
	};

	// Runtime decisions use counts. Detailed records exist only under an audit scope.
	struct FLinkerCompatibilityEvidence
	{
		uint64 CanonicalizedIdentityCount = 0;
		uint64 DeprecatedFieldRouteCount = 0;
		uint64 DiscardedFieldCount = 0;
		std::optional<FAssetLoadAudit> Details;
		FLinkerCompatibilityEvidence();
		auto RecordDeprecated(const FPackagePath& Package, const std::string& ObjectPath,
			const LinkerSchema::FBoundTag& Tag, FName Property) -> void;
		auto TransferAudit() -> void;
	};

	class FPackageLoadContext;
	class FPackageExportRead;
	using FPackageOverrideRestore = std::function<void(FPackageLoadContext&, std::unique_ptr<FOverriddenPropertyRestoreContext>)>;

	// One package application owns its first failure, including nested field reads.
	// Contexts are local to the operation, never shared through global loader state.
	class FPackageLoadContext
	{
	public:
		ENGINE_API explicit FPackageLoadContext(const ObjectPackage::FLinkerTables& Tables, FArchiveState Options = {});
		const ObjectPackage::FLinkerTables& Linker;
		const FArchiveState State;
		const FArchiveVersionContext Versions;
		LinkerSchema::FLoadSchema Schema;
		FLinkerCompatibilityEvidence Compatibility;
		ENGINE_API auto PrepareFields(ObjectPackage::FPackageLoadImage& Image, size_t Index,
			DClass* Class, const std::string& Path) -> FExportFields;
		auto IsError() const -> bool { return Failure.has_value(); }
		auto GetError() const -> const UnifiedError::FError& { require(Failure); return *Failure; }
		ENGINE_API auto Fail(UnifiedError::FError Error, std::string_view ObjectPath = {}) -> void;

		// Fields and nested records have unique, ordered (declaring type, name)
		// keys as produced by the reader and preserved by name fixup.
		// Applies fields only; graph construction, PostLoad and rollback belong to
		// the loader. Failed contexts do no further work. Serializer writes are in-place.
		// OnValidatedValues consumes restoration evidence while the archive is alive;
		// escaped evidence expires. Callback failures use this same context.
		ENGINE_API auto SerializeExport(DObject& Object, const FExportFields& Fields,
			std::span<DObject* const> Objects, const FPackageLoadBindings& Bindings,
			const FPackageOverrideRestore& OnValidatedValues = {}) -> void;

		// Begin and finish retain the archive and override traversal on the owner.
		auto BeginExport(DObject& Object, const FExportFields& Fields,
			std::span<DObject* const> Objects,
			const FPackageLoadBindings& Bindings, FPackageOverrideRestore Restore)
			-> std::shared_ptr<FPackageExportRead>;
		auto SerializeValues(FPackageExportRead& Read) -> void;
		auto FinishExport(FPackageExportRead& Read) -> void;

	private:
		auto InvokeExport(FPackageExportRead& Read, auto Callback) -> void;
		std::optional<UnifiedError::FError> Failure;
		DObject* CurrentObject = nullptr;
	};

	// Owner-thread dispatch through the object's temporary loader/export binding.
	// Detached/native objects have no pending work; this never discovers packages.
	auto PreloadPackageObject(FPackageLoadContext& Load, DObject* Object) -> void;
}
