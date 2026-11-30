#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"

#include "Asset/AssetWriteResult.h"

#include "EngineAPI.h"
#include "AssetRegistry/Catalog.h"

namespace Durin
{
	struct FAssetReferenceStoreOccurrence
	{
		std::string ProviderId;
		std::string StableId;
		FPackagePath TargetPath;
		std::string DisplayRoute;
		std::string ExpectedClass;
		bool bCookRoot = false;

		auto operator==(const FAssetReferenceStoreOccurrence&) const -> bool = default;
	};

	struct FAssetReferenceRewrite
	{
		std::string StableId;
		FPackagePath SourcePath;
		FPackagePath DestinationPath;

		auto operator==(const FAssetReferenceRewrite&) const -> bool = default;
	};

	using FAssetReferenceStoreHandle = uint64;

	struct FAssetReferenceStoreSnapshot
	{
		std::string ProviderId;
		uint64 ProviderVersion = 0;
		std::string Fingerprint;
		std::vector<FAssetReferenceStoreOccurrence> Occurrences;
		FAssetReferenceStoreHandle Handle = 0; // Assigned by the registry on capture.

		auto operator==(const FAssetReferenceStoreSnapshot&) const -> bool = default;
	};

	// Owned provider facts captured under their module gates, shared by authoring tools.
	struct FAssetReferenceStoreCapture
	{
		uint64 RegistryRevision = 0;
		std::vector<FAssetReferenceStoreSnapshot> Stores;

		auto operator==(const FAssetReferenceStoreCapture&) const -> bool = default;
	};

	// Owner-thread dispatch. Reentrant registration changes invalidate the capture.
	// The result owns its values in ascending registration-handle order.
	ENGINE_API auto CaptureAssetReferenceStores(FAssetReferenceStoreCapture& OutCapture)
		-> std::expected<void, Durin::UnifiedError::FError>;

	struct FAssetReferenceStorePackageRewrite
	{
		FPackagePath PackagePath;
		FByteBuffer PreBytes;
		FByteBuffer PostBytes;
	};

	struct FAssetReferenceStoreRewriteContribution
	{
		std::string Fingerprint;
		std::vector<FAssetReferenceRewrite> Rewrites;
		std::vector<FAssetReferenceStorePackageRewrite> PackageRewrites;
		std::string PostFingerprint;
		FByteBuffer Payload; // Provider-owned format, stored by value until commit.
	};

	class IAssetReferenceStore
	{
	public:
		virtual ~IAssetReferenceStore() = default;
		virtual auto CaptureSnapshot(FAssetReferenceStoreSnapshot& OutSnapshot)
			-> std::expected<void, Durin::UnifiedError::FError> = 0;
		virtual auto PrepareRewrite(
			std::span<const FAssetReferenceRewrite> Rewrites,
			std::string_view ExpectedFingerprint,
			FAssetReferenceStoreRewriteContribution& OutContribution
		) -> std::expected<void, UnifiedError::FError> = 0;
		virtual auto ApplyRewrite(const FAssetReferenceStoreRewriteContribution& Prepared)
			-> std::expected<void, UnifiedError::FError> = 0;
	};

	// Each call checks the registration generation and holds the provider and the
	// module dispatch gate only for the duration of the virtual call.
	ENGINE_API auto CaptureAssetReferenceStore(FAssetReferenceStoreHandle Handle, uint64 Revision,
		FAssetReferenceStoreSnapshot& OutSnapshot) -> std::expected<void, UnifiedError::FError>;
	ENGINE_API auto PrepareAssetReferenceStoreRewrite(const FAssetReferenceStoreSnapshot& Snapshot, uint64 Revision,
		std::span<const FAssetReferenceRewrite> Rewrites, FAssetReferenceStoreRewriteContribution& Out)
		-> std::expected<void, UnifiedError::FError>;
	ENGINE_API auto ApplyAssetReferenceStoreRewrite(FAssetReferenceStoreHandle Handle, uint64 Revision,
		const FAssetReferenceStoreRewriteContribution& Prepared) -> std::expected<void, UnifiedError::FError>;
	ENGINE_API auto GetAssetReferenceStoreRevision() -> uint64;

	// Register on the owner thread and unregister before module shutdown completes.
	ENGINE_API auto RegisterAssetReferenceStore(std::shared_ptr<IAssetReferenceStore> Store)
		-> FAssetReferenceStoreHandle;
	ENGINE_API auto UnregisterAssetReferenceStore(
		FAssetReferenceStoreHandle Handle
	) -> void;

} // namespace Durin
