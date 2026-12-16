#include "Tasks/Task.h"
#include "Source/SourceReferenceIndex.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"

#include "AssetRegistry/Catalog.h"
#include "Json/Json.h"

namespace Durin
{
	namespace SourceReferencePrivate
	{
		struct FSourceReferenceSnapshot
		{
			std::unordered_map<std::string, std::vector<FTopLevelAssetPath>> References;
			uint64 RegistryRevision = 0;
			uint64 Generation = 0;
			std::string Warning;
		};
	}

	namespace
	{
		struct FSourceReferenceService
		{
			std::mutex Mutex;
			std::shared_ptr<const SourceReferencePrivate::FSourceReferenceSnapshot> Published;
			Tasks::TTask<std::shared_ptr<const SourceReferencePrivate::FSourceReferenceSnapshot>> BuildTask;
			uint64 Generation = 1;
		};

		auto GetSourceReferenceService() -> FSourceReferenceService&
		{
			static FSourceReferenceService Service;
			return Service;
		}

		auto BuildSnapshot(uint64 Generation) -> SourceReferencePrivate::FSourceReferenceSnapshot
		{
			SourceReferencePrivate::FSourceReferenceSnapshot Snapshot;
			Snapshot.Generation = Generation;
			const auto Catalog = CaptureAssetCatalogSnapshot();
			Snapshot.RegistryRevision = Catalog.Revision;
			for (const auto& [Path, Package] : Catalog.Assets)
			{
				for (const auto& Asset : Package.TopLevelAssets)
				{
					const auto* Tag = Asset.FindTag("AssetImportData");
					if (!Tag) continue;
					constexpr auto InvalidTag = "Invalid AssetImportData tag. Source references may be incomplete.";
					FJsonDocument Files;
					if (!Files.Parse(*Tag) || !Files.GetRootView().IsObject())
					{
						Snapshot.Warning = InvalidTag;
						continue;
					}
					Files.GetRootView().ForEachObjectMember([&](std::string_view, FJsonNodeView Value) {
						if (!Value.IsString())
							Snapshot.Warning = InvalidTag;
						else if (auto Hint = Value.GetString(); !Hint.empty())
						{
							auto& Assets = Snapshot.References[std::move(Hint)];
							if (Assets.empty() || Assets.back() != Asset.AssetPath)
								Assets.push_back(Asset.AssetPath);
						}
					});
				}
			}
			for (auto& [Hint, Assets] : Snapshot.References)
				std::ranges::sort(Assets);
			return Snapshot;
		}

		auto PublishCompletedBuild(FSourceReferenceService& Service) -> void
		{
			if (!Service.BuildTask.IsValid() || !Service.BuildTask.IsCompleted()) return;
			const auto& Result = Service.BuildTask.GetResult();
			if (Result->Generation == Service.Generation) Service.Published = Result;
			Service.BuildTask = {};
		}
	} // namespace

	auto FSourceReferenceIndex::Drain() -> void
	{
		CheckGameThread();
		auto& Service = GetSourceReferenceService();
		decltype(Service.BuildTask) Pending;
		{
			std::lock_guard Lock(Service.Mutex);
			Pending = std::move(Service.BuildTask);
			Service.Published.reset();
			++Service.Generation;
		}
		if (Pending.IsValid()) Pending.Wait();
	}

	auto FSourceReferenceIndex::RequestRefresh() -> void
	{
		CheckGameThread();
		if (IsEngineExitRequested()) return;
		FSourceReferenceService& Service = GetSourceReferenceService();
		std::lock_guard Lock(Service.Mutex);
		PublishCompletedBuild(Service);
		RequestedGeneration = Service.Generation;
		const uint64 CatalogRevision = GetAssetCatalogRevision();
		if (Service.Published
			&& Service.Published->Generation == Service.Generation
			&& Service.Published->RegistryRevision == CatalogRevision)
		{
			Snapshot = Service.Published;
			return;
		}
		if (!Service.BuildTask.IsValid())
		{
			Service.BuildTask = Tasks::Launch(
				"BuildSourceReferenceIndex",
				[Generation = Service.Generation] {
					return std::make_shared<const SourceReferencePrivate::FSourceReferenceSnapshot>(
						BuildSnapshot(Generation));
				});
		}
		Snapshot = Service.Published;
	}

	auto FSourceReferenceIndex::Refresh() -> void
	{
		CheckGameThread();
		if (IsEngineExitRequested()) return;
		FSourceReferenceService& Service = GetSourceReferenceService();
		uint64 Generation = 0;
		{
			std::lock_guard Lock(Service.Mutex);
			PublishCompletedBuild(Service);
			Generation = Service.Generation;
			RequestedGeneration = Generation;
			const uint64 CatalogRevision = GetAssetCatalogRevision();
			if (Service.Published
				&& Service.Published->Generation == Generation
				&& Service.Published->RegistryRevision == CatalogRevision)
			{
				Snapshot = Service.Published;
				return;
			}
		}
		auto Built = std::make_shared<const SourceReferencePrivate::FSourceReferenceSnapshot>(
			BuildSnapshot(Generation));
		{
			std::lock_guard Lock(Service.Mutex);
			if (Generation == Service.Generation) Service.Published = Built;
			Snapshot = Service.Published;
		}
	}

	auto FSourceReferenceIndex::Invalidate() -> void
	{
		FSourceReferenceService& Service = GetSourceReferenceService();
		std::lock_guard Lock(Service.Mutex);
		++Service.Generation;
		RequestedGeneration = Service.Generation;
	}

	auto FSourceReferenceIndex::FindReferences(std::string_view SourceVirtualPath) const
		-> std::span<const FTopLevelAssetPath>
	{
		if (!Snapshot) return {};
		const auto It = Snapshot->References.find(std::string(SourceVirtualPath));
		return It == Snapshot->References.end()
			? std::span<const FTopLevelAssetPath>{}
			: std::span<const FTopLevelAssetPath>(It->second);
	}

	auto FSourceReferenceIndex::IsBuilding() const -> bool
	{
		FSourceReferenceService& Service = GetSourceReferenceService();
		std::lock_guard Lock(Service.Mutex);
		return Service.BuildTask.IsValid();
	}

	auto FSourceReferenceIndex::IsCurrent() const -> bool
	{
		return !IsEngineExitRequested() && Snapshot
			&& Snapshot->Generation == RequestedGeneration
			&& Snapshot->RegistryRevision == GetAssetCatalogRevision();
	}

	auto FSourceReferenceIndex::GetRegistryRevision() const -> uint64
	{
		return Snapshot ? Snapshot->RegistryRevision : 0;
	}

	auto FSourceReferenceIndex::GetWarning() const -> const std::string&
	{
		static const std::string Empty;
		return Snapshot ? Snapshot->Warning : Empty;
	}
} // namespace Durin
