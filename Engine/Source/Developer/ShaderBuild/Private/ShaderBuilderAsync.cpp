#include "DerivedDataRequestOwner.h"
#include "DerivedDataBuildExecution.h"

#include "ShaderBuilder.h"
#include "Threading/RunnableThread.h"
#include "MetalLibraryBuild.h"
#include "MetalShaderFormat.h"
#include "ShaderSharedOutput.h"
#include "ShaderOutputCache.h"
#include "Shader/ShaderCompiledOutput.h"
#include "Tasks/TaskScheduler.h"

namespace Durin
{
	namespace
	{
		auto CanceledShader() -> FShaderCompilerResult { return {.Status = EShaderBuildStatus::Canceled}; }
	}

	struct FShaderBuilder::FAsyncState : std::enable_shared_from_this<FAsyncState>
	{
		using FOwner = DerivedData::FRequestOwner;
		using EPriority = DerivedData::ERequestPriority;
		struct FJob;
		struct FSubscriber final : IShaderBuildRequest, std::enable_shared_from_this<FSubscriber>
		{
			std::weak_ptr<FAsyncState> State;
			std::shared_ptr<FOwner> Owner = std::make_shared<FOwner>();
			std::weak_ptr<FJob> Job; // Protected by the job table lock.
			std::shared_ptr<const FGeneratedShaderCompileRequest> Request;
			FShaderBuildRequestOptions Options;
			ESourceKind SourceKind = ESourceKind::Generated;
			FShaderBuildCompletion Completion;
			bool BinaryMetal = false;
			std::atomic_bool Canceled = false;
			std::string NativeProducer;
			DerivedData::FBuildPolicy NativePolicy;
			FShaderCompilerResult NativeOutput;
			size_t NativeIndex = 0;
			auto Finish(FShaderCompilerResult Output) -> void
			{
				auto Callback = std::exchange(Completion, {});
				if (!Callback) return;
				try
				{
					if (Canceled || (Options.IsCancelled && Options.IsCancelled())) Output = CanceledShader();
				}
				catch (...) { Output = FShaderCompilerResult::Failure("Shader cancellation observer failed."); }
				Request.reset();
				Options.IsCancelled = {};
				NativeOutput = {};
				try { Callback(std::move(Output)); } catch (...) {}
			}
			auto Accept(FShaderCompilerResult Output) -> void
			{
				if (!BinaryMetal || !Output || Canceled) return Finish(std::move(Output));
				if (Output.GetRetainedSize() > Request->MaximumOutputBytes)
					return Finish(FShaderCompilerResult::Failure("Metal source result exceeds retained-output budget."));
				NativeOutput = std::move(Output);
				if (auto Queue = State.lock()) return Queue->SubmitNative(shared_from_this());
				Finish(CanceledShader());
			}
			auto Deliver(FJob& Producer, FShaderCompilerResult Output) -> void;
			auto RequestCancel() -> bool override;
			auto SetPriority(EShaderBuildPriority Priority) -> void override;
			auto IsComplete() const -> bool override { return Owner->Poll(); }
			auto Wait() -> EShaderBuildWaitResult override
			{
				if (!IsComplete() && (IsInRenderingThread() || DerivedData::FRequestBarrier::HasBarrierForOwnerOnCallingThread(*Owner)))
					return EShaderBuildWaitResult::WouldBlock;
				Owner->Wait();
				return EShaderBuildWaitResult::Completed;
			}
		};

		struct FJob
		{
			FXxHash128 Key;
			bool Forced;
			FShaderCompileOptions Options;
			std::shared_ptr<FOwner> Owner = std::make_shared<FOwner>();
			std::optional<FShaderCompilerResult> CachedProduct;
			std::vector<std::shared_ptr<FSubscriber>> Subscribers;

			auto ReadResult(const DerivedData::FBuildCompleteParams& Completion) -> FShaderCompilerResult
			{
				using namespace DerivedData;
				if (Completion.Status == EStatus::Canceled) return CanceledShader();
				if (Completion.Status == EStatus::Ok)
					return CachedProduct ? std::move(*CachedProduct) : ShaderSharedOutput::Assemble(Options, Completion.Output);

				FShaderCompilerResult Output;
				Output.Errors = ShaderSharedOutput::ReadErrors(Completion.Output);
				if (!Output.Errors.empty()) return Output;
				std::string Diagnostic;
				if (!Completion.Output.GetLogs().empty())
					Diagnostic = Completion.Output.GetLogs().front().Text.substr(0, ShaderBuildDiagnosticMaxBytes);
				for (const auto& Message : Completion.Output.GetMessages())
				{
					if (Diagnostic.size() >= ShaderBuildDiagnosticMaxBytes) break;
					if (!Diagnostic.empty()) Diagnostic += '\n';
					Diagnostic.append(Message.Text, 0, ShaderBuildDiagnosticMaxBytes - Diagnostic.size());
				}
				Output.AddError(std::move(Diagnostic));
				return Output;
			}

			auto UpdatePriority() -> void
			{
				auto Priority = EPriority::Low;
				for (const auto& Item : Subscribers) Priority = std::min(Priority, Item->Owner->GetPriority());
				Owner->SetPriority(Priority);
			}
		};

		explicit FAsyncState(FShaderBuilder* InBuilder) : Builder(InBuilder) {}
		FShaderBuilder* Builder;
		std::mutex Mutex;
		bool Closed = false;
		bool WarmupStarted = false;
		FShaderOutputCache OutputCache;
		std::unordered_map<FXxHash128, std::shared_ptr<FJob>> Jobs, ForcedJobs;

		// Retain only DDC owners for shutdown, never completed requests or their payloads.
		std::vector<std::shared_ptr<FOwner>> Owners;
		auto Track(const std::shared_ptr<FOwner>& Owner) -> void
		{
			if (Owners.size() == Owners.capacity())
				std::erase_if(Owners, [](const auto& Item) { return Item->Poll(); });
			Owners.push_back(Owner);
		}

		auto Complete(const std::shared_ptr<FJob>& Job, FShaderCompilerResult Output,
			const DerivedData::FBuildOutput& Product = {}) -> void
		{
			std::vector<std::shared_ptr<FSubscriber>> Subscribers;
			{
				std::lock_guard Lock(Mutex);
				if (Output) OutputCache.Store(Job->Key, Output, Product);
				(Job->Forced ? ForcedJobs : Jobs).erase(Job->Key);
				Subscribers.swap(Job->Subscribers);
				for (const auto& Item : Subscribers) Item->Job.reset();
			}
			for (const auto& Item : Subscribers)
			{
				if (Output && !Product.CheckLimits({.MaximumTotalBytes = Item->Request->MaximumOutputBytes}))
					Item->Deliver(*Job, FShaderCompilerResult::Failure("Shader output exceeds the request output budget."));
				else Item->Deliver(*Job, Output);
			}
		}

		auto Start(const std::shared_ptr<FSubscriber>& Subscriber) -> void
		{
			DerivedData::FRequestBarrier Admission(*Subscriber->Owner, DerivedData::ERequestBarrierFlags::Priority);
			bool Rejected;
			{
				std::lock_guard Lock(Mutex);
				Rejected = Closed;
				if (!Rejected) Track(Subscriber->Owner);
			}
			if (Rejected) return Subscriber->Finish(CanceledShader());
			const auto& Settings = Subscriber->Options;
			if ((!Subscriber->BinaryMetal && (!Settings.NativeProducerIdentity.empty() || Settings.bNativeCacheOnly))
				|| Settings.NativeProducerIdentity.size() > 512
				|| std::ranges::any_of(Settings.NativeProducerIdentity, [](unsigned char Value) { return Value < 32 || Value > 126; })
				|| (Settings.bNativeCacheOnly && (Settings.NativeProducerIdentity.empty() || Subscriber->Request->bForceRecompile)))
				return Subscriber->Finish(FShaderCompilerResult::Failure("Shader native producer options are invalid."));
			if (Subscriber->BinaryMetal && Subscriber->Request->MaximumOutputBytes > ShaderCompiledOutput::MaximumValueBytes)
				return Subscriber->Finish(FShaderCompilerResult::Failure("Shader output exceeds the supported byte limit."));
			if (Settings.bInlineExecution && IsInRenderingThread())
				return Subscriber->Finish(FShaderCompilerResult::Failure("Synchronous shader compilation is forbidden on the rendering thread."));
			if (!Settings.bInlineExecution && !IsTaskSchedulerRunning())
				return Subscriber->Finish(FShaderCompilerResult::Failure("Shader preparation task scheduler is unavailable."));
			auto Work = [Queue = shared_from_this(), Subscriber] {
				try { Queue->Prepare(Subscriber); }
				catch (...) { Subscriber->Finish(FShaderCompilerResult::Failure("Shader preparation failed.")); }
			};
			if (Settings.bInlineExecution) Work();
			else Subscriber->Owner->LaunchTask("ShaderPrepare", std::move(Work));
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
				if (!Producer) return Subscriber->Finish(FShaderCompilerResult::Failure(Producer.error()));
				Subscriber->NativeProducer = *Producer;
			}
			auto Prepared = Builder->PrepareBuild(Subscriber->Request, Subscriber->SourceKind);
			if (!Prepared) return Subscriber->Finish(FShaderCompilerResult::Failure(Prepared.error()));
			if (Subscriber->Canceled.load()) return Subscriber->Finish(CanceledShader());
			const auto OutputKey = Prepared->Request.Action.GetKey().GetHash();
			const bool Forced = Subscriber->Request->bForceRecompile;
			std::optional<DerivedData::FRequestBarrier> Admission;
			std::optional<FShaderCompilerResult> Cached;
			std::shared_ptr<FJob> Job;
			{
				std::lock_guard Lock(Mutex);
				if (Closed || Subscriber->Canceled) Cached = CanceledShader();
				else if (!Forced) Cached = OutputCache.Find(OutputKey, Subscriber->Request->MaximumOutputBytes);
				if (!Cached)
				{
					auto& Table = Forced ? ForcedJobs : Jobs;
					auto& Entry = Table[OutputKey];
					if (!Entry)
					{
						Entry = std::make_shared<FJob>(OutputKey, Forced, std::move(Prepared->Options));
						Admission.emplace(*Entry->Owner, DerivedData::ERequestBarrierFlags::Priority);
						Track(Entry->Owner);
					}
					Job = Entry;
					Job->Subscribers.push_back(Subscriber);
					Subscriber->Job = Job;
					// The shared owner is a dependency, not a task waiting on another task.
					DerivedData::IRequestOwner& Consumer = *Subscriber->Owner;
					Consumer.Begin(*Job->Owner);
					Job->UpdatePriority();
				}
			}
			if (Cached) return Subscriber->Accept(std::move(*Cached));
			if (Admission) SubmitJob(Job, std::move(Prepared->Request));
		}

		auto SubmitNative(const std::shared_ptr<FSubscriber>& Subscriber) -> void
		{
			using namespace DerivedData;
			if (Subscriber->Canceled.load()) return Subscriber->Finish(CanceledShader());
			if (Subscriber->NativeIndex == Subscriber->NativeOutput.CompiledShaders.size())
				return Subscriber->Finish(std::move(Subscriber->NativeOutput));
			auto Request = MakeMetalLibraryBuildRequest(Subscriber->NativeOutput.CompiledShaders[Subscriber->NativeIndex].GetShaderCode(), Subscriber->NativeProducer);
			if (!Request) return Subscriber->Finish(FShaderCompilerResult::Failure(Request.error()));
			Request->ValidateOutput = [Limit = Subscriber->Request->MaximumOutputBytes](const auto&, const FBuildOutput& Output, EBuildOutputSource Source) -> std::string {
				// A request budget failure is terminal and handled by the consumer.
				if (Source == EBuildOutputSource::Local || !Output.CheckLimits({.MaximumTotalBytes = Limit})) return {};
				const auto* Value = Output.FindValue(FValueId::FromName("Library"));
				return Value && ShaderFormat::ValidateMetalLibrary(Value->GetData().GetBytes()) ? "" : "Invalid cached Metal library.";
			};
			Builder->BuildService.Submit(std::move(*Request), *Subscriber->Owner,
				[Self = shared_from_this(), Subscriber](FBuildCompleteParams Completion) {
					try
					{
						if (Completion.Status == EStatus::Canceled || Subscriber->Canceled.load())
							return Subscriber->Finish(CanceledShader());
						if (Completion.Status != EStatus::Ok)
							return Subscriber->Finish(FShaderCompilerResult::Failure(std::string(Completion.Output.GetLogs().empty() ? std::string_view{} : std::string_view(Completion.Output.GetLogs().front().Text))));
						if (!Completion.Output.CheckLimits({.MaximumTotalBytes = Subscriber->Request->MaximumOutputBytes}))
							return Subscriber->Finish(FShaderCompilerResult::Failure("Metal library exceeds the request output budget."));
						const auto* Value = Completion.Output.FindValue(FValueId::FromName("Library"));
						if (!Value)
							return Subscriber->Finish(FShaderCompilerResult::Failure("Invalid Metal library."));
						auto& Shader = Subscriber->NativeOutput.CompiledShaders[Subscriber->NativeIndex];
						auto Library = Shader.FinalizeMetalLibrary(Value->GetData());
						if (!Library) return Subscriber->Finish(FShaderCompilerResult::Failure(Library.error()));
						Shader = std::move(*Library);
						if (Subscriber->NativeOutput.GetRetainedSize() > Subscriber->Request->MaximumOutputBytes)
							return Subscriber->Finish(FShaderCompilerResult::Failure("Metal stage set exceeds output budget."));
						++Subscriber->NativeIndex;
						Self->SubmitNative(Subscriber);
					}
					catch (...) { Subscriber->Finish(FShaderCompilerResult::Failure("Metal library completion failed.")); }
				}, Subscriber->NativePolicy);
		}
		auto SubmitJob(const std::shared_ptr<FJob>& Job, FShaderSessionRequest Request) -> void
		{
			using namespace DerivedData;
			try
			{
				Request.ValidateOutput = [Job](const auto&, const FBuildOutput& Output, EBuildOutputSource Source) -> std::string {
					if (Source == EBuildOutputSource::Local) return {};
					auto Product = ShaderSharedOutput::Assemble(Job->Options, Output);
					if (!Product) return "Invalid cached shader product.";
					Job->CachedProduct.emplace(std::move(Product));
					return {};
				};
				const auto Policy = Job->Forced ? EBuildPolicy::BuildLocal | EBuildPolicy::CacheStoreOnBuild : EBuildPolicy::Default;
				Builder->BuildService.Submit(std::move(Request), *Job->Owner,
					[Self = shared_from_this(), Job](FBuildCompleteParams Completion) {
						FShaderCompilerResult Output;
						try { Output = Job->ReadResult(Completion); }
						catch (...) { Output = FShaderCompilerResult::Failure("Shader product assembly failed."); }
						Self->Complete(Job, std::move(Output), Completion.Output);
					}, Policy);
			}
			catch (...) { Complete(Job, FShaderCompilerResult::Failure("Shader submission failed.")); }
		}
	};

	auto FShaderBuilder::FAsyncState::FSubscriber::Deliver(FJob& Producer, FShaderCompilerResult Output) -> void
	{
		DerivedData::IRequestOwner& Consumer = *Owner;
		Consumer.End(*Producer.Owner, [&] {
			try
			{
				Consumer.LaunchTask("ShaderBuildCompletion", [Self = shared_from_this(), Result = std::move(Output)]() mutable {
					try { Self->Accept(std::move(Result)); }
					catch (...) { Self->Finish(FShaderCompilerResult::Failure("Shader completion failed.")); }
				});
			}
			catch (...) { Finish(FShaderCompilerResult::Failure("Shader completion dispatch failed.")); }
		});
	}

	auto FShaderBuilder::FAsyncState::FSubscriber::RequestCancel() -> bool
	{
		if (IsComplete() || Canceled.exchange(true)) return false;
		std::shared_ptr<FJob> Pending;
		if (auto Queue = State.lock())
		{
			std::lock_guard Lock(Queue->Mutex);
			Pending = Job.lock();
			Job.reset();
			if (Pending)
			{
				std::erase(Pending->Subscribers, shared_from_this());
				Pending->UpdatePriority();
			}
		}
		// Withdrawing demand never cancels a shared DDC owner. New requests can still join.
		if (Pending) Deliver(*Pending, CanceledShader());
		return true;
	}

	auto FShaderBuilder::FAsyncState::FSubscriber::SetPriority(EShaderBuildPriority Priority) -> void
	{
		Owner->SetPriority(static_cast<EPriority>(Priority));
		if (auto Queue = State.lock())
		{
			std::lock_guard Lock(Queue->Mutex);
			if (auto Pending = Job.lock()) Pending->UpdatePriority();
		}
	}

	auto FShaderBuilder::CompileRequest(FGeneratedShaderCompileRequest Request, FShaderBuildRequestOptions Options,
		FShaderBuildCompletion Completion, ESourceKind SourceKind) -> FShaderBuildHandle
	{
		require(Completion);
		auto Subscriber = std::make_shared<FAsyncState::FSubscriber>();
		Subscriber->BinaryMetal = Request.Target == MetalLibraryShaderTarget;
		if (Subscriber->BinaryMetal)
		{
			using DerivedData::EBuildPolicy;
			const auto Query = Request.bForceRecompile ? EBuildPolicy::None : EBuildPolicy::CacheQuery;
			const auto Build = Options.bNativeCacheOnly ? EBuildPolicy::None : EBuildPolicy::BuildLocal;
			Subscriber->NativePolicy = Query | Build | EBuildPolicy::CacheStoreOnBuild;
			Request.Target = MetalShaderTarget;
		}
		Subscriber->SourceKind = SourceKind; Subscriber->State = Async;
		Subscriber->Request = std::make_shared<const FGeneratedShaderCompileRequest>(std::move(Request));
		Subscriber->Options = std::move(Options); Subscriber->Completion = std::move(Completion);
		Subscriber->Owner->SetPriority(static_cast<DerivedData::ERequestPriority>(Subscriber->Options.Priority));
		Async->Start(Subscriber);
		return FShaderBuildHandle(std::move(Subscriber));
	}

	auto FShaderBuilder::CompileGenerated(FGeneratedShaderCompileRequest Request, FShaderBuildRequestOptions Options,
		FShaderBuildCompletion Completion) -> FShaderBuildHandle
	{ return CompileRequest(std::move(Request), std::move(Options), std::move(Completion), ESourceKind::Generated); }
	auto FShaderBuilder::GetOrCompileGenerated(const FGeneratedShaderCompileRequest& Request) -> FShaderCompilerResult
	{
		if (IsInRenderingThread())
			return FShaderCompilerResult::Failure("Synchronous shader compilation is forbidden on the rendering thread.");
		FShaderCompilerResult Output;
		auto Job = CompileGenerated(Request, {.bInlineExecution = true}, [&](auto Result) { Output = std::move(Result); });
		require(Job.Wait() == EShaderBuildWaitResult::Completed);
		return Output;
	}
	auto FShaderBuilder::StartSourceTreeWarmup(std::string_view Path, FShaderCompileOptions Options) -> void
	{
		if (Path.empty() || Options.SourceArtifacts || !IsTaskSchedulerRunning()) return;
		auto Owner = std::make_shared<DerivedData::FRequestOwner>(DerivedData::ERequestPriority::Low);
		DerivedData::FRequestBarrier Admission(*Owner);
		{
			std::lock_guard Lock(Async->Mutex);
			if (Async->Closed || Async->WarmupStarted) return;
			Async->WarmupStarted = true;
			Async->Track(Owner);
		}
		Options.VirtualShaderPath = Path;
		Owner->LaunchTask("ShaderSourceWarmup", [this, Options = std::move(Options)] {
			static_cast<void>(SourceResolver.BuildSourceTree(Options.VirtualShaderPath, Options));
		});
	}

	auto FShaderBuilder::Close() -> void
	{
		std::vector<std::shared_ptr<DerivedData::FRequestOwner>> Pending;
		{
			std::lock_guard Lock(Async->Mutex);
			Async->Closed = true;
			Pending = Async->Owners;
		}
		for (const auto& Owner : Pending) Owner->Wait();
		std::lock_guard Lock(Async->Mutex);
		Async->Owners.clear();
	}
	auto FShaderBuilder::InitializeAsync() -> void { Async = std::make_shared<FAsyncState>(this); }
}
