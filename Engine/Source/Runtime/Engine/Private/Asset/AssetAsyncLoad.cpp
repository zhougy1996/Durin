#include "Engine/StreamableManager.h"
#include "Asset/Load.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "AssetAsyncLoadInternal.h"
#include "AssetObjectLoadTiming.h"
#include "AssetPackageFileRead.h"
#include "AssetRuntimeStateInternal.h"
#include "AssetLiveLoadGuard.h"
#include "Asset/Redirector.h"
#include "Asset/RegistryOperations.h"
#include "CoreGlobals.h"
#include "DObject/Class.h"
#include "DObject/ObjectKey.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Misc/FileHelper.h"
#include "Threading/RunnableThread.h"
#include "Threading/Task.h"

namespace Durin
{
	namespace
	{
		auto CheckAsyncLoadThread() -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
		}

		// Bound detached data independently of scheduler queue capacity.
		constexpr uint64 MaximumClosureBytes = 256ull * 1024 * 1024;
		constexpr size_t MaximumConcurrentReads = 2;
		auto ReadInputs(std::vector<FPackageData> Sources, const Tasks::FCancellationToken& Token)
			-> FAsyncPackageInputs
		{
			FAsyncPackageInputs Inputs;
			uint64 RetainedBytes = 0;
			for (const auto& Source : Sources)
			{
				if (Token.IsCanceled()) break;
				auto& Input = Inputs[Source.PackagePath];
				Input.PhysicalPath = Source.PhysicalPath;
				Input.Access = FPackageFileAccess::TryReadPackage(Input.PhysicalPath);
				if (!Input.Access)
				{
					Input.Result = std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::InUse, "Package output is being written."});
					continue;
				}
				std::error_code Error;
				const auto Size = std::filesystem::file_size(Input.PhysicalPath, Error);
				if (Error)
					Input.Result = std::unexpected(AssetPrivate::MakePackageFileReadError(Source.PackagePath,
						Input.PhysicalPath, Error, Error.message()));
				else if (Size > MaximumClosureBytes - RetainedBytes)
					Input.Result = std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::InUse, "Async package closure exceeds the 256 MiB read budget."});
				else
				{
					auto Loaded = FFileHelper::LoadFileToArray(Input.PhysicalPath);
					if (!Loaded)
						Input.Result = std::unexpected(AssetPrivate::MakePackageFileReadError(Source.PackagePath,
							Input.PhysicalPath, Loaded.error().NativeError, Loaded.error().GetMessage()));
					else if (Loaded->size() > MaximumClosureBytes - RetainedBytes)
						Input.Result = std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::StaleData, "Package size changed during async read."});
					else Input.Bytes = std::move(*Loaded);
				}
				RetainedBytes += Input.Bytes.size();
				if (!Input.Result) continue;
				auto BulkSize = AssetPrivate::ReadPackageBulkSize(Source.PackagePath, Input.PhysicalPath);
				if (BulkSize) Input.BulkBytes = *BulkSize;
				else Input.Result = std::unexpected(std::move(BulkSize.error()));
			}
			return Inputs;
		}
	}

	using FStreamableAggregateRefreshQueue = std::vector<std::weak_ptr<FStreamableHandle>>;

	// Handles keep only a weak owner link, so observations can outlive a manager.
	struct FStreamableManagerState
	{
		struct FStreamableItem
		{
			explicit FStreamableItem(FObjectKey Key) : Target(Key) {}
			FStrongObjectPtr Target;
			size_t HandleCount = 0;
		};

		FStreamableManager* Owner = nullptr;
		bool bDestroying = false;
		std::vector<std::weak_ptr<FStreamableHandle>> Requests;
		std::vector<std::shared_ptr<FStreamableHandle>> Managed;
		std::unordered_map<FObjectKey, FStreamableItem> StreamableItems;
		std::weak_ptr<FStreamableAggregateRefreshQueue> AggregateRefreshes;

		auto AddReference(FObjectKey Key) -> void
		{
			++StreamableItems.try_emplace(Key, Key).first->second.HandleCount;
		}

		auto RemoveReference(FObjectKey Key) -> void
		{
			const auto It = StreamableItems.find(Key);
			check(It != StreamableItems.end() && It->second.HandleCount > 0);
			if (--It->second.HandleCount == 0) StreamableItems.erase(It);
		}

		auto GetStreamed(FObjectKey Key) const -> DObject*
		{
			const auto It = StreamableItems.find(Key);
			return It == StreamableItems.end() ? nullptr : It->second.Target.Get();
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

	struct FStreamableHandle::FImpl
	{
		EAssetLoadState State = EAssetLoadState::Pending;
		std::optional<UnifiedError::FError> Failure;
		int32 LoadedCount = 0;
		int32 RequestedCount = 0;
		FStreamableDelegate Callback;
		FStreamableDelegate CancelCallback;
		FStreamableDelegate LoadCompletedCallback;
		bool bLoadCompleted = false;
		bool bFailureHasTarget = false;
		bool bAggregate = false;
		bool bOwnChildren = false;
		std::weak_ptr<FStreamableManagerState> Manager;
		std::string DebugName;
		std::vector<FSoftObjectPath> Targets;
		std::vector<FObjectKey> TargetObjects;
		std::vector<std::shared_ptr<FStreamableHandle>> Children;
		std::vector<std::weak_ptr<FStreamableHandle>> Parents;
		// Ordered identities remain available after release for nested combinations.
		std::vector<FObjectKey> RetainedObjects;
		FObjectKey LoadedPackage;
		FObjectKey LoadedObject;
		bool bReleased = false;
		bool bReleaseWhenLoaded = false;

		auto ShouldRelease() const -> bool
		{
			return bReleaseWhenLoaded && bLoadCompleted && !Callback;
		}

		auto DetachFromChildren(const FStreamableHandle* Parent) -> void
		{
			for (const auto& Child : Children)
				std::erase_if(Child->Impl->Parents, [Parent](const auto& WeakParent) {
					const auto LinkedParent = WeakParent.lock();
					return !LinkedParent || LinkedParent.get() == Parent;
				});
		}

		auto GetLoadedObject(FObjectKey Key) const -> DObject*
		{
			if (Key.IsNull()) return nullptr;
			if (!bReleased)
				if (const auto Owner = Manager.lock()) return Owner->GetStreamed(Key);
			return Key.ResolveObjectPtr();
		}

		auto SetRetainedObjects(std::vector<FObjectKey> Keys) -> void
		{
			std::unordered_set<FObjectKey> Seen;
			std::erase_if(Keys, [&](FObjectKey Key) { return Key.IsNull() || !Seen.insert(Key).second; });
			if (Keys == RetainedObjects) return;
			const auto Owner = Manager.lock();
			check(Owner && !bReleased);
			size_t Acquired = 0;
			try
			{
				for (FObjectKey Key : Keys)
				{
					Owner->AddReference(Key);
					++Acquired;
				}
			}
			catch (...)
			{
				for (size_t Index = 0; Index < Acquired; ++Index) Owner->RemoveReference(Keys[Index]);
				throw;
			}
			for (FObjectKey Key : RetainedObjects) Owner->RemoveReference(Key);
			RetainedObjects = std::move(Keys);
		}
	};

	FStreamableHandle::FStreamableHandle() : Impl(std::make_unique<FImpl>()) {}
	FStreamableHandle::~FStreamableHandle() { CheckAsyncLoadThread(); ReleaseRetention(); }
	auto FStreamableHandle::SetLoadCompletedCallback(FStreamableDelegate Callback) -> void
	{
		CheckAsyncLoadThread();
		if (IsComplete()) Callback(*this);
		else Impl->LoadCompletedCallback = std::move(Callback);
	}
	auto FStreamableHandle::GetState() const -> EAssetLoadState { CheckAsyncLoadThread(); return Impl->State; }
	auto FStreamableHandle::IsComplete() const -> bool
	{
		const auto State = GetState();
		return State == EAssetLoadState::Succeeded || State == EAssetLoadState::Failed || State == EAssetLoadState::Cancelled;
	}
	auto FStreamableHandle::IsActive() const -> bool
	{
		CheckAsyncLoadThread();
		return !Impl->bReleased && !WasCanceled();
	}

	auto FStreamableHandle::HasLoadCompleted() const -> bool { CheckAsyncLoadThread(); return Impl->bLoadCompleted; }
	auto FStreamableHandle::WasCanceled() const -> bool { return GetState() == EAssetLoadState::Cancelled; }
	auto FStreamableHandle::HasError() const -> bool { CheckAsyncLoadThread(); return Impl->Failure.has_value(); }
	auto FStreamableHandle::GetError() const -> const std::optional<UnifiedError::FError>&
	{
		CheckAsyncLoadThread();
		return Impl->Failure;
	}
	auto FStreamableHandle::GetRequestedAssets() const -> const std::vector<FSoftObjectPath>& { CheckAsyncLoadThread(); return Impl->Targets; }
	auto FStreamableHandle::GetLoadedCount(int32& LoadedCount, int32& RequestedCount) const -> void
	{
		CheckAsyncLoadThread();
		LoadedCount = Impl->LoadedCount;
		RequestedCount = Impl->RequestedCount;
	}
	auto FStreamableHandle::GetProgress() const -> float
	{
		CheckAsyncLoadThread();
		if (Impl->bLoadCompleted) return 1.0f;
		return Impl->RequestedCount ? static_cast<float>(Impl->LoadedCount) / Impl->RequestedCount : 0.0f;
	}
	auto FStreamableHandle::GetLoadedAssets(std::vector<DObject*>& OutAssets) const -> void
	{
		CheckAsyncLoadThread();
		if (!Impl->bAggregate)
		{
			if (!Impl->Targets.empty()) OutAssets.push_back(Impl->GetLoadedObject(Impl->LoadedObject));
			return;
		}
		OutAssets.reserve(OutAssets.size() + Impl->TargetObjects.size());
		for (FObjectKey Key : Impl->TargetObjects) OutAssets.push_back(Impl->GetLoadedObject(Key));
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
		if (Impl->Targets.empty()) return nullptr;
		return Impl->GetLoadedObject(Impl->bAggregate ? Impl->TargetObjects.front() : Impl->LoadedObject);
	}
	auto FStreamableHandle::GetDebugName() const -> const std::string& { CheckAsyncLoadThread(); return Impl->DebugName; }
	auto FStreamableHandle::GetOwningManager() const -> FStreamableManager*
	{
		CheckAsyncLoadThread();
		if (!IsActive()) return nullptr;
		const auto Owner = Impl->Manager.lock();
		return Owner ? Owner->Owner : nullptr;
	}
	auto FStreamableHandle::IsManaged() const -> bool
	{
		CheckAsyncLoadThread();
		const auto Owner = Impl->Manager.lock();
		return Owner && std::ranges::any_of(Owner->Managed, [this](const auto& Handle) { return Handle.get() == this; });
	}
	auto FStreamableHandle::GetLoadedPackage() const -> DPackage*
	{
		CheckAsyncLoadThread();
		return Cast<DPackage>(Impl->GetLoadedObject(Impl->LoadedPackage));
	}
	auto FStreamableHandle::ReleaseRetention() -> void
	{
		if (Impl->bReleased) return;
		const auto KeepAlive = weak_from_this().lock();
		Impl->bReleased = true;
		Impl->bReleaseWhenLoaded = false;
		if (const auto Owner = Impl->Manager.lock())
		{
			for (FObjectKey Key : Impl->RetainedObjects) Owner->RemoveReference(Key);
			std::erase_if(Owner->Managed, [this](const auto& Handle) { return Handle.get() == this; });
		}
		Impl->DetachFromChildren(this);
		auto Children = std::exchange(Impl->Children, {});
		Impl->Parents.clear();
		if (Impl->bOwnChildren)
			for (const auto& Child : Children) if (!Child->IsComplete()) Child->CancelHandle();
	}
	auto FStreamableHandle::ReleaseHandle() -> void
	{
		CheckAsyncLoadThread();
		if (!IsActive()) return;
		Impl->bReleaseWhenLoaded = true;
		if (Impl->ShouldRelease()) ReleaseRetention();
	}
	auto FStreamableHandle::CancelHandle() -> void
	{
		CheckAsyncLoadThread();
		if (!IsActive()) return;
		const auto KeepAlive = weak_from_this().lock();
		Impl->State = EAssetLoadState::Cancelled;
		Impl->Callback = {};
		Impl->LoadCompletedCallback = {};
		auto Callback = std::move(Impl->CancelCallback);
		auto Parents = std::exchange(Impl->Parents, {});
		ReleaseRetention();
		if (Impl->bAggregate || !Parents.empty())
			if (const auto Owner = Impl->Manager.lock())
				if (const auto Refreshes = Owner->AggregateRefreshes.lock())
				{
					// Let the pump settle canceled combinations outside the caller's cancellation stack.
					if (Impl->bAggregate) Refreshes->push_back(weak_from_this());
					Refreshes->insert(Refreshes->end(), std::make_move_iterator(Parents.begin()),
						std::make_move_iterator(Parents.end()));
				}
		if (Callback)
		{
			try { Callback(*this); }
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
		struct FRequest
		{
			std::shared_ptr<FStreamableHandle> Handle;
			FPackagePath PackagePath;
			std::optional<FSoftObjectPath> ObjectPath;
			const DClass* ExpectedClass = nullptr;
			int32 Priority = 0;
		};

		struct FJob
		{
			FPackagePath Path;
			uint64 Revision = 0;
			std::vector<FRequest> Requests;
			Tasks::TTask<FAsyncPackageInputs> Read;
			Tasks::FCancellationToken Cancellation;
		};
		std::vector<FRequest> Pending;
		FStreamableDelegateDelayHelper DelayedDelegates;
		std::vector<std::shared_ptr<FJob>> Jobs;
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
			Handle->Impl->State = EAssetLoadState::Loading;
			RefreshParents(Handle->Impl->Parents);
		}

		auto Complete(const std::shared_ptr<FStreamableHandle>& Handle, std::expected<void, Durin::UnifiedError::FError> Result,
			DPackage* Package = nullptr, DObject* Object = nullptr) -> void
		{
			if (Handle->IsComplete()) return;
			auto& State = *Handle->Impl;
			if (Result && !State.bAggregate)
			{
				const FObjectKey PackageKey(Package);
				const FObjectKey ObjectKey(Object);
				std::vector<FObjectKey> Retained{PackageKey, ObjectKey};
				if (Package && State.Targets.empty())
					for (DObject* Export : Package->GetTopLevelAssets()) Retained.emplace_back(Export);
				State.SetRetainedObjects(std::move(Retained));
				State.LoadedPackage = PackageKey;
				State.LoadedObject = ObjectKey;
			}
			if (!State.bAggregate)
			{
				State.LoadedCount = State.RequestedCount;
				State.bFailureHasTarget = !Result && !State.Targets.empty();
			}
			if (!Result) State.Failure = std::move(Result.error());
			State.bLoadCompleted = true;
			State.State = Result ? EAssetLoadState::Succeeded : EAssetLoadState::Failed;
			if (State.bAggregate)
			{
				PendingAggregates.erase(Handle.get());
				State.DetachFromChildren(Handle.get());
				State.Children.clear();
			}
			// Keep links to still-pending parents for a possible cancellation after loading.
			auto Parents = State.Parents;
			if (auto Publish = std::move(State.LoadCompletedCallback)) Publish(*Handle);
			// Capture parents before a child's deferred release can drop its GC roots.
			RefreshParents(std::move(Parents));
			if (State.Callback) DelayedDelegates.AddDelegate(Handle);
			else if (State.ShouldRelease()) Handle->ReleaseRetention();
			if (!Handle->IsActive())
				if (const auto Owner = State.Manager.lock())
					std::erase_if(Owner->Managed, [&](const auto& Entry) { return Entry == Handle; });
		}

		auto RefreshAggregate(const std::shared_ptr<FStreamableHandle>& Handle, bool bPublish = true) -> void
		{
			if (Handle->IsComplete())
			{
				PendingAggregates.erase(Handle.get());
				return;
			}
			auto& State = *Handle->Impl;
			bool bComplete = true;
			bool bAllCanceled = !State.Children.empty();
			const FStreamableHandle::FImpl* FirstFailure = nullptr;
			int32 LoadedCount = 0;
			size_t Slot = 0;
			std::vector<FObjectKey> Retained;
			FObjectKey FirstPackage;
			for (const auto& Child : State.Children)
			{
				const auto& ChildState = *Child->Impl;
				const bool bChildCanceled = Child->WasCanceled();
				if (!Child->IsComplete()) bComplete = false;
				bAllCanceled &= bChildCanceled;
				if (bPublish && Child->GetState() == EAssetLoadState::Loading) State.State = EAssetLoadState::Loading;
				LoadedCount += ChildState.LoadedCount;
				if (ChildState.Failure && (!FirstFailure || (!FirstFailure->bFailureHasTarget && ChildState.bFailureHasTarget)))
					FirstFailure = &ChildState;
				if (!bChildCanceled)
					for (FObjectKey Key : ChildState.RetainedObjects)
						if (DObject* Root = ChildState.GetLoadedObject(Key))
						{
							Retained.push_back(Key);
							if (FirstPackage.IsNull() && Cast<DPackage>(Root)) FirstPackage = Key;
						}
				if (!bPublish) continue;
				for (size_t Index = 0; Index < ChildState.Targets.size(); ++Index, ++Slot)
				{
					const FObjectKey Key = ChildState.bAggregate ? ChildState.TargetObjects[Index] : ChildState.LoadedObject;
					State.TargetObjects[Slot] = bChildCanceled ? FObjectKey{} : Key;
				}
			}
			State.LoadedCount = LoadedCount;
			State.SetRetainedObjects(std::move(Retained));
			if (!bPublish) return;
			State.LoadedPackage = FirstPackage;
			if (!bComplete)
			{
				// Ancestors can observe and retain partial results before this aggregate settles.
				RefreshParents(State.Parents);
				return;
			}
			if (FirstFailure)
			{
				State.bFailureHasTarget = FirstFailure->bFailureHasTarget;
				return Complete(Handle, std::unexpected(*FirstFailure->Failure));
			}
			if (bAllCanceled)
			{
				PendingAggregates.erase(Handle.get());
				return Handle->CancelHandle();
			}
			Complete(Handle, {});
		}

		auto Apply(const FRequest& Request, const FAsyncPackageInputs* Inputs = nullptr) -> void
		{
			const auto& Handle = Request.Handle;
			if (Handle->IsComplete()) return;
			AssetPrivate::FObjectLoadTimingSession TimingSession(Request.PackagePath);
			AssetPrivate::FScopedObjectLoadPhase ApplyTiming(Request.PackagePath, AssetPrivate::EObjectLoadPhase::ObjectApplication);
			auto& Loader = FAssetRuntimeState::Get().GetLoadService();
			DPackage* Package = nullptr;
			DObject* Object = nullptr;
			std::expected<void, Durin::UnifiedError::FError> Result;
			{
				// Preserve the synchronous loader's SCC ordering, rollback and publication.
				// No uncaptured dependency may silently perform disk I/O on GameThread.
				const auto* Previous = std::exchange(Loader.AsyncInputs, Inputs);
				struct FRestore { decltype(Loader.AsyncInputs)& Slot; decltype(Previous) Value;
					~FRestore() { Slot = Value; } } Restore{Loader.AsyncInputs, Previous};
				if (Request.ObjectPath)
				{
					auto Loaded = Loader.LoadObjectDetailed(*Request.ObjectPath, Request.ExpectedClass);
					Object = Loaded.value_or(nullptr);
					if (!Loaded) Result = std::unexpected(std::move(Loaded.error()));
					Package = Object ? Object->GetPackage() : nullptr;
				}
				else
				{
					auto Loaded = Loader.LoadPackageDetailed(Request.PackagePath);
					Package = Loaded.value_or(nullptr);
					if (!Loaded) Result = std::unexpected(std::move(Loaded.error()));
				}
			}
			Complete(Handle, std::move(Result), Package, Object);
		}

		auto MakeRequest(const std::shared_ptr<FStreamableManagerState>& Owner,
			FPackagePath PackagePath, std::optional<FSoftObjectPath> ObjectPath,
			const DClass* ExpectedClass, int32 Priority = 0) -> FRequest
		{
			auto Handle = std::shared_ptr<FStreamableHandle>(new FStreamableHandle());
			auto& State = *Handle->Impl;
			State.Manager = Owner;
			if (ObjectPath) State.Targets.push_back(*ObjectPath);
			State.RequestedCount = 1;
			return {std::move(Handle), std::move(PackagePath), std::move(ObjectPath), ExpectedClass, Priority};
		}

	public:
		auto Request(const std::shared_ptr<FStreamableManagerState>& Owner,
			FPackagePath PackagePath, std::optional<FSoftObjectPath> ObjectPath,
			const DClass* ExpectedClass, FStreamableDelegate Callback, int32 Priority)
			-> std::shared_ptr<FStreamableHandle>
		{
			CheckAsyncLoadThread();
			auto Request = MakeRequest(Owner, std::move(PackagePath), std::move(ObjectPath), ExpectedClass, Priority);
			auto Handle = Request.Handle;
			// Rejected lifetime/guard admissions must never enqueue work for later escape.
			auto Admission = AssetPrivate::FAssetLiveLoadGuard::Check("async load", Request.PackagePath.ToString());
			if (Admission && bStopping) Admission = std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::ShuttingDown, "Streamable requests are draining."});
			if (Admission) Admission = FAssetRuntimeState::Get().CheckRequestAdmission();
			if (!Admission)
				Complete(Handle, std::move(Admission));
			else
			{
				Handle->Impl->Callback = std::move(Callback);
				Pending.push_back(std::move(Request));
			}
			return Handle;
		}

		auto RequestSync(const std::shared_ptr<FStreamableManagerState>& Owner,
			FPackagePath PackagePath, std::optional<FSoftObjectPath> ObjectPath,
			const DClass* ExpectedClass) -> std::shared_ptr<FStreamableHandle>
		{
			CheckAsyncLoadThread();
			auto Request = MakeRequest(Owner, std::move(PackagePath), std::move(ObjectPath), ExpectedClass);
			auto Admission = AssetPrivate::FAssetLiveLoadGuard::Check("sync load", Request.PackagePath.ToString());
			if (Admission && bStopping) Admission = std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::ShuttingDown, "Streamable requests are draining."});
			if (Admission) Admission = FAssetRuntimeState::Get().CheckRequestAdmission();
			if (Admission && (!Request.PackagePath.IsValid()
				|| (Request.ObjectPath && !Request.ObjectPath->IsValid())))
				Admission = std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::InvalidPath, "A load request requires a valid package or object path."});
			if (Admission) Apply(Request);
			else Complete(Request.Handle, std::move(Admission));
			return std::move(Request.Handle);
		}

		auto Combine(const std::shared_ptr<FStreamableManagerState>& Owner,
			std::span<const std::shared_ptr<FStreamableHandle>> Children,
			FStreamableDelegate Callback, bool bOwnChildren, bool bDeferred) -> std::shared_ptr<FStreamableHandle>
		{
			CheckAsyncLoadThread();
			auto Handle = std::shared_ptr<FStreamableHandle>(new FStreamableHandle());
			auto& State = *Handle->Impl;
			State.Manager = Owner;
			State.bAggregate = true;
			State.bOwnChildren = bOwnChildren;
			State.Callback = std::move(Callback);
			auto Admission = AssetPrivate::FAssetLiveLoadGuard::Check("combined load", "");
			if (Admission && bStopping) Admission = std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::ShuttingDown, "Streamable requests are draining."});
			if (Admission) Admission = FAssetRuntimeState::Get().CheckRequestAdmission();
			if (!Admission)
			{
				State.Callback = {};
				Complete(Handle, Admission);
				return Handle;
			}
			for (const auto& Input : Children)
			{
				const auto Child = Input ? Input : RequestSync(Owner, {}, {}, nullptr);
				State.Children.push_back(Child);
				State.RequestedCount += Child->Impl->RequestedCount;
				const auto& Targets = Child->GetRequestedAssets();
				State.Targets.insert(State.Targets.end(), Targets.begin(), Targets.end());
				if (Child->IsActive()) Child->Impl->Parents.push_back(Handle);
			}
			State.TargetObjects.resize(State.Targets.size());
			if (bDeferred)
			{
				// Adopt already-loaded child roots before the caller can release those children.
				RefreshAggregate(Handle, /*bPublish=*/false);
				PendingAggregates.emplace(Handle.get(), Handle);
				AggregateRefreshes->push_back(Handle);
			}
			else RefreshAggregate(Handle);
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
				auto Callback = std::exchange(Handle->Impl->Callback, {});
				if (Callback)
				{
					try { Callback(*Handle); }
					catch (...) { DURIN_ERROR("Async asset load completion callback threw an exception."); }
					++Completed;
				}
				if (Handle->Impl->ShouldRelease()) Handle->ReleaseRetention();
			}
			for (size_t Index = 0; Index < Jobs.size() && HasBudget();)
			{
				auto& Job = *Jobs[Index];
				std::erase_if(Job.Requests, [](const FRequest& Request) { return Request.Handle->IsComplete(); });
				if (Job.Requests.empty()) Job.Cancellation.Cancel();
				if (!Job.Read.IsCompleted()) { ++Index; continue; }
				auto Finished = std::move(Jobs[Index]);
				Jobs.erase(Jobs.begin() + Index);
				++Completed;
				if (Finished->Cancellation.IsCanceled()) continue;
				const auto Inputs = std::move(Finished->Read.GetResult());
				const bool bStale = Finished->Revision != GetAssetCatalogRevision();
				for (const auto& Request : Finished->Requests)
				{
					if (bStale) Complete(Request.Handle, std::unexpected(UnifiedError::FError{AssetLoadErrors::StaleData,
						"Asset catalog changed during async loading; retry the request."}));
					else Apply(Request, &Inputs);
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
				if (!FAssetRuntimeState::Get().IsAcceptingRequests())
				{
					Complete(Handle, std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::ShuttingDown, "Asset loading is closed."}));
					++Completed; continue;
				}
				FPackagePath Root = Request.PackagePath;
				if (Request.ObjectPath)
				{
					const auto Resolution = ResolveAssetObjectPathForOperation(*Request.ObjectPath,
						{.ExpectedClass = Request.ExpectedClass});
					if (!Resolution) { Apply(Request, &EmptyInputs); ++Completed; continue; }
					Root = Resolution.FinalPath.GetPackagePath();
				}
				if (!Root.IsValid())
				{
					Complete(Handle, std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::InvalidPath, "Async load requires a valid package path."}));
					++Completed; continue;
				}
				if (auto* Resident = FindResidentPackage(Root); Resident && Resident->IsFullyLoaded())
				{ Apply(Request, &EmptyInputs); ++Completed; continue; }
				const auto Existing = std::ranges::find_if(Jobs, [&](const auto& Job) { return Job->Path == Root; });
				if (Existing != Jobs.end() && !(*Existing)->Cancellation.IsCanceled())
				{
					auto& Consumers = (*Existing)->Requests;
					Consumers.push_back(std::move(Request));
					StartLoading(Consumers.back().Handle);
					continue;
				}
				if (Jobs.size() >= MaximumConcurrentReads) { Pending.push_back(std::move(Request)); continue; }
				if (!IsTaskSchedulerRunning())
				{
					Complete(Handle, std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::InUse, "Async loading requires a running task scheduler."}));
					++Completed; continue;
				}
				auto Job = std::make_shared<FJob>();
				Job->Path = Root;
				Job->Revision = GetAssetCatalogRevision();
				Job->Requests.push_back(std::move(Request));
				std::vector<FPackageData> Sources;
				std::vector<FPackagePath> Paths{Root};
				std::unordered_set<FPackagePath> Visited;
				while (!Paths.empty())
				{
					const auto Path = Paths.back(); Paths.pop_back();
					if (!Visited.insert(Path).second) continue;
					if (auto* Resident = FindResidentPackage(Path); Resident && Resident->IsFullyLoaded()) continue;
					const auto Entry = FindPackageExact(Path);
					if (!Entry) continue; // Only the live serializer decides which dependencies are needed.
					Paths.insert(Paths.end(), Entry->Dependencies.begin(), Entry->Dependencies.end());
					for (const auto& Asset : Entry->TopLevelAssets)
						if (Asset.IsRedirector()) Paths.push_back(Asset.RedirectDestination.GetPackagePath());
					Sources.push_back(*Entry);
				}
				Job->Read = Tasks::LaunchTask("Asset.PackageRead",
					[Sources = std::move(Sources), Job]() mutable {
						return ReadInputs(std::move(Sources), Job->Cancellation);
					}, Tasks::ETaskThread::BlockingIO);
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
				Job->Cancellation.Cancel();
				(void)Job->Read.Wait();
			}
			AggregateRefreshes->clear();
		}
	};

	namespace { auto AsyncLoader() -> FAssetLoadRequestService& { static FAssetLoadRequestService Loader; return Loader; } }
	auto FStreamableManager::CreateErrorHandle(UnifiedError::FError Error, FStreamableAsyncLoadParams Params) -> std::shared_ptr<FStreamableHandle>
	{
		CheckAsyncLoadThread();
		auto Handle = std::shared_ptr<FStreamableHandle>(new FStreamableHandle());
		auto& Impl = *Handle->Impl;
		Impl.State = EAssetLoadState::Cancelled;
		Impl.bReleased = true;
		Impl.Failure = std::move(Error);
		Impl.DebugName = std::move(Params.DebugName);
		Impl.Targets = std::move(Params.TargetsToStream);
		Impl.bAggregate = true;
		Impl.TargetObjects.resize(Impl.Targets.size());
		Impl.RequestedCount = static_cast<int32>(Impl.Targets.size());
		Impl.LoadedCount = Impl.RequestedCount;
		Impl.bFailureHasTarget = !Impl.Targets.empty();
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
				Handle->Impl->Callback = {};
				Handle->Impl->CancelCallback = {};
				Handle->Impl->LoadCompletedCallback = {};
				Handle->CancelHandle();
			}
		State->Managed.clear();
	}
	auto FStreamableManager::Track(std::shared_ptr<FStreamableHandle> Handle, bool bManaged) -> std::shared_ptr<FStreamableHandle>
	{
		check(Handle->Impl->Manager.lock() == State);
		std::erase_if(State->Requests, [](const auto& Weak) { return Weak.expired(); });
		State->Requests.push_back(Handle);
		if (State->bDestroying) { Handle->Impl->Callback = {}; Handle->Impl->CancelCallback = {}; Handle->CancelHandle(); }
		else if (bManaged && Handle->IsActive()) State->Managed.push_back(Handle);
		return Handle;
	}
	auto FStreamableManager::RequestAsyncLoad(FStreamableAsyncLoadParams Params) -> std::shared_ptr<FStreamableHandle>
	{
		auto& Loader = AsyncLoader();
		std::shared_ptr<FStreamableHandle> Handle;
		if (Params.TargetsToStream.size() == 1)
		{
			const auto& Path = Params.TargetsToStream.front();
			Handle = Loader.Request(State, Path.GetPackagePath(), Path, Params.ExpectedClass,
				std::move(Params.OnComplete), Params.Priority);
		}
		else
		{
			std::vector<std::shared_ptr<FStreamableHandle>> Children;
			Children.reserve(Params.TargetsToStream.size());
			for (const auto& Path : Params.TargetsToStream)
				Children.push_back(Loader.Request(State, Path.GetPackagePath(), Path, Params.ExpectedClass, {}, Params.Priority));
			Handle = Loader.Combine(State, Children, std::move(Params.OnComplete), true, true);
		}
		if (!Handle->IsComplete()) Handle->Impl->CancelCallback = std::move(Params.OnCancel);
		Handle->Impl->DebugName = std::move(Params.DebugName);
		return Track(std::move(Handle), Params.bManageActiveHandle);
	}
	auto FStreamableManager::RequestAsyncLoad(const FSoftObjectPath& Path, FStreamableDelegate Callback,
		const DClass* ExpectedClass, int32 Priority) -> std::shared_ptr<FStreamableHandle>
	{
		return RequestAsyncLoad({.TargetsToStream = {Path}, .OnComplete = std::move(Callback), .Priority = Priority, .ExpectedClass = ExpectedClass});
	}
	auto FStreamableManager::RequestAsyncLoad(const FTopLevelAssetPath& Path, FStreamableDelegate Callback,
		const DClass* ExpectedClass, int32 Priority) -> std::shared_ptr<FStreamableHandle>
	{
		FSoftObjectPath ObjectPath;
		FSoftObjectPath::TryCreate(Path, std::span<const std::string>{}, ObjectPath);
		return RequestAsyncLoad(ObjectPath, std::move(Callback), ExpectedClass, Priority);
	}
	auto FStreamableManager::RequestSyncLoad(std::span<const FSoftObjectPath> Targets, bool bManaged) -> std::shared_ptr<FStreamableHandle>
	{
		std::vector<std::shared_ptr<FStreamableHandle>> Children;
		for (const auto& Path : Targets) Children.push_back(AsyncLoader().RequestSync(State, Path.GetPackagePath(), Path, nullptr));
		return Track(AsyncLoader().Combine(State, Children, {}, true, false), bManaged);
	}
	auto FStreamableManager::RequestSyncLoad(const FSoftObjectPath& Path, const DClass* ExpectedClass) -> std::shared_ptr<FStreamableHandle>
	{
		return Track(AsyncLoader().RequestSync(State, Path.GetPackagePath(), Path, ExpectedClass));
	}
	auto FStreamableManager::RequestSyncLoad(const FTopLevelAssetPath& Path, const DClass* ExpectedClass) -> std::shared_ptr<FStreamableHandle>
	{
		FSoftObjectPath ObjectPath;
		FSoftObjectPath::TryCreate(Path, std::span<const std::string>{}, ObjectPath);
		return RequestSyncLoad(ObjectPath, ExpectedClass);
	}
	auto FStreamableManager::RequestAsyncLoadPackage(const FPackagePath& Path, FStreamableDelegate Callback, int32 Priority) -> std::shared_ptr<FStreamableHandle>
	{
		return Track(AsyncLoader().Request(State, Path, {}, nullptr, std::move(Callback), Priority));
	}
	auto FStreamableManager::RequestSyncLoadPackage(const FPackagePath& Path) -> std::shared_ptr<FStreamableHandle>
	{
		return Track(AsyncLoader().RequestSync(State, Path, {}, nullptr));
	}
	auto FStreamableManager::CreateCombinedHandle(std::span<const std::shared_ptr<FStreamableHandle>> Children,
		FStreamableDelegate Callback, std::string DebugName, bool bManaged, FStreamableDelegate OnCancel) -> std::shared_ptr<FStreamableHandle>
	{
		auto Handle = AsyncLoader().Combine(State, Children, std::move(Callback), false, true);
		if (!Handle->IsComplete()) Handle->Impl->CancelCallback = std::move(OnCancel);
		Handle->Impl->DebugName = std::move(DebugName);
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
