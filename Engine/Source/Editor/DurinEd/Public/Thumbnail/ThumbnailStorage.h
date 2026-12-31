#pragma once

#include "CoreMinimal.h"

#include "DurinEdAPI.h"
#include "Serialization/SharedByteBuffer.h"


namespace Durin
{
	// Configures the shared persistent thumbnail object store.
	struct FThumbnailObjectStoreSettings
	{
		std::filesystem::path CacheRoot;
		uint32 FormatVersion = 1;
		uint64 DiskBudgetBytes = 256ull * 1024ull * 1024ull;
		uint64 MaximumObjectBytes = 16ull * 1024ull * 1024ull;
		std::string ObjectExtension = ".png";
	};

	// Reports persistent object reuse and invalid-object cleanup.
	struct FThumbnailObjectStoreStats
	{
		uint64 CacheHits = 0;
		uint64 Regenerations = 0;
		uint64 Evictions = 0;
	};

	enum class EThumbnailObjectLoadResult : uint8
	{
		Miss,
		Hit,
		Invalid
	};

	// Synchronization covers one store instance. File work runs on the caller's lane.
	// Only LoadAsync delegates the byte read to the platform file backend.
	class DURINED_API FThumbnailObjectStore
	{
	public:
		explicit FThumbnailObjectStore(FThumbnailObjectStoreSettings Settings = {});
		~FThumbnailObjectStore();

		FThumbnailObjectStore(const FThumbnailObjectStore&) = delete;
		FThumbnailObjectStore& operator=(const FThumbnailObjectStore&) = delete;

		auto Load(std::string_view Key, FByteBuffer& OutBytes) -> EThumbnailObjectLoadResult;
		// Start on a file worker: index lookup and containment checks precede the byte request.
		auto LoadAsync(std::string Key, std::function<void(EThumbnailObjectLoadResult, FSharedByteBuffer)> Complete) -> void;
		auto Store(std::string_view Key, FByteView Bytes) -> bool;
		auto Invalidate(std::string_view Key) -> void;
		// Call on the owner's file lane. Publish all changes committed before this call.
		auto Flush() -> void;
		auto GetStats() const -> FThumbnailObjectStoreStats;

	private:
		struct FImpl;
		std::shared_ptr<FImpl> Impl;
	};

	// Describes one CPU or GPU thumbnail allocation for a budget pass.
	template<typename KeyType>
	struct TThumbnailBudgetEntry
	{
		KeyType Key;
		uint64 Bytes = 0;
		uint64 LastUsed = 0;
		bool bPinned = false;
	};

	using FThumbnailBudgetEntry = TThumbnailBudgetEntry<std::string>;

	// Selects least-recently-used, unpinned allocations until the requested budget is met.
	template<typename KeyType>
	auto SelectThumbnailBudgetEvictions(
		std::span<const TThumbnailBudgetEntry<KeyType>> Entries, uint64 BudgetBytes) -> std::vector<KeyType>
	{
		uint64 ResidentBytes = 0;
		for (const TThumbnailBudgetEntry<KeyType>& Entry : Entries) ResidentBytes += Entry.Bytes;
		std::vector<const TThumbnailBudgetEntry<KeyType>*> Candidates;
		for (const TThumbnailBudgetEntry<KeyType>& Entry : Entries)
			if (Entry.Bytes > 0 && !Entry.bPinned) Candidates.push_back(&Entry);
		std::ranges::sort(Candidates, [](const TThumbnailBudgetEntry<KeyType>* A, const TThumbnailBudgetEntry<KeyType>* B) {
			return std::tie(A->LastUsed, A->Key) < std::tie(B->LastUsed, B->Key);
		});
		std::vector<KeyType> Evictions;
		for (const TThumbnailBudgetEntry<KeyType>* Candidate : Candidates)
		{
			if (ResidentBytes <= BudgetBytes) break;
			ResidentBytes -= Candidate->Bytes;
			Evictions.push_back(Candidate->Key);
		}
		return Evictions;
	}

	DURINED_API auto SelectThumbnailBudgetEvictions(
		std::span<const FThumbnailBudgetEntry> Entries, uint64 BudgetBytes) -> std::vector<std::string>;
} // namespace Durin
