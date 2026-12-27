#include "Engine/StreamableManager.h"
#include "Asset/Load.h"
#include "Templates/GuardValue.h"
#include "Logging/LogMacros.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "AssetObjectLoadTiming.h"
#include "AssetRuntimeStateInternal.h"
#include "AssetLiveLoadGuard.h"
#include "PackageRead.h"
#include "PackageLoadGraph.h"
#include "Profiling/Profiling.h"
#include "AssetRegistry/Catalog.h"
#include "CoreGlobals.h"
#include "DObject/Class.h"
#include "DObject/Package.h"
#include "DObject/SoftObjectPtr.h"
#include "DObject/StrongObjectPtr.h"

namespace Durin
{
	using AssetPrivate::FAssetLiveLoadGuard;
	namespace
	{
		auto CheckAsyncLoadThread() -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
		}

		constexpr size_t MaximumBackgroundRoots = FPackagePipeline::MaxOutstanding;
		// Match the Core pool's oldest-first turn under sustained priority traffic.
		constexpr uint64 FairDispatchInterval = 8;

		auto FindResidentTarget(const FSoftObjectPath& Path) -> DObject*
		{
			if (Path.IsPackage()) return FindResidentPackage(Path.GetPackagePath());
			return FSoftObjectPtr(Path).Get();
		}
	}

	using FStreamableAggregateRefreshQueue = std::vector<std::weak_ptr<FStreamableHandle>>;

	struct FStreamableItem
	{
		FStreamableItem(FSoftObjectPath InPath, DObject* InTarget) : Path(std::move(InPath)), Target(InTarget) {}

		FSoftObjectPath Path;
		TStrongObjectPtr<DObject> Target;
		// Object slots remember the package acquired with the target.
		std::shared_ptr<FStreamableItem> Package;
		size_t HandleCount = 0;
	};

	// Handles keep only a weak owner link, so observations can outlive a manager.
	struct FStreamableManagerState
	{
		FStreamableManager* Owner = nullptr;
		bool bDestroying = false;
		std::vector<std::weak_ptr<FStreamableHandle>> Requests;
		std::vector<std::shared_ptr<FStreamableHandle>> Managed;
		// A path can be reused while an earlier handle still retains the moved object.
		std::unordered_multimap<FSoftObjectPath, std::shared_ptr<FStreamableItem>> StreamableItems;
		std::weak_ptr<FStreamableAggregateRefreshQueue> AggregateRefreshes;

		auto FindOrCreateItem(DObject* Object, const FStreamableItem* Package = nullptr) -> std::shared_ptr<FStreamableItem>
		{
			check(Object);
			FSoftObjectPath Path;
			if (const auto* Package = Cast<DPackage>(Object)) Path = FSoftObjectPath(Package->GetPackagePathIdentity());
			else FSoftObjectPath::TryCreate(Object->GetObjectPath(), Path);
			const auto [Begin, End] = StreamableItems.equal_range(Path);
			for (auto It = Begin; It != End; ++It)
			{
				const auto& Item = It->second;
				if (Item->Target.Get() == Object && (!Package || !Item->Package || Item->Package.get() == Package))
					return Item;
			}
			return std::make_shared<FStreamableItem>(std::move(Path), Object);
		}

		auto AddReferences(std::span<const std::shared_ptr<FStreamableItem>> Items) -> void
		{
			size_t Acquired = 0;
			try
			{
				for (const auto& Item : Items)
				{
					if (Item->HandleCount == 0) StreamableItems.emplace(Item->Path, Item);
					++Item->HandleCount;
					++Acquired;
				}
			}
			catch (...)
			{
				for (const auto& Item : Items.first(Acquired)) RemoveReference(Item);
				throw;
			}
		}

		auto RemoveReference(const std::shared_ptr<FStreamableItem>& Item) -> void
		{
			check(Item->HandleCount > 0);
			if (--Item->HandleCount != 0) return;
			const auto [Begin, End] = StreamableItems.equal_range(Item->Path);
			const auto It = std::find_if(Begin, End, [&](const auto& Entry) { return Entry.second == Item; });
			check(It != End);
			StreamableItems.erase(It);
			Item->Target.Reset();
		}
	};
	namespace
	{
		auto ManagerStates() -> std::vector<std::weak_ptr<FStreamableManagerState>>&
		{
			static std::vector<std::weak_ptr<FStreamableManagerState>> States;
			return States;
		}
	}

	auto FStreamableHandle::RecordFailure(const UnifiedError::FError& Error) -> void
	{
		if (Failure) return;
		Failure = Error;
		for (const auto& WeakParent : Parents)
			if (const auto Parent = WeakParent.lock()) Parent->RecordFailure(Error);
	}

	auto FStreamableHandle::DetachFromChildren() -> void
	{
		for (const auto& Child : Children)
			std::erase_if(Child->Parents, [this](const auto& WeakParent) {
				const auto LinkedParent = WeakParent.lock();
				return !LinkedParent || LinkedParent.get() == this;
			});
	}

	auto FStreamableHandle::GetLoadedTarget(size_t Slot) const -> DObject*
	{
		if (bReleased) return bLoadCompleted ? FindResidentTarget(Targets[Slot]) : nullptr;
		return GetRetainedObject(LoadedTargets[Slot]);
	}

	auto FStreamableHandle::GetRetainedObject(const std::shared_ptr<FStreamableItem>& Item) const -> DObject*
	{
		if (!Item) return nullptr;
		if (!bReleased) return Item->Target.Get();
		return FindResidentTarget(Item->Path);
	}

	auto FStreamableHandle::ForEachRetainedObject(auto&& Visit) const -> void
	{
		for (const auto& Item : RetainedObjects) Visit(Item);
		if (bAggregate) return;
		for (const auto& Item : LoadedTargets)
		{
			if (!Item) continue;
			if (Item->Package) Visit(Item->Package);
			Visit(Item);
		}
	}

	auto FStreamableHandle::RetainTarget(size_t Slot, DObject* Object) -> void
	{
		const auto Owner = Manager.lock();
		check(Owner && !bReleased && Object);
		DPackage* Package = Object->GetPackage();
		check(Package);
		auto PackageItem = Owner->FindOrCreateItem(Package);
		if (Object == Package)
		{
			Owner->AddReferences(std::span(&PackageItem, 1));
			LoadedTargets[Slot] = std::move(PackageItem);
			return;
		}

		auto ObjectItem = Owner->FindOrCreateItem(Object, PackageItem.get());
		const std::array Items{PackageItem, ObjectItem};
		Owner->AddReferences(Items);
		ObjectItem->Package = std::move(PackageItem);
		LoadedTargets[Slot] = std::move(ObjectItem);
	}

	auto FStreamableHandle::SetRetainedObjects(std::vector<std::shared_ptr<FStreamableItem>> Items) -> void
	{
		if (Items == RetainedObjects) return;
		const auto Owner = Manager.lock();
		check(Owner && !bReleased);
		Owner->AddReferences(Items);
		for (const auto& Item : RetainedObjects) Owner->RemoveReference(Item);
		RetainedObjects = std::move(Items);
	}

	auto FStreamableHandle::RefreshFromChildren(bool bPublish) -> bool
	{
		const auto Owner = Manager.lock();
		check(Owner && !bReleased);
		bool bComplete = true;
		int32 CompletedCount = 0;
		std::vector<std::shared_ptr<FStreamableItem>> Retained;
		std::vector<std::shared_ptr<FStreamableItem>> Loaded;
		if (bPublish) Loaded.reserve(Targets.size());
		std::unordered_map<DObject*, size_t> RetainedIndices;
		auto RetainOnce = [&](DObject* Object) -> const std::shared_ptr<FStreamableItem>& {
			const auto [It, bInserted] = RetainedIndices.try_emplace(Object, Retained.size());
			if (bInserted)
			{
				Retained.push_back(Owner->FindOrCreateItem(Object));
			}
			return Retained[It->second];
		};
		for (const auto& Child : Children)
		{
			const auto& ChildState = *Child;
			const bool bChildComplete = ChildState.bLoadCompleted || ChildState.bCanceled;
			bComplete &= bChildComplete;
			CompletedCount += ChildState.LoadedCount;
			if (!ChildState.bCanceled)
				ChildState.ForEachRetainedObject([&](const auto& Item) {
					if (DObject* Root = ChildState.GetRetainedObject(Item)) RetainOnce(Root);
				});
			if (!bPublish) continue;
			for (size_t Slot = 0; Slot < ChildState.Targets.size(); ++Slot)
			{
				DObject* Object = ChildState.bCanceled ? nullptr : ChildState.GetLoadedTarget(Slot);
				if (Object)
				{
					if (DPackage* Package = Object->GetPackage()) RetainOnce(Package);
					Loaded.push_back(RetainOnce(Object));
				}
				else Loaded.emplace_back();
			}
		}
		SetRetainedObjects(std::move(Retained));
		LoadedCount = CompletedCount;
		if (bPublish) LoadedTargets = std::move(Loaded);
		return bPublish && bComplete;
	}

	auto FStreamableHandle::ShouldCancelAfterChildrenComplete() const -> bool
	{
		return !Failure && !Children.empty() && std::ranges::all_of(Children, [](const auto& Child) {
			return Child->bCanceled;
		});
	}

	FStreamableHandle::FStreamableHandle() = default;
	FStreamableHandle::~FStreamableHandle() { CheckAsyncLoadThread(); ReleaseRetention(); }
	auto FStreamableHandle::SetLoadCompletedCallback(FStreamableDelegate NewCallback) -> void
	{
		CheckAsyncLoadThread();
		if (IsComplete()) NewCallback(*this);
		else LoadCompletedCallback = std::move(NewCallback);
	}
	auto FStreamableHandle::IsComplete() const -> bool
	{
		CheckAsyncLoadThread();
		return bLoadCompleted || bCanceled;
	}
	auto FStreamableHandle::IsActive() const -> bool
	{
		CheckAsyncLoadThread();
		return !bReleased && !bCanceled;
	}

	auto FStreamableHandle::HasLoadCompleted() const -> bool { CheckAsyncLoadThread(); return bLoadCompleted; }
	auto FStreamableHandle::WasCanceled() const -> bool { CheckAsyncLoadThread(); return bCanceled; }
	auto FStreamableHandle::HasError() const -> bool { CheckAsyncLoadThread(); return Failure.has_value(); }
	auto FStreamableHandle::GetError() const -> const std::optional<UnifiedError::FError>&
	{
		CheckAsyncLoadThread();
		return Failure;
	}
	auto FStreamableHandle::GetRequestedAssets() const -> const std::vector<FSoftObjectPath>& { CheckAsyncLoadThread(); return Targets; }
	auto FStreamableHandle::GetLoadedCount(int32& OutLoadedCount, int32& OutRequestedCount) const -> void
	{
		CheckAsyncLoadThread();
		OutLoadedCount = LoadedCount;
		OutRequestedCount = RequestedCount;
	}
	auto FStreamableHandle::GetProgress() const -> float
	{
		CheckAsyncLoadThread();
		if (bLoadCompleted) return 1.0f;
		return RequestedCount ? static_cast<float>(LoadedCount) / RequestedCount : 0.0f;
	}
	auto FStreamableHandle::GetLoadedAssets(std::vector<DObject*>& OutAssets) const -> void
	{
		CheckAsyncLoadThread();
		OutAssets.reserve(OutAssets.size() + Targets.size());
		for (size_t Slot = 0; Slot < Targets.size(); ++Slot) OutAssets.push_back(GetLoadedTarget(Slot));
	}
	auto FStreamableHandle::GetLoadedAsset() const -> DObject*
	{
		CheckAsyncLoadThread();
		return Targets.empty() ? nullptr : GetLoadedTarget(0);
	}
	auto FStreamableHandle::GetDebugName() const -> const std::string& { CheckAsyncLoadThread(); return DebugName; }
	auto FStreamableHandle::GetOwningManager() const -> FStreamableManager*
	{
		CheckAsyncLoadThread();
		if (!IsActive()) return nullptr;
		const auto Owner = Manager.lock();
		return Owner ? Owner->Owner : nullptr;
	}
	auto FStreamableHandle::ReleaseRetention() -> void
	{
		if (bReleased) return;
		const auto KeepAlive = weak_from_this().lock();
		bReleased = true;
		bReleaseWhenLoaded = false;
		if (const auto Owner = Manager.lock())
		{
			ForEachRetainedObject([&](const auto& Item) { Owner->RemoveReference(Item); });
			std::erase_if(Owner->Managed, [this](const auto& Handle) { return Handle.get() == this; });
		}
		DetachFromChildren();
		Children.clear();
		Parents.clear();
	}
	auto FStreamableHandle::ReleaseHandle() -> void
	{
		CheckAsyncLoadThread();
		if (!IsActive()) return;
		if (bLoadCompleted) ReleaseRetention();
		else bReleaseWhenLoaded = true;
	}
	auto FStreamableHandle::CancelHandle() -> void
	{
		CheckAsyncLoadThread();
		if (!IsActive()) return;
		const auto KeepAlive = weak_from_this().lock();
		bCanceled = true;
		Callback = {};
		LoadCompletedCallback = {};
		auto OnCancel = std::move(CancelCallback);
		auto ParentsToRefresh = std::exchange(Parents, {});
		ReleaseRetention();
		if (bAggregate || !ParentsToRefresh.empty())
			if (const auto Owner = Manager.lock())
				if (const auto Refreshes = Owner->AggregateRefreshes.lock())
				{
					// Let the pump settle canceled combinations outside the caller's cancellation stack.
					if (bAggregate) Refreshes->push_back(weak_from_this());
					Refreshes->insert(Refreshes->end(), std::make_move_iterator(ParentsToRefresh.begin()),
						std::make_move_iterator(ParentsToRefresh.end()));
				}
		if (OnCancel)
		{
			try { OnCancel(*this); }
			catch (...) { DURIN_ERROR("Async asset cancellation callback threw an exception."); }
		}
	}

	namespace
	{
		class FStreamableDelegateDelayHelper
		{
		public:
			auto AdvanceFrame(std::optional<uint64> HostFrame) -> void
			{
				if (!HostFrame || HostFrame != LastHostFrame) ++Frame;
				if (HostFrame) LastHostFrame = HostFrame;
				std::erase_if(Pending, [](const auto& Entry) { return Entry.second->WasCanceled(); });
			}

			auto AddDelegate(const std::shared_ptr<FStreamableHandle>& Handle) -> void
			{
				Pending.emplace_back(Frame + 1, Handle);
			}

			auto TakeReadyHandle() -> std::shared_ptr<FStreamableHandle>
			{
				if (Pending.empty() || Pending.front().first > Frame) return {};
				auto Handle = std::move(Pending.front().second);
				Pending.pop_front();
				return Handle;
			}

			auto TakePendingDelegates() { return std::exchange(Pending, {}); }

		private:
			std::deque<std::pair<uint64, std::shared_ptr<FStreamableHandle>>> Pending;
			std::optional<uint64> LastHostFrame;
			uint64 Frame = 0;
		};
	}

	class FAssetLoadRequestService
	{
	public:
		enum class EMode { Async, Sync };

	private:
		using FLoadResult = FAssetLoadService::FLoadResult;

		inline static uint64 NextRequestId = 1;
		inline static uint64 NextTurn = 1;
		struct FRequest
		{
			std::shared_ptr<FStreamableHandle> Handle;
			size_t Slot = 0;
			const DClass* ExpectedClass = nullptr;
			int32 Priority = 0;
			EMode Mode = EMode::Async;
			FSoftObjectPath FinalPath;
			uint64 Id = NextRequestId++;
			uint64 Turn = NextTurn++;
			std::chrono::steady_clock::time_point Submitted = std::chrono::steady_clock::now();

			auto GetPath() const -> const FSoftObjectPath& { return Handle->Targets[Slot]; }
		};

		struct FJob
		{
			FJob(FPackagePath Root, FPackagePipeline& Pipeline, const FRequest& Request)
				: Path(std::move(Root)), Schedule(Pipeline, Path, Request.Id, Request.Priority, Request.Mode == EMode::Sync),
				  Turn(Request.Turn)
			{}

			FPackagePath Path;
			FPackageSchedule Schedule;
			std::vector<FRequest> Requests;
			uint64 Turn;
			bool bParked = true;

		};
		// Separate FIFO lanes allow an oldest-first turn without resorting
		// the entire pending queue on every host frame.
		std::map<int32, std::deque<FRequest>, std::greater<>> Pending;
		uint64 DispatchCount = 0;
		bool bPreferDelegate = true;
		FStreamableDelegateDelayHelper DelayedDelegates;
		FPackagePipeline Pipeline;
		std::vector<std::unique_ptr<FJob>> Jobs;
		std::unordered_map<const FStreamableHandle*, std::shared_ptr<FStreamableHandle>> PendingAggregates;
		std::shared_ptr<FStreamableAggregateRefreshQueue> AggregateRefreshes = std::make_shared<FStreamableAggregateRefreshQueue>();
		bool bProcessing = false;
		bool bStopping = false;

		auto RefreshParents(FStreamableAggregateRefreshQueue Parents) -> void
		{
			for (const auto& WeakParent : Parents)
				if (auto Parent = WeakParent.lock()) RefreshAggregate(Parent);
		}

		auto RefreshQueuedAggregates() -> void
		{
			const auto Queued = std::exchange(*AggregateRefreshes, {});
			std::unordered_set<const FStreamableHandle*> Refreshed;
			for (const auto& WeakHandle : Queued)
			{
				if (const auto Handle = WeakHandle.lock(); Handle && Refreshed.insert(Handle.get()).second)
					RefreshAggregate(Handle);
			}
		}

		auto Complete(const std::shared_ptr<FStreamableHandle>& Handle) -> void
		{
			if (Handle->IsComplete()) return;
			auto& State = *Handle;
			State.bLoadCompleted = true;
			if (State.bAggregate)
			{
				PendingAggregates.erase(Handle.get());
				State.DetachFromChildren();
				State.Children.clear();
			}
			// Keep links to still-pending parents for a possible cancellation after loading.
			auto Parents = State.Parents;
			if (auto Publish = std::move(State.LoadCompletedCallback)) Publish(*Handle);
			// Capture parents before a child's deferred release can drop its GC roots.
			RefreshParents(std::move(Parents));
			if (State.Callback) DelayedDelegates.AddDelegate(Handle);
			if (State.bReleaseWhenLoaded) Handle->ReleaseHandle();
		}

		auto CompleteRequest(const std::shared_ptr<FStreamableHandle>& Handle, size_t Slot, const FLoadResult& Result) -> void
		{
			if (Handle->IsComplete()) return;
			auto& State = *Handle;
			if (!Result) State.RecordFailure(Result.error());
			else State.RetainTarget(Slot, *Result);
			if (++State.LoadedCount == State.RequestedCount) Complete(Handle);
			else RefreshParents(State.Parents);
		}

		auto RefreshAggregate(const std::shared_ptr<FStreamableHandle>& Handle) -> void
		{
			if (Handle->IsComplete())
			{
				PendingAggregates.erase(Handle.get());
				return;
			}
			auto& State = *Handle;
			if (!State.RefreshFromChildren())
			{
				// Ancestors can observe and retain partial results before this aggregate settles.
				return RefreshParents(State.Parents);
			}
			if (State.ShouldCancelAfterChildrenComplete())
			{
				PendingAggregates.erase(Handle.get());
				return Handle->CancelHandle();
			}
			Complete(Handle);
		}

		static auto WithContext(const FSoftObjectPath& Path, const FSoftObjectPath& FinalPath,
			FLoadResult Result) -> FLoadResult
		{
			if (!Result)
			{
				if (FinalPath.IsValid() && FinalPath != Path)
					Result.error().PushContext("resolved object", FinalPath.ToString());
				Result.error().PushContext(Path.IsPackage() ? "requested package" : "requested object", Path.ToString());
			}
			return Result;
		}

		auto AdvanceJob(FJob& Job) -> std::optional<FAssetLoadService::FPackageResult>
		{
			auto& Loader = FAssetRuntimeState::Get().GetLoadService();
			auto Package = Loader.Advance(Job.Schedule);
			if (!Package) return std::nullopt;
			for (const auto& Request : Job.Requests)
			{
				if (Request.Handle->IsComplete()) continue;
				CompleteRequest(Request.Handle, Request.Slot, WithContext(Request.GetPath(), Request.FinalPath,
					Loader.FinishTarget(Request.FinalPath, Request.ExpectedClass, *Package)));
			}
			return Package;
		}

		// Cold targets join one root. Only the submitting caller may flush its own request.
		auto Submit(const FSoftObjectPath& Path, FRequest& Request) -> std::optional<FLoadResult>
		{
			if (bStopping)
				return WithContext(Path, {}, std::unexpected(UnifiedError::FError{
					AssetLoadErrors::ShuttingDown, "Streamable requests are draining."}));
			if (Request.Mode == EMode::Sync) Request.Priority = std::numeric_limits<int32>::max();
			DURIN_PROFILE_CPU_ZONE_NAMED("Asset.SubmitRequest");
			DURIN_PROFILE_CPU_ZONE_TEXT(std::format("request={} priority={} queue_us={} {}", Request.Id, Request.Priority,
				std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - Request.Submitted).count(),
				Path.ToString()));
			auto& Loader = FAssetRuntimeState::Get().GetLoadService();
			auto Immediate = Loader.ResolveTarget(Path, Request.ExpectedClass, Request.FinalPath);
			if (!Immediate || *Immediate) return WithContext(Path, Request.FinalPath, std::move(Immediate));
			const auto& Root = Request.FinalPath.GetPackagePath();
			auto It = std::ranges::find_if(Jobs, [&](const auto& Job) {
				return Job->Path == Root && !Job->Requests.empty();
			});
			if (It == Jobs.end())
			{
				if (Request.Mode == EMode::Async && Jobs.size() >= MaximumBackgroundRoots)
				{
					// Only a new cold root consumes a slot. Preserve FIFO until one opens.
					Pending[Request.Priority].push_front(std::move(Request));
					return std::nullopt;
				}
				Jobs.push_back(std::make_unique<FJob>(Root, Pipeline, Request));
				It = std::prev(Jobs.end());
			}
			DURIN_PROFILE_CPU_ZONE_TEXT(std::format("root_request={}", (*It)->Schedule.RequestId));
			const auto Id = Request.Id;
			const auto Mode = Request.Mode;
			(*It)->Schedule.RaisePriority(Request.Priority);
			(*It)->Requests.push_back(std::move(Request));
			if (Mode == EMode::Sync) return Flush(Id, Path);
			return std::nullopt;
		}

		auto Flush(uint64 RequestId, const FSoftObjectPath& Path) -> FLoadResult
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Asset.FlushRequest");
			DURIN_PROFILE_CPU_ZONE_TEXT(std::format("request={}", RequestId));
			for (auto It = Jobs.begin(); It != Jobs.end(); ++It)
			{
				auto& Requests = (*It)->Requests;
				auto Found = std::ranges::find(Requests, RequestId, &FRequest::Id);
				if (Found == Requests.end()) continue;
				auto Request = std::move(*Found);
				Requests.erase(Found);
				auto Job = std::move(*It);
				Jobs.erase(It);
				Job->Schedule.Promote();
				// A nested host pump must not advance unrelated graphs or the delegate clock.
				TGuardValue Processing(bProcessing, true);
				AssetPrivate::FObjectLoadTimingSession TimingSession(Job->Path);
				AssetPrivate::FScopedObjectLoadPhase ApplyTiming(Job->Path, AssetPrivate::EObjectLoadPhase::ObjectApplication);
				while (true)
				{
					if (auto Package = AdvanceJob(*Job))
						return WithContext(Path, Request.FinalPath,
							FAssetRuntimeState::Get().GetLoadService().FinishTarget(Request.FinalPath, Request.ExpectedClass, *Package));
					if (Job->Schedule.bWaiting) Job->Schedule.Wait();
				}
			}
			return std::unexpected(UnifiedError::FError{AssetLoadErrors::InvalidObjectGraph, "Missing package load request."});
		}

		auto CheckAdmission(std::string_view Operation, const FPackagePath& Path = {}) const
			-> std::expected<void, UnifiedError::FError>
		{
			if (!FAssetLiveLoadGuard::Check())
				return std::unexpected(FAssetLiveLoadGuard::RejectionError(Operation, Path.ToString()));
			if (bStopping)
				return std::unexpected(UnifiedError::FError{AssetLoadErrors::ShuttingDown, "Streamable requests are draining."});
			return FAssetRuntimeState::Get().CheckRequestAdmission();
		}

	public:
		auto LoadSync(const FSoftObjectPath& Path, const DClass* ExpectedClass) -> FLoadResult
		{
			FRequest Request{.ExpectedClass = ExpectedClass, .Mode = EMode::Sync};
			return *Submit(Path, Request);
		}

		auto Request(const std::shared_ptr<FStreamableManagerState>& Owner,
			FStreamableAsyncLoadParams Params, EMode Mode = EMode::Async)
			-> std::shared_ptr<FStreamableHandle>
		{
			CheckAsyncLoadThread();
			auto Handle = std::shared_ptr<FStreamableHandle>(new FStreamableHandle());
			auto& State = *Handle;
			State.Manager = Owner;
			State.DebugName = std::move(Params.DebugName);
			State.Targets = std::move(Params.TargetsToStream);
			State.LoadedTargets.resize(State.Targets.size());
			State.RequestedCount = static_cast<int32>(State.Targets.size());
			const FPackagePath FirstPackage = State.Targets.size() == 1 ? State.Targets.front().GetPackagePath() : FPackagePath{};
			auto Admission = CheckAdmission(Mode == EMode::Async ? "async load" : "sync load", FirstPackage);
			if (!Admission)
			{
				if (State.RequestedCount == 1)
					CompleteRequest(Handle, 0, WithContext(State.Targets.front(), {}, std::unexpected(std::move(Admission.error()))));
				else
				{
					State.RecordFailure(Admission.error());
					Complete(Handle);
				}
				return Handle;
			}

			State.Callback = std::move(Params.OnComplete);
			State.CancelCallback = std::move(Params.OnCancel);
			if (State.RequestedCount == 0 && Mode == EMode::Sync) Complete(Handle);
			const size_t SlotCount = std::max(size_t{1}, State.Targets.size());
			for (size_t Slot = 0; Slot < SlotCount && !Handle->IsComplete(); ++Slot)
			{
				FRequest Request{Handle, Slot, Params.ExpectedClass, Params.Priority, Mode};
				if (Mode == EMode::Async) Pending[Request.Priority].push_back(std::move(Request));
				else
				{
					auto Result = Submit(Request.GetPath(), Request);
					CompleteRequest(Handle, Slot, *Result);
				}
			}
			return Handle;
		}

		auto Combine(const std::shared_ptr<FStreamableManagerState>& Owner,
			std::span<const std::shared_ptr<FStreamableHandle>> Children,
			FStreamableDelegate Callback) -> std::shared_ptr<FStreamableHandle>
		{
			CheckAsyncLoadThread();
			auto Handle = std::shared_ptr<FStreamableHandle>(new FStreamableHandle());
			auto& State = *Handle;
			State.Manager = Owner;
			State.bAggregate = true;
			auto Admission = CheckAdmission("combined load");
			if (!Admission)
			{
				State.RecordFailure(Admission.error());
				Complete(Handle);
				return Handle;
			}
			State.Callback = std::move(Callback);
			for (const auto& Input : Children)
			{
				const auto Child = Input ? Input : Request(Owner, {.TargetsToStream = {FSoftObjectPath{}}}, EMode::Sync);
				State.Children.push_back(Child);
				State.RequestedCount += Child->RequestedCount;
				const auto& Targets = Child->GetRequestedAssets();
				State.Targets.insert(State.Targets.end(), Targets.begin(), Targets.end());
				if (Child->IsActive()) Child->Parents.push_back(Handle);
				if (const auto& Failure = Child->GetError()) State.RecordFailure(*Failure);
			}
			State.LoadedTargets.resize(State.Targets.size());
			// Adopt already-loaded child roots before the caller can release those children.
			State.RefreshFromChildren(/*bPublish=*/false);
			PendingAggregates.emplace(Handle.get(), Handle);
			AggregateRefreshes->push_back(Handle);
			return Handle;
		}

		auto GetAggregateRefreshQueue() const -> std::weak_ptr<FStreamableAggregateRefreshQueue>
		{
			return AggregateRefreshes;
		}

	private:
		auto DeliverDelegate() -> bool
		{
			while (auto Handle = DelayedDelegates.TakeReadyHandle())
			{
				auto Callback = std::exchange(Handle->Callback, {});
				if (!Callback) continue;
				try { Callback(*Handle); }
				catch (...) { DURIN_ERROR("Async asset load completion callback threw an exception."); }
				return true;
			}
			return false;
		}

		enum class EStep { Idle, Progress, Complete };

		auto AdvanceGraph() -> EStep
		{
			const bool Oldest = (DispatchCount + 1) % FairDispatchInterval == 0;
			auto Before = [Oldest](int32 A, uint64 TurnA, int32 B, uint64 TurnB) {
				return Oldest || A == B ? TurnA < TurnB : A > B;
			};
			auto Lane = Pending.end();
			for (auto It = Pending.begin(); It != Pending.end(); ++It)
			{
				const auto& Head = It->second.front();
				// A resolved request still in Pending was deferred for root capacity.
				if (Head.FinalPath.IsValid() && Jobs.size() >= MaximumBackgroundRoots && !Head.Handle->IsComplete()) continue;
				if (Lane == Pending.end() || Head.Turn < Lane->second.front().Turn) Lane = It;
				if (!Oldest) break;
			}
			auto Best = Jobs.end();
			for (auto It = Jobs.begin(); It != Jobs.end(); ++It)
			{
				const auto& Job = **It;
				if (Job.bParked) continue;
				if (Best == Jobs.end() || Before(Job.Schedule.Priority, Job.Turn, (*Best)->Schedule.Priority, (*Best)->Turn))
					Best = It;
			}
			if (Lane == Pending.end() && Best == Jobs.end()) return EStep::Idle;
			++DispatchCount;
			if (Lane != Pending.end() && (Best == Jobs.end() || Before(Lane->first, Lane->second.front().Turn,
				(*Best)->Schedule.Priority, (*Best)->Turn)))
			{
				auto Request = std::move(Lane->second.front());
				Lane->second.pop_front();
				if (Lane->second.empty()) Pending.erase(Lane);
				if (Request.Handle->IsComplete()) return EStep::Progress;
				if (Request.Handle->RequestedCount == 0) Complete(Request.Handle);
				else if (auto Result = Submit(Request.GetPath(), Request))
					CompleteRequest(Request.Handle, Request.Slot, *Result);
				else return EStep::Progress;
				return EStep::Complete;
			}

			// Detach before entering user code. Nested flushes can remove other jobs.
			auto Active = std::move(*Best);
			Jobs.erase(Best);
			std::erase_if(Active->Requests, [](const FRequest& R) { return R.Handle->IsComplete(); });
			if (Active->Requests.empty()) return EStep::Complete;
			AssetPrivate::FObjectLoadTimingSession TimingSession(Active->Path);
			AssetPrivate::FScopedObjectLoadPhase ApplyTiming(Active->Path, AssetPrivate::EObjectLoadPhase::ObjectApplication);
			if (AdvanceJob(*Active)) return EStep::Complete;
			Active->Turn = NextTurn++;
			Active->bParked = Active->Schedule.bWaiting;
			Jobs.push_back(std::move(Active));
			return EStep::Progress;
		}

	public:
		auto Process(double Milliseconds, uint32 MaximumCompletions, std::optional<uint64> HostFrame = std::nullopt) -> void
		{
			CheckAsyncLoadThread();
			if (bProcessing || bStopping || MaximumCompletions == 0 || !FAssetLiveLoadGuard::Check()) return;
			TGuardValue Processing(bProcessing, true);
			using Clock = std::chrono::steady_clock;
			const auto Start = Clock::now();
			Pipeline.Reap();
			DelayedDelegates.AdvanceFrame(HostFrame);
			for (auto& Job : Jobs) Job->bParked = false;
			uint32 Completed = 0;
			do
			{
				const auto Before = Clock::now();
				DURIN_PROFILE_CPU_ZONE_NAMED("Asset.OwnerEvent");
				bool Delivered = bPreferDelegate && DeliverDelegate();
				if (!Delivered)
				{
					const auto Step = AdvanceGraph();
					if (Step == EStep::Idle)
					{
						if (!DeliverDelegate()) break;
						Delivered = true;
					}
					else if (Step == EStep::Complete) ++Completed;
				}
				if (Delivered) ++Completed;
				bPreferDelegate = !Delivered;
				const auto Now = Clock::now();
				const double Elapsed = std::chrono::duration<double, std::milli>(Now - Start).count();
				if (Elapsed >= Milliseconds)
				{
					const auto Kind = Delivered ? "delegate" : "graph";
					const auto Duration = std::chrono::duration<double, std::milli>(Now - Before).count();
					DURIN_PROFILE_CPU_ZONE_TEXT(std::format("{} event_ms={:.3f} overrun_ms={:.3f}", Kind, Duration, Elapsed - Milliseconds));
					if (Milliseconds > 0 && Profiling::AreStartupDiagnosticsEnabled())
						DURIN_DEBUG_CATEGORY("AssetLoad", "OwnerEvent kind={} event_ms={:.3f} overrun_ms={:.3f}", Kind, Duration, Elapsed - Milliseconds);
					break;
				}
			} while (Completed < MaximumCompletions);
			RefreshQueuedAggregates();
		}

		auto Shutdown() -> void
		{
			CheckAsyncLoadThread();
			if (!FAssetLiveLoadGuard::Check()) return;
			if (bStopping) return;
			bStopping = true;
			struct FReset { bool& Flag; ~FReset() { Flag = false; } } Reset{bStopping};
			// Cancellation delegates can create managers and submit/reenter drains.
			// Snapshot owner/queue containers and reject new requests until this drain ends.
			const auto Owners = ManagerStates();
			auto Parents = std::exchange(PendingAggregates, {});
			auto Requests = std::exchange(Pending, {});
			auto Callbacks = DelayedDelegates.TakePendingDelegates();
			auto Reads = std::exchange(Jobs, {});
			for (const auto& WeakOwner : Owners)
				if (const auto Owner = WeakOwner.lock())
				{
					const auto Handles = Owner->Requests;
					for (const auto& Weak : Handles) if (const auto Handle = Weak.lock()) Handle->CancelHandle();
					Owner->Managed.clear();
				}
			for (const auto& Entry : Parents) Entry.second->CancelHandle();
			for (const auto& [Priority, Lane] : Requests)
				for (const auto& Request : Lane) Request.Handle->CancelHandle();
			for (const auto& Entry : Callbacks) Entry.second->CancelHandle();
			for (auto& Job : Reads)
			{
				for (const auto& Request : Job->Requests) Request.Handle->CancelHandle();
				Job.reset();
			}
			Pipeline.Drain();
			AggregateRefreshes->clear();
			DispatchCount = 0;
			bPreferDelegate = true;
		}
	};

	namespace { auto LoadRequests() -> FAssetLoadRequestService& { static FAssetLoadRequestService Loader; return Loader; } }

	auto FAssetLoadService::LoadPackageDetailed(const FPackagePath& Path) -> FPackageResult
	{
		if (!Path.IsValid())
			return std::unexpected(UnifiedError::FError{AssetLoadErrors::InvalidPath, "A package load requires a valid package path."}
				.PushContext("requested package", Path.ToString()));
		auto Result = LoadRequests().LoadSync(FSoftObjectPath(Path), nullptr);
		if (!Result) return std::unexpected(std::move(Result.error()));
		return static_cast<DPackage*>(*Result);
	}

	auto FAssetLoadService::LoadObjectDetailed(const FSoftObjectPath& Path, const DClass* ExpectedClass) -> FLoadResult
	{
		if (Path.IsPackage())
			return std::unexpected(UnifiedError::FError{AssetLoadErrors::InvalidPath, "An object load requires an exact object path."}
				.PushContext("requested object", Path.ToString()));
		return LoadRequests().LoadSync(Path, ExpectedClass);
	}

	auto FStreamableManager::CreateErrorHandle(UnifiedError::FError Error, FStreamableAsyncLoadParams Params) -> std::shared_ptr<FStreamableHandle>
	{
		CheckAsyncLoadThread();
		auto Handle = std::shared_ptr<FStreamableHandle>(new FStreamableHandle());
		Handle->bCanceled = true;
		Handle->bReleased = true;
		Handle->RecordFailure(Error);
		Handle->DebugName = std::move(Params.DebugName);
		Handle->Targets = std::move(Params.TargetsToStream);
		Handle->RequestedCount = static_cast<int32>(Handle->Targets.size());
		Handle->LoadedCount = Handle->RequestedCount;
		return Handle;
	}

	FStreamableManager::FStreamableManager() : State(std::make_shared<FStreamableManagerState>())
	{
		CheckAsyncLoadThread();
		State->Owner = this;
		State->AggregateRefreshes = LoadRequests().GetAggregateRefreshQueue();
		std::erase_if(ManagerStates(), [](const auto& Owner) { return Owner.expired(); });
		ManagerStates().push_back(State);
	}
	FStreamableManager::~FStreamableManager()
	{
		CheckAsyncLoadThread();
		State->bDestroying = true;
		State->Owner = nullptr;
		ClearRequests();
	}
	auto FStreamableManager::ClearRequests() -> void
	{
		CheckAsyncLoadThread();
		const auto Requests = std::exchange(State->Requests, {});
		for (const auto& Weak : Requests)
			if (const auto Handle = Weak.lock())
			{
				Handle->Callback = {};
				Handle->CancelCallback = {};
				Handle->LoadCompletedCallback = {};
				Handle->CancelHandle();
			}
		State->Managed.clear();
	}
	auto FStreamableManager::Track(std::shared_ptr<FStreamableHandle> Handle, bool bManaged) -> std::shared_ptr<FStreamableHandle>
	{
		check(Handle->Manager.lock() == State);
		std::erase_if(State->Requests, [](const auto& Weak) { return Weak.expired(); });
		State->Requests.push_back(Handle);
		if (State->bDestroying) { Handle->Callback = {}; Handle->CancelCallback = {}; Handle->CancelHandle(); }
		else if (bManaged && Handle->IsActive()) State->Managed.push_back(Handle);
		return Handle;
	}
	auto FStreamableManager::RequestAsyncLoad(FStreamableAsyncLoadParams Params) -> std::shared_ptr<FStreamableHandle>
	{
		const bool bManaged = Params.bManageActiveHandle;
		return Track(LoadRequests().Request(State, std::move(Params)), bManaged);
	}
	auto FStreamableManager::RequestAsyncLoad(const FSoftObjectPath& Path, FStreamableDelegate Callback,
		const DClass* ExpectedClass, int32 Priority) -> std::shared_ptr<FStreamableHandle>
	{
		return RequestAsyncLoad({.TargetsToStream = {Path}, .OnComplete = std::move(Callback), .Priority = Priority, .ExpectedClass = ExpectedClass});
	}
	auto FStreamableManager::RequestSyncLoad(std::span<const FSoftObjectPath> Targets, bool bManaged) -> std::shared_ptr<FStreamableHandle>
	{
		return Track(LoadRequests().Request(State, {.TargetsToStream = {Targets.begin(), Targets.end()}},
			FAssetLoadRequestService::EMode::Sync), bManaged);
	}
	auto FStreamableManager::RequestSyncLoad(const FSoftObjectPath& Path, const DClass* ExpectedClass) -> std::shared_ptr<FStreamableHandle>
	{
		return Track(LoadRequests().Request(State, {.TargetsToStream = {Path}, .ExpectedClass = ExpectedClass},
			FAssetLoadRequestService::EMode::Sync));
	}
	auto FStreamableManager::CreateCombinedHandle(std::span<const std::shared_ptr<FStreamableHandle>> Children,
		FStreamableDelegate Callback, std::string DebugName, bool bManaged, FStreamableDelegate OnCancel) -> std::shared_ptr<FStreamableHandle>
	{
		auto Handle = LoadRequests().Combine(State, Children, std::move(Callback));
		if (!Handle->IsComplete()) Handle->CancelCallback = std::move(OnCancel);
		Handle->DebugName = std::move(DebugName);
		return Track(std::move(Handle), bManaged);
	}
	auto GetStreamableManager() -> FStreamableManager& { static FStreamableManager Manager; return Manager; }

	auto ProcessAsyncLoading(double Milliseconds, uint32 MaximumCompletions) -> void { LoadRequests().Process(Milliseconds, MaximumCompletions); }
	auto ProcessAsyncLoadingForFrame(uint64 FrameNumber, double Milliseconds, uint32 MaximumCompletions) -> void
	{
		LoadRequests().Process(Milliseconds, MaximumCompletions, FrameNumber);
	}
	auto CancelAsyncLoading() -> void { LoadRequests().Shutdown(); }
}
