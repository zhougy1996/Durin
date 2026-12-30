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
		constexpr uint32 ThumbnailIndexSchemaVersion = 2;
		constexpr uint32 MaximumIndexEntries = 1'000'000;
		constexpr uint32 ThumbnailIndexAccessFlushInterval = 64;
		constexpr uint32 ThumbnailIndexMutationFlushInterval = 16;

		struct FObjectIndexEntry
		{
			std::string Key;
			uint64 EncodedBytes = 0;
			uint64 LastAccess = 0;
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
			const size_t PreviousCount = Entries.size();
			MaintainBudget();
			if (Entries.size() != PreviousCount) SaveIndex();
		}

		~FImpl()
		{
			if (UnsavedAccesses != 0 || UnsavedMutations != 0) SaveIndex();
		}

		struct FReadLocation
		{
			std::filesystem::path Path;
			uint64 Size = 0;
		};
		auto PrepareRead(const std::string& Key) -> std::expected<FReadLocation, EThumbnailObjectLoadResult>
		{
			if (!IsSafeKey(Key)) return std::unexpected(EThumbnailObjectLoadResult::Invalid);
			FReadLocation Location;
			{
				std::lock_guard Lock(Mutex);
				const auto It = Entries.find(Key);
				if (It == Entries.end()) return std::unexpected(EThumbnailObjectLoadResult::Miss);
				Location.Size = It->second.EncodedBytes;
			}
			std::error_code Error;
			if (TryResolveContainedBy(Settings.CacheRoot, ObjectPath(Key), Location.Path) &&
				Location.Size <= Settings.MaximumObjectBytes &&
				std::filesystem::file_size(Location.Path, Error) == Location.Size && !Error)
				return Location;
			return std::unexpected(FinishRead(Key, false));
		}

		auto FinishRead(const std::string& Key, bool Success) -> EThumbnailObjectLoadResult
		{
			std::lock_guard Lock(Mutex);
			auto It = Entries.find(Key);
			if (It == Entries.end()) return EThumbnailObjectLoadResult::Invalid;
			if (Success)
			{
				It->second.LastAccess = ++AccessCounter;
				++Stats.CacheHits;
				if (++UnsavedAccesses >= ThumbnailIndexAccessFlushInterval) SaveIndex();
				return EThumbnailObjectLoadResult::Hit;
			}
			RemoveObject(It->second);
			TotalBytes -= It->second.EncodedBytes;
			Entries.erase(It);
			++Stats.Regenerations;
			SaveIndex();
			return EThumbnailObjectLoadResult::Invalid;
		}

		FThumbnailObjectStoreSettings Settings;
		std::unordered_map<std::string, FObjectIndexEntry> Entries;
		FThumbnailObjectStoreStats Stats;
		uint64 AccessCounter = 0;
		uint32 UnsavedAccesses = 0;
		uint32 UnsavedMutations = 0;
		uint64 TotalBytes = 0;
		mutable std::mutex Mutex;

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
			std::unordered_map<std::string, FObjectIndexEntry> Loaded;
			for (uint32 Index = 0; Index < Count; ++Index)
			{
				FObjectIndexEntry Entry;
				if (!Reader.ReadString(Entry.Key, 128) || !Reader.ReadInteger<uint64>(Entry.EncodedBytes)
					|| !Reader.ReadInteger<uint64>(Entry.LastAccess) || !IsSafeKey(Entry.Key)
					|| Entry.EncodedBytes > Settings.MaximumObjectBytes
					|| !Loaded.emplace(Entry.Key, Entry).second)
					return;
				AccessCounter = std::max(AccessCounter, Entry.LastAccess);
			}
			if (Reader.IsAtEnd())
			{
				Entries = std::move(Loaded);
				for (const auto& [Key, Entry] : Entries) TotalBytes += Entry.EncodedBytes;
			}
		}

		auto SaveIndex() -> void
		{
			std::vector<FObjectIndexEntry> Sorted;
			Sorted.reserve(Entries.size());
			for (const auto& [Key, Entry] : Entries) Sorted.push_back(Entry);
			std::ranges::sort(Sorted, {}, &FObjectIndexEntry::Key);
			FByteBuffer WriterStorage;
			FMemoryWriter Writer(WriterStorage);
			WriteBinaryHeader(Writer, {ThumbnailIndexMagic,
				ThumbnailIndexSchemaVersion, Settings.FormatVersion});
			Writer.WriteInteger<uint32>(static_cast<uint32>(Sorted.size()));
			for (const FObjectIndexEntry& Entry : Sorted)
			{
				Writer.WriteString(Entry.Key);
				Writer.WriteInteger<uint64>(Entry.EncodedBytes);
				Writer.WriteInteger<uint64>(Entry.LastAccess);
			}
			if (FFileHelper::SaveArrayToFileAtomically(WriterStorage, IndexPath()))
			{
				UnsavedAccesses = 0;
				UnsavedMutations = 0;
			}
		}

		auto MarkIndexChanged() -> void
		{
			if (++UnsavedMutations >= ThumbnailIndexMutationFlushInterval || !Settings.bBatchIndexWrites) SaveIndex();
		}

		auto RemoveObject(const FObjectIndexEntry& Entry) -> void
		{
			const std::filesystem::path Path = ObjectPath(Entry.Key);
			std::filesystem::path ResolvedPath;
			if (!TryResolveContainedBy(Settings.CacheRoot, Path, ResolvedPath)) return;
			std::error_code Error;
			std::filesystem::remove(ResolvedPath, Error);
		}

		auto MaintainBudget() -> void
		{
			while (TotalBytes > Settings.DiskBudgetBytes && !Entries.empty())
			{
				const auto Candidate = std::ranges::min_element(Entries, {}, [](const auto& Pair) {
					return std::pair(Pair.second.LastAccess, Pair.first);
				});
				TotalBytes -= Candidate->second.EncodedBytes;
				RemoveObject(Candidate->second);
				Entries.erase(Candidate);
				++Stats.Evictions;
			}
		}
	};

	FThumbnailObjectStore::FThumbnailObjectStore(FThumbnailObjectStoreSettings Settings)
		: Impl(std::make_shared<FImpl>(std::move(Settings)))
	{
	}

	FThumbnailObjectStore::~FThumbnailObjectStore() = default;

	auto FThumbnailObjectStore::Flush() -> void
	{
		std::lock_guard Lock(Impl->Mutex);
		if (Impl->UnsavedAccesses != 0 || Impl->UnsavedMutations != 0) Impl->SaveIndex();
	}

	auto FThumbnailObjectStore::Load(std::string_view Key, FByteBuffer& OutBytes)
		-> EThumbnailObjectLoadResult
	{
		OutBytes.clear();
		const std::string OwnedKey(Key);
		auto Location = Impl->PrepareRead(OwnedKey);
		if (!Location) return Location.error();
		auto Bytes = FFileHelper::LoadFileToArray(Location->Path);
		auto Result = Impl->FinishRead(OwnedKey, Bytes && Bytes->size() == Location->Size);
		if (Result == EThumbnailObjectLoadResult::Hit) OutBytes = std::move(*Bytes);
		return Result;
	}

	auto FThumbnailObjectStore::LoadAsync(std::string Key,
		std::function<void(EThumbnailObjectLoadResult, FSharedByteBuffer)> Complete) -> void
	{
		auto Location = Impl->PrepareRead(Key);
		if (!Location) { Complete(Location.error(), {}); return; }
		auto File = IPlatformFile::GetPlatformPhysical().OpenAsyncRead(Location->Path,
			IPlatformFile::EOpenReadFlags::AllowWrite | IPlatformFile::EOpenReadFlags::AllowDelete);
		if (!File) { Complete(Impl->FinishRead(Key, false), {}); return; }
		const auto Size = Location->Size;
		(*File)->ReadRequest(0, static_cast<int64>(Size), EQueuedWorkPriority::Normal,
			[State = Impl, Key = std::move(Key), Location = std::move(*Location), Complete = std::move(Complete)]
			(bool, IAsyncReadRequest* Request) {
				auto Bytes = Request->GetReadResults();
				std::error_code Error;
				const bool Valid = Bytes && std::filesystem::file_size(Location.Path, Error) == Location.Size && !Error;
				auto Result = State->FinishRead(Key, Valid);
				Complete(Result, Result == EThumbnailObjectLoadResult::Hit ? std::move(*Bytes) : FSharedByteBuffer{});
			});
	}

	auto FThumbnailObjectStore::Store(std::string_view Key, FByteView Bytes) -> bool
	{
		if (!IsSafeKey(Key) || Bytes.empty() || Bytes.size() > Impl->Settings.MaximumObjectBytes) return false;
		const std::filesystem::path ObjectPath = Impl->ObjectPath(Key);
		std::filesystem::path ResolvedObjectPath;
		if (!TryResolveContainedBy(Impl->Settings.CacheRoot, ObjectPath, ResolvedObjectPath)) return false;
		std::error_code Error;
		std::filesystem::create_directories(ObjectPath.parent_path(), Error);
		if (Error || !TryResolveContainedBy(
			Impl->Settings.CacheRoot, ObjectPath, ResolvedObjectPath)) return false;
		if (!FFileHelper::SaveArrayToFileAtomically(Bytes, ResolvedObjectPath)) return false;
		std::lock_guard Lock(Impl->Mutex);
		if (const auto Existing = Impl->Entries.find(std::string(Key)); Existing != Impl->Entries.end())
			Impl->TotalBytes -= Existing->second.EncodedBytes;
		Impl->TotalBytes += Bytes.size();
		Impl->Entries.insert_or_assign(std::string(Key), FObjectIndexEntry{
			.Key = std::string(Key),
			.EncodedBytes = Bytes.size(),
			.LastAccess = ++Impl->AccessCounter});
		Impl->MaintainBudget();
		Impl->MarkIndexChanged();
		return true;
	}

	auto FThumbnailObjectStore::Invalidate(std::string_view Key) -> void
	{
		if (!IsSafeKey(Key)) return;
		std::lock_guard Lock(Impl->Mutex);
		if (auto It = Impl->Entries.find(std::string(Key)); It != Impl->Entries.end())
		{
			Impl->RemoveObject(It->second);
			Impl->TotalBytes -= It->second.EncodedBytes;
			Impl->Entries.erase(It);
			++Impl->Stats.Regenerations;
			Impl->SaveIndex();
		}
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
