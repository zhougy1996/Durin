#include "Engine/StreamableManager.h"
#include "Asset/Load.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "AssetAsyncLoadInternal.h"
#include "AssetObjectLoadTiming.h"
#include "AssetRuntimeStateInternal.h"
#include "AssetLiveLoadGuard.h"
#include "Asset/RegistryOperations.h"
#include "StreamableAsyncLoader.h"
#include "CoreGlobals.h"
#include "DObject/Class.h"
#include "DObject/Package.h"
#include "DObject/SoftObjectPtr.h"
#include "DObject/StrongObjectPtr.h"

namespace Durin
{
	namespace
	{
		auto CheckAsyncLoadThread() -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
		}

		constexpr size_t MaximumConcurrentReads = 2;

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
		FStrongObjectPtr Target;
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
		std::shared_ptr<FStreamableItem> FirstPackage;
		std::unordered_map<DObject*, size_t> RetainedIndices;
		auto RetainOnce = [&](DObject* Object) -> const std::shared_ptr<FStreamableItem>& {
			const auto [It, bInserted] = RetainedIndices.try_emplace(Object, Retained.size());
			if (bInserted)
			{
				Retained.push_back(Owner->FindOrCreateItem(Object));
				if (!FirstPackage && Cast<DPackage>(Object)) FirstPackage = Retained.back();
			}
			return Retained[It->second];
		};
		for (const auto& Child : Children)
		{
			const auto& ChildState = *Child;
			const bool bChildComplete = ChildState.bLoadCompleted || ChildState.bCanceled;
			bComplete &= bChildComplete;
			if (bPublish && ChildState.bLoadStarted && !bChildComplete) bLoadStarted = true;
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
		if (bPublish)
		{
			LoadedTargets = std::move(Loaded);
			LoadedPackage = std::move(FirstPackage);
		}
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

	auto FStreamableHandle::HasLoadStarted() const -> bool { CheckAsyncLoadThread(); return bLoadStarted; }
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
	auto FStreamableHandle::GetLoadedAssets() const -> std::vector<DObject*>
	{
		std::vector<DObject*> Result;
		GetLoadedAssets(Result);
		return Result;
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
	auto FStreamableHandle::IsManaged() const -> bool
	{
		CheckAsyncLoadThread();
		const auto Owner = Manager.lock();
		return Owner && std::ranges::any_of(Owner->Managed, [this](const auto& Handle) { return Handle.get() == this; });
	}
	auto FStreamableHandle::GetLoadedPackage() const -> DPackage*
	{
		CheckAsyncLoadThread();
		if (!bAggregate)
			for (const auto& Item : LoadedTargets)
				if (Item) return Cast<DPackage>(GetRetainedObject(Item->Package ? Item->Package : Item));
		return Cast<DPackage>(GetRetainedObject(LoadedPackage));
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
				if (HostFrame)
				{
					Frame += LastHostFrame && *HostFrame >= *LastHostFrame ? *HostFrame - *LastHostFrame : 1;
					LastHostFrame = HostFrame;
				}
				else ++Frame;
				std::erase_if(Pending, [](const auto& Entry) { return Entry.second->WasCanceled(); });
			}

			auto SetDelayFrames(uint32 Frames) -> void { DelayFrames = std::max(1u, Frames); }

			auto AddDelegate(const std::shared_ptr<FStreamableHandle>& Handle) -> void
			{
				Pending.emplace(Frame + DelayFrames, Handle);
			}

			auto TakeReadyHandle() -> std::shared_ptr<FStreamableHandle>
			{
				const auto Next = Pending.begin();
				if (Next == Pending.end() || Next->first > Frame) return {};
				auto Handle = std::move(Next->second);
				Pending.erase(Next);
				return Handle;
			}

			auto TakePendingDelegates() { return std::exchange(Pending, {}); }

		private:
			std::multimap<uint64, std::shared_ptr<FStreamableHandle>> Pending;
			std::optional<uint64> LastHostFrame;
			uint64 Frame = 0;
			uint32 DelayFrames = 1;
		};
	}

	class FAssetLoadRequestService
	{
		using FLoadResult = std::expected<DObject*, UnifiedError::FError>;

		struct FRequest
		{
			std::shared_ptr<FStreamableHandle> Handle;
			size_t Slot = 0;
			const DClass* ExpectedClass = nullptr;
			int32 Priority = 0;

			auto GetPath() const -> const FSoftObjectPath& { return Handle->Targets[Slot]; }
		};

		struct FJob
		{
			FPackagePath Path;
			FStreamableAsyncLoader::FPackageRead Read;
			std::vector<FRequest> Requests;
		};
		std::vector<FRequest> Pending;
		FStreamableDelegateDelayHelper DelayedDelegates;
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

		auto StartLoading(const std::shared_ptr<FStreamableHandle>& Handle) -> void
		{
			if (Handle->bLoadStarted) return;
			Handle->bLoadStarted = true;
			RefreshParents(Handle->Parents);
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

		auto CompleteRequest(const FRequest& Request, const FLoadResult& Result) -> void
		{
			const auto& Handle = Request.Handle;
			if (Handle->IsComplete()) return;
			auto& State = *Handle;
			if (!Result) State.RecordFailure(Result.error());
			else State.RetainTarget(Request.Slot, *Result);
			if (++State.LoadedCount == State.RequestedCount) Complete(Handle);
			else RefreshParents(State.Parents);
		}

		auto FailRequest(const FRequest& Request, UnifiedError::FError Error) -> void
		{
			const auto& Path = Request.GetPath();
			Error.PushContext(Path.IsPackage() ? "requested package" : "requested object", Path.ToString());
			CompleteRequest(Request, std::unexpected(std::move(Error)));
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

		auto Apply(const FRequest& Request, const FAsyncPackageInputs* Inputs = nullptr) -> void
		{
			const auto& Handle = Request.Handle;
			if (Handle->IsComplete()) return;
			const auto& Path = Request.GetPath();
			AssetPrivate::FObjectLoadTimingSession TimingSession(Path.GetPackagePath());
			AssetPrivate::FScopedObjectLoadPhase ApplyTiming(Path.GetPackagePath(), AssetPrivate::EObjectLoadPhase::ObjectApplication);
			auto& Loader = FAssetRuntimeState::Get().GetLoadService();
			CompleteRequest(Request, Loader.LoadWithInputs(Path, Request.ExpectedClass, Inputs));
		}

		auto CheckAdmission(std::string_view Operation, std::string_view Path) const
			-> std::expected<void, UnifiedError::FError>
		{
			if (auto Guard = AssetPrivate::FAssetLiveLoadGuard::Check(Operation, Path); !Guard) return Guard;
			if (bStopping)
				return std::unexpected(UnifiedError::FError{AssetLoadErrors::ShuttingDown, "Streamable requests are draining."});
			return FAssetRuntimeState::Get().CheckRequestAdmission();
		}

	public:
		enum class EMode { Async, Sync };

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
			auto Admission = CheckAdmission(Mode == EMode::Async ? "async load" : "sync load", FirstPackage.ToString());
			if (!Admission)
			{
				if (State.RequestedCount == 1) FailRequest({Handle}, std::move(Admission.error()));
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
				FRequest Request{Handle, Slot, Params.ExpectedClass, Params.Priority};
				if (Mode == EMode::Async) Pending.push_back(std::move(Request));
				else if (!Request.GetPath().IsValid())
					FailRequest(Request, UnifiedError::FError{AssetLoadErrors::InvalidPath, "A load request requires a valid package or object path."});
				else Apply(Request);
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
			auto Admission = CheckAdmission("combined load", "");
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

		auto SetDelegateDelayFrames(uint32 DelayFrames) -> void
		{
			CheckAsyncLoadThread();
			DelayedDelegates.SetDelayFrames(DelayFrames);
		}

		auto GetAggregateRefreshQueue() const -> std::weak_ptr<FStreamableAggregateRefreshQueue>
		{
			return AggregateRefreshes;
		}

		auto Process(double Milliseconds, uint32 MaximumCompletions, std::optional<uint64> HostFrame = std::nullopt) -> void
		{
			CheckAsyncLoadThread();
			if (bProcessing || MaximumCompletions == 0) return;
			if (!AssetPrivate::FAssetLiveLoadGuard::Check("async load pump", "")) return;
			bProcessing = true;
			struct FReset { bool& Flag; ~FReset() { Flag = false; } } Reset{bProcessing};
			DelayedDelegates.AdvanceFrame(HostFrame);
			const auto Start = std::chrono::steady_clock::now();
			uint32 Completed = 0;
			const FAsyncPackageInputs EmptyInputs;
			auto HasBudget = [&] {
				return Completed < MaximumCompletions && (Completed == 0 ||
					std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - Start).count() < Milliseconds);
			};
			// Deliver only after the previous pump released input read leases. Callbacks
			// may save, enqueue, cancel peers, or shut down the manager.
			while (HasBudget())
			{
				auto Handle = DelayedDelegates.TakeReadyHandle();
				if (!Handle) break;
				auto Callback = std::exchange(Handle->Callback, {});
				if (Callback)
				{
					try { Callback(*Handle); }
					catch (...) { DURIN_ERROR("Async asset load completion callback threw an exception."); }
					++Completed;
				}
			}
			for (size_t Index = 0; Index < Jobs.size() && HasBudget();)
			{
				auto& Job = *Jobs[Index];
				std::erase_if(Job.Requests, [](const FRequest& Request) { return Request.Handle->IsComplete(); });
				if (Job.Requests.empty()) Job.Read.Cancel();
				if (!Job.Read.IsReady()) { ++Index; continue; }
				auto Finished = std::move(Jobs[Index]);
				Jobs.erase(Jobs.begin() + Index);
				++Completed;
				if (Finished->Read.IsCanceled()) continue;
				const auto Inputs = Finished->Read.TakeInputs();
				for (const auto& Request : Finished->Requests)
				{
					if (Inputs) Apply(Request, &*Inputs);
					else FailRequest(Request, Inputs.error());
				}
			}
			RefreshQueuedAggregates();

			// Snapshot requests so callbacks can safely enqueue the next generation.
			auto Requests = std::exchange(Pending, {});
			std::stable_sort(Requests.begin(), Requests.end(), [](const FRequest& A, const FRequest& B) {
				return A.Priority > B.Priority;
			});
			for (auto& Request : Requests)
			{
				const auto& Handle = Request.Handle;
				if (Handle->IsComplete()) continue;
				if (!HasBudget()) { Pending.push_back(std::move(Request)); continue; }
				if (Handle->RequestedCount == 0) { Complete(Handle); ++Completed; continue; }
				if (!FAssetRuntimeState::Get().IsAcceptingRequests())
				{
					FailRequest(Request, UnifiedError::FError{AssetLoadErrors::ShuttingDown, "Asset loading is closed."});
					++Completed; continue;
				}
				const auto& Path = Request.GetPath();
				FPackagePath Root = Path.GetPackagePath();
				if (!Path.IsPackage())
				{
					const auto Resolution = ResolveAssetObjectPathForOperation(Path,
						{.ExpectedClass = Request.ExpectedClass});
					if (!Resolution) { Apply(Request, &EmptyInputs); ++Completed; continue; }
					Root = Resolution.FinalPath.GetPackagePath();
				}
				if (!Root.IsValid())
				{
					FailRequest(Request, UnifiedError::FError{AssetLoadErrors::InvalidPath, "Async load requires a valid package path."});
					++Completed; continue;
				}
				if (auto* Resident = FindResidentPackage(Root); Resident && Resident->IsFullyLoaded())
				{ Apply(Request, &EmptyInputs); ++Completed; continue; }
				const auto Existing = std::ranges::find_if(Jobs, [&](const auto& Job) { return Job->Path == Root; });
				if (Existing != Jobs.end() && !(*Existing)->Read.IsCanceled())
				{
					auto& Consumers = (*Existing)->Requests;
					Consumers.push_back(std::move(Request));
					StartLoading(Consumers.back().Handle);
					continue;
				}
				if (Jobs.size() >= MaximumConcurrentReads) { Pending.push_back(std::move(Request)); continue; }
				auto Read = FStreamableAsyncLoader::StartPackageRead(Root);
				if (!Read)
				{
					FailRequest(Request, std::move(Read.error()));
					++Completed; continue;
				}
				auto Job = std::make_unique<FJob>(std::move(Root), std::move(*Read));
				Job->Requests.push_back(std::move(Request));
				auto Started = Job->Requests.front().Handle;
				Jobs.push_back(std::move(Job));
				StartLoading(Started);
			}
			RefreshQueuedAggregates();

		}

		auto Shutdown() -> void
		{
			CheckAsyncLoadThread();
			if (!AssetPrivate::FAssetLiveLoadGuard::Check("async load cancellation", "")) return;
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
			for (const auto& Request : Requests) Request.Handle->CancelHandle();
			for (const auto& Entry : Callbacks) Entry.second->CancelHandle();
			for (auto& Job : Reads)
			{
				for (const auto& Request : Job->Requests) Request.Handle->CancelHandle();
				Job->Read.Cancel();
				Job->Read.Wait();
			}
			AggregateRefreshes->clear();
		}
	};

	namespace { auto AsyncLoader() -> FAssetLoadRequestService& { static FAssetLoadRequestService Loader; return Loader; } }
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
		State->AggregateRefreshes = AsyncLoader().GetAggregateRefreshQueue();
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
		return Track(AsyncLoader().Request(State, std::move(Params)), bManaged);
	}
	auto FStreamableManager::RequestAsyncLoad(const FSoftObjectPath& Path, FStreamableDelegate Callback,
		const DClass* ExpectedClass, int32 Priority) -> std::shared_ptr<FStreamableHandle>
	{
		return RequestAsyncLoad({.TargetsToStream = {Path}, .OnComplete = std::move(Callback), .Priority = Priority, .ExpectedClass = ExpectedClass});
	}
	auto FStreamableManager::RequestSyncLoad(std::span<const FSoftObjectPath> Targets, bool bManaged) -> std::shared_ptr<FStreamableHandle>
	{
		return Track(AsyncLoader().Request(State, {.TargetsToStream = {Targets.begin(), Targets.end()}},
			FAssetLoadRequestService::EMode::Sync), bManaged);
	}
	auto FStreamableManager::RequestSyncLoad(const FSoftObjectPath& Path, const DClass* ExpectedClass) -> std::shared_ptr<FStreamableHandle>
	{
		return Track(AsyncLoader().Request(State, {.TargetsToStream = {Path}, .ExpectedClass = ExpectedClass},
			FAssetLoadRequestService::EMode::Sync));
	}
	auto FStreamableManager::CreateCombinedHandle(std::span<const std::shared_ptr<FStreamableHandle>> Children,
		FStreamableDelegate Callback, std::string DebugName, bool bManaged, FStreamableDelegate OnCancel) -> std::shared_ptr<FStreamableHandle>
	{
		auto Handle = AsyncLoader().Combine(State, Children, std::move(Callback));
		if (!Handle->IsComplete()) Handle->CancelCallback = std::move(OnCancel);
		Handle->DebugName = std::move(DebugName);
		return Track(std::move(Handle), bManaged);
	}
	auto FStreamableManager::GetActiveHandles() const -> std::vector<std::shared_ptr<FStreamableHandle>>
	{
		CheckAsyncLoadThread();
		std::vector<std::shared_ptr<FStreamableHandle>> Result;
		for (const auto& Weak : State->Requests) if (auto Handle = Weak.lock(); Handle && Handle->IsActive()) Result.push_back(std::move(Handle));
		return Result;
	}
	auto GetStreamableManager() -> FStreamableManager& { static FStreamableManager Manager; return Manager; }

	auto ProcessAsyncLoading(double Milliseconds, uint32 MaximumCompletions) -> void { AsyncLoader().Process(Milliseconds, MaximumCompletions); }
	auto ProcessAsyncLoadingForFrame(uint64 FrameNumber, double Milliseconds, uint32 MaximumCompletions) -> void
	{
		AsyncLoader().Process(Milliseconds, MaximumCompletions, FrameNumber);
	}
	auto SetStreamableDelegateDelayFrames(uint32 DelayFrames) -> void { AsyncLoader().SetDelegateDelayFrames(DelayFrames); }
	auto CancelAsyncLoading() -> void { AsyncLoader().Shutdown(); }
}
