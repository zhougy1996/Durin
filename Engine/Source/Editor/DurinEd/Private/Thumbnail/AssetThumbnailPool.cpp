#include "Thumbnail/AssetThumbnailPool.h"
#include "Misc/PackageFilePath.h"
#include "RHITransition.h"
#include "Thumbnail/AssetThumbnail.h"
#include "Thumbnail/ThumbnailRenderer.h"
#include "Thumbnail/AssetThumbnailCache.h"
#include "Thumbnail/AssetThumbnailRequestQueue.h"
#include "Thumbnail/AssetThumbnailKey.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/Class.h"
#include "DObject/Package.h"
#include "Thumbnail/ThumbnailManager.h"
#include "Thumbnail/ThumbnailRenderTarget.h"
#include "Thumbnail/ThumbnailDrawContext.h"
#include "Engine/StreamableManager.h"

#include "DynamicRHI.h"
#include "MonaCoreGlobals.h"
#include "MonaUIBackend.h"
#include "RHICommandList.h"
#include "Threading/Future.h"
#include "RenderingThread.h"
#include "Shader/GlobalShader.h"
#include "AssetRegistry/Catalog.h"
#include "Misc/MountPaths.h"
#include "Misc/Paths.h"

namespace Durin
{
	namespace
	{
		struct FAssetThumbnailUploadResult
		{
			FTextureRHIRef Texture;
			uint32 Width = 0;
			uint32 Height = 0;
			std::string Error;
		};
	} // namespace

	struct FAssetThumbnailPool::FImpl
	{
		struct FThumbnailRenderRequest
		{
			std::string CacheKey;
			FAssetData Asset;
			FAssetThumbnailOutputSettings Output;
			bool bCacheable = true;
			auto GetId() const -> FThumbId { return {Asset.AssetPath, Output.Width, Output.Height}; }
		};
		struct FRenderedJob
		{
			FThumbnailRenderRequest Work;
			uint64 FirstWaitFrame = 0;
			bool bWaitingForCachePixels = false;
			TStrongObjectPtr<DThumbnailRenderer> Renderer;
			TStrongObjectPtr<DObject> LoadedOverride;
			std::shared_ptr<FStreamableHandle> Load;
			std::unique_ptr<FThumbnailDrawContext> Draw;

			FRenderedJob() = default;
			FRenderedJob(FRenderedJob&&) = default;
			auto operator=(FRenderedJob&& Other) -> FRenderedJob&
			{
				if (this == &Other) return *this;
				Draw.reset();
				if (Load) Load->CancelHandle();
				Work = std::move(Other.Work);
				FirstWaitFrame = Other.FirstWaitFrame;
				bWaitingForCachePixels = Other.bWaitingForCachePixels;
				Renderer = std::move(Other.Renderer);
				LoadedOverride = std::move(Other.LoadedOverride);
				Load = std::move(Other.Load);
				Draw = std::move(Other.Draw);
				return *this;
			}
			~FRenderedJob() { Draw.reset(); if (Load) Load->CancelHandle(); }
		};
		struct FParkedJob
		{
			FRenderedJob Job;
			uint64 NextPollFrame = 0;
		};

		struct FThumbnailInfo
		{
			FAssetData AssetData;
			std::string CacheKey;
			std::vector<FPackagePath> Dependencies;
			FTextureRHIRef Texture;
			TFuture<FAssetThumbnailUploadResult> Upload;
			uint64 LastUsedFrame = 0;
			bool bVisible = false;

			EAssetThumbnailState State = EAssetThumbnailState::None;
			bool bBackgroundRequested = false;
			bool bNeedsRefresh = false;
			bool bMissingPackageThumbnail = false;
			// Consume property notifications outside callbacks and retry a full scheduler next tick.
			bool bRefreshOnTick = false;
			uint32 ReferencerCount = 0;
			uint32 Width = 0;
			uint32 Height = 0;
			std::string Diagnostic;
		};

		DThumbnailManager& Manager;
		FAssetThumbnailBudgets Budgets;
		FAssetThumbnailRequestQueue Scheduler;
		const bool bUseObjectStore;
		FAssetThumbnailCache Cache;
		FAssetThumbnailGenerationStats Stats;
		uint32 RendersStartedThisFrame = 0;
		struct FCacheJob
		{
			FThumbnailRenderRequest Work;
			TFuture<FThumbnailCacheReadResult> Read;
			uint64 Bytes = 0;
		};
		std::deque<FCacheJob> CacheJobs;
		std::map<FThumbId, FThumbnailInfo> Entries;
		// Each submitted draw owns its result until display publication and any requested pixel readback.
		std::vector<FRenderedJob> SubmittedDraws;
		std::vector<FParkedJob> ParkedJobs;
		uint64 FrameNumber = 0;
		uint64 CaptureOutputCreations = 0;
		uint64 CapturesStarted = 0;
		uint64 UploadsQueued = 0;
		uint64 TexturesPublished = 0;
		uint64 UploadFailures = 0;
		uint64 GpuEvictions = 0;
		uint64 PeakParkedResourceWaits = 0;
		uint64 ResourceWaitTimeouts = 0;
		std::optional<uint64> ShaderRevision = GetGlobalShaderMap().GetPublicationRevision();
		uint64 CatalogRevision = 0;
		std::deque<std::string> BackgroundPackages;

		FImpl(
			DThumbnailManager& InService,
			FAssetThumbnailBudgets InBudgets,
			FThumbnailObjectStoreSettings StoreSettings)
			: Manager(InService)
			, Budgets(InBudgets)
			, Scheduler(Budgets.MaximumQueuedJobs)
			, bUseObjectStore(!StoreSettings.CacheRoot.empty())
			, Cache(std::move(StoreSettings), Budgets.CpuPixelBudgetBytes)
		{
			CatalogRevision = GetAssetCatalogRevision();
		}

		auto CollectBackgroundPackages(FAssetThumbnailPool& Pool) -> void
		{
			const FContentChangeBatch Changes = CaptureAssetCatalogChanges(CatalogRevision);
			CatalogRevision = Changes.ToRevision;
			Pool.ApplyContentChanges(Changes);
			if (!Budgets.bPreGenerateOnAssetChanges) return;
			// Mounts and journal rollover must not generate thumbnails for a whole project.
			if (Changes.bFullRefresh)
			{
				BackgroundPackages.clear();
				return;
			}
			for (const FContentChange& Change : Changes.Changes)
			{
				if (Change.bDirectory || Change.NewAssetPath.empty()) continue;
				if (std::ranges::contains(BackgroundPackages, Change.NewAssetPath)) continue;
				if (BackgroundPackages.size() >= Budgets.MaximumQueuedJobs) break;
				BackgroundPackages.push_back(Change.NewAssetPath);
			}
		}

		auto AdmitBackgroundPackage(FAssetThumbnailPool& Pool) -> void
		{
			if (BackgroundPackages.empty()) return;
			std::string Path = std::move(BackgroundPackages.front());
			BackgroundPackages.pop_front();
			FPackagePath PackagePath;
			if (!FPackagePath::TryCreate(Path, PackagePath)) return;
			const auto Package = FindPackageExact(PackagePath);
			if (!Package) return;
			for (const FAssetData& Asset : Package->TopLevelAssets)
			{
				if (Asset.IsRedirector() || !Manager.Find(Asset.AssetClassName)) continue;
				Pool.Prefetch(Asset);
			}
		}

		auto FailThumbnail(const FThumbId& Id, std::string_view Error) -> void
		{
			const auto It = Entries.find(Id);
			if (It == Entries.end()) return;
			It->second.State = EAssetThumbnailState::Failed;
			It->second.Diagnostic = Error.empty() ? "The thumbnail renderer could not produce a preview." : std::string(Error);
			++Stats.Failures;
		}
		auto AcceptPixels(const FThumbnailRenderRequest& Work, FByteView Pixels, uint32 Width, uint32 Height) -> void
		{
			const uint64 PixelCount = uint64(Width) * Height;
			const uint64 Bytes = PixelCount <= Budgets.CpuPixelBudgetBytes / 4 ? PixelCount * 4 : 0;
			if (!Bytes || Pixels.size() != Bytes)
			{
				++Stats.Failures;
				return;
			}
			++Stats.Readbacks;
			uint64 PendingBytes = 0;
			for (const auto& Job : CacheJobs)
				PendingBytes += Job.Bytes;
			if (PendingBytes <= Budgets.CpuPixelBudgetBytes - Bytes
				&& Cache.GetRetainedBytes() <= Budgets.CpuPixelBudgetBytes - Bytes - PendingBytes)
				Cache.Save(Work.CacheKey, Pixels, Width, Height);
		}
		auto DiscardAdmittedWork(const FThumbId& Id, FThumbnailInfo& Entry) -> bool
		{
			const auto SubmittedCount = std::erase_if(SubmittedDraws, [&](const FRenderedJob& Job) { return Job.Work.GetId() == Id; });
			const auto ParkedCount = std::erase_if(ParkedJobs, [&](const FParkedJob& Parked) {
				return Parked.Job.Work.GetId() == Id;
			});
			const auto Reads = std::erase_if(CacheJobs, [&](const FCacheJob& Job) {
				return Job.Work.GetId() == Id;
			});
			const bool bHadUpload = Entry.Upload.IsValid();
			Entry.Upload.Reset();
			return SubmittedCount || ParkedCount || Reads || bHadUpload;
		}

		auto CancelThumbnail(const FThumbId& Id) -> void
		{
			auto& Entry = Entries.at(Id);
			Scheduler.Remove(Id);
			DiscardAdmittedWork(Id, Entry);
			if (Entry.State == EAssetThumbnailState::Pending)
			{
				++Stats.Cancellations;
				Entry.bNeedsRefresh |= Entry.Texture != nullptr;
			}
			if (std::exchange(Entry.bRefreshOnTick, false))
			{
				Entry.bNeedsRefresh = true;
				if (!Entry.CacheKey.empty()) Cache.Invalidate(Entry.CacheKey);
			}
			Entry.State = Entry.Texture ? EAssetThumbnailState::Ready : EAssetThumbnailState::None;
			Entry.Diagnostic.clear();
		}

		auto CanRequest(const FAssetData& Asset) const -> bool
		{
			if (!Asset.AssetPath.IsValid() || Manager.IsShuttingDown()) return false;
			if (Manager.Find(Asset.AssetClassName)) return true;
			const auto Record = FindAssetExact(Asset.AssetPath, EAssetQuerySource::OnDisk);
			return Record && Record->AssetClassName == Asset.AssetClassName && Record.Package && !Record.Package->PhysicalPath.empty();
		}

		auto QueueThumbnail(const FThumbId& Id, FThumbnailInfo& Entry, EAssetThumbnailPriority Priority) -> bool
		{
			if (!Scheduler.Request({.Asset = Entry.AssetData, .Width = Id.Width, .Height = Id.Height, .Priority = Priority}))
				return false;
			Entry.State = EAssetThumbnailState::Pending;
			return true;
		}

		auto RefreshThumbnailFor(const FThumbId& Id, bool bPackagePublished = false) -> void
		{
			const auto It = Entries.find(Id);
			if (It == Entries.end()) return;
			auto& Entry = It->second;
			if (!Entry.bNeedsRefresh)
			{
				if (DiscardAdmittedWork(Id, Entry))
					++Stats.Cancellations;
				if (!Entry.CacheKey.empty()) Cache.Invalidate(Entry.CacheKey);
				Entry.bNeedsRefresh = true;
			}
			Entry.bMissingPackageThumbnail = false;
			if (bPackagePublished) Entry.bNeedsRefresh = false;
			Entry.Diagnostic.clear();
			Entry.State = EAssetThumbnailState::None;
			Entry.bRefreshOnTick = CanRequest(Entry.AssetData)
				&& !QueueThumbnail(Id, Entry, Entry.bVisible ? EAssetThumbnailPriority::Visible : EAssetThumbnailPriority::Prefetch);
		}

		auto UnregisterTexture(FThumbnailInfo& Entry) -> void
		{
			if (Entry.Texture && Mona::GetActiveUIBackend())
				Mona::GetActiveUIBackend()->UnregisterTexture(Entry.Texture);
			Entry.Texture = nullptr;
			if (Entry.State == EAssetThumbnailState::Ready) Entry.State = EAssetThumbnailState::None;
		}

		auto QueueUpload(
			const FThumbnailRenderRequest& Request,
			FByteBuffer Pixels,
			uint32 Width,
			uint32 Height) -> void
		{
			auto It = Entries.find(Request.GetId());
			if (It == Entries.end()) return;

			It->second.State = EAssetThumbnailState::Pending;
			++UploadsQueued;
			auto Promise = std::make_shared<TPromise<FAssetThumbnailUploadResult>>();
			It->second.Upload = Promise->GetFuture();
			ENQUEUE_RENDER_COMMAND(UploadRenderedAssetThumbnail)(
				[Promise, Pixels = std::move(Pixels), Width, Height](FRHICommandListImmediate& CommandList) {
					FAssetThumbnailUploadResult Result{.Width = Width, .Height = Height};

					FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create2D(
						"RenderedAssetThumbnail",
						Width,
						Height,
						EPixelFormat::SRGBA8_UNORM);
					Desc.AddFlags(ETextureCreateFlags::ShaderResource);
					Result.Texture = GDynamicRHI != nullptr
						? GDynamicRHI->RHICreateTexture(CommandList, Desc)
						: nullptr;
					if (Result.Texture != nullptr)
					{
						const FUpdateTextureRegion2D Region(
							0, 0, 0, 0, Width, Height);
						CommandList.UpdateTexture2D(Result.Texture,
							0,
							0,
							Region,
							Width * 4,
							Pixels);
						CommandList.Transition(std::array{FRHITransitionInfo{
							Result.Texture, {ERHITextureAspect::Color, 0, 1, 0, 1},
							ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead}});
					}
					else
					{
						Result.Error =
							"Unable to create the rendered-asset thumbnail UI texture.";
					}
					(void)Promise->TrySetValue(std::move(Result));
				});
		}

		auto PublishTexture(FThumbnailInfo& Entry, FTextureRHIRef Texture, uint32 Width, uint32 Height) -> void
		{
			UnregisterTexture(Entry);
			Mona::GetActiveUIBackend()->RegisterTexture(Texture);
			Entry.Texture = std::move(Texture);
			Entry.Width = Width;
			Entry.Height = Height;
			Entry.Diagnostic.clear();
			Entry.State = EAssetThumbnailState::Ready;
			++TexturesPublished;
		}

		auto DrainUploads() -> void
		{
			for (auto& [Path, Entry] : Entries)
			{
				if (!Entry.Upload.IsReady()) continue;
				FAssetThumbnailUploadResult Result;
				if (Entry.Upload.GetState() == EFutureState::Succeeded) Result = Entry.Upload.Consume();
				else
				{
					Entry.Upload.Reset();
					Result.Error = "The thumbnail upload did not complete.";
				}

				if (Result.Texture == nullptr || !Mona::GetActiveUIBackend())
				{
					Entry.Diagnostic = Result.Error.empty()
						? "The UI backend is unavailable for rendered-asset thumbnails."
						: std::move(Result.Error);
					Entry.State = EAssetThumbnailState::Failed;
					++UploadFailures;
					continue;
				}
				PublishTexture(Entry, std::move(Result.Texture), Result.Width, Result.Height);
			}
		}

		auto FinishSubmittedDraw(FRenderedJob& Job) -> bool
		{
			const auto& Work = Job.Work;
			auto& Entry = Entries.at(Work.GetId());
			auto IsCurrent = [&] {
				if (GetGlobalShaderMap().GetPublicationRevision() == ShaderRevision && Job.Draw->Validate())
					return true;
				Entry.bRefreshOnTick = true;
				return false;
			};
			if (!Job.bWaitingForCachePixels)
			{
				auto Texture = Job.Draw->Result.GetRenderedTexture();
				if (Texture && !*Texture) return false;
				if (!IsCurrent()) return true;
				if (!Texture)
				{
					FailThumbnail(Work.GetId(), Texture.error());
					return true;
				}
				if (Mona::GetActiveUIBackend())
				{
					PublishTexture(Entry, std::move(*Texture), Work.Output.Width, Work.Output.Height);
				}
				else FailThumbnail(Work.GetId(), "The UI backend is unavailable for rendered-asset thumbnails.");
				if (!Work.bCacheable) return true;
				Job.bWaitingForCachePixels = true;
				return false;
			}

			auto Capture = Job.Draw->Result.PollCapture();
			if (Capture && !*Capture) return false;
			if (!IsCurrent()) return true;
			if (Capture)
				AcceptPixels(Work, **Capture, Work.Output.Width, Work.Output.Height);
			else
				++Stats.Failures;
			return true;
		}

		auto Park(FRenderedJob& Job) -> void
		{
			if (Budgets.MaximumParkedRenderedJobs == 0
				|| ParkedJobs.size() >= Budgets.MaximumParkedRenderedJobs)
			{
				FailThumbnail(Job.Work.GetId(),
					"The rendered-thumbnail parked-resource budget is exhausted.");
				return;
			}
			++Stats.ResourceWaits;
			if (!Job.FirstWaitFrame) Job.FirstWaitFrame = FrameNumber;
			ParkedJobs.push_back({
				.Job = std::move(Job),
				.NextPollFrame = FrameNumber
					+ std::max<uint32>(1, Budgets.ResourcePollIntervalFrames)});
			PeakParkedResourceWaits = std::max<uint64>(
				PeakParkedResourceWaits, ParkedJobs.size());
		}

		// A completed preparation attempt either transfers the job to SubmittedDraws or reports a failure.
		// Return false while loading, resource publication or the frame budget defers submission.
		auto FinishPreparation(FRenderedJob& Job) -> bool
		{
			auto Fail = [&](std::string_view Error) {
				FailThumbnail(Job.Work.GetId(), Error);
				return true;
			};
			if (!Job.Draw)
			{
				DObject* Object = Job.LoadedOverride.Get();
				if (!Object)
				{
					if (!Job.Load) return Fail("The thumbnail asset load is unavailable.");
					if (!Job.Load->IsComplete()) return false;
					if (const auto& Failure = Job.Load->GetError()) return Fail(Failure->ToString());
					Object = Job.Load->GetLoadedAsset();
					if (!Object || Object->GetClass()->GetQualifiedName().ToString() != Job.Work.Asset.AssetClassName)
						return Fail("The thumbnail asset does not match its catalog class.");
				}
				if (!Job.Renderer->CanVisualizeAsset(Object)) return Fail("The renderer cannot visualize this asset.");
				Job.Draw = std::make_unique<FThumbnailDrawContext>(Object);
			}
			if (RendersStartedThisFrame >= Budgets.MaximumRendersPerFrame) return false;
			DObject* Object = Job.LoadedOverride ? Job.LoadedOverride.Get() : Job.Load->GetLoadedAsset();
			const auto Prepared = Job.Renderer->PrepareDraw(Object, *Job.Draw);
			if (!Prepared) return Fail(Prepared.error());
			if (!*Prepared) return false;

			++RendersStartedThisFrame;
			++Stats.DrawCalls;
			FThumbnailRenderTarget Output(Job.Work.Output, Job.Work.bCacheable
				? EThumbnailOutput::DisplayAndReadback : EThumbnailOutput::DisplayOnly);
			++CaptureOutputCreations;
			Job.Draw->DrawPrepared(*Job.Renderer, Object, Output);
			if (Job.Draw->Status == FThumbnailDrawContext::EState::Failed) return Fail(Job.Draw->Diagnostic);
			++Stats.Renders;
			++CapturesStarted;
			SubmittedDraws.push_back(std::move(Job));
			return true;
		}

		auto PollParkedJobs(bool bVisible) -> void
		{
			std::erase_if(ParkedJobs, [&](FParkedJob& Parked) {
				const auto Entry = Entries.find(Parked.Job.Work.GetId());
				if ((Entry != Entries.end() && Entry->second.bVisible) != bVisible) return false;
				if (Budgets.MaximumResourceWaitFrames != 0
					&& FrameNumber - Parked.Job.FirstWaitFrame >= Budgets.MaximumResourceWaitFrames)
				{
					FailThumbnail(Parked.Job.Work.GetId(), "Timed out waiting for rendered-thumbnail resources.");
					++ResourceWaitTimeouts;
					return true;
				}
				if (FrameNumber < Parked.NextPollFrame || RendersStartedThisFrame >= Budgets.MaximumRendersPerFrame)
					return false;
				if (FinishPreparation(Parked.Job)) return true;
				++Stats.ResourceWaits;
				Parked.NextPollFrame = FrameNumber + std::max<uint32>(1, Budgets.ResourcePollIntervalFrames);
				return false;
			});
		}

		auto AdmitNextRequest() -> bool
		{
			if (CacheJobs.size() >= 8) return false;
			auto Request = Scheduler.TakeNext();
			if (!Request) return false;
			auto& Entry = Entries.at(Request->GetId());
			const bool bRefresh = std::exchange(Entry.bNeedsRefresh, false);
			const TStrongObjectPtr<DThumbnailRenderer> Renderer(Manager.Find(Request->Asset.AssetClassName));
			auto Captured = CaptureThumbnailKeyInput(Request->Asset, Renderer ? Renderer->GetClass() : nullptr);
			const bool bHasCacheKey = bUseObjectStore && Captured.has_value();
			if (!Captured)
			{
				// Reading a named package image does not require its renderer or its dependencies.
				auto Record = FindAssetExact(Request->Asset.AssetPath, EAssetQuerySource::OnDisk);
				if (!Record || Record->AssetClassName != Request->Asset.AssetClassName ||
					!Record.Package || Record.Package->PhysicalPath.empty())
				{
					FailThumbnail(Request->GetId(), Captured.error());
					return true;
				}
				Captured = FAssetThumbnailKeyInput{.Asset = std::move(*Record.Asset), .Packages = {std::move(*Record.Package)}};
			}
			auto& Input = *Captured;
			Input.Output.Width = Request->Width;
			Input.Output.Height = Request->Height;
			const uint64 PixelCount = uint64(Request->Width) * Request->Height;
			const auto* Caps = GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr;
			if (Caps && std::max(Request->Width, Request->Height) > Caps->MaxTextureDimension2D)
			{
				FailThumbnail(Request->GetId(), "Thumbnail dimensions exceed the device texture limit.");
				return true;
			}
			if (PixelCount > Budgets.CpuPixelBudgetBytes / 4)
			{
				FailThumbnail(Request->GetId(), "Thumbnail dimensions exceed the CPU pixel budget.");
				return true;
			}
			const bool bClean = std::ranges::none_of(Input.Packages, [](const FPackageData& Data) {
				const auto* Package = FindPackage(Data.PackagePath.GetView());
				return Package && Package->IsDirty();
			});
			FThumbnailRenderRequest Work{
				.CacheKey = bHasCacheKey ? BuildAssetThumbnailCacheKey(Input) : std::string{},
				.Asset = Request->Asset,
				.Output = Input.Output,
				.bCacheable = bHasCacheKey && bClean};
			if (bRefresh && !Work.CacheKey.empty() && Entry.CacheKey != Work.CacheKey) Cache.Invalidate(Work.CacheKey);
			Entry.CacheKey = Work.CacheKey;
			Entry.Dependencies.clear();
			for (const auto& Package : Input.Packages)
				if (Package.PackagePath != Input.Asset.AssetPath.GetPackagePath())
					Entry.Dependencies.push_back(Package.PackagePath);
			const uint64 Bytes = PixelCount * 4;
			uint64 Retained = 0;
			for (const auto& Job : CacheJobs)
				Retained += Job.Bytes;
			TFuture<FThumbnailCacheReadResult> Read;
			const bool CanRead = Bytes && Retained <= Budgets.CpuPixelBudgetBytes - Bytes
				&& Cache.GetRetainedBytes() <= Budgets.CpuPixelBudgetBytes - Bytes - Retained;
			if (!CanRead && !Renderer)
			{
				// This asset can only be displayed from disk. Defer until its reservation fits.
				QueueThumbnail(Request->GetId(), Entry, Request->Priority);
				return false;
			}
			if (CanRead && (!Renderer || (bClean && !bRefresh)))
			{
				const auto Root = std::ranges::find(Input.Packages, Request->Asset.AssetPath.GetPackagePath(), &FPackageData::PackagePath);
				check(Root != Input.Packages.end());
				Read = Cache.Load(Work.CacheKey, Input.Output, Root->PhysicalPath, std::string(Input.Asset.AssetPath.GetAssetName()));
			}
			const uint64 ReservedBytes = Read.IsValid() ? Bytes : 0;
			++Stats.Jobs;
			CacheJobs.push_back({std::move(Work), std::move(Read), ReservedBytes});
			return true;
		}

		auto StartColdRender(FThumbnailRenderRequest ColdWork) -> void
		{
			FRenderedJob Job;
			Job.Work = std::move(ColdWork);
			auto& Request = Job.Work;
			Job.Renderer = TStrongObjectPtr<DThumbnailRenderer>(Manager.Find(Request.Asset.AssetClassName));
			if (!Job.Renderer)
			{
				auto& Entry = Entries.at(Request.GetId());
				Entry.State = EAssetThumbnailState::None;
				Entry.bMissingPackageThumbnail = true;
				return;
			}
			++Stats.Loads;
			Job.LoadedOverride = TStrongObjectPtr<DObject>(Manager.GetLoadedObjectOverride(Request.Asset.AssetClassName));
			if (!Job.LoadedOverride) Job.Load = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Request.Asset.AssetPath));
			if (!FinishPreparation(Job)) Park(Job);
		}

		auto HasPreparationSlot() const -> bool
		{
			return ParkedJobs.size() + SubmittedDraws.size() < Budgets.MaximumParkedRenderedJobs;
		}

		auto HasFrameTime(std::chrono::steady_clock::time_point Start) const -> bool
		{
			return std::chrono::duration<double>(std::chrono::steady_clock::now() - Start).count()
				< Budgets.FrameTimeAllowanceSeconds;
		}

		auto ProcessCacheResults(std::chrono::steady_clock::time_point Start) -> void
		{
			std::erase_if(CacheJobs, [&](FCacheJob& Job) {
				const auto State = Job.Read.GetState();
				if (State == EFutureState::Pending) return false;
				if (State == EFutureState::Succeeded)
				{
					auto Result = Job.Read.Consume();
					if (!Result.Pixels.empty())
					{
						++Stats.DiskHits;
						QueueUpload(Job.Work, std::move(Result.Pixels), Job.Work.Output.Width, Job.Work.Output.Height);
						return true;
					}
					if (Result.bInvalid) ++Stats.Retries;
				}
				// Misses can wait for a preparation slot without holding decoded bytes
				// or preventing a later cache hit from reaching the UI.
				Job.Bytes = 0;
				if (!HasPreparationSlot() || !HasFrameTime(Start)) return false;
				StartColdRender(std::move(Job.Work));
				return true;
			});
		}

		auto EvictToBudget() -> void
		{
			std::vector<TThumbnailBudgetEntry<FThumbId>> BudgetEntries;
			BudgetEntries.reserve(Entries.size());
			for (const auto& [Id, Entry] : Entries)
			{
				BudgetEntries.push_back({
					.Key = Id,
					.Bytes = Entry.Texture
						? static_cast<uint64>(Entry.Width) * Entry.Height * 4
						: 0,
					.LastUsed = Entry.LastUsedFrame,
					.bPinned = Entry.bVisible || Entry.ReferencerCount != 0});
			}
			for (const FThumbId& Id : SelectThumbnailBudgetEvictions<FThumbId>(
					BudgetEntries, Budgets.GpuTextureBudgetBytes))
			{
				if (auto It = Entries.find(Id); It != Entries.end())
				{
					UnregisterTexture(It->second);
					CancelThumbnail(Id);
					Entries.erase(It);
					++GpuEvictions;
				}
			}

			BudgetEntries.clear();
			BudgetEntries.reserve(Entries.size());
			for (const auto& [Id, Entry] : Entries)
			{
				const bool bActive = Entry.State == EAssetThumbnailState::Pending || Entry.bRefreshOnTick;
				BudgetEntries.push_back({
					.Key = Id,
					.Bytes = 1,
					.LastUsed = Entry.LastUsedFrame,
					.bPinned = Entry.bVisible || Entry.ReferencerCount != 0 || bActive});
			}
			for (const FThumbId& Id : SelectThumbnailBudgetEvictions<FThumbId>(
					BudgetEntries, Budgets.MaximumRetainedEntries))
			{
				if (auto It = Entries.find(Id); It != Entries.end())
				{
					const bool bHadTexture = It->second.Texture != nullptr;
					UnregisterTexture(It->second);
					CancelThumbnail(Id);
					Entries.erase(It);
					GpuEvictions += bHadTexture ? 1u : 0u;
				}
			}
		}
	};

	FAssetThumbnailPool::FAssetThumbnailPool(
		FAssetThumbnailBudgets Budgets,
		FThumbnailObjectStoreSettings StoreSettings)
		: FAssetThumbnailPool(
			GetDefaultThumbnailManager(),
			Budgets,
			std::move(StoreSettings))
	{
	}

	FAssetThumbnailPool::FAssetThumbnailPool(
		DThumbnailManager& Manager,
		FAssetThumbnailBudgets Budgets,
		FThumbnailObjectStoreSettings StoreSettings)
		: Impl(std::make_unique<FImpl>(
			Manager, Budgets, std::move(StoreSettings)))
	{
		Manager.AttachPool(this);
	}

	auto FAssetThumbnailPool::InvalidateRenderer(std::string_view AssetClassName) -> void
	{
		for (const auto& [Id, Entry] : Impl->Entries)
			if (Entry.AssetData.AssetClassName == AssetClassName) Impl->CancelThumbnail(Id);
	}

	FAssetThumbnailPool::~FAssetThumbnailPool()
	{
		Impl->Manager.DetachPool(this);
		Clear();
	}

	auto FAssetThumbnailPool::Prefetch(const FAssetData& Asset, uint32 Width, uint32 Height) -> void
	{
		AccessTexture(Asset, EAssetThumbnailPriority::Prefetch, Width, Height);
		if (const auto It = Impl->Entries.find({Asset.AssetPath, Width, Height}); It != Impl->Entries.end())
			It->second.bBackgroundRequested = true;
	}

	auto FAssetThumbnailPool::AccessTexture(
		const FAssetData& Asset,
		EAssetThumbnailPriority Priority, uint32 Width, uint32 Height) -> FAssetThumbnailView
	{
		const FThumbId Id{Asset.AssetPath, Width, Height};
		if (!Width || !Height || !Asset.AssetPath.IsValid()) return {};
		// Apply already-published changes before accepting fresh UI demand.
		if (Impl->CatalogRevision != GetAssetCatalogRevision()) Impl->CollectBackgroundPackages(*this);
		auto [It, bInserted] = Impl->Entries.try_emplace(Id);
		FImpl::FThumbnailInfo& Entry = It->second;
		if (bInserted)
			Entry.AssetData = Asset;
		else if (Entry.AssetData.AssetClassName != Asset.AssetClassName)
		{
			const uint32 ReferencerCount = Entry.ReferencerCount;
			Impl->CancelThumbnail(Id);
			Impl->UnregisterTexture(Entry);
			Entry = {};
			Entry.AssetData = Asset;
			Entry.ReferencerCount = ReferencerCount;
		}
		else Entry.AssetData = Asset;
		Entry.bVisible |= Priority == EAssetThumbnailPriority::Visible;
		Entry.LastUsedFrame = Impl->FrameNumber;
		if (Entry.Texture && !Entry.bNeedsRefresh && Entry.State != EAssetThumbnailState::Pending)
		{
			Entry.Diagnostic.clear();
			return Find(Asset.AssetPath, Width, Height);
		}
		if (Entry.State == EAssetThumbnailState::Pending)
		{
			if (Priority == EAssetThumbnailPriority::Visible) Impl->Scheduler.Prioritize(Id);
		}
		else if ((Entry.State == EAssetThumbnailState::None || Entry.bNeedsRefresh)
			&& (!Entry.bMissingPackageThumbnail || Impl->Manager.Find(Asset.AssetClassName)) && Impl->CanRequest(Asset))
		{
			Impl->QueueThumbnail(Id, Entry, Priority);
		}
		return Find(Asset.AssetPath, Width, Height);
	}

	auto FAssetThumbnailPool::Find(const FTopLevelAssetPath& AssetPath, uint32 Width, uint32 Height) const -> FAssetThumbnailView
	{
		const auto It = Impl->Entries.find({AssetPath, Width, Height});
		if (It == Impl->Entries.end()) return {};
		const auto& Entry = It->second;
		FAssetThumbnailView View;
		View.State = Entry.Texture ? EAssetThumbnailState::Ready : Entry.State;
		View.Texture = Entry.Texture;
		View.Width = Entry.Width;
		View.Height = Entry.Height;
		if (Entry.State == EAssetThumbnailState::Failed) View.Diagnostic = Entry.Diagnostic;
		return View;
	}

	auto FAssetThumbnailPool::AddReferencer(const FTopLevelAssetPath& AssetPath, uint32 Width, uint32 Height) -> void
	{
		if (!Width || !Height || !AssetPath.IsValid()) return;
		auto [It, Inserted] = Impl->Entries.try_emplace(FThumbId{AssetPath, Width, Height});
		(void)Inserted;
		++It->second.ReferencerCount;
	}

	auto FAssetThumbnailPool::RemoveReferencer(const FTopLevelAssetPath& AssetPath, uint32 Width, uint32 Height) -> void
	{
		const auto It = Impl->Entries.find({AssetPath, Width, Height});
		if (It == Impl->Entries.end() || It->second.ReferencerCount == 0) return;
		--It->second.ReferencerCount;
		if (It->second.ReferencerCount != 0) return;
		if (It->second.bBackgroundRequested) return;
		// Directory navigation releases cold work while keeping cached pixels.
		Impl->CancelThumbnail(It->first);
	}

	auto FAssetThumbnailPool::OnThumbnailDirtied(const FTopLevelAssetPath& AssetPath) -> void
	{
		for (auto& [Id, Entry] : Impl->Entries)
			if (Id.AssetPath == AssetPath) Entry.bRefreshOnTick = true;
	}

	auto FAssetThumbnailPool::RefreshThumbnail(const FAssetThumbnail& Thumbnail) -> void
	{
		const FThumbId Id{Thumbnail.GetAssetData().AssetPath, Thumbnail.GetWidth(), Thumbnail.GetHeight()};
		Impl->RefreshThumbnailFor(Id);
	}

	auto FAssetThumbnailPool::RefreshThumbnailsFor(const FTopLevelAssetPath& AssetPath) -> void
	{
		for (auto& [Id, Entry] : Impl->Entries)
			if (Id.AssetPath == AssetPath) Impl->RefreshThumbnailFor(Id);
	}

	auto FAssetThumbnailPool::ApplyContentChanges(const FContentChangeBatch& Changes) -> void
	{
		if (!Changes.bFullRefresh && Changes.Changes.empty()) return;
		auto AffectsPackage = [&](const FPackagePath& Package, bool WithdrawnOnly = false) {
			if (!Package.IsValid()) return false;
			const auto Virtual = Package.ToString();
			const auto Physical = FMountPaths::ResolveAssetPath(Virtual);
			return std::ranges::any_of(Changes.Changes, [&](const auto& Change) {
				if (WithdrawnOnly && Change.Kind != EContentChangeKind::Removed && Change.Kind != EContentChangeKind::Renamed) return false;
				for (const auto* Changed : {&Change.OldAssetPath, &Change.NewAssetPath})
				{
					if (WithdrawnOnly && Changed == &Change.NewAssetPath) continue;
					std::string_view Path = *Changed;
					while (Path.size() > 1 && Path.ends_with('/')) Path.remove_suffix(1);
					if (!Path.empty() && (Virtual == Path || (Path.starts_with(Virtual) && Path.size() > Virtual.size() && Path[Virtual.size()] == '.')
						|| (Change.bDirectory && Virtual.starts_with(Path) && (Path == "/" || (Virtual.size() > Path.size() && Virtual[Path.size()] == '/'))))) return true;
				}
				if (Physical)
					for (const auto* Changed : {&Change.OldPhysicalPath, &Change.NewPhysicalPath})
					{
						if (WithdrawnOnly && Changed == &Change.NewPhysicalPath) continue;
						if (Changed->empty()) continue;
						std::filesystem::path Relative;
						std::filesystem::path Target(*Changed);
						if (Change.bDirectory)
						{
							if (FPaths::IsLexicalDescendantPath(Physical->PhysicalPath, Target, true)) return true;
						}
						else if (PackageFiles::IsPackage(Target)
							&& FPaths::TryMakeLexicalRelativePath(Physical->PhysicalPath, Target.replace_extension(), Relative)
							&& Relative.empty()) return true;
					}
				return false;
			});
		};
		for (auto& [Id, Entry] : Impl->Entries)
			if (Changes.bFullRefresh || AffectsPackage(Id.AssetPath.GetPackagePath())
				|| std::ranges::any_of(Entry.Dependencies, [&](const auto& Dependency) { return AffectsPackage(Dependency); }))
			{
				if (Changes.bFullRefresh || AffectsPackage(Id.AssetPath.GetPackagePath(), true)
					|| std::ranges::any_of(Entry.Dependencies, [&](const auto& Dependency) { return AffectsPackage(Dependency, true); }))
				{
					Impl->UnregisterTexture(Entry);
					Impl->CancelThumbnail(Id);
					Entry.bNeedsRefresh = true;
					Entry.bMissingPackageThumbnail = false;
				}
				else Impl->RefreshThumbnailFor(Id, AffectsPackage(Id.AssetPath.GetPackagePath()));
			}
	}

	auto FAssetThumbnailPool::Tick(bool bAllowNewAdmissions) -> void
	{
		++Impl->FrameNumber;
		Impl->CollectBackgroundPackages(*this);
		for (auto& [Id, Entry] : Impl->Entries)
			if (std::exchange(Entry.bRefreshOnTick, false)) Impl->RefreshThumbnailFor(Id);
		const auto Revision = GetGlobalShaderMap().GetPublicationRevision();
		if (Revision != Impl->ShaderRevision)
		{
			Impl->ShaderRevision = Revision;
			for (auto& [Id, Entry] : Impl->Entries)
				if (Entry.State == EAssetThumbnailState::Pending || Entry.Texture)
					Impl->RefreshThumbnailFor(Id);
				else if (!Entry.CacheKey.empty())
					Impl->Cache.Invalidate(Entry.CacheKey);
		}
		Impl->DrainUploads();
		std::erase_if(Impl->SubmittedDraws, [&](FImpl::FRenderedJob& Job) { return Impl->FinishSubmittedDraw(Job); });
		Impl->RendersStartedThisFrame = 0;
		Impl->Cache.Tick();

		const auto StartTime = std::chrono::steady_clock::now();
		if (Revision)
		{
			Impl->PollParkedJobs(true);
			Impl->PollParkedJobs(false);
			Impl->ProcessCacheResults(StartTime);
		}
		for (uint32 Admission = 0; Revision && bAllowNewAdmissions && Admission < Impl->Budgets.MaximumAdmissionsPerFrame; ++Admission)
		{
			if (!Impl->HasFrameTime(StartTime) || !Impl->HasPreparationSlot()) break;
			Impl->AdmitBackgroundPackage(*this);
			if (!Impl->AdmitNextRequest()) break;
		}
		Impl->EvictToBudget();

		Impl->Scheduler.BeginFrame();
		for (auto& [Id, Entry] : Impl->Entries) Entry.bVisible = false;
	}

	auto FAssetThumbnailPool::CancelPendingRequests() -> void
	{
		Impl->BackgroundPackages.clear();
		for (auto& [Id, Entry] : Impl->Entries)
		{
			Impl->CancelThumbnail(Id);
		}
	}

	auto FAssetThumbnailPool::Clear() -> void
	{
		CancelPendingRequests();
		for (auto& [Path, Entry] : Impl->Entries)
			Impl->UnregisterTexture(Entry);
		Impl->Entries.clear();
	}

	auto FAssetThumbnailPool::GetStats() const
		-> FAssetThumbnailPoolStats
	{
		uint64 LiveGpuTextures = 0;
		uint64 PinnedEntries = 0;
		uint64 Referencers = 0;
		for (const auto& [Path, Entry] : Impl->Entries)
		{
			LiveGpuTextures += Entry.Texture != nullptr ? 1u : 0u;
			PinnedEntries += Entry.ReferencerCount != 0 ? 1u : 0u;
			Referencers += Entry.ReferencerCount;
		}
		auto GenerationStats = Impl->Stats;
		const auto CacheStats = Impl->Cache.GetStats();
		GenerationStats.Evictions = CacheStats.Evictions;
		GenerationStats.CacheWrites = CacheStats.CacheWrites;
		GenerationStats.CacheWriteFailures = CacheStats.CacheWriteFailures;
		GenerationStats.CacheWritesSkipped = CacheStats.CacheWritesSkipped;
		return {
			.Generation = GenerationStats,
			.CaptureOutputCreations = Impl->CaptureOutputCreations,
			.CapturesStarted = Impl->CapturesStarted,
			.UploadsQueued = Impl->UploadsQueued,
			.TexturesPublished = Impl->TexturesPublished,
			.UploadFailures = Impl->UploadFailures,
			.GpuEvictions = Impl->GpuEvictions,
			.LiveGpuTextures = LiveGpuTextures,
			.ParkedResourceWaits = Impl->ParkedJobs.size(),
			.PeakParkedResourceWaits = Impl->PeakParkedResourceWaits,
			.ResourceWaitTimeouts = Impl->ResourceWaitTimeouts,
			.QueuedJobs = Impl->Scheduler.Num(),
			.RetainedEntries = Impl->Entries.size(),
			.PinnedEntries = PinnedEntries,
			.Referencers = Referencers,
			.SubmittedDraws = Impl->SubmittedDraws.size()};
	}
} // namespace Durin
