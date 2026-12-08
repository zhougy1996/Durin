#include "Thumbnail/AssetThumbnailCache.h"

#include "Async/AsyncFileHandle.h"
#include "Threading/QueuedThreadPool.h"
#include "Image/ImageEncoder.h"
#include "Image/ImageDecoder.h"
#include "Threading/Task.h"
#include "DObject/PackageFormat.h"
#include "Thumbnail/ThumbnailImage.h"

namespace Durin
{
	struct FAssetThumbnailCache::FImpl
	{
		static constexpr size_t MaximumCacheReads = 8;
		static constexpr size_t MaximumQueuedSaves = 8;
		// Background store operations are serialized, including the initial index scan.
		struct FCacheState
		{
			FThumbnailObjectStoreSettings Settings;
			std::unique_ptr<FThumbnailObjectStore> Store;
			auto GetStore() -> FThumbnailObjectStore&
			{
				if (!Store) Store = std::make_unique<FThumbnailObjectStore>(Settings);
				return *Store;
			}
		};
		struct FCacheResult
		{
			FByteBuffer Pixels;
			bool bSucceeded = false;
			bool bInvalid = false;
			uint64 Evictions = 0;
		};
		struct FCacheRead
		{
			std::string Key;
			FAssetThumbnailOutputSettings Output;
			std::shared_ptr<TPromise<FThumbnailCacheReadResult>> Promise;
			uint64 ReservedBytes = 0;
			std::filesystem::path PackageFile;
			std::string ObjectName;
		};

		struct FCacheWrite
		{
			std::string Key;
			FByteBuffer Bytes;
			uint32 Width = 0;
			uint32 Height = 0;
		};

		FImpl(FThumbnailObjectStoreSettings Settings, uint64 InBudget)
			: Cache(std::make_shared<FCacheState>(std::move(Settings)))
			, CpuBudgetBytes(InBudget)
		{
			Cache->Settings.bBatchIndexWrites = true;
		}

		std::shared_ptr<FCacheState> Cache;
		uint64 CpuBudgetBytes;
		FThumbnailCacheStats Stats;
		std::deque<FCacheRead> Reads;
		// Deque entries stay stable until their completed result is consumed.
		// Workers capture values, never this game-thread-only observer.
		FCacheRead* ActiveRead = nullptr;
		std::deque<FCacheWrite> Writes;
		Tasks::TTask<FCacheResult> CacheTask;
		TFuture<FCacheResult> FileWork;
		Tasks::TTask<FCacheWrite> EncodeTask;
		std::deque<FCacheWrite> PendingEncodes;
		std::string EncodingKey;
		std::unordered_set<std::string> Invalidations;
		uint64 EncodingBytes = 0;
		uint64 ActiveWriteBytes = 0;
		uint64 RetainedBytes = 0;
		bool bNeedsIndexFlush = false;
		bool bMaintenanceTask = false;

		auto PumpEncoding() -> void
		{
			if (EncodeTask.IsValid())
			{
				if (!EncodeTask.IsCompleted()) return;
				auto Encoded = std::move(EncodeTask.GetResult());
				EncodeTask = {};
				RetainedBytes -= EncodingBytes;
				if (EncodingKey.empty())
					++Stats.CacheWritesSkipped;
				else if (Encoded.Bytes.empty())
					++Stats.CacheWriteFailures;
				else if (Encoded.Bytes.size() > CpuBudgetBytes
						 || RetainedBytes > CpuBudgetBytes - Encoded.Bytes.size())
					++Stats.CacheWritesSkipped;
				else
				{
					RetainedBytes += Encoded.Bytes.size();
					Writes.push_back(std::move(Encoded));
				}
			}
			if (PendingEncodes.empty()) return;
			FCacheWrite Write = std::move(PendingEncodes.front());
			PendingEncodes.pop_front();
			EncodingKey = Write.Key;
			EncodingBytes = Write.Bytes.size();
			EncodeTask = Tasks::Launch("EncodeAssetThumbnailCache", [Write = std::move(Write)]() mutable {
				FByteBuffer Encoded;
				(void)Image::EncodeRgba8Png(Write.Bytes, Write.Width, Write.Height, Encoded);
				Write.Bytes = std::move(Encoded);
				return std::move(Write);
			});
		}

		template<typename F>
		auto QueueFileWork(const char* Name, F Work) -> void
		{
			TPromise<FCacheResult> Completion;
			FileWork = Completion.GetFuture();
			// Rejection or discard abandons the promise and releases the observer.
			GetAsyncFileIOThreadPool().Enqueue(Name, [Work = std::move(Work), Completion = std::move(Completion)]() mutable {
				Completion.SetValue(Work());
			});
		}

		auto PumpCache() -> void
		{
			PumpEncoding();
			if (CacheTask.IsValid() || FileWork.IsValid())
			{
				FCacheResult Result;
				if (FileWork.IsValid())
				{
					if (!FileWork.IsReady()) return;
					if (FileWork.GetState() == EFutureState::Succeeded) Result = FileWork.Consume();
					else
					{
						Result.bInvalid = ActiveRead != nullptr;
						FileWork.Reset();
					}
				}
				else
				{
					if (!CacheTask.IsCompleted()) return;
					Result = std::move(CacheTask.GetResult());
					CacheTask = {};
				}
				Stats.Evictions = std::max(Stats.Evictions, Result.Evictions);
				if (ActiveRead && Result.bInvalid && !bMaintenanceTask)
					Invalidations.insert(ActiveRead->Key);
				else if (ActiveRead)
				{
					(void)ActiveRead->Promise->TrySetValue({std::move(Result.Pixels), Result.bInvalid});
					RetainedBytes -= ActiveRead->ReservedBytes;
					Reads.pop_front();
					ActiveRead = nullptr;
				}
				else if (!bMaintenanceTask)
				{
					RetainedBytes -= ActiveWriteBytes;
					bNeedsIndexFlush |= Result.bSucceeded;
					if (Result.bSucceeded)
						++Stats.CacheWrites;
					else
						++Stats.CacheWriteFailures;
				}
				bMaintenanceTask = false;
			}
			if (!Invalidations.empty())
			{
				bMaintenanceTask = true;
				bNeedsIndexFlush = true;
				QueueFileWork("InvalidateAssetThumbnailCache",
					[State = Cache, Keys = std::exchange(Invalidations, {}), bInvalidRead = ActiveRead != nullptr] {
						for (const auto& Key : Keys) State->GetStore().Invalidate(Key);
						return FCacheResult{.bInvalid = bInvalidRead};
					});
				return;
			}
			const auto Next = Reads.begin();
			if (Next != Reads.end())
			{
				ActiveRead = &*Next;
				FCacheRead& Read = *Next;
				struct FEncodedRead
				{
					FSharedByteBuffer Bytes;
					bool bHit = false;
					uint32 Width = 0, Height = 0;
					uint64 Evictions = 0;
				};
				auto Encoded = std::make_shared<FEncodedRead>();
				// Retiring the last producer releases the decoder even if a store operation throws.
				struct FReadCompletion
				{
					Tasks::FTaskEvent Ready{"Thumbnail bytes ready"};
					~FReadCompletion() { Ready.Trigger(); }
				};
				auto Completion = std::make_shared<FReadCompletion>();
				CacheTask = Tasks::Launch("DecodeAssetThumbnailCache", [Encoded, Output = Read.Output, Budget = CpuBudgetBytes] {
					FCacheResult Result{.Evictions = Encoded->Evictions};
					if (!Encoded->bHit) return Result;
					const bool FromPackage = Encoded->Width != 0;
					const uint32 Width = FromPackage ? Encoded->Width : Output.Width;
					const uint32 Height = FromPackage ? Encoded->Height : Output.Height;
					const uint64 Pixels = uint64(Width) * Height;
					const bool Resize = Width != Output.Width || Height != Output.Height;
					const uint64 OutputBytes = Resize ? uint64(Output.Width) * Output.Height * 4 : 0;
					if (OutputBytes > Budget || Pixels > (Budget - OutputBytes) / 4) return Result;
					auto Decoded = Image::DecodeImageFromMemory(Encoded->Bytes.GetBytes(),
						{.MaximumEncodedBytes = Encoded->Bytes.GetSize(), .MaximumDecodedPixels = Pixels});
					if (Decoded && Decoded->Width == Width && Decoded->Height == Height)
						Result.Pixels = Resize ? ResizeThumbnailBilinear(*Decoded, Output.Width, Output.Height)
							: std::move(Decoded->Pixels);
					else Result.bInvalid = !FromPackage; // Only the independent store can be invalidated here.
					return Result;
				}, Completion->Ready);
				GetAsyncFileIOThreadPool().Enqueue("ReadAssetThumbnailCache", [State = Cache, Key = Read.Key,
					File = Read.PackageFile, Name = Read.ObjectName, Budget = CpuBudgetBytes, Encoded, Completion]() mutable {
#if DURIN_WITH_EDITORONLY_DATA
					FThumbnailMap Images;
					if (!File.empty() && ObjectPackage::LoadThumbnailsFromPackage(File, std::span{&Name, 1}, Images, Budget))
					{
						if (auto It = Images.find(Name); It != Images.end() && !It->second.CompressedImageData.empty())
						{
							Encoded->Bytes = FSharedByteBuffer::Take(std::move(It->second.CompressedImageData));
							Encoded->Width = It->second.Width;
							Encoded->Height = It->second.Height;
							Encoded->bHit = true;
							return;
						}
					}
#endif
					if (Key.empty()) return;
					State->GetStore().LoadAsync(std::move(Key), [State, Encoded, Completion](EThumbnailObjectLoadResult Status, FSharedByteBuffer Bytes) {
						Encoded->Bytes = std::move(Bytes);
						Encoded->bHit = Status == EThumbnailObjectLoadResult::Hit;
						Encoded->Evictions = State->GetStore().GetStats().Evictions;
					});
				});
				return;
			}
			if (Writes.empty())
			{
				if (bNeedsIndexFlush && !EncodeTask.IsValid() && PendingEncodes.empty())
				{
					bNeedsIndexFlush = false;
					bMaintenanceTask = true;
					QueueFileWork("FlushAssetThumbnailIndex", [State = Cache] {
						State->GetStore().Flush();
						return FCacheResult{};
					});
				}
				return;
			}
			FCacheWrite Write = std::move(Writes.front());
			Writes.pop_front();
			ActiveWriteBytes = Write.Bytes.size();
			QueueFileWork("SaveAssetThumbnailCache", [State = Cache, Write = std::move(Write)] {
				FCacheResult Result;
				const FByteView Bytes = Write.Bytes;
				auto& Store = State->GetStore();
				Result.bSucceeded = Store.Store(Write.Key, Bytes);
				Result.Evictions = Store.GetStats().Evictions;
				return Result;
			});
		}

		auto QueueWrite(std::string Key, FByteView Bytes, uint32 Width, uint32 Height) -> void
		{
			// Persistence is optional. A slow disk must not accumulate unlimited pixels
			// or hold back display and capture admission.
			if (Writes.size() + PendingEncodes.size() + (EncodeTask.IsValid() ? 1u : 0u) >= MaximumQueuedSaves
				|| Bytes.size() > CpuBudgetBytes
				|| RetainedBytes > CpuBudgetBytes - Bytes.size())
			{
				++Stats.CacheWritesSkipped;
				return;
			}
			RetainedBytes += Bytes.size();
			PendingEncodes.push_back({std::move(Key), FByteBuffer(Bytes.begin(), Bytes.end()), Width, Height});
		}

		auto DrainCache() -> void
		{
			PumpCache();
			while (CacheTask.IsValid() || FileWork.IsValid() || EncodeTask.IsValid())
			{
				if (EncodeTask.IsValid()) (void)EncodeTask.Wait();
				if (CacheTask.IsValid()) (void)CacheTask.Wait();
				if (FileWork.IsValid()) FileWork.Wait();
				PumpCache();
			}
		}
	};

	FAssetThumbnailCache::FAssetThumbnailCache(FThumbnailObjectStoreSettings Settings, uint64 Budget)
		: Impl(std::make_unique<FImpl>(std::move(Settings), Budget))
	{
	}
	FAssetThumbnailCache::~FAssetThumbnailCache() { Impl->DrainCache(); }
	auto FAssetThumbnailCache::Tick() -> void { Impl->PumpCache(); }
	auto FAssetThumbnailCache::WaitForTasksForTesting() -> void { Impl->DrainCache(); }
	auto FAssetThumbnailCache::GetRetainedBytes() const -> uint64 { return Impl->RetainedBytes; }
	auto FAssetThumbnailCache::GetStats() const -> FThumbnailCacheStats { return Impl->Stats; }
	auto FAssetThumbnailCache::Load(std::string Key, FAssetThumbnailOutputSettings Output,
		std::filesystem::path PackageFile, std::string ObjectName) -> TFuture<FThumbnailCacheReadResult>
	{
		auto Promise = std::make_shared<TPromise<FThumbnailCacheReadResult>>();
		auto Future = Promise->GetFuture();
		const uint64 PixelCount = uint64(Output.Width) * Output.Height;
		const uint64 Bytes = PixelCount <= Impl->CpuBudgetBytes / 4 ? PixelCount * 4 : 0;
		if (!Bytes || Bytes > Impl->CpuBudgetBytes || Impl->RetainedBytes > Impl->CpuBudgetBytes - Bytes || Impl->Reads.size() >= FImpl::MaximumCacheReads)
			(void)Promise->TrySetValue({});
		else
		{
			Impl->RetainedBytes += Bytes;
			Impl->Reads.push_back({std::move(Key), Output, std::move(Promise), Bytes, std::move(PackageFile), std::move(ObjectName)});
			Impl->PumpCache();
		}
		return Future;
	}
	auto FAssetThumbnailCache::Invalidate(const std::string& Key) -> void
	{
		Impl->Invalidations.insert(Key);
		if (Impl->EncodingKey == Key) Impl->EncodingKey.clear();
		auto Obsolete = [&](const FImpl::FCacheWrite& Write) {
			if (Write.Key != Key) return false;
			Impl->RetainedBytes -= Write.Bytes.size();
			return true;
		};
		std::erase_if(Impl->PendingEncodes, Obsolete);
		std::erase_if(Impl->Writes, Obsolete);
	}
	auto FAssetThumbnailCache::Save(std::string Key, FByteView Pixels, uint32 Width, uint32 Height) -> void
	{
		Impl->QueueWrite(std::move(Key), Pixels, Width, Height);
	}
} // namespace Durin
