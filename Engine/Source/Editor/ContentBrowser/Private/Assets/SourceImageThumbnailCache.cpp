#include "Assets/SourceImageThumbnailCache.h"
#include "RHITransition.h"
#include "Misc/Paths.h"

#include "Assets/SourceImageThumbnailDecoder.h"
#include "Assets/SourceImageThumbnailDiskCache.h"

#include "DynamicRHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "Tasks/CancellationToken.h"
#include "Tasks/Task.h"

namespace Durin::ContentBrowser::Private
{
	enum class ESourceImageThumbnailState : uint8 { Queued, Loading, Uploading, Ready, Failed };

	namespace
	{
		constexpr uint32 MaximumConcurrentDecodes = 4;
		constexpr uint32 MaximumUploadsPerFrame = 2;
		constexpr uint64 ThumbnailMemoryBudget = 64ull * 1024ull * 1024ull;

		using FPathKey = std::filesystem::path::string_type;

		auto SourceKey(const std::string& Path) -> FPathKey
		{
			// A removed or renamed path need not exist. Keep the original spelling for I/O.
			auto Normalized = std::filesystem::path(Path).lexically_normal();
			if (Normalized.has_relative_path() && Normalized.filename().empty()) Normalized = Normalized.parent_path();
			return FPaths::MakePathComparisonKey(Normalized.make_preferred()).native();
		}

		// Transfers decoded pixels from a worker to the game-thread cache.
		struct FDecodeResult
		{
			FPathKey Key;
			uint64 Serial = 0;
			FDecodedSourceImageThumbnail Thumbnail;
			std::string Error;
			bool bSucceeded = false;
		};

		// Transfers an uploaded texture and byte cost into a cache entry.
		struct FUploadResult
		{
			FPathKey Key;
			uint64 Serial = 0;
			FTextureRHIRef Texture;
			uint32 Width = 0;
			uint32 Height = 0;
		};

		// Keeps worker queues alive independently from the public cache object.
		struct FAsyncThumbnailState
		{
			std::mutex Mutex;
			std::vector<FUploadResult> UploadedResults;
			bool bAcceptingResults = true;
			uint64 FirstAcceptedSerial = 1;
		};
	} // namespace

	FSourceImageThumbnailRequest::FSourceImageThumbnailRequest(std::string Path, uintmax_t Size,
		std::filesystem::file_time_type Time)
		: PhysicalPath(std::move(Path)), Key(SourceKey(PhysicalPath)), FileSize(Size), LastWriteTime(Time)
	{
	}

	// Owns asynchronous thumbnail state and coordinates decode and upload queues.
	struct FSourceImageThumbnailCache::FImpl
	{
		// Owns one thumbnail's state, texture, revision, and recency metadata.
		struct FEntry
		{
			~FEntry() { CancelDecode(); }

			auto CancelDecode() -> void
			{
				if (DecodeCancellation) DecodeCancellation->Cancel();
				DecodeCancellation.reset();
			}

			std::shared_ptr<Tasks::FCancellationToken> DecodeCancellation;
			std::string PhysicalPath;
			ESourceImageThumbnailState State = ESourceImageThumbnailState::Queued;
			uintmax_t FileSize = 0;
			std::filesystem::file_time_type LastWriteTime{};
			uint64 Serial = 0;
			uint64 LastDemand = 0;
			FTextureRHIRef Texture;
			uint32 Width = 0;
			uint32 Height = 0;
			bool bVisible = false;
			std::string Error;
		};

		std::map<FPathKey, FEntry> Entries;
		std::vector<FPathKey> Demand;
		std::deque<FPathKey> PendingRequests;
		std::set<std::pair<uint64, FPathKey>> Evictable;
		uint64 ResidentBytes = 0;
		std::vector<FDecodeResult> PendingUploads;
		std::shared_ptr<FAsyncThumbnailState> AsyncState = std::make_shared<FAsyncThumbnailState>();
		std::vector<Tasks::TTask<FDecodeResult>> Decodes;
		std::shared_ptr<FSourceImageThumbnailDiskCache> DiskCache = FSourceImageThumbnailDiskCache::GetShared();
		uint64 DemandRevision = 0;
		// Never reuse a generation after Clear, eviction, or rapid close/reopen.
		uint64 NextSerial = 1;

		auto ReleaseTexture(const FPathKey& Key, FEntry& Entry) -> void
		{
			if (!Entry.Texture) return;
			Evictable.erase({Entry.LastDemand, Key});
			ResidentBytes -= static_cast<uint64>(Entry.Width) * Entry.Height * 4;
			Entry.Texture = nullptr;
		}

		auto ResetEntry(const FPathKey& Key, FEntry& Entry, uintmax_t FileSize, const std::filesystem::file_time_type& LastWriteTime) -> void
		{
			Entry.CancelDecode();
			ReleaseTexture(Key, Entry);
			Entry.State = ESourceImageThumbnailState::Queued;
			Entry.FileSize = FileSize;
			Entry.LastWriteTime = LastWriteTime;
			Entry.Serial = NextSerial++;
			Entry.Width = 0;
			Entry.Height = 0;
			Entry.Error.clear();
		}

		auto DrainUploadResults() -> bool
		{
			std::vector<FUploadResult> Results;
			{
				std::lock_guard Lock(AsyncState->Mutex);
				Results.swap(AsyncState->UploadedResults);
			}
			for (FUploadResult& Result : Results)
			{
				auto It = Entries.find(Result.Key);
				if (It == Entries.end() || It->second.Serial != Result.Serial || It->second.State != ESourceImageThumbnailState::Uploading)
					continue;
				FEntry& Entry = It->second;
				if (!Result.Texture)
				{
					Entry.State = ESourceImageThumbnailState::Failed;
					Entry.Error = "Unable to create the preview texture.";
					continue;
				}
				Entry.Texture = std::move(Result.Texture);
				Entry.Width = Result.Width;
				Entry.Height = Result.Height;
				Entry.State = ESourceImageThumbnailState::Ready;
				ResidentBytes += static_cast<uint64>(Entry.Width) * Entry.Height * 4;
				if (!Entry.bVisible) Evictable.emplace(Entry.LastDemand, It->first);
			}
			return !Results.empty();
		}

		auto DrainDecodeResults() -> void
		{
			for (auto Flight = Decodes.begin(); Flight != Decodes.end();)
			{
				if (!Flight->IsCompleted()) { ++Flight; continue; }
				auto Result = std::move(Flight->GetResult());
				Flight = Decodes.erase(Flight);
				auto It = Entries.find(Result.Key);
				if (It == Entries.end() || It->second.Serial != Result.Serial || It->second.State != ESourceImageThumbnailState::Loading)
					continue;
				It->second.DecodeCancellation.reset();
				if (!Result.bSucceeded)
				{
					It->second.State = ESourceImageThumbnailState::Failed;
					It->second.Error = std::move(Result.Error);
					continue;
				}
				PendingUploads.push_back(std::move(Result));
			}
		}

		auto SubmitUploads() -> void
		{
			const uint32 UploadCount = std::min<uint32>(MaximumUploadsPerFrame, static_cast<uint32>(PendingUploads.size()));
			for (uint32 Index = 0; Index < UploadCount; ++Index)
			{
				FDecodeResult Result = std::move(PendingUploads.front());
				PendingUploads.erase(PendingUploads.begin());
				auto It = Entries.find(Result.Key);
				if (It == Entries.end() || It->second.Serial != Result.Serial || It->second.State != ESourceImageThumbnailState::Loading)
					continue;
				It->second.State = ESourceImageThumbnailState::Uploading;
				const std::weak_ptr<FAsyncThumbnailState> WeakState = AsyncState;
				const FPathKey Key = std::move(Result.Key);
				const uint64 Serial = Result.Serial;
				const uint32 Width = Result.Thumbnail.Width;
				const uint32 Height = Result.Thumbnail.Height;
				auto Pixels = std::make_shared<FByteBuffer>(std::move(Result.Thumbnail.Pixels));
				ENQUEUE_RENDER_COMMAND(UploadSourceImageThumbnail)([WeakState, Key, Serial, Width, Height, Pixels](FRHICommandListImmediate& CommandList) {
					FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create2D("SourceImageThumbnail", Width, Height, EPixelFormat::SRGBA8_UNORM);
					Desc.AddFlags(ETextureCreateFlags::ShaderResource);
					FTextureRHIRef Texture = GDynamicRHI->RHICreateTexture(CommandList, Desc);
					if (Texture)
					{
						const FUpdateTextureRegion2D Region(0, 0, 0, 0, Width, Height);
						CommandList.UpdateTexture2D(Texture, 0, 0, Region, Width * 4, *Pixels);
						CommandList.Transition({Texture, {ERHITextureAspect::Color, 0, 1, 0, 1},
							ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
					}
					if (const std::shared_ptr<FAsyncThumbnailState> State = WeakState.lock())
					{
						std::lock_guard Lock(State->Mutex);
						if (!State->bAcceptingResults || Serial < State->FirstAcceptedSerial) return;
						State->UploadedResults.push_back({Key, Serial, std::move(Texture), Width, Height});
					}
				});
			}
		}

		auto Enqueue(const FPathKey& Key, bool Visible) -> void
		{
			if (Visible) PendingRequests.push_back(Key);
			else PendingRequests.push_front(Key);
		}

		auto LaunchPendingDecodes() -> void
		{
			while (!PendingRequests.empty() && Decodes.size() < MaximumConcurrentDecodes)
			{
				const FPathKey Key = std::move(PendingRequests.back());
				PendingRequests.pop_back();
				const auto It = Entries.find(Key);
				if (It == Entries.end()) continue; // Removed before a decode slot became available.
				FEntry& Entry = It->second;
				Entry.State = ESourceImageThumbnailState::Loading;
				const uint64 Serial = Entry.Serial;
				Entry.DecodeCancellation = std::make_shared<Tasks::FCancellationToken>();
				auto Task = Tasks::Launch("DecodeSourceImageThumbnail", [Cache = DiskCache, Key, Serial,
					PhysicalPath = Entry.PhysicalPath, Cancellation = Entry.DecodeCancellation]() {
					FDecodeResult Result;
					Result.Key = Key;
					Result.Serial = Serial;
					auto Decoded = Cache->LoadOrGenerate(PhysicalPath, *Cancellation);
					Result.bSucceeded = Decoded.has_value();
					if (Decoded) Result.Thumbnail = std::move(*Decoded);
					else Result.Error = std::move(Decoded.error());
					return Result;
				});
				Decodes.push_back(std::move(Task));
			}
		}

		auto EvictToBudget() -> void
		{
			while (ResidentBytes > ThumbnailMemoryBudget && !Evictable.empty())
			{
				auto It = Entries.find(Evictable.begin()->second);
				ReleaseTexture(It->first, It->second);
				Entries.erase(It);
			}
		}

		// Only the previous window can lose demand. Cold entries already participate in eviction.
		auto RetirePrevious(std::span<const FPathKey> Previous) -> void
		{
			for (const auto& Key : Previous)
			{
				auto It = Entries.find(Key);
				if (It == Entries.end() || It->second.LastDemand == DemandRevision) continue;
				auto& Entry = It->second;
				if (!Entry.Texture) Entries.erase(It);
				else if (Entry.bVisible) Evictable.emplace(Entry.LastDemand, Key);
			}
		}
	};

	FSourceImageThumbnailCache::FSourceImageThumbnailCache()
		: Impl(std::make_unique<FImpl>())
	{
	}

	FSourceImageThumbnailCache::~FSourceImageThumbnailCache()
	{
		{
			std::lock_guard Lock(Impl->AsyncState->Mutex);
			Impl->AsyncState->bAcceptingResults = false;
			Impl->AsyncState->UploadedResults.clear();
		}
		Impl->Entries.clear();
		for (const auto& Task : Impl->Decodes) (void)Task.Wait();
		Impl->Decodes.clear();
		if (GRenderingThread) FlushRenderingCommands();
	}

	auto FSourceImageThumbnailCache::SetDemand(std::span<const FSourceImageThumbnailRequest> Requests) -> void
	{
		++Impl->DemandRevision;
		Impl->PendingRequests.clear();
		const auto Previous = std::exchange(Impl->Demand, {});
		Impl->Demand.reserve(Requests.size());
		for (const auto& Request : Requests)
		{
			auto [It, Inserted] = Impl->Entries.try_emplace(Request.Key);
			auto& Entry = It->second;
			const bool Visible = Request.Priority == EAssetThumbnailPriority::Visible;
			if (Entry.LastDemand == Impl->DemandRevision)
			{
				Entry.bVisible |= Visible;
				continue;
			}
			if (Inserted || Entry.FileSize != Request.FileSize || Entry.LastWriteTime != Request.LastWriteTime)
				Impl->ResetEntry(It->first, Entry, Request.FileSize, Request.LastWriteTime);
			if (Entry.Texture) Impl->Evictable.erase({Entry.LastDemand, It->first});
			Entry.PhysicalPath = Request.PhysicalPath;
			Impl->Demand.push_back(It->first);
			Entry.LastDemand = Impl->DemandRevision;
			Entry.bVisible = Visible;
		}
		Impl->RetirePrevious(Previous);
		for (const auto& Key : Impl->Demand)
		{
			const auto& Entry = Impl->Entries.at(Key);
			if (Entry.State == ESourceImageThumbnailState::Queued) Impl->Enqueue(Key, Entry.bVisible);
			else if (Entry.Texture && !Entry.bVisible) Impl->Evictable.emplace(Entry.LastDemand, Key);
		}
		std::erase_if(Impl->PendingUploads, [&](const auto& Result) {
			auto It = Impl->Entries.find(Result.Key);
			return It == Impl->Entries.end() || It->second.Serial != Result.Serial;
		});
		Impl->EvictToBudget();
		Impl->LaunchPendingDecodes();
	}

	auto FSourceImageThumbnailCache::Find(const FSourceImageThumbnailRequest& Request) const -> FAssetThumbnailView
	{
		const auto It = Impl->Entries.find(Request.Key);
		if (It == Impl->Entries.end() || It->second.LastDemand != Impl->DemandRevision) return {};
		const FImpl::FEntry& Entry = It->second;
		return {
			.State = Entry.State == ESourceImageThumbnailState::Ready ? EAssetThumbnailState::Ready
				: Entry.State == ESourceImageThumbnailState::Failed ? EAssetThumbnailState::Failed
				: EAssetThumbnailState::Pending,
			.Texture = Entry.Texture,
			.Width = Entry.Width,
			.Height = Entry.Height,
			.Diagnostic = Entry.Error};
	}

	auto FSourceImageThumbnailCache::Tick() -> void
	{
		if (Impl->DrainUploadResults()) Impl->EvictToBudget();
		Impl->DrainDecodeResults();
		Impl->SubmitUploads();
		Impl->LaunchPendingDecodes();
	}

	auto FSourceImageThumbnailCache::CancelPendingRequests() -> void
	{
		++Impl->DemandRevision;
		Impl->PendingRequests.clear();
		Impl->PendingUploads.clear();
		{
			std::lock_guard Lock(Impl->AsyncState->Mutex);
			Impl->AsyncState->FirstAcceptedSerial = Impl->NextSerial;
			Impl->AsyncState->UploadedResults.clear();
		}
		Impl->RetirePrevious(Impl->Demand);
		Impl->Demand.clear();
		Impl->EvictToBudget();
	}

	auto FSourceImageThumbnailCache::ApplyContentChanges(std::span<const FContentChange> Changes) -> void
	{
		auto Invalidate = [&](auto It, bool Removed) {
			auto& [Key, Entry] = *It;
			if (Removed || Entry.LastDemand != Impl->DemandRevision)
			{
				Impl->ReleaseTexture(Key, Entry);
				Impl->Entries.erase(It);
			}
			else if (Entry.State != ESourceImageThumbnailState::Queued)
			{
				Impl->ResetEntry(Key, Entry, Entry.FileSize, Entry.LastWriteTime);
				Impl->Enqueue(Key, Entry.bVisible);
			}
		};
		auto InvalidatePath = [&](FPathKey Key, bool Directory, bool Removed) {
			if (Key.empty()) return;
			if (!Directory)
			{
				if (auto It = Impl->Entries.find(Key); It != Impl->Entries.end()) Invalidate(It, Removed);
				return;
			}
			constexpr auto Separator = std::filesystem::path::preferred_separator;
			if (Key.back() != Separator) Key += Separator;
			for (auto It = Impl->Entries.lower_bound(Key); It != Impl->Entries.end() && It->first.starts_with(Key);)
				Invalidate(It++, Removed);
		};
		for (const auto& Change : Changes)
		{
			// Discovery reports child changes separately from the directory timestamp.
			if (Change.bDirectory && Change.Kind == EContentChangeKind::Modified) continue;
			auto New = SourceKey(Change.NewPhysicalPath);
			if (!Change.OldPhysicalPath.empty() && Change.OldPhysicalPath != Change.NewPhysicalPath)
			{
				auto Old = SourceKey(Change.OldPhysicalPath);
				if (Old != New) InvalidatePath(std::move(Old), Change.bDirectory,
					Change.Kind == EContentChangeKind::Removed || Change.Kind == EContentChangeKind::Renamed);
			}
			InvalidatePath(std::move(New), Change.bDirectory, false);
		}
	}

	auto FSourceImageThumbnailCache::Clear() -> void
	{
		CancelPendingRequests();
		Impl->Entries.clear();
		Impl->Evictable.clear();
		Impl->ResidentBytes = 0;
	}
} // namespace Durin::ContentBrowser::Private
