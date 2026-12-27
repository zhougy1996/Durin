#include "DerivedDataRequestOwner.h"
#include "DerivedDataBuildExecution.h"

#include "ShaderBuilder.h"
#include "ShaderBuildTrace.h"
#include "Threading/RunnableThread.h"
#include "MetalLibraryBuild.h"
#include "MetalShaderFormat.h"
#include "ShaderSharedOutput.h"
#include "ShaderCaptureLimits.h"
#include "Shader/ShaderCompiledOutput.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"

namespace Durin::ShaderBuildPrivate
{
	static std::mutex TraceMutex;
	static std::atomic<FScopedStageTrace*> Trace;

	FScopedStageTrace::FScopedStageTrace()
	{
		std::lock_guard Lock(TraceMutex);
		check(!Trace.load());
		Trace.store(this);
	}

	FScopedStageTrace::~FScopedStageTrace()
	{
		std::lock_guard Lock(TraceMutex);
		Trace.store(nullptr);
	}

	auto FScopedStageTrace::Drain() -> std::vector<FStageEvent>
	{
		std::lock_guard Lock(TraceMutex);
		return std::exchange(Events, {});
	}

	auto FScopedStageTrace::Record(EStageEvent Kind, std::span<const std::string> Entries, std::span<const EShaderFrequency> Frequencies) -> void
	{
		if (!Trace.load(std::memory_order_relaxed)) return;
		std::lock_guard Lock(TraceMutex);
		if (auto* Active = Trace.load())
			for (size_t Index = 0; Index < std::min(Entries.size(), Frequencies.size()); ++Index)
				Active->Events.push_back({Kind, Frequencies[Index], Entries[Index]});
	}
}

namespace Durin
{
	namespace
	{
		thread_local std::vector<const IShaderBuildRequest*> ShaderCallbacks;
		auto CanceledShader() -> FShaderCompilerOutput { return {.Status = EShaderBuildStatus::Canceled}; }
	}

	auto ShaderBuildPrivate::GetInitialMetalLibraryBuildPolicy(bool bForceRecompile, bool bCacheOnly) -> DerivedData::FBuildPolicy
	{
		using DerivedData::EBuildPolicy;
		const auto Query = bForceRecompile ? EBuildPolicy::None : EBuildPolicy::CacheQuery;
		const auto Build = bCacheOnly ? EBuildPolicy::None : EBuildPolicy::BuildLocal;
		return Query | Build | EBuildPolicy::CacheStoreOnBuild;
	}

	struct FShaderBuilder::FAsyncState : std::enable_shared_from_this<FAsyncState>
	{
		struct FFlightKey
		{
			FXxHash128 OutputKey;
			uint64 MaximumOutputBytes = 0;
			bool bForceRecompile = false;

			auto operator==(const FFlightKey&) const -> bool = default;
		};
		struct FFlightKeyHash
		{
			auto operator()(const FFlightKey& Key) const noexcept -> size_t
			{
				return std::hash<FXxHash128>{}({Key.OutputKey.HashLow ^ Key.MaximumOutputBytes,
					Key.OutputKey.HashHigh ^ uint64(Key.bForceRecompile)});
			}
		};
		struct FFlight;
		struct FSubscriber final : IShaderBuildRequest, std::enable_shared_from_this<FSubscriber>
		{
			std::weak_ptr<FAsyncState> State;
			std::shared_ptr<const FGeneratedShaderCompileRequest> Request;
			FShaderBuildRequestOptions Options;
			ESourceKind SourceKind = ESourceKind::Generated;
			FShaderBuildCompletion Completion;
			mutable std::mutex Mutex;
			std::condition_variable Condition;
			Tasks::FTask Preparation;
			std::shared_ptr<FFlight> Flight;
			enum class EDelivery { Pending, Delivering, Completed };
			EDelivery Delivery = EDelivery::Pending;
			bool Published = false;
			bool BinaryMetal = false;
			std::atomic_bool NativeStarted = false;
			std::atomic_bool Canceled = false;
			std::string NativeProducer;
			DerivedData::FBuildPolicy NativePolicy;
			DerivedData::FRequestOwner RequestOwner;
			FShaderCompilerOutput NativeOutput;
			size_t NativeIndex = 0;
			auto Finish(FShaderCompilerOutput Output) -> void
			{
				{ std::lock_guard Lock(Mutex); if (Delivery != EDelivery::Pending) return; }
				if (BinaryMetal && Output && !NativeStarted.exchange(true))
				{
					if (Output.GetRetainedSize() > Request->MaximumOutputBytes)
						Output = FShaderCompilerOutput::Failure("Metal source result exceeds retained-output budget.");
					else if (auto Owner = State.lock())
					{
						NativeOutput = std::move(Output);
						return Owner->SubmitNative(shared_from_this());
					}
					else Output = FShaderCompilerOutput::Failure("Shader build owner was retired.");
				}
				FShaderBuildCompletion Callback;
				{
					std::lock_guard Lock(Mutex);
					if (Delivery != EDelivery::Pending) return;
					Delivery = EDelivery::Delivering;
					Callback = std::move(Completion);
				}
				try { if (Canceled.load() || (Options.IsCancelled && Options.IsCancelled())) Output = CanceledShader(); } catch (...) { Output = FShaderCompilerOutput::Failure("Shader cancellation observer failed."); }
				ShaderCallbacks.push_back(this);
				try { if (Callback) Callback(std::move(Output)); } catch (...) { }
				Callback = {};
				ShaderCallbacks.pop_back();
				{ std::lock_guard Lock(Mutex); Delivery = EDelivery::Completed; }
				Condition.notify_all();
			}
			auto ReleaseCaptures() -> void
			{
				std::shared_ptr<const FGeneratedShaderCompileRequest> RetiredRequest;
				std::function<bool()> RetiredObserver;
				{ std::lock_guard Lock(Mutex); RetiredRequest = std::move(Request); RetiredObserver = std::move(Options.IsCancelled); NativeOutput = {}; }
			}
			auto Start() -> void;
			auto RequestCancel() -> bool override;
			auto SetPriority(EShaderBuildPriority Priority) -> void override;
			auto Wait() -> EShaderBuildWaitResult override;
			auto IsComplete() const -> bool override;
		};
		struct FFlight
		{
			FFlightKey Key;
			std::shared_ptr<const FShaderSessionRecipe> Recipe;
			std::optional<FShaderCompilerOutput> CachedProduct;
			std::vector<std::shared_ptr<FSubscriber>> Subscribers;
			DerivedData::FRequestOwner Owner;
		};
		FShaderBuilder* Builder;
		mutable std::mutex Mutex;
		bool Closed = false;
		std::vector<std::shared_ptr<FSubscriber>> Operations;
		std::unordered_map<FFlightKey, std::shared_ptr<FFlight>, FFlightKeyHash> Flights;
		std::vector<std::shared_ptr<FFlight>> CompilerOperations;
		explicit FAsyncState(FShaderBuilder* InBuilder) : Builder(InBuilder) {}
		auto PruneCompilerOperations() -> void
		{
			std::erase_if(CompilerOperations, [&](const auto& Flight) {
				if (!Flight->Owner.Poll()) return false;
				Flight->Recipe.reset(); return true;
			});
		}
		auto Priority(const std::shared_ptr<FFlight>& Flight) -> void
		{
			auto Priority = EShaderBuildPriority::Low;
			for (const auto& Subscriber : Flight->Subscribers) Priority = std::min(Priority, Subscriber->Options.Priority);
			Flight->Owner.SetPriority(static_cast<DerivedData::ERequestPriority>(Priority));
		}
		auto Complete(const std::shared_ptr<FFlight>& Flight, FShaderCompilerOutput Output) -> void
		{
			{
				std::lock_guard Lock(Mutex);
				const auto It = Flights.find(Flight->Key);
				if (It != Flights.end() && It->second == Flight) Flights.erase(It);
			}
			for (;;) {
				std::shared_ptr<FSubscriber> Subscriber;
				std::optional<DerivedData::FRequestBarrier> Publication;
				{
					std::lock_guard Lock(Mutex);
					if (Flight->Subscribers.empty()) break;
					Subscriber = Flight->Subscribers.back();
					// Publish delivery before releasing the producer dependency seen by Wait/Cancel.
					Publication.emplace(Subscriber->RequestOwner, DerivedData::ERequestBarrierFlags::Priority);
					Flight->Subscribers.pop_back();
					Subscriber->Flight.reset();
				}
				try { Subscriber->RequestOwner.LaunchTask("ShaderBuildCompletion", [Subscriber, Output]() mutable { Subscriber->Finish(std::move(Output)); }); }
				catch (...) { Subscriber->Finish(FShaderCompilerOutput::Failure("Shader completion dispatch failed.")); }
			}
		}
		auto Prepare(const std::shared_ptr<FSubscriber>& Subscriber) -> void
		{
			if (Subscriber->Canceled.load() || (Subscriber->Options.IsCancelled && Subscriber->Options.IsCancelled())) return Subscriber->Finish(CanceledShader());
			if (Subscriber->BinaryMetal && !Subscriber->Options.NativeProducerIdentity.empty())
				Subscriber->NativeProducer = Subscriber->Options.NativeProducerIdentity;
			else if (Subscriber->BinaryMetal)
			{
				const auto Producer = GetMetalLibraryProducerIdentity([Weak = std::weak_ptr(Subscriber)] {
					const auto Owner = Weak.lock(); return !Owner || Owner->Canceled.load()
					|| (Owner->Options.IsCancelled && Owner->Options.IsCancelled());
				});
				if (!Producer) return Subscriber->Finish(FShaderCompilerOutput::Failure(Producer.error()));
				Subscriber->NativeProducer = *Producer;
			}
			const auto& Input = *Subscriber->Request;
			ShaderBuildPrivate::FScopedStageTrace::Record(ShaderBuildPrivate::EStageEvent::Request, Input.EntryPoints, Input.Frequencies);
			auto Prepared = Builder->PrepareBuild(Subscriber->Request, Subscriber->SourceKind);
			if (!Prepared) return Subscriber->Finish(FShaderCompilerOutput::Failure(Prepared.error()));
			if (Subscriber->Canceled.load()) return Subscriber->Finish(CanceledShader());
			if (!Subscriber->Request->bForceRecompile)
			{
				auto Retained = Builder->OutputCache.Find(Prepared->OutputKey, std::min(ShaderCompiledOutput::MaximumValueBytes, Subscriber->Request->MaximumOutputBytes));
				if (Retained)
				{
					ShaderBuildPrivate::FScopedStageTrace::Record(ShaderBuildPrivate::EStageEvent::MemoryHit, Input.EntryPoints, Input.Frequencies);
					return Subscriber->Finish(std::move(*Retained));
				}
			}
			std::shared_ptr<FFlight> Flight;
			std::unique_ptr<DerivedData::FRequestBarrier> AdmissionBarrier;
			bool Leader = false;
			{
				std::lock_guard Lock(Mutex);
				PruneCompilerOperations();
				if (Subscriber->Canceled.load() || Closed) { }
				else
				{
					const FFlightKey Key{.OutputKey = Prepared->OutputKey,
						.MaximumOutputBytes = Subscriber->Request->MaximumOutputBytes,
						.bForceRecompile = Subscriber->Request->bForceRecompile};
					const auto Existing = Flights.find(Key);
					if (Existing != Flights.end()) Flight = Existing->second;
					else
					{
						Flight = std::make_shared<FFlight>();
						AdmissionBarrier = std::make_unique<DerivedData::FRequestBarrier>(Flight->Owner);
						Flight->Key = Key; Flight->Recipe = std::move(Prepared->Recipe);

						Flights.emplace(Key, Flight); CompilerOperations.push_back(Flight); Leader = true;
					}
					if (Flight) { Flight->Subscribers.push_back(Subscriber); Subscriber->Flight = Flight; Priority(Flight); }
				}
			}
			if (!Flight) return Subscriber->Finish(CanceledShader());
			if (!Leader) return;
			SubmitFlight(Flight);
		}
		auto SubmitNative(const std::shared_ptr<FSubscriber>& Subscriber) -> void
		{
			using namespace DerivedData;
			FRequestBarrier Barrier(Subscriber->RequestOwner);
			if (Subscriber->Canceled.load()) return Subscriber->Finish(CanceledShader());
			if (Subscriber->NativeIndex == Subscriber->NativeOutput.CompiledShaders.size())
				return Subscriber->Finish(std::move(Subscriber->NativeOutput));
			auto Request = MakeMetalLibraryBuildRequest(Subscriber->NativeOutput.CompiledShaders[Subscriber->NativeIndex], Subscriber->NativeProducer);
			if (!Request) return Subscriber->Finish(FShaderCompilerOutput::Failure(Request.error()));
			Request->ValidateOutput = [Limit = Subscriber->Request->MaximumOutputBytes](const auto&, const FBuildOutput& Output, EBuildOutputSource Source) -> std::string {
				// A request budget failure is terminal and handled by the consumer.
				if (Source == EBuildOutputSource::Local || !Output.CheckLimits({.MaximumTotalBytes = Limit})) return {};
				const auto* Value = Output.FindValue(FValueId::FromName("Library"));
				return Value && ShaderFormat::ValidateMetalLibrary(Value->GetData().GetBytes()) ? "" : "Invalid cached Metal library.";
			};
			Builder->BuildService->Submit(std::move(*Request), Subscriber->RequestOwner,
				[Self = shared_from_this(), Subscriber](FBuildCompleteParams Completion) {
					try
					{
						if (Completion.Status == EStatus::Canceled || Subscriber->Canceled.load())
							return Subscriber->Finish(CanceledShader());
						if (Completion.Status != EStatus::Ok)
							return Subscriber->Finish(FShaderCompilerOutput::Failure(std::string(Completion.Output.GetLogs().empty() ? std::string_view{} : std::string_view(Completion.Output.GetLogs().front().Text))));
						if (!Completion.Output.CheckLimits({.MaximumTotalBytes = Subscriber->Request->MaximumOutputBytes}))
							return Subscriber->Finish(FShaderCompilerOutput::Failure("Metal library exceeds the request output budget."));
						const auto* Value = Completion.Output.FindValue(FValueId::FromName("Library"));
						if (!Value)
							return Subscriber->Finish(FShaderCompilerOutput::Failure("Invalid Metal library."));
						auto& Shader = Subscriber->NativeOutput.CompiledShaders[Subscriber->NativeIndex];
						auto Library = ShaderFormat::FinalizeMetalLibrary(Shader, Value->GetData());
						if (!Library) return Subscriber->Finish(FShaderCompilerOutput::Failure(Library.error()));
						Shader = std::move(*Library);
						if (Subscriber->NativeOutput.GetRetainedSize() > Subscriber->Request->MaximumOutputBytes)
							return Subscriber->Finish(FShaderCompilerOutput::Failure("Metal stage set exceeds output budget."));
						++Subscriber->NativeIndex;
						Self->SubmitNative(Subscriber);
					}
					catch (...) { Subscriber->Finish(FShaderCompilerOutput::Failure("Metal library completion failed.")); }
				}, Subscriber->NativePolicy);
		}
		auto SubmitFlight(const std::shared_ptr<FFlight>& Flight) -> void
		{
			using namespace DerivedData;
			try
			{
				auto Request = MakeShaderSessionRequest(Flight->Recipe);
				if (!Request) return Complete(Flight, FShaderCompilerOutput::Failure(Request.error()));
				Request->ValidateOutput = [Flight](const auto&, const FBuildOutput& Output, EBuildOutputSource Source) -> std::string {
					if (Source == EBuildOutputSource::Local || !Output.CheckLimits({.MaximumTotalBytes = Flight->Key.MaximumOutputBytes})) return {};
					auto Product = ShaderSharedOutput::Assemble(Flight->Recipe->Options, Output);
					if (!Product) return "Invalid cached shader product.";
					Flight->CachedProduct.emplace(std::move(Product));
					return {};
				};
				const auto Policy = Flight->Key.bForceRecompile ? EBuildPolicy::BuildLocal | EBuildPolicy::CacheStoreOnBuild : EBuildPolicy::Default;
				Builder->BuildService->Submit(std::move(*Request), Flight->Owner,
					[Self = shared_from_this(), Flight](FBuildCompleteParams Completion) {
						try
						{
							FShaderCompilerOutput Output;
							if (Completion.Status == EStatus::Canceled) Output = CanceledShader();
							else if (Completion.Status == EStatus::Ok)
							{
								if (!Completion.Output.CheckLimits({.MaximumTotalBytes = Flight->Key.MaximumOutputBytes}))
									return Self->Complete(Flight, FShaderCompilerOutput::Failure("Shader output exceeds the request output budget."));
								if (Flight->CachedProduct)
									ShaderBuildPrivate::FScopedStageTrace::Record(ShaderBuildPrivate::EStageEvent::DerivedDataHit,
										Flight->Recipe->Options.EntryPoints, Flight->Recipe->Options.Frequencies);
								Output = Flight->CachedProduct ? std::move(*Flight->CachedProduct)
									: ShaderSharedOutput::Assemble(Flight->Recipe->Options, Completion.Output, {}, EBuildOutputSource::Local);
								if (Output && !Flight->Owner.IsCanceled()) Self->Builder->OutputCache.Store(Flight->Key.OutputKey, Output, Completion.Output);
							}
							else
							{
								std::string Diagnostic(Completion.Output.GetLogs().empty() ? std::string_view{} : std::string_view(Completion.Output.GetLogs().front().Text));
								for (const auto& Message : Completion.Output.GetMessages())
								{
									if (!Diagnostic.empty()) Diagnostic += '\n';
									Diagnostic.append(Message.Text, 0, ShaderBuildDiagnosticMaxBytes - std::min(Diagnostic.size(), ShaderBuildDiagnosticMaxBytes));
									if (Diagnostic.size() >= ShaderBuildDiagnosticMaxBytes) break;
								}
								Output.Errors = ShaderSharedOutput::ReadErrors(Completion.Output);
								if (Output.Errors.empty()) Output.AddError(std::move(Diagnostic));
							}
							Self->Complete(Flight, std::move(Output));
						}
						catch (...) { Self->Complete(Flight, FShaderCompilerOutput::Failure("Shader entry-point request is invalid.")); }
					}, Policy);
			}
			catch (...) { Complete(Flight, FShaderCompilerOutput::Failure("Shader entry-point request is invalid.")); }
		}
	};
	auto FShaderBuilder::FAsyncState::FSubscriber::RequestCancel() -> bool
	{
		if (Canceled.exchange(true)) return false;
		if (auto Owner = State.lock())
		{
			std::lock_guard Lock(Owner->Mutex);
			if (auto Pending = std::exchange(Flight, {}))
			{
				std::erase_if(Pending->Subscribers, [&](const auto& Item) { return Item.get() == this; });
				if (Pending->Subscribers.empty())
				{
					const auto It = Owner->Flights.find(Pending->Key);
					if (It != Owner->Flights.end() && It->second == Pending) {
						Owner->Flights.erase(It);
					}
				}
				else Owner->Priority(Pending);
			}
		}
		// CompilerOperations retains abandoned producers until their owner and callbacks finish.
		bool PublishedNow;
		{ std::lock_guard Lock(Mutex); PublishedNow = Published; }
		if (PublishedNow) Finish(CanceledShader());
		return true;
	}
	auto FShaderBuilder::FAsyncState::FSubscriber::SetPriority(EShaderBuildPriority Priority) -> void
	{
		if (auto Owner = State.lock()) {
			{ std::lock_guard Lock(Owner->Mutex); Options.Priority = Priority; if (Flight) Owner->Priority(Flight); }
			for (;;) {
				{ std::lock_guard Lock(Owner->Mutex); Priority = Options.Priority; }
				RequestOwner.SetPriority(static_cast<DerivedData::ERequestPriority>(Priority));
				{ std::lock_guard Lock(Owner->Mutex); if (Priority == Options.Priority) return; }
			}
		}
		RequestOwner.SetPriority(static_cast<DerivedData::ERequestPriority>(Priority));
	}
	auto FShaderBuilder::FAsyncState::FSubscriber::IsComplete() const -> bool
	{
		{ std::lock_guard Lock(Mutex); if (Delivery != EDelivery::Completed || !Published || (Preparation.IsValid() && !Preparation.IsCompleted())) return false; }
		return RequestOwner.Poll();
	}
	auto FShaderBuilder::FAsyncState::FSubscriber::Wait() -> EShaderBuildWaitResult
	{
		if (!IsComplete() && (std::ranges::contains(ShaderCallbacks, this) || IsInRenderingThread())) return EShaderBuildWaitResult::WouldBlock;
		Tasks::FTask Task;
		{ std::unique_lock Lock(Mutex); Condition.wait(Lock, [&] { return Published; }); Task = Preparation; }
		if (Task.IsValid() && !Task.Wait()) return EShaderBuildWaitResult::WouldBlock;
		std::shared_ptr<FFlight> Pending;
		if (auto Owner = State.lock()) { std::lock_guard Lock(Owner->Mutex); Pending = Flight; }
		if (Pending) Pending->Owner.Wait();
		RequestOwner.Wait();
		{ std::unique_lock Lock(Mutex); Condition.wait(Lock, [&] { return Delivery == EDelivery::Completed; }); }
		ReleaseCaptures();
		if (auto Owner = State.lock()) { std::lock_guard Lock(Owner->Mutex); Owner->PruneCompilerOperations(); }
		return EShaderBuildWaitResult::Completed;
	}
	auto FShaderBuilder::CompileRequest(FGeneratedShaderCompileRequest Request, FShaderBuildRequestOptions Options,
		FShaderBuildCompletion Completion, ESourceKind SourceKind) -> FShaderBuildHandle
	{
		require(Completion);
		auto Subscriber = std::make_shared<FAsyncState::FSubscriber>();
		Subscriber->BinaryMetal = Request.Target == MetalLibraryShaderTarget;
		if (Subscriber->BinaryMetal)
		{
			Subscriber->NativePolicy = ShaderBuildPrivate::GetInitialMetalLibraryBuildPolicy(
				Request.bForceRecompile, Options.bNativeCacheOnly);
			Request.Target = MetalShaderTarget;
		}
		Subscriber->SourceKind = SourceKind; Subscriber->State = Async;
		Subscriber->Request = std::make_shared<const FGeneratedShaderCompileRequest>(std::move(Request));
		Subscriber->Options = std::move(Options); Subscriber->Completion = std::move(Completion);
		Subscriber->RequestOwner.SetPriority(static_cast<DerivedData::ERequestPriority>(Subscriber->Options.Priority));
		Subscriber->Start();
		return FShaderBuildHandle(std::move(Subscriber));
	}
	auto FShaderBuilder::FAsyncState::FSubscriber::Start() -> void
	{
		const auto Subscriber = shared_from_this();
		const auto Owner = State.lock();
		const auto Publish = [this] {
			{ std::lock_guard Lock(Mutex); Published = true; }
			Condition.notify_all();
		};
		const auto Complete = [this, &Publish](FShaderCompilerOutput Output) { Finish(std::move(Output)); Publish(); };
		if (!Owner) { Canceled = true; return Complete(CanceledShader()); }
		bool Closed;
		{
			std::lock_guard Lock(Owner->Mutex);
			Closed = Owner->Closed;
		}
		if (Closed) Canceled = true;
		if (Canceled.load()) return Complete(CanceledShader());
		if ((!BinaryMetal && (!Options.NativeProducerIdentity.empty() || Options.bNativeCacheOnly))
			|| Options.NativeProducerIdentity.size() > 512
			|| std::ranges::any_of(Options.NativeProducerIdentity, [](unsigned char Value) { return Value < 32 || Value > 126; })
			|| (Options.bNativeCacheOnly && (Options.NativeProducerIdentity.empty() || Request->bForceRecompile)))
			return Complete(FShaderCompilerOutput::Failure("Shader native producer options are invalid."));
		if (BinaryMetal && Request->MaximumOutputBytes > ShaderCompiledOutput::MaximumValueBytes)
			return Complete(FShaderCompilerOutput::Failure("Shader output exceeds the supported byte limit."));
		if (Options.bInlineExecution && IsInRenderingThread())
			return Complete(FShaderCompilerOutput::Failure("Synchronous shader compilation is forbidden on the rendering thread."));
		if (!Options.bInlineExecution && !IsTaskSchedulerRunning())
			return Complete(FShaderCompilerOutput::Failure("Shader preparation task scheduler is unavailable."));
		std::vector<std::shared_ptr<FSubscriber>> Retired;
		{ std::lock_guard Lock(Owner->Mutex); Retired = Owner->Operations; }
		std::erase_if(Retired, [](const auto& Item) { return !Item->IsComplete(); });
		{
			std::lock_guard Lock(Owner->Mutex);
			for (const auto& Item : Retired) {
				Item->ReleaseCaptures();
				const auto It = std::ranges::find(Owner->Operations, Item);
				if (It != Owner->Operations.end()) { Owner->Operations.erase(It); }
			}
			Owner->PruneCompilerOperations();
			Closed = Owner->Closed;
			if (!Closed) Owner->Operations.push_back(Subscriber);
		}
		if (Closed) Canceled = true;
		if (Canceled.load()) return Complete(CanceledShader());
		if (Options.bInlineExecution) {
			try { Owner->Prepare(Subscriber); }
			catch (...) { Finish(FShaderCompilerOutput::Failure("Shader entry-point request is invalid.")); }
		}
		else {
			EShaderBuildPriority Priority;
			{ std::lock_guard Lock(Owner->Mutex); Priority = Options.Priority; }
			auto Dispatch = Tasks::Launch("ShaderPrepare",
				[Owner, Subscriber]() {
					try { if (Subscriber->Canceled.load()) Subscriber->Finish(CanceledShader()); else Owner->Prepare(Subscriber); }
					catch (...) { Subscriber->Finish(FShaderCompilerOutput::Failure("Shader entry-point request is invalid.")); }
				}, Priority == EShaderBuildPriority::High ? Tasks::ETaskPriority::High
					: Priority == EShaderBuildPriority::Low ? Tasks::ETaskPriority::BackgroundLow : Tasks::ETaskPriority::Normal);
			{ std::lock_guard Lock(Mutex); Preparation = Dispatch; }
		}
		Publish();
	}
	auto FShaderBuilder::CompileGenerated(FGeneratedShaderCompileRequest Request, FShaderBuildRequestOptions Options,
		FShaderBuildCompletion Completion) -> FShaderBuildHandle
	{ return CompileRequest(std::move(Request), std::move(Options), std::move(Completion), ESourceKind::Generated); }
	auto FShaderBuilder::GetOrCompileGenerated(const FGeneratedShaderCompileRequest& Request) -> FShaderCompilerOutput
	{
		if (IsInRenderingThread())
			return FShaderCompilerOutput::Failure("Synchronous shader compilation is forbidden on the rendering thread.");
		FShaderCompilerOutput Output;
		auto Job = CompileGenerated(Request, {.bInlineExecution = true}, [&](auto Result) { Output = std::move(Result); });
		require(Job.Wait() == EShaderBuildWaitResult::Completed);
		return Output;
	}
	auto FShaderBuilder::Close() -> void
	{
		if (!Async) return;
		std::vector<std::shared_ptr<FAsyncState::FSubscriber>> Pending;
		std::vector<std::shared_ptr<FAsyncState::FFlight>> Producers;
		{ std::lock_guard Lock(Async->Mutex); Async->Closed = true; Pending = Async->Operations; Producers = Async->CompilerOperations; }
		for (const auto& Subscriber : Pending) Subscriber->RequestCancel();
		for (const auto& Producer : Producers) Producer->Owner.Wait();
		for (const auto& Subscriber : Pending) require(Subscriber->Wait() == EShaderBuildWaitResult::Completed);
		{ std::lock_guard Lock(Async->Mutex); Async->Operations.clear(); Async->Flights.clear(); Async->CompilerOperations.clear(); }
	}
	auto FShaderBuilder::InitializeAsync() -> void { Async = std::make_shared<FAsyncState>(this); }
}
