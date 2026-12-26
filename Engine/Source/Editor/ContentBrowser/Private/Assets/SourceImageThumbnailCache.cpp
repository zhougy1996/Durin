#include "Assets/SourceImageThumbnailCache.h"
#include "RHITransition.h"
#include "AssetRegistry/ContentChangeScopes.h"

#include "Assets/SourceImageThumbnailDecoder.h"
#include "Assets/SourceImageThumbnailDiskCache.h"

#include "DynamicRHI.h"
#include "MonaCoreGlobals.h"
#include "MonaUIBackend.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "Thumbnail/ThumbnailStorage.h"
#include "Tasks/Task.h"

namespace Durin::ContentBrowser::Private
{
	enum class ESourceImageThumbnailState : uint8 { NotRequested, Queued, Loading, Uploading, Ready, Failed };

	namespace
	{
		constexpr uint32 ThumbnailMaximumDimension = 256;
		constexpr uint32 MaximumConcurrentDecodes = 4;
		constexpr uint32 MaximumUploadsPerFrame = 2;
		constexpr uint64 ThumbnailMemoryBudget = 64ull * 1024ull * 1024ull;

		// Transfers decoded pixels from a worker to the game-thread cache.
		struct FDecodeResult
		{
			std::string PhysicalPath;
			uint64 Serial = 0;
			FDecodedSourceImageThumbnail Thumbnail;
			std::string Error;
			bool bSucceeded = false;
		};

		// Transfers an uploaded texture and byte cost into a cache entry.
		struct FUploadResult
		{
			std::string PhysicalPath;
			uint64 Serial = 0;
			FTextureRHIRef Texture;
			uint32 Width = 0;
			uint32 Height = 0;
			bool bHasTransparency = false;
		};

		// Keeps worker queues alive independently from the public cache object.
		struct FAsyncThumbnailState
		{
			Tasks::FCancellationToken Cancellation;
			std::mutex Mutex;
			std::vector<FUploadResult> UploadedResults;
			std::shared_ptr<FSourceImageThumbnailDiskCache> DiskCache = std::make_shared<FSourceImageThumbnailDiskCache>();
			bool bAcceptingResults = true;
			uint64 FirstAcceptedSerial = 1;
		};
	} // namespace

	// Owns asynchronous thumbnail state and coordinates decode and upload queues.
	struct FSourceImageThumbnailCache::FImpl
	{
		// Owns one thumbnail's state, texture, revision, and recency metadata.
		struct FEntry
		{
			ESourceImageThumbnailState State = ESourceImageThumbnailState::NotRequested;
			uintmax_t FileSize = 0;
			std::filesystem::file_time_type LastWriteTime{};
			uint64 Serial = 0;
			uint64 LastUsedFrame = 0;
			uint64 RequestedFrame = 0;
			FTextureRHIRef Texture;
			uint32 Width = 0;
			uint32 Height = 0;
			bool bHasTransparency = false;
			bool bVisible = false;
			std::string Error;
		};

		// Captures the source identity required by one queued decode request.
		struct FPendingRequest
		{
			std::string PhysicalPath;
			bool bVisible = false;
		};

		std::unordered_map<std::string, FEntry> Entries;
		std::unordered_map<std::string, std::string> IdentityToSource;
		std::vector<FPendingRequest> PendingRequests;
		std::vector<FDecodeResult> PendingUploads;
		std::shared_ptr<FAsyncThumbnailState> AsyncState = std::make_shared<FAsyncThumbnailState>();
		std::vector<Tasks::TTask<FDecodeResult>> Decodes;
		std::unordered_set<std::string> BypassDiskSources;
		uint64 FrameNumber = 0;
		// Never reuse a generation after Clear, eviction, or rapid close/reopen.
		uint64 NextSerial = 1;
		bool bShuttingDown = false;

		auto UnregisterTexture(FEntry& Entry) -> void
		{
			if (Entry.Texture && Mona::GetActiveUIBackend())
				Mona::GetActiveUIBackend()->UnregisterTexture(Entry.Texture);
			Entry.Texture = nullptr;
		}

		auto ResetEntry(FEntry& Entry, uintmax_t FileSize, const std::filesystem::file_time_type& LastWriteTime) -> void
		{
			UnregisterTexture(Entry);
			Entry.State = ESourceImageThumbnailState::NotRequested;
			Entry.FileSize = FileSize;
			Entry.LastWriteTime = LastWriteTime;
			Entry.Serial = NextSerial++;
			Entry.RequestedFrame = 0;
			Entry.Width = 0;
			Entry.Height = 0;
			Entry.bHasTransparency = false;
			Entry.Error.clear();
		}

		auto DrainUploadResults() -> void
		{
			std::vector<FUploadResult> Results;
			{
				std::lock_guard Lock(AsyncState->Mutex);
				Results.swap(AsyncState->UploadedResults);
			}
			for (FUploadResult& Result : Results)
			{
				auto It = Entries.find(Result.PhysicalPath);
				if (It == Entries.end() || It->second.Serial != Result.Serial || It->second.State != ESourceImageThumbnailState::Uploading)
					continue;
				FEntry& Entry = It->second;
				if (!Result.Texture || !Mona::GetActiveUIBackend())
				{
					Entry.State = ESourceImageThumbnailState::Failed;
					Entry.Error = "Unable to create the preview texture.";
					continue;
				}
				Mona::GetActiveUIBackend()->RegisterTexture(Result.Texture);
				Entry.Texture = std::move(Result.Texture);
				Entry.Width = Result.Width;
				Entry.Height = Result.Height;
				Entry.bHasTransparency = Result.bHasTransparency;
				Entry.State = ESourceImageThumbnailState::Ready;
				Entry.LastUsedFrame = FrameNumber;
			}
		}

		auto DrainDecodeResults() -> void
		{
			for (auto Flight = Decodes.begin(); Flight != Decodes.end();)
			{
				if (!Flight->IsCompleted()) { ++Flight; continue; }
				auto Result = std::move(Flight->GetResult());
				Flight = Decodes.erase(Flight);
				auto It = Entries.find(Result.PhysicalPath);
				if (It == Entries.end() || It->second.Serial != Result.Serial || It->second.State != ESourceImageThumbnailState::Loading)
					continue;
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
				auto It = Entries.find(Result.PhysicalPath);
				if (It == Entries.end() || It->second.Serial != Result.Serial || It->second.State != ESourceImageThumbnailState::Loading)
					continue;
				It->second.State = ESourceImageThumbnailState::Uploading;
				const std::weak_ptr<FAsyncThumbnailState> WeakState = AsyncState;
				const std::string PhysicalPath = std::move(Result.PhysicalPath);
				const uint64 Serial = Result.Serial;
				const uint32 Width = Result.Thumbnail.Width;
				const uint32 Height = Result.Thumbnail.Height;
				const bool bHasTransparency = Result.Thumbnail.bHasTransparency;
				auto Pixels = std::make_shared<FByteBuffer>(std::move(Result.Thumbnail.Pixels));
				ENQUEUE_RENDER_COMMAND(UploadSourceImageThumbnail)([WeakState, PhysicalPath, Serial, Width, Height, bHasTransparency, Pixels](FRHICommandListImmediate& CommandList) {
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
						State->UploadedResults.push_back({PhysicalPath, Serial, std::move(Texture), Width, Height, bHasTransparency});
					}
				});
			}
		}

		auto LaunchPendingDecodes() -> void
		{
			std::ranges::stable_sort(PendingRequests, [](const FPendingRequest& A, const FPendingRequest& B) { return A.bVisible && !B.bVisible; });
			for (const FPendingRequest& Request : PendingRequests)
			{
				if (Decodes.size() >= MaximumConcurrentDecodes) break;
				auto It = Entries.find(Request.PhysicalPath);
				if (It == Entries.end() || It->second.State != ESourceImageThumbnailState::Queued) continue;
				FEntry& Entry = It->second;
				Entry.State = ESourceImageThumbnailState::Loading;
				const uint64 Serial = Entry.Serial;
				const uintmax_t FileSize = Entry.FileSize;
				const std::filesystem::file_time_type LastWriteTime = Entry.LastWriteTime;
				const std::string PhysicalPath = Request.PhysicalPath;
				const std::shared_ptr<FAsyncThumbnailState> State = AsyncState;
				const std::shared_ptr<FSourceImageThumbnailDiskCache> DiskCache = State->DiskCache;
				auto Task = Tasks::Launch("DecodeSourceImageThumbnail", [State, DiskCache, PhysicalPath, FileSize, LastWriteTime, Serial, BypassDisk = BypassDiskSources.contains(PhysicalPath)]() {
					FDecodeResult Result;
					Result.PhysicalPath = PhysicalPath;
					Result.Serial = Serial;
					if (State->Cancellation.IsCanceled()) { Result.Error = "Source image thumbnail request canceled."; return Result; }
					auto Decoded = BypassDisk
						? DecodeSourceImageThumbnail(PhysicalPath, 256)
						: DiskCache->LoadOrGenerate(PhysicalPath, FileSize, LastWriteTime);
					Result.bSucceeded = Decoded.has_value();
					if (Decoded) Result.Thumbnail = std::move(*Decoded);
					else Result.Error = std::move(Decoded.error());
					return Result;
				});
				Decodes.push_back(std::move(Task));
			}
			std::erase_if(PendingRequests, [&](const FPendingRequest& Request) {
				const auto Entry = Entries.find(Request.PhysicalPath);
				return Entry == Entries.end() || Entry->second.State != ESourceImageThumbnailState::Queued;
			});
		}

		auto EvictToBudget() -> void
		{
			std::vector<FThumbnailBudgetEntry> BudgetEntries;
			BudgetEntries.reserve(Entries.size());
			for (const auto& [Path, Entry] : Entries)
			{
				BudgetEntries.push_back({
					.Key = Path,
					.Bytes = Entry.Texture ? static_cast<uint64>(Entry.Width) * Entry.Height * 4 : 0,
					.LastUsed = Entry.LastUsedFrame,
					.bPinned = Entry.bVisible});
			}
			for (const std::string& Key : SelectThumbnailBudgetEvictions(BudgetEntries, ThumbnailMemoryBudget))
				if (auto It = Entries.find(Key); It != Entries.end())
				{
					UnregisterTexture(It->second);
					Entries.erase(It);
				}
		}
	};

	FSourceImageThumbnailCache::FSourceImageThumbnailCache()
		: Impl(std::make_unique<FImpl>())
	{
	}



	FSourceImageThumbnailCache::~FSourceImageThumbnailCache()
	{
		Shutdown();
	}

	auto FSourceImageThumbnailCache::BeginFrame() -> void
	{
		if (Impl->bShuttingDown) return;
		++Impl->FrameNumber;
		for (auto& [Path, Entry] : Impl->Entries) Entry.bVisible = false;
		Impl->DrainUploadResults();
		Impl->DrainDecodeResults();
	}

	auto FSourceImageThumbnailCache::Request(const FSourceImageThumbnailRequest& Request) -> void
	{
		if (Impl->bShuttingDown)
		{
			DURIN_WARN("Source-image thumbnail request rejected after cache shutdown.");
			return;
		}
		if (Request.Identity.empty() || Request.PhysicalPath.empty()) return;
		const std::string Identity(Request.Identity);
		const std::string Key(Request.PhysicalPath);
		Impl->IdentityToSource.insert_or_assign(Identity, Key);

		auto [It, bInserted] = Impl->Entries.try_emplace(Key);
		FImpl::FEntry& Entry = It->second;
		if (bInserted || Entry.FileSize != Request.FileSize || Entry.LastWriteTime != Request.LastWriteTime)
			Impl->ResetEntry(Entry, Request.FileSize, Request.LastWriteTime);
		const bool bVisible = Request.Priority == EAssetThumbnailPriority::Visible;
		Entry.bVisible |= bVisible;
		Entry.LastUsedFrame = Impl->FrameNumber;
		if (Entry.RequestedFrame == Impl->FrameNumber)
		{
			if (Entry.State == ESourceImageThumbnailState::Queued && bVisible)
			{
				const auto Pending = std::ranges::find_if(Impl->PendingRequests,
					[&](const FImpl::FPendingRequest& PendingRequest) { return PendingRequest.PhysicalPath == Key; });
				if (Pending != Impl->PendingRequests.end()) Pending->bVisible = true;
			}
			return;
		}
		Entry.RequestedFrame = Impl->FrameNumber;
		if (Entry.State == ESourceImageThumbnailState::NotRequested)
		{
			Entry.State = ESourceImageThumbnailState::Queued;
			Impl->PendingRequests.push_back({Key, bVisible});
		}
		else if (Entry.State == ESourceImageThumbnailState::Queued && bVisible)
		{
			auto Pending = std::ranges::find_if(Impl->PendingRequests, [&](const FImpl::FPendingRequest& Request) { return Request.PhysicalPath == Key; });
			if (Pending != Impl->PendingRequests.end())
				Pending->bVisible = true;
			else
				Impl->PendingRequests.push_back({Key, true});
		}
		else if (Entry.State == ESourceImageThumbnailState::Queued)
		{
			const auto Pending = std::ranges::find_if(Impl->PendingRequests, [&](const FImpl::FPendingRequest& Request) { return Request.PhysicalPath == Key; });
			if (Pending == Impl->PendingRequests.end()) Impl->PendingRequests.push_back({Key, false});
		}
	}

	auto FSourceImageThumbnailCache::Find(std::string_view Identity) const -> FContentBrowserThumbnailView
	{
		const auto IdentityIt = Impl->IdentityToSource.find(std::string(Identity));
		if (IdentityIt == Impl->IdentityToSource.end()) return {};
		const auto It = Impl->Entries.find(IdentityIt->second);
		if (It == Impl->Entries.end()) return {};
		const FImpl::FEntry& Entry = It->second;
		FAssetThumbnailView View{
			.State = Entry.State == ESourceImageThumbnailState::Ready ? EAssetThumbnailState::Ready
				: Entry.State == ESourceImageThumbnailState::Failed ? EAssetThumbnailState::Failed
				: Entry.State == ESourceImageThumbnailState::NotRequested ? EAssetThumbnailState::None : EAssetThumbnailState::Pending,
			.Texture = Entry.Texture,
			.Width = Entry.Width,
			.Height = Entry.Height,
			.Diagnostic = Entry.Error};
		return {std::move(View), Entry.bHasTransparency};
	}

	auto FSourceImageThumbnailCache::EndFrame() -> void
	{
		if (Impl->bShuttingDown) return;
		// Only the current demand window may launch work. In-flight decodes
		// finish independently and their generation is checked at publication.
		std::erase_if(Impl->Entries, [&](const auto& Pair) {
			return Pair.second.RequestedFrame != Impl->FrameNumber && !Pair.second.Texture;
		});
		std::erase_if(Impl->PendingUploads, [&](const auto& Result) {
			auto It = Impl->Entries.find(Result.PhysicalPath);
			return It == Impl->Entries.end() || It->second.Serial != Result.Serial;
		});
		Impl->SubmitUploads();
		Impl->LaunchPendingDecodes();
		Impl->EvictToBudget();
		std::erase_if(Impl->IdentityToSource, [&](const auto& Pair) { return !Impl->Entries.contains(Pair.second); });
	}

	auto FSourceImageThumbnailCache::CancelPendingRequests() -> void
	{
		Impl->PendingRequests.clear();
		Impl->PendingUploads.clear();
		if (Impl->AsyncState)
		{
			std::lock_guard Lock(Impl->AsyncState->Mutex);
			Impl->AsyncState->FirstAcceptedSerial = Impl->NextSerial;
			Impl->AsyncState->UploadedResults.clear();
		}
		std::erase_if(Impl->Entries, [](const auto& Pair) { return !Pair.second.Texture; });
		std::erase_if(Impl->IdentityToSource, [&](const auto& Pair) { return !Impl->Entries.contains(Pair.second); });
	}

	auto FSourceImageThumbnailCache::ApplyContentChanges(const FContentChangeBatch& Changes) -> void
	{
		// Cached textures can outlive visible rows, even when reimport preserves size and timestamp.
		std::vector<std::string> Affected;
		for (const auto& [Identity, Path] : Impl->IdentityToSource)
			if (Changes.bFullRefresh || std::ranges::any_of(Changes.Changes, [&](const FContentChange& Change) {
				return ContentChangeScopes::SamePath(Path, Change.OldPhysicalPath)
					|| ContentChangeScopes::SamePath(Path, Change.NewPhysicalPath)
					|| (Change.bDirectory && ContentChangeScopes::Within(Path, Change.OldPhysicalPath));
			})) Affected.push_back(Identity);
		for (const auto& Identity : Affected) Invalidate(Identity);
	}

	auto FSourceImageThumbnailCache::Invalidate(std::string_view Identity) -> void
	{
		const auto Mapping = Impl->IdentityToSource.find(std::string(Identity));
		if (Mapping == Impl->IdentityToSource.end()) return;
		const auto Path = Mapping->second;
		const auto It = Impl->Entries.find(Path);
		if (It != Impl->Entries.end())
		{
			Impl->ResetEntry(It->second, It->second.FileSize, It->second.LastWriteTime);
		}
		// Explicit changes can preserve timestamps. Do not resurrect an old disk result.
		Impl->BypassDiskSources.insert(Path);
		std::erase_if(Impl->PendingRequests, [&](const auto& Request) { return Request.PhysicalPath == Path; });
		std::erase_if(Impl->PendingUploads, [&](const auto& Result) { return Result.PhysicalPath == Path; });
		Impl->IdentityToSource.erase(Mapping);
	}

	auto FSourceImageThumbnailCache::Clear() -> void
	{
		CancelPendingRequests();
		for (auto& [Path, Entry] : Impl->Entries) Impl->UnregisterTexture(Entry);
		Impl->Entries.clear();
		Impl->IdentityToSource.clear();
	}

	auto FSourceImageThumbnailCache::Shutdown() -> void
	{
		if (Impl->bShuttingDown) return;
		Impl->bShuttingDown = true;
		{
			std::lock_guard Lock(Impl->AsyncState->Mutex);
			Impl->AsyncState->bAcceptingResults = false;
			Impl->AsyncState->UploadedResults.clear();
		}
		Impl->AsyncState->Cancellation.Cancel();
		for (const auto& Task : Impl->Decodes) (void)Task.Wait();
		Impl->Decodes.clear();
		if (GRenderingThread) FlushRenderingCommands();
		Clear();
		Impl->AsyncState.reset();
	}

	auto FSourceImageThumbnailCache::IsShuttingDown() const -> bool
	{
		return Impl->bShuttingDown;
	}
} // namespace Durin::ContentBrowser::Private
