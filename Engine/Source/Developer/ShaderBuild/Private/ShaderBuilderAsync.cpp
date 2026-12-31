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
	struct FShaderBuilder::FAsyncState
	{
		using FOwner = DerivedData::FRequestOwner;

		// Duplicates retain only their result destination and per-output policy.
		struct FDestination
		{
			FShaderBuildCompletion Callback;
			uint64 Limit;
			std::string NativeProducer;
			DerivedData::FBuildPolicy NativePolicy;

			void Complete(FShaderCompilerResult Output) const
			{
				// A failing destination must not strand the other jobs in this wait list.
				try { Callback(std::move(Output)); }
				catch (...) { DURIN_ERROR("Shader result delivery failed."); }
			}
		};

		struct FNativeBuild
		{
			FDestination Target;
			FShaderCompilerResult Output;
			size_t Index = 0;
		};

		struct FJob
		{
			FXxHash128 Key;
			bool Forced;
			FShaderCompileOptions Options;
			std::optional<FShaderCompilerResult> CachedProduct;
			std::vector<FDestination> Waiting;

			auto ReadResult(const DerivedData::FBuildCompleteParams& Completion) -> FShaderCompilerResult
			{
				using namespace DerivedData;
				if (Completion.Status == EStatus::Canceled) return {.Status = EShaderBuildStatus::Canceled};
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
		};

		explicit FAsyncState(FShaderBuilder& InBuilder) : Builder(InBuilder) {}
		FShaderBuilder& Builder;
		// Each chain stays on its submission queue, including native continuations.
		FOwner High{DerivedData::ERequestPriority::High}, Normal;
		std::mutex Mutex;
		FShaderOutputCache OutputCache;
		std::unordered_map<FXxHash128, std::shared_ptr<FJob>> Jobs, ForcedJobs;

		void Deliver(FOwner& Owner, FDestination Target, FShaderCompilerResult Output)
		{
			if (!Output || Target.NativeProducer.empty()) return Target.Complete(std::move(Output));
			if (Output.GetRetainedSize() > Target.Limit)
				return Target.Complete(FShaderCompilerResult::Failure("Metal source result exceeds retained-output budget."));
			auto Native = std::make_shared<FNativeBuild>(std::move(Target), std::move(Output));
			try { SubmitNative(Owner, Native); }
			catch (...) { Native->Target.Complete(FShaderCompilerResult::Failure("Metal library submission failed.")); }
		}

		void Complete(FOwner& Owner, const std::shared_ptr<FJob>& Job, FShaderCompilerResult Output,
			const DerivedData::FBuildOutput& Product = {})
		{
			{
				std::lock_guard Lock(Mutex);
				if (Output) OutputCache.Store(Job->Key, Output, Product);
				(Job->Forced ? ForcedJobs : Jobs).erase(Job->Key);
			}
			// Removing the entry seals the wait list. Completion may submit more work.
			auto Waiting = std::move(Job->Waiting);
			for (auto& Target : Waiting)
			{
				if (Output && !Product.CheckLimits({.MaximumTotalBytes = Target.Limit}))
					Target.Complete(FShaderCompilerResult::Failure("Shader output exceeds the request output budget."));
				else if (&Target == &Waiting.back()) Deliver(Owner, std::move(Target), std::move(Output));
				else Deliver(Owner, std::move(Target), Output);
			}
		}

		void Prepare(FOwner& Owner, FGeneratedShaderCompileRequest Input, ESourceKind Kind,
			FShaderBuildRequestOptions Settings, FShaderBuildCompletion Callback)
		{
			FDestination Target{std::move(Callback), Input.MaximumOutputBytes};
			const bool BinaryMetal = Input.Target == MetalLibraryShaderTarget;
			if ((!BinaryMetal && (!Settings.NativeProducerIdentity.empty() || Settings.bNativeCacheOnly))
				|| Settings.NativeProducerIdentity.size() > 512
				|| std::ranges::any_of(Settings.NativeProducerIdentity, [](unsigned char Value) { return Value < 32 || Value > 126; })
				|| (Settings.bNativeCacheOnly && (Settings.NativeProducerIdentity.empty() || Input.bForceRecompile)))
				return Target.Complete(FShaderCompilerResult::Failure("Shader native producer options are invalid."));
			if (BinaryMetal)
			{
				using DerivedData::EBuildPolicy;
				if (Target.Limit > ShaderCompiledOutput::MaximumValueBytes)
					return Target.Complete(FShaderCompilerResult::Failure("Shader output exceeds the supported byte limit."));
				Target.NativeProducer = std::move(Settings.NativeProducerIdentity);
				if (Target.NativeProducer.empty())
				{
					auto Producer = GetMetalLibraryProducerIdentity();
					if (!Producer) return Target.Complete(FShaderCompilerResult::Failure(Producer.error()));
					Target.NativeProducer = std::move(*Producer);
				}
				const auto Query = Input.bForceRecompile ? EBuildPolicy::None : EBuildPolicy::CacheQuery;
				const auto Build = Settings.bNativeCacheOnly ? EBuildPolicy::None : EBuildPolicy::BuildLocal;
				Target.NativePolicy = Query | Build | EBuildPolicy::CacheStoreOnBuild;
				Input.Target = MetalShaderTarget;
			}
			const bool Forced = Input.bForceRecompile;
			auto Prepared = Builder.PrepareBuild(std::make_shared<const FGeneratedShaderCompileRequest>(std::move(Input)), Kind);
			if (!Prepared) return Target.Complete(FShaderCompilerResult::Failure(Prepared.error()));
			const auto Key = Prepared->Request.Action.GetKey().GetHash();
			std::unique_lock Lock(Mutex);
			if (!Forced)
			{
				if (auto Cached = OutputCache.Find(Key, Target.Limit))
				{
					Lock.unlock();
					return Deliver(Owner, std::move(Target), std::move(*Cached));
				}
			}
			auto& Table = Forced ? ForcedJobs : Jobs;
			if (auto Existing = Table.find(Key); Existing != Table.end())
			{
				Existing->second->Waiting.push_back(std::move(Target));
				return;
			}
			auto Job = std::make_shared<FJob>(Key, Forced, std::move(Prepared->Options));
			Job->Waiting.push_back(std::move(Target));
			Table.emplace(Key, Job);
			Lock.unlock();
			SubmitJob(Owner, Job, std::move(Prepared->Request));
		}

		void SubmitNative(FOwner& Owner, const std::shared_ptr<FNativeBuild>& Native)
		{
			using namespace DerivedData;
			if (Native->Index == Native->Output.CompiledShaders.size())
				return Native->Target.Complete(std::move(Native->Output));
			auto Request = MakeMetalLibraryBuildRequest(Native->Output.CompiledShaders[Native->Index].GetShaderCode(), Native->Target.NativeProducer);
			if (!Request) return Native->Target.Complete(FShaderCompilerResult::Failure(Request.error()));
			Request->ValidateOutput = [Limit = Native->Target.Limit](const auto&, const FBuildOutput& Output, EBuildOutputSource Source) -> std::string {
				// A request budget failure is terminal and handled by the consumer.
				if (Source == EBuildOutputSource::Local || !Output.CheckLimits({.MaximumTotalBytes = Limit})) return {};
				const auto* Value = Output.FindValue(FValueId::FromName("Library"));
				return Value && ShaderFormat::ValidateMetalLibrary(Value->GetData().GetBytes()) ? "" : "Invalid cached Metal library.";
			};
			Builder.BuildService.Submit(std::move(*Request), Owner,
				[this, &Owner, Native](FBuildCompleteParams Completion) {
					try
					{
						if (Completion.Status == EStatus::Canceled)
							return Native->Target.Complete(FShaderCompilerResult{.Status = EShaderBuildStatus::Canceled});
						if (Completion.Status != EStatus::Ok)
							return Native->Target.Complete(FShaderCompilerResult::Failure(std::string(Completion.Output.GetLogs().empty() ? std::string_view{} : std::string_view(Completion.Output.GetLogs().front().Text))));
						if (!Completion.Output.CheckLimits({.MaximumTotalBytes = Native->Target.Limit}))
							return Native->Target.Complete(FShaderCompilerResult::Failure("Metal library exceeds the request output budget."));
						const auto* Value = Completion.Output.FindValue(FValueId::FromName("Library"));
						if (!Value)
							return Native->Target.Complete(FShaderCompilerResult::Failure("Invalid Metal library."));
						auto& Shader = Native->Output.CompiledShaders[Native->Index];
						auto Library = Shader.FinalizeMetalLibrary(Value->GetData());
						if (!Library) return Native->Target.Complete(FShaderCompilerResult::Failure(Library.error()));
						Shader = std::move(*Library);
						if (Native->Output.GetRetainedSize() > Native->Target.Limit)
							return Native->Target.Complete(FShaderCompilerResult::Failure("Metal stage set exceeds output budget."));
						++Native->Index;
						SubmitNative(Owner, Native);
					}
					catch (...) { Native->Target.Complete(FShaderCompilerResult::Failure("Metal library completion failed.")); }
				}, Native->Target.NativePolicy);
		}
		auto SubmitJob(FOwner& Owner, const std::shared_ptr<FJob>& Job, FShaderSessionRequest Request) -> void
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
				Builder.BuildService.Submit(std::move(Request), Owner,
					[this, &Owner, Job](FBuildCompleteParams Completion) {
						FShaderCompilerResult Output;
						try { Output = Job->ReadResult(Completion); }
						catch (...) { Output = FShaderCompilerResult::Failure("Shader product assembly failed."); }
						Complete(Owner, Job, std::move(Output), Completion.Output);
					}, Policy);
			}
			catch (...) { Complete(Owner, Job, FShaderCompilerResult::Failure("Shader submission failed.")); }
		}
	};

	auto FShaderBuilder::CompileRequest(FGeneratedShaderCompileRequest Request, FShaderBuildRequestOptions Options,
		FShaderBuildCompletion Completion, ESourceKind Kind) -> void
	{
		require(Completion);
		if (Options.bInlineExecution && IsInRenderingThread())
			return Completion(FShaderCompilerResult::Failure("Synchronous shader compilation is forbidden on the rendering thread."));
		if (!Options.bInlineExecution && !IsTaskSchedulerRunning())
			return Completion(FShaderCompilerResult::Failure("Shader preparation task scheduler is unavailable."));

		auto& Owner = Options.Priority == EShaderBuildPriority::High ? Async->High : Async->Normal;
		const bool Inline = Options.bInlineExecution;
		auto Prepare = [this, &Owner, Kind, Input = std::move(Request), Settings = std::move(Options),
			Done = Completion]() mutable {
			try { Async->Prepare(Owner, std::move(Input), Kind, std::move(Settings), Done); }
			catch (...) { Done(FShaderCompilerResult::Failure("Shader preparation failed.")); }
		};
		if (Inline) return Prepare();
		DerivedData::FRequestBarrier Submission(Owner);
		try { Owner.LaunchTask("ShaderPrepare", std::move(Prepare)); }
		catch (...) { Completion(FShaderCompilerResult::Failure("Shader preparation dispatch failed.")); }
	}

	auto FShaderBuilder::CompileGenerated(FGeneratedShaderCompileRequest Request, FShaderBuildRequestOptions Options,
		FShaderBuildCompletion Completion) -> void
	{ CompileRequest(std::move(Request), std::move(Options), std::move(Completion), ESourceKind::Generated); }

	auto FShaderBuilder::StartSourceTreeWarmup(std::string_view Path, FShaderCompileOptions Options) -> void
	{
		if (SourceWarmup.IsValid() || Path.empty() || Options.SourceArtifacts || !IsTaskSchedulerRunning()) return;
		Options.VirtualShaderPath = Path;
		SourceWarmup.Launch("ShaderSourceWarmup", [this, Options = std::move(Options)] {
			static_cast<void>(SourceResolver.BuildSourceTree(Options.VirtualShaderPath, Options));
		}, Tasks::ETaskPriority::BackgroundLow);
	}

	FShaderBuilder::~FShaderBuilder()
	{
		if (SourceWarmup.IsValid()) require(SourceWarmup.Wait());
		Async->High.Wait();
		Async->Normal.Wait();
	}

	FShaderBuilder::FShaderBuilder(std::shared_ptr<DerivedData::ICacheBackend> Cache)
		: Async(std::make_unique<FAsyncState>(*this)), BuildService(std::move(Cache)),
		  SourceResolver(BuildService.GetCompilerEnvironmentIdentity())
	{
	}
}
