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
#include "DObject/DObjectGlobals.h"

namespace Durin::AssetPrivate
{
	struct FAuthoredPackageSummary
	{
		std::vector<FPackagePath> Dependencies;
	};

	// Per-package sources shared by all object reads, for authored or cooked data.
	// The loader owns dependency admission/lifetime and keeps these bindings alive
	// during each read. Missing bindings fail instead of falling back to live state.
	struct FPackageLoadBindings
	{
		FPackageResourceHandle BulkResource;
		std::function<std::expected<void, Durin::UnifiedError::FError>(const FSoftObjectPath&, DObject*&)> ResolveExternalObject;
	};
	class FPackageLoadContext;
	class FPackageExportRead;
	using FPackageOverrideRestore = std::function<void(FPackageLoadContext&, std::unique_ptr<FOverriddenPropertyRestoreContext>)>;

	// One package application owns its first failure, including nested field reads.
	// Contexts are local to the operation, never shared through global loader state.
	class FPackageLoadContext
	{
	public:
		LinkerSchema::FLoadSchema Schema;
		uint64 DiscardedFieldCount = 0;
		auto IsError() const -> bool { return Failure.has_value(); }
		auto GetError() const -> const UnifiedError::FError& { require(Failure); return *Failure; }
		ENGINE_API auto Fail(UnifiedError::FError Error, std::string_view ObjectPath = {}) -> void;

		// Fields and nested records have unique, ordered (declaring type, name)
		// keys as produced by the reader and preserved by name fixup.
		// Applies fields only; graph construction, PostLoad and rollback belong to
		// the loader. Failed contexts do no further work. Serializer writes are in-place.
		// OnValidatedValues consumes restoration evidence while the archive is alive;
		// escaped evidence expires. Callback failures use this same context.
		ENGINE_API auto SerializeExport(
			DObject& Object,
			std::span<const ObjectPackage::FPropertyTag> Fields,
			const ObjectPackage::FLinkerTables& Linker,
			std::span<DObject* const> Objects,
			const FPackageLoadBindings& Bindings,
			const FArchiveState& Context = {},
			const FPackageOverrideRestore& OnValidatedValues = {}) -> void;

		// Begin and finish retain the archive and override traversal on the owner.
		auto BeginExport(DObject& Object, std::span<const ObjectPackage::FPropertyTag> Fields,
			const ObjectPackage::FLinkerTables& Linker, std::span<DObject* const> Objects,
			const FPackageLoadBindings& Bindings, const FArchiveState& Context, FPackageOverrideRestore Restore)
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
