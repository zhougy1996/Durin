#include "CacheRecordStorage.h"
#include "CacheBackend.h"

#include "CacheDiagnosticsPrivate.h"
#include "FileSystemCacheBackend.h"
#include "CompressedCacheValue.h"

namespace Durin::DerivedData
{
	namespace
	{
		// Bound actual inflation per read. References and shared decoded buffers cost no extra allocation.
		constexpr uint64 MaximumDecodedBytes = 2ull * 1024 * 1024 * 1024;

		// FCacheBlobIdentity fixes the supported identity version; size remains
		// part of request-local deduplication even though storage addresses by hash.
		struct FBlobContentKey
		{
			Private::FCacheBlobIdentity Identity;
			uint64 RawSize;
			auto operator==(const FBlobContentKey&) const -> bool = default;
		};
		struct FBlobContentKeyHash
		{
			auto operator()(const FBlobContentKey& Key) const noexcept -> size_t
			{
				const size_t Hash = std::hash<FXxHash128>{}(Key.Identity.Hash);
				return Hash ^ (std::hash<uint64>{}(Key.RawSize) + 0x9e3779b97f4a7c15ull + (Hash << 6) + (Hash >> 2));
			}
		};

		struct FCacheBucketRegistry
		{
			std::mutex Mutex;
			std::unordered_set<std::string> Entries;
		};

		// Bucket identities remain valid until process exit, including while other
		// static objects are being destroyed.
		auto GetCacheBucketRegistry() -> FCacheBucketRegistry&
		{
			static FCacheBucketRegistry* Registry = new FCacheBucketRegistry;
			return *Registry;
		}

		auto InternCacheBucket(std::string Name) -> const char*
		{
			FCacheBucketRegistry& Registry = GetCacheBucketRegistry();
			std::lock_guard Lock(Registry.Mutex);
			// Entries are never modified or erased; rehash preserves element addresses.
			const auto Entry = Registry.Entries.emplace(std::move(Name)).first;
			return Entry->c_str();
		}

		class FRecordCache final : public ICacheBackend
		{
			mutable std::array<std::mutex, 64> WriteLocks;
		public:
			auto Get(const FCacheGetBackendRequest& Request) const -> FCacheGetResult override
			{
				const auto Start = std::chrono::steady_clock::now();
				FCacheQueryStats Stats;
				auto Result = GetImpl(Request, Stats);
				Stats.DurationNanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - Start).count();
				if (Request.Stats) *Request.Stats = Stats;
				Private::ObserveCacheGet(Request.Key, Result, Stats); return Result;
			}
			auto Put(const FCachePutBackendRequest& Request) const -> FCachePutResult override
			{
				const auto Start = std::chrono::steady_clock::now();
				FCacheStoreStats Stats;
				auto Result = PutImpl(Request, Stats);
				if (Request.Stats) *Request.Stats = Stats;
				Private::ObserveCachePut(Request.Record.GetKey(), Result, Stats,
					std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - Start).count());
				return Result;
			}
		private:
			static auto GetImpl(const FCacheGetBackendRequest& Request, FCacheQueryStats& Stats) -> FCacheGetResult
			try
			{
				if (Request.ShouldCancel && Request.ShouldCancel())
					return std::unexpected(FCacheError{ECacheError::Canceled, "Cache query canceled."});
				if (!HasCachePolicy(Request.Policy.GetRecordPolicy(), ECachePolicy::Query)) return std::optional<FCacheRecord>{};
				auto Storage = FFileSystemCacheBackend::Open();
				if (!Storage) return std::unexpected(std::move(Storage.error()));
				return ReadRecord(*Storage, Request, Stats);
			}
			catch (const std::bad_alloc&) { return std::unexpected(FCacheError{ECacheError::StorageFailure, "Cache read allocation failed."}); }

			static auto ReadRecord(const FFileSystemCacheBackend& Storage, const FCacheGetBackendRequest& Request,
				FCacheQueryStats& Stats, const FCacheRecord* Incoming = nullptr) -> FCacheGetResult
			{
				const auto Canceled = [&] { return Request.ShouldCancel && Request.ShouldCancel(); };
				const auto CancelError = [] { return std::unexpected(FCacheError{ECacheError::Canceled, "Cache query canceled."}); };
				auto Stored = Storage.Get({Request.Key,
					Private::MaximumManifestFileBytes, ECacheStorageNamespace::Records});
				if (Stored && *Stored) Stats.ReadBytes = (**Stored).GetSize();
				if (Canceled()) return CancelError();
				if (!Stored && Stored.error().Code == ECacheError::ValueTooLarge)
					return std::unexpected(FCacheError{ECacheError::Corrupt, "Manifest exceeds the format size limit."});
				if (!Stored) return std::unexpected(std::move(Stored.error()));
				if (!*Stored) return std::optional<FCacheRecord>{};
				auto Record = Private::DecodeCacheManifest(Request.Key, std::move(**Stored));
				if (!Record) return std::unexpected(std::move(Record.error()));
				if (Canceled()) return CancelError();
				// Default Put can return the stored metadata with the caller's complete matching value set.
				if (Incoming)
				{
					if (auto Match = Record->WithValues(Incoming->GetValues())) *Record = std::move(*Match);
				}
				std::vector<FValueWithId> Values;
				std::unordered_map<FBlobContentKey, FValue, FBlobContentKeyHash> Resolved;
				std::unordered_set<FBlobContentKey, FBlobContentKeyHash> Present;
				for (const auto& Item : Record->GetValues())
				{
					const auto Policy = Request.Policy.GetValuePolicy(Item.Id);
					if (!HasCachePolicy(Policy, ECachePolicy::Query)) continue;
					if (Canceled()) return CancelError();
					const FBlobContentKey Identity{Private::BlobIdentity(Item.Value), Item.Value.GetRawSize()};
					const auto Key = FCacheKey::FromHash(FCacheBucket::FromString("Content"), Item.Value.GetRawHash());
					if (Item.Value.HasData() || HasCachePolicy(Policy, ECachePolicy::SkipData))
					{
						if (Resolved.contains(Identity) || !Present.insert(Identity).second) continue;
						auto Exists = Storage.Exists(Key, ECacheStorageNamespace::Values);
						if (!Exists) return std::unexpected(std::move(Exists.error()));
						if (!*Exists) return std::unexpected(FCacheError{ECacheError::MissingValue, "Queried value data is unavailable."});
						continue;
					}
					if (const auto Existing = Resolved.find(Identity); Existing != Resolved.end())
					{
						Values.push_back({Item.Id, Existing->second});
						continue;
					}
					// The codec stores raw bytes whenever compression does not shrink the value.
					const uint64 RawSize = Item.Value.GetRawSize();
					if (RawSize > MaximumDecodedBytes - Stats.DecodedBytes)
						return std::unexpected(FCacheError{ECacheError::ValueTooLarge, "Requested blobs exceed the cache decode limit."});
					auto Blob = Storage.Get({Key, RawSize + FCompressedCacheValue::EnvelopeBytes, ECacheStorageNamespace::Values});
					if (!Blob) return std::unexpected(std::move(Blob.error()));
					if (!*Blob) return std::unexpected(FCacheError{ECacheError::MissingValue, "Manifest references a missing value blob."});
					Stats.ReadBytes += (**Blob).GetSize();
					++Stats.ValuesRead;
					if (Canceled()) return CancelError();
					const auto FailBlob = [&](FCacheError Error) -> FCacheGetResult {
						if (Error.Code == ECacheError::Corrupt) Storage.DiscardCorruptBlob(Key);
						return std::unexpected(std::move(Error));
					};
					auto Compressed = FCompressedCacheValue::Load(std::move(**Blob), RawSize);
					if (!Compressed) return FailBlob(std::move(Compressed.error()));
					if (Compressed->GetRawHash() != Item.Value.GetRawHash())
						return FailBlob({ECacheError::Corrupt, "Blob hash differs from its address."});
					// A bad descriptor alone does not invalidate shared content.
					if (Compressed->GetRawSize() != RawSize)
						return std::unexpected(FCacheError{ECacheError::Corrupt, "Blob size differs from manifest."});
					auto Value = Compressed->Decompress();
					if (!Value) return FailBlob(std::move(Value.error()));
					Stats.DecodedBytes += Value->GetRawSize();
					if (Canceled()) return CancelError();
					Resolved.emplace(Identity, *Value);
					Values.push_back({Item.Id, std::move(*Value)});
				}
				if (Canceled()) return CancelError();
				if (Values.empty()) return std::move(*Record);
				auto Complete = Record->WithSelectedValues(Values);
				if (!Complete) return std::unexpected(std::move(Complete.error()));
				return std::optional<FCacheRecord>{std::move(*Complete)};
			}

			auto PutImpl(const FCachePutBackendRequest& Request, FCacheStoreStats& Stats) const -> FCachePutResult
			try
			{
				const auto Canceled = [&] { return Request.ShouldCancel && Request.ShouldCancel(); };
				const auto CancelError = [] { return std::unexpected(FCacheError{ECacheError::Canceled, "Cache persistence canceled."}); };
				if (Canceled()) return CancelError();
				auto Storage = FFileSystemCacheBackend::Open();
				if (!Storage) return std::unexpected(std::move(Storage.error()));
				if (Request.Policy != ECachePolicy::Default && Request.Policy != ECachePolicy::Store)
					return std::unexpected(FCacheError{ECacheError::InvalidRequest, "Put requires Default or Store policy."});
				if (!Request.Record.IsValid() || std::ranges::any_of(Request.Record.GetValues(),
					[](const FValueWithId& Item) { return !Item.Value.HasData(); }))
					return std::unexpected(FCacheError{ECacheError::InvalidRequest, "Cache put requires a complete resident record."});
				std::unique_lock WriteLock(WriteLocks[Request.Record.GetKey().GetHash().HashLow % WriteLocks.size()]);
				if (Request.Policy == ECachePolicy::Default)
				{
					FCacheQueryStats QueryStats;
					if (Canceled()) return CancelError();
					auto Existing = ReadRecord(*Storage, {.Key = Request.Record.GetKey(),
						.ShouldCancel = Request.ShouldCancel}, QueryStats, &Request.Record);
					Stats.ReadBytes += QueryStats.ReadBytes;
					if (Existing && *Existing) return std::move(**Existing);
					if (!Existing && Existing.error().Code != ECacheError::Corrupt && Existing.error().Code != ECacheError::MissingValue)
						return std::unexpected(std::move(Existing.error()));
				}
				auto Manifest = Private::EncodeCacheManifest(Request.Record);
				if (!Manifest) return std::unexpected(std::move(Manifest.error()));
				std::unordered_set<FBlobContentKey, FBlobContentKeyHash> Published;
				for (const auto& Entry : Request.Record.GetValues())
				{
					const auto& Item = Entry.Value;
					if (Canceled()) return CancelError();
					const FBlobContentKey Identity{Private::BlobIdentity(Item), Item.GetRawSize()};
					if (!Published.emplace(Identity).second) continue;
					const auto Key = FCacheKey::FromHash(FCacheBucket::FromString("Content"), Item.GetRawHash());
					auto Exists = Storage->Exists(Key, ECacheStorageNamespace::Values);
					if (!Exists) return std::unexpected(std::move(Exists.error()));
					if (*Exists)
					{
						++Stats.BlobsReused;
						continue;
					}
					if (Canceled()) return CancelError();
					auto Blob = FCompressedCacheValue::Compress(Item);
					if (!Blob) return std::unexpected(std::move(Blob.error()));
					++Stats.BlobsCompressed; Stats.CompressedBytes += Item.GetRawSize();
					if (Canceled()) return CancelError();
					auto Saved = Storage->Put({Key, Blob->GetEncoded().GetBytes(), ECacheStorageNamespace::Values});
					if (!Saved) return std::unexpected(std::move(Saved.error()));
					++Stats.BlobsWritten; Stats.WrittenBytes += Blob->GetEncoded().GetSize();
				}
				// All required content is complete before the manifest becomes visible.
				if (Canceled()) return CancelError();
				auto Saved = Storage->Put({Request.Record.GetKey(), Manifest->GetBytes(), ECacheStorageNamespace::Records});
				if (Saved) Stats.WrittenBytes += Manifest->GetSize();
				if (!Saved) return std::unexpected(std::move(Saved.error()));
				return Request.Record;
			}
			catch (const std::bad_alloc&) { return std::unexpected(FCacheError{ECacheError::StorageFailure, "Cache write allocation failed."}); }
		};

		FRecordCache GRecordCache;

		auto SetError(std::string* OutError, std::string Message) -> void
		{
			if (OutError) *OutError = std::move(Message);
		}
	}

	auto FCacheBucket::FromString(std::string_view InValue, std::string* OutError)
		-> FCacheBucket
	{
		FCacheBucket Result;
		const std::filesystem::path Path(InValue);
		if (Path.empty() || Path.is_absolute() || Path.has_root_path()
			|| Path.lexically_normal() != Path
			|| std::ranges::any_of(Path, [](const std::filesystem::path& Part) {
				return Part.empty() || Part == "." || Part == "..";
			}))
		{
			SetError(OutError, "Cache bucket must be a canonical relative path.");
			return Result;
		}
		const std::string Value = Path.generic_string();
		if (Value.size() > FCacheBucket::MaximumNameLength)
		{
			SetError(OutError, "Cache bucket exceeds its maximum name length.");
			return Result;
		}
		Result.Name = InternCacheBucket(Value);
		if (OutError) OutError->clear();
		return Result;
	}

	auto FCacheBucket::ToString() const -> std::string_view
	{
		return Name ? std::string_view(Name) : std::string_view{};
	}

	auto FCacheKey::FromString(FCacheBucket InBucket, std::string_view InValue,
		std::string* OutError)
		-> FCacheKey
	{
		if (!InBucket.IsValid())
		{
			SetError(OutError, "Cache key bucket is invalid.");
			return {};
		}
		if (InValue.size() != 32 || !std::ranges::all_of(InValue, [](char Character) {
			return Character >= '0' && Character <= '9'
				|| Character >= 'a' && Character <= 'f';
		}))
		{
			SetError(OutError, "Cache key must be a lowercase 128-bit hexadecimal identity.");
			return {};
		}
		FCacheKey Result = FromHash(
			std::move(InBucket), FXxHash128::FromString(InValue));
		if (!Result.IsValid())
		{
			SetError(OutError, "Cache key must not be the zero identity.");
			return {};
		}
		if (OutError) OutError->clear();
		return Result;
	}

	auto FCacheKey::FromHash(FCacheBucket InBucket, FXxHash128 InHash) -> FCacheKey
	{
		FCacheKey Result;
		if (InBucket.IsValid() && !InHash.IsZero())
		{
			Result.Bucket = std::move(InBucket);
			Result.Hash = InHash;
		}
		return Result;
	}

	auto FCacheKey::ToString() const -> std::string
	{
		return IsValid() ? Hash.ToString() : std::string{};
	}

	auto GetCacheBackend() -> ICacheBackend& { return GRecordCache; }
}
