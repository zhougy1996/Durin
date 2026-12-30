#include "PackageRead.h"
#include "Logging/LogMacros.h"
#include "Asset/Load.h"
#include "Asset/LoadErrors.h"
#include "AssetRegistry/PackageReadInfo.h"
#include "AssetPackageFileRead.h"
#include "AssetPackageTaggedCodec.h"
#include "DObject/DObjectArray.h"
#include "DObject/Package.h"
#include "Async/AsyncFileHandle.h"
#include "Threading/QueuedThreadPool.h"
#include "Misc/FileHelper.h"
#include "Profiling/Profiling.h"

namespace Durin
{
	namespace
	{
		std::shared_ptr<const AssetPrivate::FPreparationTestHooks> PreparationHooks;

		auto Stamp(const std::filesystem::path& File, bool bOptional = false)
			-> std::expected<FPackageFileStamp, std::error_code>
		{
			std::error_code Error;
			const auto Size = std::filesystem::file_size(File, Error);
			if (bOptional && Error == std::errc::no_such_file_or_directory) return FPackageFileStamp{};
			if (Error) return std::unexpected(Error);
			const auto Modified = std::filesystem::last_write_time(File, Error);
			if (Error) return std::unexpected(Error);
			return FPackageFileStamp{Size, Modified};
		}
	}

	auto AssetPrivate::SetPreparationHooksForTests(FPreparationTestHooks Hooks) -> void
	{
		PreparationHooks = Hooks.BeforeRead || Hooks.AfterBulkBinding
			? std::make_shared<const FPreparationTestHooks>(std::move(Hooks)) : nullptr;
	}

	auto FPackagePreparation::ReleaseStorage() -> void
	{
		Image.reset();
		Bulk.reset();
		// A completed work node can outlive publication and an immediate resave.
		Lease.reset();
		if (Charge) Memory->Update(Charge, 0);
	}

	auto FPackagePreparation::CheckGeneration() const -> FResult
	{
		if (Stamp(File) != MainStamp || Stamp(PackageFiles::Bulk(File), true) != BulkStamp)
			return std::unexpected(UnifiedError::FError{AssetLoadErrors::StaleData, "Package generation changed during preparation."});
		return {};
	}

	auto FPackagePreparation::Prepare(const FPackagePath& Path, uint64 MaximumBytes) -> FResult
	{
		using namespace AssetPrivate;
		Lease = FPackageFileAccess::TryReadPackage(File);
		if (!Lease)
			return std::unexpected(UnifiedError::FError{AssetLoadErrors::InUse, "Package output is being written."});
		const auto Main = Stamp(File);
		if (!Main) return std::unexpected(MakePackageFileReadError(Path, File, Main.error(), Main.error().message()));
		MainStamp = *Main;
		const auto Segment = Stamp(PackageFiles::Bulk(File), true);
		if (!Segment) return std::unexpected(MakePackageFileReadError(Path, File, Segment.error(), Segment.error().message()));
		BulkStamp = *Segment;
		if (TestHooks && TestHooks->BeforeRead) TestHooks->BeforeRead(Path);
		uint64 Retained = 0;
		std::vector<FPackageBulkDataEntry> DecodedEntries;
		{
			auto Loaded = FFileHelper::LoadFileToArray(File, {.MaximumBytes = MaximumBytes});
			if (!Loaded)
			{
				if (Loaded.error().NativeError == std::errc::file_too_large)
					return std::unexpected(UnifiedError::FError{AssetLoadErrors::StaleData, "Package grew beyond its catalog size."});
				return std::unexpected(MakePackageFileReadError(Path, File,
					Loaded.error().NativeError, Loaded.error().GetMessage()));
			}
			if (MainStamp.Size != Loaded->size())
				return std::unexpected(UnifiedError::FError{AssetLoadErrors::StaleData, "Package size changed during read."});
			if (Canceled.load()) return {};
			DURIN_PROFILE_CPU_ZONE_NAMED("Asset.DecodePackage");
			Digest = FXxHash128::HashBuffer(*Loaded);
			Image = std::make_unique<ObjectPackage::FPackageLoadImage>();
			const FAssetPackageReadContext Context{.PackagePath = Path,
				.PhysicalBulkBytes = BulkStamp.Size, .bResourceBackedBulk = true,
				.PhysicalPath = File, .OutBulkEntries = BulkStamp.Size ? &DecodedEntries : nullptr,
				.OutRetainedBytes = &Retained};
			if (auto Result = TaggedPackage::ReadLoadImage(FSharedByteBuffer::Take(std::move(*Loaded)), Context, *Image); !Result) return Result;
		}
		if (Canceled.load()) return {};
		if (BulkStamp.Size)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Asset.BindBulkMetadata");
			const auto Entries = std::move(DecodedEntries);
			const auto& Summary = Image->Tables.Metadata.Summary;
			Memory->Update(Charge, Retained + Entries.capacity() * sizeof(FPackageBulkDataEntry));
			auto Binding = FLoosePackageBinding::Prepare(File,
				{.Extent = Summary.BulkDataSize, .Digest = Summary.BulkDataHash, .bCooked = Summary.bCooked}, Entries, Lease);
			if (!Binding)
				return std::unexpected(UnifiedError::FError{PackageReadErrors::CorruptFile,
					FormatPackageResourceRegistrationError(Binding.error())});
			Bulk.emplace(std::move(*Binding));
			if (TestHooks && TestHooks->AfterBulkBinding) TestHooks->AfterBulkBinding(Path, Charge);
		}
		Memory->Update(Charge, Retained);
		return {};
	}

	auto FPackageReads::Reap() -> void
	{
		std::erase_if(Running, [](const auto& Work) { return Work->Done.IsTriggered(); });
	}

	auto FPackageReads::Drain() -> void
	{
		for (const auto& Work : Running) Work->Done.Wait();
		Running.clear();
		if (Profiling::AreStartupDiagnosticsEnabled())
			DURIN_DEBUG("[AssetLoad] pipeline_peak_bytes={}", Memory->GetPeakBytes());
	}

	static auto ReadPriority(int32 Priority) -> EQueuedWorkPriority
	{
		if (Priority > 0) return EQueuedWorkPriority::High;
		return Priority < 0 ? EQueuedWorkPriority::Low : EQueuedWorkPriority::Normal;
	}

	auto FAssetPackageState::RaisePriority(int32 NewPriority) -> void
	{
		if (NewPriority <= Priority) return;
		Priority = NewPriority;
		if (Work && !Work->Done.IsTriggered())
			GetAsyncFileIOThreadPool().SetPriorityNode(Work, ReadPriority(Priority));
	}

	auto FPackagePreparation::Execute() -> void
	{
		try
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Asset.PackageIO");
			DURIN_PROFILE_CPU_ZONE_TEXT(std::format("execution={} main_bytes={} lane={} queue_us={} {}", ExecutionId, FileSize,
				static_cast<int>(QueuePriority.load()),
				std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - Queued).count(),
				PackagePath.GetView()));
			if (!Canceled.load()) Result = Prepare(PackagePath, FileSize);
		}
		catch (...)
		{
			Result = std::unexpected(UnifiedError::FError{PackageReadErrors::IoError, "Package preparation threw an exception."});
		}
		if (!Result || Canceled.load()) ReleaseStorage();
		Done.Trigger();
		Progress->Trigger();
	}

	auto FPackagePreparation::Discard() -> void
	{
		Result = std::unexpected(UnifiedError::FError{AssetLoadErrors::Cancelled, "File pool discarded package preparation."});
		ReleaseStorage();
		Done.Trigger();
		Progress->Trigger();
	}

	auto FPackageReads::Start(FAsyncPackage& Flight, EReadKind Kind,
		const std::shared_ptr<FThreadEvent>& Progress, std::vector<FPackagePath>* CookedImports) -> bool
	{
		const auto& Path = Flight.Path;
		const bool bPrediction = Kind == EReadKind::Prediction;
		if (Flight.Failure || !Flight.PublishedPins.empty()) return true;
		if (Flight.Work)
		{
			if (bPrediction) return true;
			// Demand may promote an earlier speculative read. A remap invalidates
			// only that prediction. Running retains the worker until it signals.
			const auto Current = FindPackageReadInfo(Path);
			if (Current && Current->PhysicalPath == Flight.Work->File && Current->FileSize == Flight.Work->FileSize)
				return true;
			Flight.Work->Canceled.store(true);
			Flight.Work = nullptr;
		}
		// Predictions cannot occupy the last demand slot. Background work
		// cannot occupy the last slot reserved for a targeted flush.
		const size_t Limit = MaxOutstanding - (Kind == EReadKind::Flush ? 0 : 1) - (bPrediction ? 1 : 0);
		if (Running.size() >= Limit) return false;
		const bool Cooked = GetAssetRuntimeConfiguration().IsCooked();
		const auto Entry = FindPackageReadInfo(Path, Cooked ? CookedImports : nullptr);
		if (!Entry)
		{
			if (!bPrediction)
				Flight.Failure.emplace(Flight.RootCount ? AssetLoadErrors::NotFound : AssetLoadErrors::MissingDependency,
					"Package left the catalog.");
			return !bPrediction;
		}
		const uint64 Size = Entry->FileSize;
		if (Size > ObjectPackage::DastMaximumPackageBytes)
		{
			if (!bPrediction)
				Flight.Failure.emplace(PackageReadErrors::CorruptFile, "Package exceeds the DAST main file size limit.");
			return !bPrediction;
		}
		auto Work = MakeRefCount<FPackagePreparation>(Memory, Entry->PhysicalPath);
		Memory->Update(Work->Charge, Size);
		Work->PackagePath = Path;
		Work->ExecutionId = Flight.ExecutionId;
		Work->FileSize = Size;
		Work->bCookedInput = Cooked;
		Work->TestHooks = PreparationHooks;
		Work->Progress = Progress;
		Running.push_back(Work);
		Flight.Work = Work;
		if (!GetAsyncFileIOThreadPool().EnqueueNode(Work, ReadPriority(Flight.Priority))) Work->Discard();
		return true;
	}


	auto FAssetPackageState::PinResident(const FPackagePath& Path) -> void
	{
		if (auto* Resident = FindResidentPackage(Path); Resident && Resident->IsFullyLoaded())
			for (auto* Object : GDObjectArray.GetObjectHierarchy(Resident, EObjectQueryScope::LiveOnly))
				PublishedPins.emplace_back(Object);
	}

	auto FAssetPackageLoader::Submit(const FPackagePath& Path, int32 Priority, bool bSync) -> std::expected<uint64, UnifiedError::FError>
	{
		const auto Id = NextRequestId++;
		auto Attached = Attach(Id, Path, Priority);
		if (!Attached) return std::unexpected(std::move(Attached.error()));
		auto& Root = **Attached;
		DURIN_PROFILE_CPU_ZONE_NAMED("Asset.PackageInterest");
		DURIN_PROFILE_CPU_ZONE_TEXT(std::format("request={} execution={}", Id, Root.ExecutionId));
		if (bSync || Root.RootCount > 1 || Root.State != EState::Pending) return Id;
		Fill();
		if (Root.State != EState::Reading || GetAssetRuntimeConfiguration().IsCooked()) return Id;
		// Pin resident hints until admission. Speculative reads never gate readiness.
		std::vector<FPackagePath> Hints;
		if (FindPackageReadInfo(Path, &Hints))
		{
			bool Space = true;
			for (const auto& Hint : Hints)
			{
				if (!Space && !FindResidentPackage(Hint)) continue;
				auto Predicted = FindOrInsert(Hint, Hint.GetPackageId());
				if (!Predicted) continue;
				auto& Child = **Predicted;
				Root.Predictions.push_back(&Child);
				if (Space && Child.State == EState::Predicted)
					Space = Reads.Start(Child, FPackageReads::EReadKind::Prediction, Progress);
			}
		}
		return Id;
	}

	auto FAssetPackageLoader::Fill() -> void
	{
		while (auto* Node = Take(Pending, [](auto*) { return true; }))
		{
			const auto Kind = FlushId ? FPackageReads::EReadKind::Flush : FPackageReads::EReadKind::Background;
			std::vector<FPackagePath> CookedImports;
			if (!Reads.Start(*Node, Kind, Progress, &CookedImports))
			{
				Pending.insert(Pending.begin(), Node);
				break;
			}
			Node->State = EState::Reading;
			Reading.push_back(Node);
			// CookedRegistry carries the package projection of the export directory.
			// Require children on this same queue, including during targeted flushes.
			if (!CookedImports.empty() && Node->Work)
			{
				std::ranges::sort(CookedImports);
				if (!LinkDependencies(*Node, CookedImports)) return;
			}
		}
	}

	auto FAssetPackageLoader::NextSummary() -> FAsyncPackage*
	{
		Fill();
		auto* Result = Take(Reading, [](auto* Node) { return !Node->Work || Node->Work->Done.IsTriggered(); });
		if (Result) Reads.Reap();
		return Result;
	}

	auto FAssetPackageLoader::Shutdown() -> void
	{
		Drain();
		Reads.Drain();
	}
}
