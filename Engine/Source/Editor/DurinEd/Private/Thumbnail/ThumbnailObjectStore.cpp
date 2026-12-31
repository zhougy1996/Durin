#include "Thumbnail/ThumbnailStorage.h"

#include "Async/AsyncFileHandle.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/BinaryFormat.h"
#include "Serialization/MemoryArchive.h"

namespace Durin
{
	namespace
	{
		constexpr uint32 ThumbnailIndexMagic = 0x58444954; // TIDX
		constexpr uint32 ThumbnailIndexSchemaVersion = 3;
		constexpr uint32 MaximumIndexEntries = 1'000'000;
		constexpr uint32 ThumbnailIndexMutationFlushInterval = 16;

		struct FObjectIndexEntry
		{
			std::string Key;
			uint64 EncodedBytes = 0;
			uint64 Generation = 0;
		};

		// Nodes own their keys. Splicing changes recency without invalidating the lookup.
		struct FObjectIndex
		{
			using FOrder = std::list<FObjectIndexEntry>;
			FOrder Order;
			std::unordered_map<std::string_view, FOrder::iterator> ByKey;
			uint64 TotalBytes = 0;
			uint64 NextGeneration = 1;

			auto Add(std::string Key, uint64 Size) -> void
			{
				auto Node = Order.insert(Order.end(), FObjectIndexEntry{std::move(Key), Size, NextGeneration++});
				ByKey.emplace(Node->Key, Node);
				TotalBytes += Size;
			}

			auto Touch(FOrder::iterator Node) -> bool
			{
				if (Node == std::prev(Order.end())) return false;
				Order.splice(Order.end(), Order, Node);
				return true;
			}

			auto Record(std::string_view Key, uint64 Size) -> void
			{
				const auto It = ByKey.find(Key);
				if (It == ByKey.end())
				{
					Add(std::string(Key), Size);
					return;
				}
				auto Node = It->second;
				TotalBytes -= Node->EncodedBytes;
				Node->Generation = NextGeneration++;
				Node->EncodedBytes = Size;
				TotalBytes += Size;
				Touch(Node);
			}

			auto Erase(FOrder::iterator Node) -> void
			{
				TotalBytes -= Node->EncodedBytes;
				ByKey.erase(Node->Key);
				Order.erase(Node);
			}
		};

		auto IsSafeKey(std::string_view Key) -> bool
		{
			return Key.size() >= 2 && Key.size() <= 128
				&& std::ranges::all_of(Key, [](char Character) {
					return (Character >= '0' && Character <= '9')
						|| (Character >= 'a' && Character <= 'z')
						|| (Character >= 'A' && Character <= 'Z')
						|| Character == '-' || Character == '_';
				});
		}

		auto TryResolveContainedBy(const std::filesystem::path& Root,
			const std::filesystem::path& Candidate,
			std::filesystem::path& OutResolved) -> bool
		{
			std::error_code Error;
			return FPaths::TryResolveContainedPath(
				Candidate, Root, OutResolved, Error);
		}
	} // namespace

	struct FThumbnailObjectStore::FImpl
	{
		explicit FImpl(FThumbnailObjectStoreSettings InSettings)
			: Settings(std::move(InSettings))
		{
			if (Settings.CacheRoot.empty())
				Settings.CacheRoot = std::filesystem::path(FPaths::DerivedDataCacheDir()) / "Thumbnails";
			Settings.CacheRoot = Settings.CacheRoot.lexically_normal();
			LoadIndex();
			auto Removed = MaintainBudget();
			if (!Removed.empty())
			{
				for (const auto& Key : Removed) RemoveFile(Key);
				++UnsavedMutations;
				Flush();
			}
		}

		// In-flight reads own the state, but may no longer mutate this directory after close.
		auto Close() -> void
		{
			{
				std::unique_lock Lock(Mutex);
				bClosing = true;
				KeyReleased.wait(Lock, [&] { return Writing.empty(); });
			}
			Flush();
		}

		// Reserve a single object name, never the whole index, during replacement or deletion.
		struct FKeyWrite
		{
			FImpl& Store;
			std::string_view Key;

			FKeyWrite(const FKeyWrite&) = delete;
			FKeyWrite(FImpl& InStore, std::string_view InKey) : Store(InStore), Key(InKey)
			{
				std::unique_lock Lock(Store.Mutex);
				Store.KeyReleased.wait(Lock, [&] { return !Store.Writing.contains(Key); });
				Store.Writing.insert(Key);
			}
			~FKeyWrite()
			{
				{
					std::lock_guard Lock(Store.Mutex);
					Store.Writing.erase(Key);
				}
				Store.KeyReleased.notify_all();
			}
		};

		struct FReadLocation
		{
			std::filesystem::path Path;
			uint64 Size = 0;
			uint64 Generation = 0;
		};
		auto PrepareRead(std::string_view Key) -> std::expected<FReadLocation, EThumbnailObjectLoadResult>
		{
			if (!IsSafeKey(Key)) return std::unexpected(EThumbnailObjectLoadResult::Invalid);
			FReadLocation Location;
			{
				std::unique_lock Lock(Mutex);
				KeyReleased.wait(Lock, [&] { return !Writing.contains(Key); });
				const auto It = Index.ByKey.find(Key);
				if (It == Index.ByKey.end()) return std::unexpected(EThumbnailObjectLoadResult::Miss);
				Location.Size = It->second->EncodedBytes;
				Location.Generation = It->second->Generation;
			}
			if (TryResolveContainedBy(Settings.CacheRoot, ObjectPath(Key), Location.Path)) return Location;
			return std::unexpected(FinishRead(Key, Location.Generation, false));
		}

		auto FinishRead(std::string_view Key, uint64 Generation, bool Success) -> EThumbnailObjectLoadResult
		{
			if (!Success)
			{
				Discard(Key, Generation);
				return EThumbnailObjectLoadResult::Invalid;
			}
			std::lock_guard Lock(Mutex);
			const auto It = Index.ByKey.find(Key);
			if (bClosing || It == Index.ByKey.end() || It->second->Generation != Generation || Writing.contains(Key))
				return EThumbnailObjectLoadResult::Miss;
			++Stats.CacheHits;
			bOrderChanged |= Index.Touch(It->second);
			return EThumbnailObjectLoadResult::Hit;
		}

		FThumbnailObjectStoreSettings Settings;
		FObjectIndex Index;
		FThumbnailObjectStoreStats Stats;
		bool bOrderChanged = false;
		uint32 UnsavedMutations = 0;
		std::mutex Mutex;
		std::unordered_set<std::string_view> Writing;
		std::condition_variable KeyReleased;
		std::condition_variable Published;
		bool bClosing = false;
		bool bPublishing = false;

		auto IndexPath() const -> std::filesystem::path { return Settings.CacheRoot / "Index.bin"; }
		auto ObjectPath(std::string_view Key) const -> std::filesystem::path
		{
			return Settings.CacheRoot / "Objects" / std::string(Key.substr(0, 2))
				/ (std::string(Key) + Settings.ObjectExtension);
		}

		auto LoadIndex() -> void
		{
			std::error_code Error;
			if (!std::filesystem::is_regular_file(IndexPath(), Error)) return;
			auto Bytes = FFileHelper::LoadFileToArray(IndexPath());
			if (!Bytes) return;
			FMemoryReader Reader(*Bytes);
			uint32 Count = 0;
			if (!ReadAndValidateBinaryHeader(Reader, ThumbnailIndexMagic,
					ThumbnailIndexSchemaVersion, Settings.FormatVersion)
				|| !Reader.ReadInteger<uint32>(Count) || Count > MaximumIndexEntries)
				return;
			FObjectIndex Loaded;
			for (uint32 I = 0; I < Count; ++I)
			{
				std::string Key;
				uint64 Size = 0;
				if (!Reader.ReadString(Key, 128) || !IsSafeKey(Key) || Loaded.ByKey.contains(Key)
					|| !Reader.ReadInteger<uint64>(Size) || !Size || Size > Settings.MaximumObjectBytes
					|| Size > std::numeric_limits<uint64>::max() - Loaded.TotalBytes)
					return;
				Loaded.Add(std::move(Key), Size);
			}
			if (Reader.IsAtEnd()) Index = std::move(Loaded);
		}

		auto SerializeIndex() const -> FByteBuffer
		{
			FByteBuffer WriterStorage;
			FMemoryWriter Writer(WriterStorage);
			WriteBinaryHeader(Writer, {ThumbnailIndexMagic,
				ThumbnailIndexSchemaVersion, Settings.FormatVersion});
			Writer.WriteInteger<uint32>(static_cast<uint32>(Index.Order.size()));
			for (const FObjectIndexEntry& Entry : Index.Order)
			{
				Writer.WriteString(Entry.Key);
				Writer.WriteInteger<uint64>(Entry.EncodedBytes);
			}
			return WriterStorage;
		}

		// The caller owns the file work. A flush publishes one snapshot so a continuous
		// stream of stores cannot keep an earlier caller in a write loop.
		auto Flush(bool Force = true) -> void
		{
			std::unique_lock Lock(Mutex);
			if (Force) Published.wait(Lock, [&] { return !bPublishing; });
			else if (bPublishing || UnsavedMutations < ThumbnailIndexMutationFlushInterval) return;
			if (!bOrderChanged && !UnsavedMutations) return;

			auto Snapshot = SerializeIndex();
			const auto Mutations = std::exchange(UnsavedMutations, 0);
			bOrderChanged = false;
			bPublishing = true;
			Lock.unlock();
			const bool Saved = FFileHelper::SaveArrayToFileAtomically(Snapshot, IndexPath()).has_value();
			Lock.lock();
			if (!Saved)
			{
				bOrderChanged = true;
				UnsavedMutations += Mutations;
			}
			bPublishing = false;
			Lock.unlock();
			Published.notify_all();
		}

		auto RemoveFile(std::string_view Key) const -> void
		{
			std::filesystem::path ResolvedPath;
			if (!TryResolveContainedBy(Settings.CacheRoot, ObjectPath(Key), ResolvedPath)) return;
			std::error_code Error;
			std::filesystem::remove(ResolvedPath, Error);
		}

		auto Discard(std::string_view Key, std::optional<uint64> Generation = {}) -> void
		{
			{
				FKeyWrite Write(*this, Key);
				{
					std::lock_guard Lock(Mutex);
					const auto It = Index.ByKey.find(Key);
					if (bClosing || It == Index.ByKey.end() || (Generation && It->second->Generation != *Generation)) return;
					Index.Erase(It->second);
					++Stats.Regenerations;
					++UnsavedMutations;
				}
				RemoveFile(Key);
			}
			Flush(false);
		}

		auto MaintainBudget() -> std::vector<std::string>
		{
			std::vector<std::string> Removed;
			while (Index.TotalBytes > Settings.DiskBudgetBytes || Index.Order.size() > MaximumIndexEntries)
			{
				Removed.push_back(Index.Order.front().Key);
				Index.Erase(Index.Order.begin());
				++Stats.Evictions;
			}
			return Removed;
		}

		auto RemoveEvicted(std::string_view Key) -> void
		{
			FKeyWrite Write(*this, Key);
			{
				std::lock_guard Lock(Mutex);
				if (Index.ByKey.contains(Key)) return;
			}
			RemoveFile(Key);
		}
	};

	FThumbnailObjectStore::FThumbnailObjectStore(FThumbnailObjectStoreSettings Settings)
		: Impl(std::make_shared<FImpl>(std::move(Settings)))
	{
	}

	FThumbnailObjectStore::~FThumbnailObjectStore() { Impl->Close(); }

	auto FThumbnailObjectStore::Flush() -> void
	{
		Impl->Flush();
	}

	auto FThumbnailObjectStore::Load(std::string_view Key, FByteBuffer& OutBytes)
		-> EThumbnailObjectLoadResult
	{
		OutBytes.clear();
		auto Location = Impl->PrepareRead(Key);
		if (!Location) return Location.error();
		auto Bytes = FFileHelper::LoadFileToArray(Location->Path, {.ExpectedBytes = Location->Size});
		auto Result = Impl->FinishRead(Key, Location->Generation, Bytes.has_value());
		if (Result == EThumbnailObjectLoadResult::Hit) OutBytes = std::move(*Bytes);
		return Result;
	}

	auto FThumbnailObjectStore::LoadAsync(std::string Key,
		std::function<void(EThumbnailObjectLoadResult, FSharedByteBuffer)> Complete) -> void
	{
		auto Location = Impl->PrepareRead(Key);
		if (!Location) { Complete(Location.error(), {}); return; }
		// The range API accepts a prefix of a larger file. The synchronous reader checks its handle size.
		std::error_code Error;
		if (std::filesystem::file_size(Location->Path, Error) != Location->Size || Error)
		{
			Complete(Impl->FinishRead(Key, Location->Generation, false), {});
			return;
		}
		auto File = IPlatformFile::GetPlatformPhysical().OpenAsyncRead(Location->Path,
			IPlatformFile::EOpenReadFlags::AllowWrite | IPlatformFile::EOpenReadFlags::AllowDelete);
		if (!File) { Complete(Impl->FinishRead(Key, Location->Generation, false), {}); return; }
		const auto Size = Location->Size;
		(*File)->ReadRequest(0, static_cast<int64>(Size), EQueuedWorkPriority::Normal,
			[State = Impl, Key = std::move(Key), Size, Generation = Location->Generation, Complete = std::move(Complete)]
			(bool Cancelled, IAsyncReadRequest* Request) {
				if (Cancelled) { Complete(EThumbnailObjectLoadResult::Miss, {}); return; }
				auto Bytes = Request->GetReadResults();
				auto Result = State->FinishRead(Key, Generation, Bytes && Bytes->GetSize() == Size);
				Complete(Result, Result == EThumbnailObjectLoadResult::Hit ? std::move(*Bytes) : FSharedByteBuffer{});
			});
	}

	auto FThumbnailObjectStore::Store(std::string_view Key, FByteView Bytes) -> bool
	{
		if (!IsSafeKey(Key) || Bytes.empty() || Bytes.size() > Impl->Settings.MaximumObjectBytes
			|| Bytes.size() > Impl->Settings.DiskBudgetBytes) return false;
		const std::filesystem::path ObjectPath = Impl->ObjectPath(Key);
		std::filesystem::path ResolvedObjectPath;
		if (!TryResolveContainedBy(Impl->Settings.CacheRoot, ObjectPath, ResolvedObjectPath)) return false;
		std::error_code Error;
		std::filesystem::create_directories(ObjectPath.parent_path(), Error);
		if (Error || !TryResolveContainedBy(
			Impl->Settings.CacheRoot, ObjectPath, ResolvedObjectPath)) return false;
		std::vector<std::string> Removed;
		{
			FImpl::FKeyWrite Write(*Impl, Key);
			if (!FFileHelper::SaveArrayToFileAtomically(Bytes, ResolvedObjectPath)) return false;
			std::lock_guard Lock(Impl->Mutex);
			Impl->Index.Record(Key, Bytes.size());
			Removed = Impl->MaintainBudget();
			++Impl->UnsavedMutations;
		}
		// Release the written key before claiming any victim. Another writer may already have restored it.
		for (const auto& Victim : Removed) Impl->RemoveEvicted(Victim);
		Impl->Flush(false);
		return true;
	}

	auto FThumbnailObjectStore::Invalidate(std::string_view Key) -> void
	{
		if (IsSafeKey(Key)) Impl->Discard(Key);
	}

	auto FThumbnailObjectStore::GetStats() const -> FThumbnailObjectStoreStats
	{
		std::lock_guard Lock(Impl->Mutex);
		return Impl->Stats;
	}

	auto SelectThumbnailBudgetEvictions(
		std::span<const FThumbnailBudgetEntry> Entries, uint64 BudgetBytes) -> std::vector<std::string>
	{
		return SelectThumbnailBudgetEvictions<std::string>(Entries, BudgetBytes);
	}
} // namespace Durin
