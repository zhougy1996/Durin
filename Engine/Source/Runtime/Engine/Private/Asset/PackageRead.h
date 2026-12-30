#pragma once

#include "CoreMinimal.h"
#include "DObject/AssetPath.h"
#include "DObject/PackageLoadImage.h"
#include "DObject/StrongObjectPtr.h"
#include "Misc/UnifiedError.h"
#include "Threading/ThreadEvent.h"
#include "Threading/Private/QueuedWorkNode.h"
#include "DObject/Internal/AsyncPackageLoader.h"
#include "LoosePackageBinding.h"

namespace Durin
{
	namespace AssetPrivate { struct FLinkerEvents; }

	// One charge per physical execution, independent of the number of importers.
	class FPackageReadMemory
	{
	public:
		auto Update(uint64& Charge, uint64 Bytes) -> void
		{
			std::lock_guard Lock(Mutex);
			Used = Used - Charge + Bytes;
			Peak = std::max(Peak, Used);
			Charge = Bytes;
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
			std::function<void(const FPackagePath&, uint64 TrackedBytes)> AfterBulkBinding;
		};
		// Installed on the owner thread. In-flight reads retain their own snapshot.
		ENGINE_API auto SetPreparationHooksForTests(FPreparationTestHooks Hooks) -> void;
	}

	struct FPackageFileStamp
	{
		uintmax_t Size = 0;
		std::filesystem::file_time_type Modified{};
		auto operator==(const FPackageFileStamp&) const -> bool = default;
	};

	// Only the worker writes the detached payload. Done transfers exclusive
	// ownership of the load image to the owner thread. No live object crosses lanes.
	struct FPackagePreparation final : Private::FQueuedWorkNode
	{
		FPackagePreparation(std::shared_ptr<FPackageReadMemory> Memory, std::string File)
			: Memory(std::move(Memory)), File(std::move(File)) {}
		~FPackagePreparation() override { ReleaseStorage(); }

		auto Execute() -> void override;
		auto Discard() -> void override;
		auto GetName() const -> const char* override { return "Asset.PackageRead"; }
		FPackagePath PackagePath;
		uint64 ExecutionId = 0;
		uint64 FileSize = 0;
		bool bCookedInput = false;
		std::shared_ptr<const AssetPrivate::FPreparationTestHooks> TestHooks;
		std::shared_ptr<FThreadEvent> Progress;
		std::chrono::steady_clock::time_point Queued = std::chrono::steady_clock::now();

		using FResult = std::expected<void, UnifiedError::FError>;
		auto Prepare(const FPackagePath& Path, uint64 MaximumBytes) -> FResult;
		auto CheckGeneration() const -> FResult;
		auto ReleaseStorage() -> void;

		std::shared_ptr<FPackageReadMemory> Memory;
		uint64 Charge = 0;
		std::string File;
		FPackageFileStamp MainStamp, BulkStamp;
		std::shared_ptr<FPackageFileAccess> Lease;
		std::optional<AssetPrivate::FLoosePackageBinding> Bulk;
		FXxHash128 Digest{};
		std::unique_ptr<ObjectPackage::FPackageLoadImage> Image;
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
		auto RaisePriority(int32 NewPriority) -> void;
		~FAssetPackageState() { if (Work) Work->Canceled.store(true); }
	};

	using FAsyncPackage = TAsyncPackageLoader<FAssetPackageState>::FAsyncPackage;

	class FPackageReads
	{
	public:
		enum class EReadKind { Prediction, Background, Flush };
		auto Start(FAsyncPackage& Package, EReadKind Kind,
			const std::shared_ptr<FThreadEvent>& Progress, std::vector<FPackagePath>* CookedImports = nullptr) -> bool;
		auto Reap() -> void;
		auto Drain() -> void;
	private:
		static constexpr size_t MaxOutstanding = 8;
		std::shared_ptr<FPackageReadMemory> Memory = std::make_shared<FPackageReadMemory>();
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
