#pragma once

#include "CoreMinimal.h"
#include "DObject/AssetPath.h"
#include "DObject/PackageLinker.h"
#include "DObject/StrongObjectPtr.h"
#include "Misc/UnifiedError.h"
#include "Threading/ThreadEvent.h"
#include "Threading/Private/QueuedWorkNode.h"
#include "PackageLoadGraph.h"
#include "ValidatedLoosePackage.h"

namespace Durin
{
	namespace AssetPrivate { struct FLinkerEvents; }

	// One charge per physical execution, independent of the number of importers.
	class FPackageReadBudget
	{
	public:
		static constexpr uint64 BackgroundLimit = 256ull << 20;
		static constexpr uint64 FlushLimit = 2ull << 30;

		auto Resize(uint64& Charge, uint64 Bytes, uint64 Limit) -> bool
		{
			std::lock_guard Lock(Mutex);
			if (Bytes > Charge && (Bytes > Limit || Used - Charge > Limit - Bytes)) return false;
			Used = Used - Charge + Bytes;
			Peak = std::max(Peak, Used);
			Charge = Bytes;
			return true;
		}
		auto GetPeakBytes() -> uint64
		{
			std::lock_guard Lock(Mutex);
			return Peak;
		}
	private:
		std::mutex Mutex;
		uint64 Used = 0, Peak = 0;
	};

	namespace AssetPrivate
	{
		struct FPreparationTestHooks
		{
			std::function<void(const FPackagePath&)> BeforeRead;
			std::function<void(const FPackagePath&)> AfterBulkValidation;
			uint64 BackgroundLimit = FPackageReadBudget::BackgroundLimit;
		};
		// Installed on the owner thread and copied into newly dispatched work.
		ENGINE_API auto SetPreparationHooksForTests(FPreparationTestHooks Hooks) -> void;
	}

	struct FPackageFileStamp
	{
		uintmax_t Size = 0;
		std::filesystem::file_time_type Modified{};
		auto operator==(const FPackageFileStamp&) const -> bool = default;
	};

	// Only the worker writes the detached payload. Done transfers exclusive
	// ownership of the tables to the owner thread. No live object crosses lanes.
	struct FPackagePreparation final : Private::FQueuedWorkNode
	{
		FPackagePreparation(std::shared_ptr<FPackageReadBudget> Budget, std::string File)
			: Budget(std::move(Budget)), File(std::move(File)) {}
		~FPackagePreparation() override { ReleaseStorage(); }

		auto Execute() -> void override;
		auto Discard() -> void override;
		auto GetName() const -> const char* override { return "Asset.PackageRead"; }
		FPackagePath PackagePath;
		uint64 ExecutionId = 0;
		uint64 FileSize = 0;
		bool bCookedInput = false;
		AssetPrivate::FPreparationTestHooks Callbacks;
		std::shared_ptr<FThreadEvent> Progress;
		std::chrono::steady_clock::time_point Queued = std::chrono::steady_clock::now();

		using FResult = std::expected<void, UnifiedError::FError>;
		auto Prepare(const FPackagePath& Path, uint64 MaximumBytes, bool bCooked,
			const AssetPrivate::FPreparationTestHooks& Hooks) -> FResult;
		auto CheckGeneration() const -> FResult;
		auto ReleaseStorage() -> void;

		std::shared_ptr<FPackageReadBudget> Budget;
		uint64 Charge = 0;
		std::atomic<uint64> Limit = FPackageReadBudget::BackgroundLimit;
		std::string File;
		FPackageFileStamp MainStamp, BulkStamp;
		std::shared_ptr<FPackageFileAccess> Lease;
		std::optional<AssetPrivate::FValidatedLoosePackage> Bulk;
		FXxHash128 Digest{};
		std::unique_ptr<ObjectPackage::FLinkerTables> Tables;
		FResult Result;
		FThreadEvent Done;
		std::atomic_bool Canceled = false;
	};

	struct FPackageApplication;
	struct FInFlightPackage
	{
		uint64 Revision;
		uint64 ExecutionId;
		int32 Priority = std::numeric_limits<int32>::min();
		auto RaisePriority(int32 NewPriority) -> void;
		TRefCountPtr<FPackagePreparation> Work;
		std::shared_ptr<AssetPrivate::FLinkerEvents> Linker;
		std::shared_ptr<FPackageApplication> Application;
		std::vector<FPackagePath> Dependencies;
		std::vector<std::pair<FSoftObjectPath, FSoftObjectPath>> Imports;
		std::optional<UnifiedError::FError> Failure;
		std::vector<TStrongObjectPtr<DObject>> PublishedPins;
		auto CanAdvance() const -> bool;
		~FInFlightPackage() { if (Work) Work->Canceled.store(true); }
	};

	class FPackagePipeline
	{
	public:
		static constexpr size_t MaxOutstanding = 8;
		~FPackagePipeline() { Drain(); }
		auto GetPeakReadBytes() const -> uint64 { return Budget->GetPeakBytes(); }
		auto Acquire(const FPackagePath& Path, uint64 Revision) -> std::shared_ptr<FInFlightPackage>;
		enum class EDemand { Prediction, Deferrable, Required };
		auto Start(const FPackagePath& Path, FInFlightPackage& Flight, bool bBlocking, EDemand Demand) -> bool;
		auto Reap() -> void;
		auto Drain() -> void;
		auto Forget(const FPackagePath& Path, const std::shared_ptr<FInFlightPackage>& Flight) -> void;
		std::shared_ptr<FThreadEvent> Progress = std::make_shared<FThreadEvent>();
	private:
		std::shared_ptr<FPackageReadBudget> Budget = std::make_shared<FPackageReadBudget>();
		std::unordered_map<FPackagePath, std::weak_ptr<FInFlightPackage>> Table;
		std::vector<TRefCountPtr<FPackagePreparation>> Running;
		std::vector<std::pair<FPackagePath, std::shared_ptr<FInFlightPackage>>> Retiring;
		uint64 NextExecutionId = 1;
	};

	// Edges and consumer interest are request-local. The package work is shared.
	// Ordinary leaves enter Ready directly. Only cycles require a low-link search.
	class FPackageSchedule
	{
	public:
		using FVertex = FPackageLoadGraph::FVertex;
		FPackageSchedule(FPackagePipeline& Pipeline, const FPackagePath& Root, uint64 RequestId, int32 Priority, bool bBlocking);
		~FPackageSchedule();
		FPackageSchedule(const FPackageSchedule&) = delete;
		auto operator=(const FPackageSchedule&) -> FPackageSchedule& = delete;
		auto RaisePriority(int32 NewPriority) -> void;
		auto Promote() -> void;
		auto Wait() -> void;

	private:
		friend class FAssetLoadService;
		friend class FAssetLoadRequestService;
		struct FNode
		{
			FPackagePath Path;
			std::shared_ptr<FInFlightPackage> Flight;
			std::vector<FNode*> Parents;
			size_t Remaining = 0;
			enum class EState { Predicted, Queued, Prepared, Applying, Published } State = EState::Predicted;
		};
		auto Interest(const FPackagePath& Path) -> FNode&;
		auto Require(FNode& Node) -> void;
		auto Fill() -> void;
		auto NextSummary() -> FNode*;
		auto Discover(FNode& Node) -> void;
		auto Publish(FNode& Node) -> void;
		auto NextComponent() -> std::vector<FVertex>;
		FPackagePipeline& Pipeline;
		FPackagePath Root;
		uint64 RequestId;
		uint64 CatalogRevision;
		int32 Priority;
		bool bBlocking;
		bool bWaiting = false;
		bool bCheckCycles = false;
		bool bHasNonTreeEdge = false;
		std::unordered_map<FPackagePath, FNode> Nodes;
		std::deque<FNode*> Pending;
		std::vector<FNode*> Reading;
		std::deque<FNode*> Ready;
		std::deque<FNode*> Applying;
	};
}
