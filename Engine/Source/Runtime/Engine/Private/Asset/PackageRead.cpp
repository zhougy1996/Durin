#include "PackageRead.h"
#include "Logging/LogMacros.h"
#include "Asset/Load.h"
#include "Asset/LoadErrors.h"
#include "AssetRegistry/Catalog.h"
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

	auto FPackagePreparation::Prepare(const FPackagePath& Path, uint64 MaximumBytes, bool bCooked,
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
				.PhysicalBulkBytes = BulkStamp.Size, .bResourceBackedBulk = true, .bCooked = bCooked,
				.MainDigest = Digest, .PhysicalPath = File};
			if (auto Result = TaggedPackage::DecodeLinker(Context, *Tables); !Result) return Result;
		}
		if (Canceled.load()) return {};
		const uint64 Retained = DecodedStorage(*Tables);
		if (BulkStamp.Size)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Asset.ValidateBulk");
			const auto& Summary = Tables->Metadata.Summary;
			const auto Entries = TaggedPackage::CollectBulkEntries(*Tables);
			if (!Budget->Resize(Charge, Retained + Storage(Entries) + PackageValidationScratchBytes, Limit.load()))
				return std::unexpected(BudgetError());
			auto Valid = FValidatedLoosePackage::Prepare(File, {Summary.BulkDataSize, Summary.BulkDataHash}, Entries);
			if (!Valid)
				return std::unexpected(UnifiedError::FError{PackageReadErrors::CorruptFile,
					FormatPackageResourceRegistrationError(Valid.error())});
			Bulk.emplace(std::move(*Valid));
			if (Hooks.AfterBulkValidation) Hooks.AfterBulkValidation(Path);
		}
		if (!Budget->Resize(Charge, Retained, Limit.load())) return std::unexpected(BudgetError());
		return CheckGeneration();
	}

	auto FPackagePipeline::Acquire(const FPackagePath& Path, uint64 Revision) -> std::shared_ptr<FInFlightPackage>
	{
		auto& Slot = Table[Path];
		auto Flight = Slot.lock();
		if (!Flight || Flight->Revision != Revision)
		{
			Flight = std::make_shared<FInFlightPackage>();
			Flight->Revision = Revision;
			Flight->ExecutionId = NextExecutionId++;
			Slot = Flight;
		}
		return Flight;
	}

	auto FPackagePipeline::Forget(const FPackagePath& Path, const std::shared_ptr<FInFlightPackage>& Flight) -> void
	{
		if (Flight.use_count() != 1) return;
		// Keep the private graph alive on the owner without blocking cancellation.
		// A new interest can still join this exact revision through Table.
		if (!Flight->CanAdvance())
		{
			Retiring.emplace_back(Path, Flight);
			return;
		}
		auto It = Table.find(Path);
		if (It != Table.end() && It->second.lock() == Flight) Table.erase(It);
	}

	auto FPackagePipeline::Reap() -> void
	{
		Progress->Reset();
		std::erase_if(Retiring, [this](const auto& Entry) {
			const auto& [Path, Flight] = Entry;
			if (!Flight->CanAdvance()) return false;
			Forget(Path, Flight);
			return true;
		});
		std::erase_if(Running, [](const auto& Work) { return Work->Done.IsTriggered(); });
	}

	auto FPackagePipeline::Drain() -> void
	{
		for (const auto& Work : Running) Work->Done.Wait();
		Running.clear();
		Retiring.clear();
	}

	static auto ReadPriority(int32 Priority) -> EQueuedWorkPriority
	{
		if (Priority > 0) return EQueuedWorkPriority::High;
		return Priority < 0 ? EQueuedWorkPriority::Low : EQueuedWorkPriority::Normal;
	}

	auto FInFlightPackage::RaisePriority(int32 NewPriority) -> void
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
			if (!Canceled.load()) Result = Prepare(PackagePath, FileSize, bCookedInput, Callbacks);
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

	auto FPackagePipeline::Start(const FPackagePath& Path, FInFlightPackage& Flight, bool bBlocking,
		EDemand Demand) -> bool
	{
		const bool bPrediction = Demand == EDemand::Prediction;
		if (Flight.Work || Flight.Failure || !Flight.PublishedPins.empty()) return true;
		// Predictions cannot occupy the last demand slot. Background work
		// cannot occupy the last slot reserved for a targeted flush.
		const size_t Limit = MaxOutstanding - (bBlocking ? 0 : 1) - (bPrediction ? 1 : 0);
		if (Running.size() >= Limit) return false;
		const auto Entry = FindPackageExact(Path);
		if (!Entry || Entry.Revision != Flight.Revision)
		{
			if (!bPrediction) Flight.Failure.emplace(AssetLoadErrors::StaleData, "Package left the catalog.");
			return !bPrediction;
		}
		auto Work = MakeRefCount<FPackagePreparation>(Budget, Entry->PhysicalPath);
		Work->Limit = bBlocking && !bPrediction ? FPackageReadBudget::FlushLimit : PreparationHooks.BackgroundLimit;
		const uint64 Size = Entry->FileSize;
		if (Size > ObjectPackage::DastMaximumPackageBytes ||
			!Budget->Resize(Work->Charge, Size + AssetPrivate::PackageValidationScratchBytes, Work->Limit.load()))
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

	FPackageSchedule::FPackageSchedule(FPackagePipeline& Pipeline, const FPackagePath& Root, uint64 RequestId,
		int32 Priority, bool bBlocking)
		: Pipeline(Pipeline), Root(Root), RequestId(RequestId), CatalogRevision(GetAssetCatalogRevision()),
		  Priority(Priority), bBlocking(bBlocking)
	{
		Require(Interest(Root));
		Fill();
		if (bBlocking) return;
		// A single level of hints is enough to overlap the root with initial reads.
		// The decoded import table alone can promote a hint to a required edge.
		if (auto Entry = FindPackageExact(Root))
		{
			bool bSpace = true;
			for (const auto& Path : Entry->Dependencies)
			{
				if (!bSpace && !FindResidentPackage(Path)) continue;
				auto& Node = Interest(Path);
				if (bSpace) bSpace = Pipeline.Start(Path, *Node.Flight, bBlocking, FPackagePipeline::EDemand::Prediction);
			}
		}
	}

	FPackageSchedule::~FPackageSchedule()
	{
		if (Profiling::AreStartupDiagnosticsEnabled() && Nodes.size() > 1)
			DURIN_DEBUG_CATEGORY("AssetLoad", "Package graph request={} root={} nodes={} pipeline_peak_bytes={}",
				RequestId, Root.GetView(), Nodes.size(), Pipeline.GetPeakReadBytes());
		for (const auto& [Path, Node] : Nodes) Pipeline.Forget(Path, Node.Flight);
		Nodes.clear();
		Pipeline.Reap();
	}

	auto FPackageSchedule::RaisePriority(int32 NewPriority) -> void
	{
		if (NewPriority <= Priority) return;
		Priority = NewPriority;
		// Every required node belongs to this root's transitive closure.
		// Shared executions retain the highest demand until retirement.
		for (const auto& [Path, Node] : Nodes)
			if (Node.State != FNode::EState::Predicted) Node.Flight->RaisePriority(Priority);
	}

	auto FPackageSchedule::Promote() -> void
	{
		bBlocking = true;
		RaisePriority(std::numeric_limits<int32>::max());
		for (const auto& [Path, Node] : Nodes)
			if (Node.State != FNode::EState::Predicted && Node.Flight->Work) Node.Flight->Work->Limit = FPackageReadBudget::FlushLimit;
	}

	auto FPackageSchedule::Wait() -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Asset.WaitForPreparation");
		DURIN_PROFILE_CPU_ZONE_TEXT(std::format("request={}", RequestId));
		Pipeline.Progress->Wait();
	}

	auto FPackageSchedule::Interest(const FPackagePath& Path) -> FNode&
	{
		auto [It, New] = Nodes.try_emplace(Path);
		auto& Node = It->second;
		if (!New) return Node;
		Node.Path = Path;
		Node.Flight = Pipeline.Acquire(Path, CatalogRevision);
		auto& Flight = *Node.Flight;
		if (Flight.PublishedPins.empty())
			if (auto* Resident = FindResidentPackage(Path); Resident && Resident->IsFullyLoaded())
				for (auto* Object : GDObjectArray.GetObjectHierarchy(Resident, EObjectQueryScope::LiveOnly))
					Flight.PublishedPins.emplace_back(Object);
		DURIN_PROFILE_CPU_ZONE_NAMED("Asset.PackageInterest");
		DURIN_PROFILE_CPU_ZONE_TEXT(std::format("request={} execution={} revision={} {}", RequestId,
			Flight.ExecutionId, CatalogRevision, Path.GetView()));
		return Node;
	}

	auto FPackageSchedule::Require(FNode& Node) -> void
	{
		if (Node.State != FNode::EState::Predicted) return;
		Node.Flight->RaisePriority(Priority);
		if (bBlocking && Node.Flight->Work) Node.Flight->Work->Limit = FPackageReadBudget::FlushLimit;
		Node.State = FNode::EState::Queued;
		Pending.push_back(&Node);
	}

	auto FPackageSchedule::Fill() -> void
	{
		Pipeline.Reap();
		while (!Pending.empty())
		{
			auto* Node = Pending.front();
			const auto Demand = Reading.empty() && Ready.empty() && Applying.empty()
				? FPackagePipeline::EDemand::Required : FPackagePipeline::EDemand::Deferrable;
			if (!Pipeline.Start(Node->Path, *Node->Flight, bBlocking, Demand)) break;
			Reading.push_back(Node);
			Pending.pop_front();
		}
	}

	auto FPackageSchedule::NextSummary() -> FNode*
	{
		Fill();
		for (auto It = Reading.begin(); It != Reading.end(); ++It)
		{
			auto* Node = *It;
			const auto& Work = Node->Flight->Work;
			if (Work && !Work->Done.IsTriggered()) continue;
			Reading.erase(It);
			return Node;
		}
		return nullptr;
	}

	auto FPackageSchedule::Discover(FNode& Node) -> void
	{
		Node.State = FNode::EState::Prepared;
		for (const auto& Path : Node.Flight->Dependencies)
		{
			auto& Child = Interest(Path);
			if (Child.State == FNode::EState::Published) continue;
			if (Child.State == FNode::EState::Prepared) bHasNonTreeEdge = bCheckCycles = true;
			Require(Child);
			Child.Parents.push_back(&Node);
			++Node.Remaining;
		}
		if (Node.Path == Root)
		{
			// Only the root predicts. Drop unused hints before admitting further
			// demand so their decoded tables cannot starve required imports.
			std::erase_if(Nodes, [&](const auto& Pair) {
				if (Pair.second.State != FNode::EState::Predicted) return false;
				Pipeline.Forget(Pair.first, Pair.second.Flight);
				return true;
			});
		}
		if (!Node.Remaining) Ready.push_back(&Node);
		Fill();
	}

	auto FPackageSchedule::Publish(FNode& Node) -> void
	{
		Node.State = FNode::EState::Published;
		if (bHasNonTreeEdge && !Node.Parents.empty()) bCheckCycles = true;
		for (auto* Parent : Node.Parents)
			if (Parent->State != FNode::EState::Published && --Parent->Remaining == 0)
				Ready.push_back(Parent);
	}

	auto FPackageSchedule::NextComponent() -> std::vector<FVertex>
	{
		while (!Ready.empty())
		{
			auto* Node = Ready.front();
			Ready.pop_front();
			if (Node->State != FNode::EState::Published)
				return {{Node->Path, 0, Node->Flight.get()}};
		}
		if (!bCheckCycles && (!Reading.empty() || !Pending.empty() || !Applying.empty())) return {};
		bCheckCycles = false;
		// Search only when a non-tree edge was discovered and no leaf is ready.
		// Unknown summaries are barriers, never members of a runnable component.
		FPackageLoadGraph Search(Root);
		while (!Search.IsComplete())
		{
			auto& Vertex = Search.Current();
			auto& Node = Nodes.at(Vertex.Path);
			if (Node.State == FNode::EState::Prepared)
			{
				Vertex.Flight = Node.Flight.get();
				if (Vertex.NextImport < Node.Flight->Dependencies.size())
				{
					Search.Visit(Node.Flight->Dependencies[Vertex.NextImport++]);
					continue;
				}
				const auto Group = Search.ReadyComponent();
				if (!Group.empty())
				{
					std::unordered_set<FPackagePath> Members;
					for (const auto& Member : Group) Members.insert(Member.Path);
					bool bReady = true;
					for (const auto& Member : Group)
						for (const auto& Path : Member.Flight->Dependencies)
							if (!Members.contains(Path) && Nodes.at(Path).State != FNode::EState::Published)
								bReady = false;
					if (bReady) return {Group.begin(), Group.end()};
				}
			}
			Search.FinishVertex();
		}
		return {};
	}
}
