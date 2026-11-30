#include "AssetMutationRegistryInternal.h"
#include "Modules/ModularFeature.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"

namespace Durin
{
	namespace AssetPrivate
	{
		auto GetAssetReferenceStoreRegistry() -> FAssetReferenceStoreRegistry&
		{
			static FAssetReferenceStoreRegistry Registry;
			return Registry;
		}

		auto GetAssetReferenceStoreRevision() -> uint64
		{
			return GetAssetReferenceStoreRegistry().Revision;
		}

	}

	namespace
	{
		template<typename F>
		auto Dispatch(FAssetReferenceStoreHandle Handle, uint64 Revision, F&& Call)
			-> std::expected<void, UnifiedError::FError>
		{
			const auto& Registry = AssetPrivate::GetAssetReferenceStoreRegistry();
			const auto It = Registry.Stores.find(Handle);
			if (Revision != Registry.Revision || It == Registry.Stores.end())
				return std::unexpected(UnifiedError::FError{AssetWriteErrors::StaleData, "Reference store registration changed."});
			FScopedModularFeatureAccess ModuleAccess;
			auto Store = It->second;
			auto Result = Call(*Store);
			Store.reset(); // Release self-retired providers while the module gate is held.
			if (Revision != Registry.Revision)
				return std::unexpected(UnifiedError::FError{AssetWriteErrors::StaleData, "Reference store registration changed during dispatch."});
			return Result;
		}
	}

	auto GetAssetReferenceStoreRevision() -> uint64
	{
		return AssetPrivate::GetAssetReferenceStoreRevision();
	}

	auto CaptureAssetReferenceStore(FAssetReferenceStoreHandle Handle, uint64 Revision,
		FAssetReferenceStoreSnapshot& OutSnapshot) -> std::expected<void, UnifiedError::FError>
	{
		OutSnapshot = {};
		FAssetReferenceStoreSnapshot Snapshot;
		auto Result = Dispatch(Handle, Revision, [&](auto& Store) { return Store.CaptureSnapshot(Snapshot); });
		if (!Result) return Result;
		Snapshot.Handle = Handle;
		OutSnapshot = std::move(Snapshot);
		return {};
	}

	auto CaptureAssetReferenceStores(FAssetReferenceStoreCapture& OutCapture) -> std::expected<void, UnifiedError::FError>
	{
		OutCapture = {};
		const auto& Registry = AssetPrivate::GetAssetReferenceStoreRegistry();
		FAssetReferenceStoreCapture Capture{.RegistryRevision = Registry.Revision};
		for (const auto& [Handle, Store] : Registry.Stores)
		{
			// Dispatch rejects reentrant registry changes before the iterator advances.
			auto Result = CaptureAssetReferenceStore(Handle, Capture.RegistryRevision, Capture.Stores.emplace_back());
			if (Registry.Revision != Capture.RegistryRevision)
				return std::unexpected(UnifiedError::FError{AssetLoadErrors::StaleData,
					"Reference store registrations changed during capture."});
			if (!Result) return Result;
		}
		OutCapture = std::move(Capture);
		return {};
	}

	auto PrepareAssetReferenceStoreRewrite(const FAssetReferenceStoreSnapshot& Snapshot, uint64 Revision,
		std::span<const FAssetReferenceRewrite> Rewrites, FAssetReferenceStoreRewriteContribution& Out)
		-> std::expected<void, UnifiedError::FError>
	{
		Out = {};
		FAssetReferenceStoreRewriteContribution Prepared;
		auto Result = Dispatch(Snapshot.Handle, Revision, [&](auto& Store) {
			return Store.PrepareRewrite(Rewrites, Snapshot.Fingerprint, Prepared);
		});
		if (!Result) return Result;
		Out = std::move(Prepared);
		return {};
	}

	auto ApplyAssetReferenceStoreRewrite(FAssetReferenceStoreHandle Handle, uint64 Revision,
		const FAssetReferenceStoreRewriteContribution& Prepared) -> std::expected<void, UnifiedError::FError>
	{
		return Dispatch(Handle, Revision, [&](auto& Store) { return Store.ApplyRewrite(Prepared); });
	}

	auto RegisterAssetReferenceStore(std::shared_ptr<IAssetReferenceStore> Store) -> FAssetReferenceStoreHandle
	{
		if (!Store) return 0;
		auto& Registry = AssetPrivate::GetAssetReferenceStoreRegistry();
		const auto Handle = Registry.NextHandle++;
		Registry.Stores.emplace(Handle, std::move(Store));
		++Registry.Revision;
		return Handle;
	}

	auto UnregisterAssetReferenceStore(FAssetReferenceStoreHandle Handle) -> void
	{
		auto& Registry = AssetPrivate::GetAssetReferenceStoreRegistry();
		FScopedModularFeatureAccess ModuleAccess;
		auto Retired = Registry.Stores.extract(Handle);
		if (!Retired.empty()) ++Registry.Revision;
	}
}
