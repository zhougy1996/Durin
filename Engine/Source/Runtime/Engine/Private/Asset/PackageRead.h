#pragma once

#include "CoreMinimal.h"
#include "DObject/AssetPath.h"
#include "DObject/PackageLinker.h"
#include "DObject/StrongObjectPtr.h"
#include "Misc/UnifiedError.h"
#include "Threading/ThreadEvent.h"
#include "Threading/Private/QueuedWorkNode.h"
#include "DObject/Internal/AsyncPackageLoader.h"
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
		auto Prepare(const FPackagePath& Path, uint64 MaximumBytes,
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

	struct FPackageCandidate;
	struct FAssetPackageState
	{
		int32 Priority = std::numeric_limits<int32>::min();
		TRefCountPtr<FPackagePreparation> Work;
		std::shared_ptr<FPackageCandidate> Candidate;
		std::shared_ptr<AssetPrivate::FLinkerEvents> Linker;
		std::vector<std::pair<FSoftObjectPath, FSoftObjectPath>> Imports;
		std::vector<TStrongObjectPtr<DObject>> PublishedPins;
		auto CanAdvance() const -> bool;
		auto ReleaseFailedLoad() -> void
		{
			Linker.reset();
			Candidate.reset();
			Work = nullptr;
		}
		auto PinResident(const FPackagePath& Path) -> void;
		auto RaisePriority(int32 NewPriority, bool bBlocking) -> void;
		~FAssetPackageState() { if (Work) Work->Canceled.store(true); }
	};

	using FAsyncPackage = TAsyncPackageLoader<FAssetPackageState>::FAsyncPackage;

	class FPackageReads
	{
	public:
		enum class EDemand { Prediction, Deferrable, Required };
		auto Start(FAsyncPackage& Package, bool bBlocking, EDemand Demand,
			const std::shared_ptr<FThreadEvent>& Progress) -> bool;
		auto Reap() -> void;
		auto Drain() -> void;
	private:
		static constexpr size_t MaxOutstanding = 8;
		std::shared_ptr<FPackageReadBudget> Budget = std::make_shared<FPackageReadBudget>();
		std::vector<TRefCountPtr<FPackagePreparation>> Running;
	};

	class FAssetPackageLoader : public TAsyncPackageLoader<FAssetPackageState>
	{
	public:
		~FAssetPackageLoader() { Shutdown(); }
		auto Submit(const FPackagePath& Path, int32 Priority, bool bSync) -> std::expected<uint64, UnifiedError::FError>;
		auto Reap() -> void { Reads.Reap(); TAsyncPackageLoader<FAssetPackageState>::Reap(); }
		auto NextSummary() -> FAsyncPackage*;
		auto Shutdown() -> void;
	private:
		auto Fill() -> void;
		uint64 NextRequestId = 1;
		FPackageReads Reads;
	};
}
