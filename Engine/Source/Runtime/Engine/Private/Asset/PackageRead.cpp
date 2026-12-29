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
		AssetPrivate::FPreparationTestHooks PreparationHooks;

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

		auto Storage(const auto& Values) -> uint64
		{
			return Values.capacity() * sizeof(typename std::decay_t<decltype(Values)>::value_type);
		}

		auto ValueStorage(const ObjectPackage::FSerializedValue& Value) -> uint64
		{
			uint64 Bytes = Value.Text.capacity() + Value.Bytes.capacity() + Storage(Value.ComponentBits)
				+ Storage(Value.Elements) + Storage(Value.Properties);
			for (const auto& Element : Value.Elements) Bytes += ValueStorage(Element);
			for (const auto& Tag : Value.Properties)
				Bytes += Tag.DeclaringType.capacity() + Tag.FieldName.capacity() + ValueStorage(Tag.Value);
			return Bytes;
		}

		auto DecodedStorage(const ObjectPackage::FLinkerTables& Tables) -> uint64
		{
			const auto& Data = Tables.Metadata;
			uint64 Bytes = sizeof(Tables) + Storage(Tables.Names) + Storage(Tables.Imports) + Storage(Tables.Exports)
				+ Storage(Data.TopLevelAssets) + Storage(Data.CustomVersions) + Storage(Data.HardPackageDependencies)
				+ Storage(Data.SoftPackageDependencies) + Storage(Data.BuildPackageDependencies)
				+ Storage(Data.ExportClasses) + Storage(Data.SearchableNames);
			for (const auto& Name : Tables.Names) Bytes += Name.capacity();
			for (const auto& Name : Data.ExportClasses) Bytes += Name.capacity();
			for (const auto& Name : Data.SearchableNames) Bytes += Name.capacity();
			for (const auto& Asset : Data.TopLevelAssets)
			{
				Bytes += Asset.AssetClassName.capacity() + Storage(Asset.AssetBundleData.Bundles);
				for (const auto& Bundle : Asset.AssetBundleData.Bundles) Bytes += Storage(Bundle.BundleAssets);
				for (const auto& Pair : Asset.TagsAndValues) Bytes += sizeof(Pair) + Pair.second.capacity();
			}
			for (const auto& Import : Tables.Imports) Bytes += Import.ClassName.capacity();
			for (const auto& Export : Tables.Exports)
			{
				Bytes += Export.ObjectName.capacity() + Export.ClassName.capacity() + Storage(Export.Properties);
				for (const auto& Tag : Export.Properties)
					Bytes += Tag.DeclaringType.capacity() + Tag.FieldName.capacity() + ValueStorage(Tag.Value);
			}
#if DURIN_WITH_EDITORONLY_DATA
			for (const auto& Pair : Tables.Thumbnails)
				Bytes += sizeof(Pair) + Pair.first.capacity() + Pair.second.CompressedImageData.capacity();
#endif
			return Bytes;
		}

		auto BudgetError() -> UnifiedError::FError
		{
			return UnifiedError::FError{AssetLoadErrors::InUse, "Package preparation exceeds the retained byte budget."};
		}
	}

	auto AssetPrivate::SetPreparationHooksForTests(FPreparationTestHooks Hooks) -> void
	{
		PreparationHooks = std::move(Hooks);
	}

	auto FPackagePreparation::ReleaseStorage() -> void
	{
		Tables.reset();
		Bulk.reset();
		if (Charge) Budget->Resize(Charge, 0, 0);
	}

	auto FPackagePreparation::CheckGeneration() const -> FResult
	{
		if (Stamp(File) != MainStamp || Stamp(PackageFiles::Bulk(File), true) != BulkStamp)
			return std::unexpected(UnifiedError::FError{AssetLoadErrors::StaleData, "Package generation changed during preparation."});
		return {};
	}

	auto FPackagePreparation::Prepare(const FPackagePath& Path, uint64 MaximumBytes,
		const AssetPrivate::FPreparationTestHooks& Hooks) -> FResult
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
		if (Hooks.BeforeRead) Hooks.BeforeRead(Path);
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
			Tables = std::make_unique<ObjectPackage::FLinkerTables>();
			const FAssetPackageReadContext Context{.PackageBytes = *Loaded, .PackagePath = Path,
				.PhysicalBulkBytes = BulkStamp.Size, .bResourceBackedBulk = true,
				.PhysicalPath = File, .OutBulkEntries = BulkStamp.Size ? &DecodedEntries : nullptr};
			if (auto Result = TaggedPackage::DecodeLinker(Context, *Tables); !Result) return Result;
		}
		if (Canceled.load()) return {};
		const uint64 Retained = DecodedStorage(*Tables);
		if (BulkStamp.Size)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Asset.BindBulkMetadata");
			const auto Entries = std::move(DecodedEntries);
			const auto& Summary = Tables->Metadata.Summary;
			if (!Budget->Resize(Charge, Retained + Storage(Entries), Limit.load()))
				return std::unexpected(BudgetError());
			auto Binding = FLoosePackageBinding::Prepare(File,
				{.Extent = Summary.BulkDataSize, .Digest = Summary.BulkDataHash, .bCooked = Summary.bCooked}, Entries, Lease);
			if (!Binding)
				return std::unexpected(UnifiedError::FError{PackageReadErrors::CorruptFile,
					FormatPackageResourceRegistrationError(Binding.error())});
			Bulk.emplace(std::move(*Binding));
			if (Hooks.AfterBulkBinding) Hooks.AfterBulkBinding(Path);
		}
		if (!Budget->Resize(Charge, Retained, Limit.load())) return std::unexpected(BudgetError());
		return CheckGeneration();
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
			DURIN_DEBUG_CATEGORY("AssetLoad", "pipeline_peak_bytes={}", Budget->GetPeakBytes());
	}

	static auto ReadPriority(int32 Priority) -> EQueuedWorkPriority
	{
		if (Priority > 0) return EQueuedWorkPriority::High;
		return Priority < 0 ? EQueuedWorkPriority::Low : EQueuedWorkPriority::Normal;
	}

	auto FAssetPackageState::RaisePriority(int32 NewPriority, bool bBlocking) -> void
	{
		if (bBlocking && Work) Work->Limit = FPackageReadBudget::FlushLimit;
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
			if (!Canceled.load()) Result = Prepare(PackagePath, FileSize, Callbacks);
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

	auto FPackageReads::Start(FAsyncPackage& Flight, bool bBlocking, EDemand Demand,
		const std::shared_ptr<FThreadEvent>& Progress) -> bool
	{
		const auto& Path = Flight.Path;
		const bool bPrediction = Demand == EDemand::Prediction;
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
		const size_t Limit = MaxOutstanding - (bBlocking ? 0 : 1) - (bPrediction ? 1 : 0);
		if (Running.size() >= Limit) return false;
		const auto Entry = FindPackageReadInfo(Path);
		if (!Entry)
		{
			if (!bPrediction)
				Flight.Failure.emplace(Flight.RootCount ? AssetLoadErrors::NotFound : AssetLoadErrors::MissingDependency,
					"Package left the catalog.");
			return !bPrediction;
		}
		auto Work = MakeRefCount<FPackagePreparation>(Budget, Entry->PhysicalPath);
		Work->Limit = bBlocking && !bPrediction ? FPackageReadBudget::FlushLimit : PreparationHooks.BackgroundLimit;
		const uint64 Size = Entry->FileSize;
		if (Size > ObjectPackage::DastMaximumPackageBytes ||
			!Budget->Resize(Work->Charge, Size, Work->Limit.load()))
		{
			if (Demand != EDemand::Required || !Running.empty()) return false;
			Flight.Failure = BudgetError();
			return true;
		}
		Work->PackagePath = Path;
		Work->ExecutionId = Flight.ExecutionId;
		Work->FileSize = Size;
		Work->bCookedInput = GetAssetRuntimeConfiguration().IsCooked();
		Work->Callbacks = PreparationHooks;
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
		if (Root.State != EState::Reading) return Id;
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
					Space = Reads.Start(Child, false, FPackageReads::EDemand::Prediction, Progress);
			}
		}
		return Id;
	}

	auto FAssetPackageLoader::Fill() -> void
	{
		while (auto* Node = Take(Pending, [](auto*) { return true; }))
		{
			const auto InScope = [this](auto* Item) { return Eligible(*Item); };
			const auto Demand = std::ranges::none_of(Reading, InScope) && std::ranges::none_of(Ready, InScope)
				? FPackageReads::EDemand::Required : FPackageReads::EDemand::Deferrable;
			if (!Reads.Start(*Node, FlushId != 0, Demand, Progress))
			{
				Pending.insert(Pending.begin(), Node);
				break;
			}
			Node->State = EState::Reading;
			Reading.push_back(Node);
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
