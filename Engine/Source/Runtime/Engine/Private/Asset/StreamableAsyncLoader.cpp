#include "StreamableAsyncLoader.h"

#include "Asset/Load.h"
#include "Asset/LoadErrors.h"
#include "AssetRegistry/Catalog.h"
#include "AssetPackageFileRead.h"
#include "DObject/DObjectArray.h"
#include "DObject/Package.h"
#include "Misc/FileHelper.h"

namespace Durin
{
	namespace
	{
		// Bound detached data independently of scheduler queue capacity.
		constexpr uint64 MaximumClosureBytes = 256ull * 1024 * 1024;

		auto ReadInputs(std::vector<FPackageData> Sources, const Tasks::FCancellationToken& Token)
			-> FAsyncPackageInputs
		{
			FAsyncPackageInputs Inputs;
			uint64 RetainedBytes = 0;
			for (const auto& Source : Sources)
			{
				if (Token.IsCanceled()) break;
				auto& Input = Inputs[Source.PackagePath];
				Input.PhysicalPath = Source.PhysicalPath;
				Input.Access = FPackageFileAccess::TryReadPackage(Input.PhysicalPath);
				if (!Input.Access)
				{
					Input.Result = std::unexpected(UnifiedError::FError{AssetLoadErrors::InUse, "Package output is being written."});
					continue;
				}
				std::error_code Error;
				const auto Size = std::filesystem::file_size(Input.PhysicalPath, Error);
				if (Error)
					Input.Result = std::unexpected(AssetPrivate::MakePackageFileReadError(Source.PackagePath,
						Input.PhysicalPath, Error, Error.message()));
				else if (Size > MaximumClosureBytes - RetainedBytes)
					Input.Result = std::unexpected(UnifiedError::FError{AssetLoadErrors::InUse, "Async package closure exceeds the 256 MiB read budget."});
				else
				{
					auto Loaded = FFileHelper::LoadFileToArray(Input.PhysicalPath);
					if (!Loaded)
						Input.Result = std::unexpected(AssetPrivate::MakePackageFileReadError(Source.PackagePath,
							Input.PhysicalPath, Loaded.error().NativeError, Loaded.error().GetMessage()));
					else if (Loaded->size() > MaximumClosureBytes - RetainedBytes)
						Input.Result = std::unexpected(UnifiedError::FError{AssetLoadErrors::StaleData, "Package size changed during async read."});
					else Input.Bytes = std::move(*Loaded);
				}
				RetainedBytes += Input.Bytes.size();
				if (!Input.Result) continue;
				auto BulkSize = AssetPrivate::ReadPackageBulkSize(Source.PackagePath, Input.PhysicalPath);
				if (BulkSize) Input.BulkBytes = *BulkSize;
				else Input.Result = std::unexpected(std::move(BulkSize.error()));
			}
			return Inputs;
		}
	}

	auto FStreamableAsyncLoader::StartPackageRead(const FPackagePath& Root)
		-> std::expected<FPackageRead, UnifiedError::FError>
	{
		if (!IsTaskSchedulerRunning())
			return std::unexpected(UnifiedError::FError{AssetLoadErrors::InUse, "Async loading requires a running task scheduler."});
		FPackageRead Read;
		Read.CatalogRevision = GetAssetCatalogRevision();
		std::vector<FPackageData> Sources;
		std::vector<FPackagePath> Paths{Root};
		std::unordered_set<FPackagePath> Visited;
		while (!Paths.empty())
		{
			const auto Path = Paths.back();
			Paths.pop_back();
			if (!Visited.insert(Path).second) continue;
			if (auto* Resident = FindResidentPackage(Path); Resident && Resident->IsFullyLoaded())
			{
				// The live application needs the resident package and its exports in place of captured bytes.
				auto& Pins = Read.ResidentDependencyPins;
				const size_t Begin = Pins.size();
				Pins.emplace_back(Resident);
				for (size_t Index = Begin; Index < Pins.size(); ++Index)
					for (DObject* Child : GDObjectArray.GetObjectsWithOuter(Pins[Index].Get(), EObjectQueryScope::LiveOnly))
						Pins.emplace_back(Child);
				continue;
			}
			const auto Entry = FindPackageExact(Path);
			if (!Entry) continue; // Only the live serializer decides which dependencies are needed.
			Paths.insert(Paths.end(), Entry->Dependencies.begin(), Entry->Dependencies.end());
			for (const auto& Asset : Entry->TopLevelAssets)
				if (Asset.IsRedirector()) Paths.push_back(Asset.RedirectDestination.GetPackagePath());
			Sources.push_back(*Entry);
		}
		Read.Task = Tasks::LaunchTask("Asset.PackageRead",
			[Sources = std::move(Sources), Cancellation = Read.Cancellation]() mutable {
				return ReadInputs(std::move(Sources), *Cancellation);
			}, Tasks::ETaskThread::BlockingIO);
		return Read;
	}

	auto FStreamableAsyncLoader::FPackageRead::Cancel() -> void
	{
		Cancellation->Cancel();
		ResidentDependencyPins.clear();
	}

	auto FStreamableAsyncLoader::FPackageRead::TakeInputs() -> std::expected<FAsyncPackageInputs, UnifiedError::FError>
	{
		if (CatalogRevision != GetAssetCatalogRevision())
			return std::unexpected(UnifiedError::FError{AssetLoadErrors::StaleData,
				"Asset catalog changed during async loading; retry the request."});
		return std::move(Task.GetResult());
	}
}
