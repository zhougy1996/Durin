#include "PackageRead.h"

#include "Asset/Load.h"
#include "Asset/LoadErrors.h"
#include "AssetRegistry/Catalog.h"
#include "AssetPackageFileRead.h"
#include "DObject/DObjectArray.h"
#include "DObject/Package.h"
#include "Async/AsyncFileHandle.h"
#include "Threading/QueuedThreadPool.h"
#include "Misc/FileHelper.h"

namespace Durin
{
	namespace
	{
		// Bound detached data independently of scheduler queue capacity.
		constexpr uint64 MaximumClosureBytes = 256ull * 1024 * 1024;
	}

	auto FPackageRead::Read(const FPackagePath& Path, uint64 MaximumBytes)
		-> std::expected<void, UnifiedError::FError>
	{
		Access = FPackageFileAccess::TryReadPackage(PhysicalPath);
		if (!Access)
			return std::unexpected(UnifiedError::FError{AssetLoadErrors::InUse, "Package output is being written."});
		auto Loaded = FFileHelper::LoadFileToArray(PhysicalPath, {.MaximumBytes = MaximumBytes});
		if (!Loaded)
		{
			if (Loaded.error().NativeError == std::errc::file_too_large)
				return std::unexpected(UnifiedError::FError{AssetLoadErrors::StaleData, "Package grew beyond its catalog size."});
			return std::unexpected(AssetPrivate::MakePackageFileReadError(Path, PhysicalPath,
				Loaded.error().NativeError, Loaded.error().GetMessage()));
		}
		std::error_code Error;
		const auto Size = std::filesystem::file_size(PhysicalPath, Error);
		if (Error) return std::unexpected(AssetPrivate::MakePackageFileReadError(Path, PhysicalPath, Error, Error.message()));
		if (Size != Loaded->size())
			return std::unexpected(UnifiedError::FError{AssetLoadErrors::StaleData, "Package size changed during read."});
		Bytes = std::move(*Loaded);
		auto BulkSize = AssetPrivate::ReadPackageBulkSize(Path, PhysicalPath);
		if (!BulkSize) return std::unexpected(std::move(BulkSize.error()));
		BulkBytes = *BulkSize;
		return {};
	}

	FPackageRead::FPackageRead(const FPackagePath& Path, std::string File, uint64 MaximumBytes, bool bBlocking)
		: PhysicalPath(std::move(File))
	{
		// The last root drains every submitted read before releasing it.
		require(GetAsyncFileIOThreadPool().Enqueue("Asset.PackageRead", [this, Path, MaximumBytes] {
			try
			{
				if (!Canceled.load()) Result = Read(Path, MaximumBytes);
			}
			catch (...)
			{
				Result = std::unexpected(UnifiedError::FError{PackageReadErrors::IoError, "Package read threw an exception."});
			}
			Done.Trigger();
		}, {}, bBlocking ? EQueuedWorkPriority::High : EQueuedWorkPriority::Normal));
	}

	FPackageRead::~FPackageRead()
	{
		// Normally already signaled. Also drain on exceptional exits during graph construction.
		Done.Wait();
	}

	FPackageLoadInputs::FPackageLoadInputs() : CatalogRevision(GetAssetCatalogRevision()) {}

	auto FPackageLoadInputs::Prefetch(const FPackagePath& Root) -> void
	{
		uint64 Remaining = MaximumClosureBytes;
		std::vector<FPackagePath> Paths{Root};
		std::unordered_set<FPackagePath> Visited;
		while (!Paths.empty())
		{
			const auto Path = Paths.back();
			Paths.pop_back();
			if (!Visited.insert(Path).second) continue;
			if (auto* Resident = FindResidentPackage(Path); Resident && Resident->IsFullyLoaded())
			{
				auto& Pins = ResidentDependencyPins;
				const size_t Begin = Pins.size();
				Pins.emplace_back(Resident);
				for (size_t Index = Begin; Index < Pins.size(); ++Index)
					for (DObject* Child : GDObjectArray.GetObjectsWithOuter(Pins[Index].Get(), EObjectQueryScope::LiveOnly))
						Pins.emplace_back(Child);
				continue;
			}
			const auto Entry = FindPackageExact(Path);
			if (!Entry) continue;
			// Catalog validation already includes external redirect destinations in hard dependencies.
			if (Entry->FileSize > Remaining)
			{
				Reads.emplace(Path, nullptr);
				continue;
			}
			Remaining -= Entry->FileSize;
			Reads.emplace(Path, FindOrStart(Path, Entry->PhysicalPath, Entry->FileSize));
			Paths.insert(Paths.end(), Entry->Dependencies.begin(), Entry->Dependencies.end());
		}
	}

	auto FPackageLoadInputs::IsReady() const -> bool
	{
		return std::ranges::all_of(Reads, [](const auto& Pair) {
			return !Pair.second || Pair.second->Done.IsTriggered();
		});
	}

	auto FPackageLoadInputs::Wait() const -> void
	{
		for (const auto& [Path, Read] : Reads)
			if (Read) Read->Done.Wait();
	}

	auto FPackageLoadInputs::Cancel() -> void
	{
		ResidentDependencyPins.clear();
		// Ownership changes only on GameThread. Leave shared reads with the surviving roots.
		std::erase_if(Reads, [](const auto& Pair) {
			if (!Pair.second || Pair.second.use_count() > 1) return true;
			Pair.second->Canceled.store(true);
			return false;
		});
	}

	auto FPackageLoadInputs::Get(const FPackagePath& Path)
		-> std::expected<const FPackageRead*, UnifiedError::FError>
	{
		const auto Entry = FindPackageExact(Path);
		if (!Entry) return std::unexpected(UnifiedError::FError{AssetLoadErrors::StaleData, "Package left the catalog."});
		auto It = Reads.find(Path);
		if (bBlocking && (It == Reads.end() || !It->second))
		{
			auto Read = FindOrStart(Path, Entry->PhysicalPath, std::numeric_limits<uint64>::max());
			It = Reads.insert_or_assign(Path, std::move(Read)).first;
			It->second->Done.Wait();
		}
		if (It == Reads.end() || (It->second && It->second->PhysicalPath != Entry->PhysicalPath))
			return std::unexpected(UnifiedError::FError{AssetLoadErrors::StaleData, "Package is outside the captured dependency graph."});
		if (!It->second)
			return std::unexpected(UnifiedError::FError{AssetLoadErrors::InUse, "Async package graph exceeds the 256 MiB read budget."});
		return It->second.get();
	}
}
