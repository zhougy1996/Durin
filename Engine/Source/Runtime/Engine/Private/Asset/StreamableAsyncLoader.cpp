#include "StreamableAsyncLoader.h"

#include "Asset/Load.h"
#include "Asset/LoadErrors.h"
#include "AssetRegistry/Catalog.h"
#include "AssetPackageFileRead.h"
#include "DObject/DObjectArray.h"
#include "DObject/Package.h"
#include "Async/AsyncFileHandle.h"
#include "Threading/QueuedThreadPool.h"
#include "Threading/TaskRuntime.h"
#include "Threading/ThreadEvent.h"

namespace Durin
{
	namespace
	{
		// Bound detached data independently of scheduler queue capacity.
		constexpr uint64 MaximumClosureBytes = 256ull * 1024 * 1024;
	}

	struct FStreamableAsyncLoader::FPackageRead::FReadState : std::enable_shared_from_this<FReadState>
	{
		std::vector<FPackageData> Sources;
		FAsyncPackageInputs Inputs;
		size_t Next = 0;
		uint64 RetainedBytes = 0;
		std::atomic_bool Cancelled = false;
		FThreadEvent Done;

		auto QueueNext() -> void
		{
			require(GetAsyncFileIOThreadPool().Enqueue("Asset.PackageRead", [Self = shared_from_this()] { Self->ReadNext(); }));
		}

		auto ReadNext() noexcept -> void
		{
			// One active file per closure keeps both open handles and the byte budget bounded.
			while (!Cancelled.load() && Next < Sources.size())
			{
				const auto& Source = Sources[Next++];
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
				{
					Input.Result = std::unexpected(AssetPrivate::MakePackageFileReadError(Source.PackagePath,
						Input.PhysicalPath, Error, Error.message()));
					continue;
				}
				if (Size > MaximumClosureBytes - RetainedBytes)
				{
					Input.Result = std::unexpected(UnifiedError::FError{AssetLoadErrors::InUse, "Async package closure exceeds the 256 MiB read budget."});
					continue;
				}
				auto File = IPlatformFile::GetPlatformPhysical().OpenAsyncRead(Input.PhysicalPath,
					IPlatformFile::EOpenReadFlags::AllowWrite | IPlatformFile::EOpenReadFlags::AllowDelete);
				if (!File)
				{
					Input.Result = std::unexpected(AssetPrivate::MakePackageFileReadError(Source.PackagePath,
						Input.PhysicalPath, File.error().NativeError, File.error().GetMessage()));
					continue;
				}
				(*File)->ReadRequest(0, static_cast<int64>(Size), EQueuedWorkPriority::Normal,
					[Self = shared_from_this(), &Source, &Input, Size](bool, IAsyncReadRequest* Request) noexcept {
						auto Loaded = Request->GetReadResults();
						std::error_code SizeError;
						const auto CurrentSize = std::filesystem::file_size(Input.PhysicalPath, SizeError);
						if (SizeError)
							Input.Result = std::unexpected(AssetPrivate::MakePackageFileReadError(Source.PackagePath,
								Input.PhysicalPath, SizeError, SizeError.message()));
						else if (CurrentSize != Size)
							Input.Result = std::unexpected(UnifiedError::FError{AssetLoadErrors::StaleData, "Package size changed during async read."});
						else if (!Loaded)
							Input.Result = std::unexpected(AssetPrivate::MakePackageFileReadError(Source.PackagePath,
								Input.PhysicalPath, Loaded.error().NativeError, Loaded.error().GetMessage()));
						else
						{
							Input.Bytes = std::move(*Loaded);
							Self->RetainedBytes += Input.Bytes.GetSize();
							auto BulkSize = AssetPrivate::ReadPackageBulkSize(Source.PackagePath, Input.PhysicalPath);
							if (BulkSize) Input.BulkBytes = *BulkSize;
							else Input.Result = std::unexpected(std::move(BulkSize.error()));
						}
						Self->QueueNext();
					});
				return;
			}
			Done.Trigger();
		}
	};

	auto FStreamableAsyncLoader::StartPackageRead(const FPackagePath& Root)
		-> std::expected<FPackageRead, UnifiedError::FError>
	{
		if (!IsTaskSchedulerRunning())
			return std::unexpected(UnifiedError::FError{AssetLoadErrors::InUse, "Async loading requires a running task scheduler."});
		FPackageRead Read;
		Read.CatalogRevision = GetAssetCatalogRevision();
		Read.State = std::make_shared<FPackageRead::FReadState>();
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
			Read.State->Sources.push_back(*Entry);
		}
		Read.State->QueueNext();
		return Read;
	}

	auto FStreamableAsyncLoader::FPackageRead::IsReady() const -> bool { return State->Done.IsTriggered(); }
	auto FStreamableAsyncLoader::FPackageRead::IsCanceled() const -> bool { return State->Cancelled.load(); }
	auto FStreamableAsyncLoader::FPackageRead::Wait() const -> void { State->Done.Wait(); }

	auto FStreamableAsyncLoader::FPackageRead::Cancel() -> void
	{
		State->Cancelled.store(true);
		ResidentDependencyPins.clear();
	}

	auto FStreamableAsyncLoader::FPackageRead::TakeInputs() -> std::expected<FAsyncPackageInputs, UnifiedError::FError>
	{
		if (CatalogRevision != GetAssetCatalogRevision())
			return std::unexpected(UnifiedError::FError{AssetLoadErrors::StaleData,
				"Asset catalog changed during async loading; retry the request."});
		Wait();
		return std::move(State->Inputs);
	}
}
