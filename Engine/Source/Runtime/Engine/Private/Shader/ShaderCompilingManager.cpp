#if DURIN_WITH_EDITOR
#include "Shader/ShaderCompilingManager.h"
#include "Shader/ShaderCompiler.h"
#include "Shader/Shader.h"
#include "DerivedDataRequestOwner.h"
#include "Shader/IShaderBuildModule.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	FShaderCompilingManager::FShaderCompilingManager()
		: Submissions(std::make_unique<DerivedData::FRequestOwner>()) {}
	FShaderCompilingManager::~FShaderCompilingManager() = default;

	auto FShaderCompilingManager::Get() -> FShaderCompilingManager&
	{
		static FShaderCompilingManager Manager;
		return Manager;
	}

	auto FShaderCompilingManager::SubmitMounted(std::string_view Path, const FShaderCompileOptions& Options,
		EShaderBuildPriority Priority, FShaderBuildCompletion Completion) -> FShaderBuildHandle
	{
		// Protect the gap between admission and receiving the backend handle, including inline completion.
		DerivedData::FRequestBarrier Submission(*Submissions);
		if (!Accepting)
		{
			Completion({.Status = EShaderBuildStatus::Canceled});
			return {};
		}
		auto* Backend = IShaderBuildModule::Get();
		if (!Backend)
		{
			Completion(FShaderCompilerResult::Failure("ShaderBuild module is unavailable."));
			return {};
		}
		auto Job = Backend->CompileMounted(Path, Options, {.Priority = Priority}, std::move(Completion));
		if (!Job.IsComplete())
		{
			std::lock_guard Lock(JobMutex);
			if (Jobs.size() == Jobs.capacity()) std::erase_if(Jobs, [](const auto& Item) { return Item.expired(); });
			Jobs.emplace_back(Job.Request);
		}
		return Job;
	}

	namespace
	{
		template<class F>
		auto CompileSync(DerivedData::FRequestOwner& Submissions, const std::atomic_bool& Accepting, F&& Submit)
			-> FShaderCompilerResult
		{
			if (IsInRenderingThread())
				return FShaderCompilerResult::Failure("Synchronous shader compilation is forbidden on the rendering thread.");
			DerivedData::FRequestBarrier Submission(Submissions);
			if (!Accepting) return {.Status = EShaderBuildStatus::Canceled};
			auto* Backend = IShaderBuildModule::Get();
			if (!Backend) return FShaderCompilerResult::Failure("ShaderBuild module is unavailable.");
			FShaderCompilerResult Output;
			auto Handle = Submit(*Backend, FShaderBuildRequestOptions{.Priority = EShaderBuildPriority::High, .bInlineExecution = true},
				[&](FShaderCompilerResult Result) { Output = std::move(Result); });
			require(Handle.Wait() == EShaderBuildWaitResult::Completed);
			return Output;
		}
	}

	auto FShaderCompilingManager::CompileGeneratedSync(const FGeneratedShaderCompileRequest& Job) -> FShaderCompilerResult
	{
		return CompileSync(*Submissions, Accepting, [&](auto& Backend, auto Settings, auto Callback) {
			return Backend.CompileGenerated(Job, std::move(Settings), std::move(Callback));
		});
	}

	auto FShaderCompilingManager::CompileMountedSync(std::string_view Path, const FShaderCompileOptions& Options) -> FShaderCompilerResult
	{
		return CompileSync(*Submissions, Accepting, [&](auto& Backend, auto Settings, auto Callback) {
			return Backend.CompileMounted(Path, Options, std::move(Settings), std::move(Callback));
		});
	}

	auto CompileShaderMapSync(FShaderMapBase& Map, std::span<const FShaderType* const> Types,
		const FShaderTargetIdentity& Target) -> FShaderCompletion
	{
		FShaderCompileOptions Options(Target);
		if (auto Result = BuildShaderMapCompileOptions(Types, Options); !Result) return Result;
		auto Output = FShaderCompilingManager::Get().CompileMountedSync(Options.VirtualShaderPath, Options);
		if (!Output) return {Output.Status, FormatShaderCompilerErrors(Output.Errors)};
		return Map.Initialize(Types, Output, Target);
	}

	auto FShaderCompilingManager::PendingShaderJobs() const -> std::vector<std::shared_ptr<IShaderBuildRequest>>
	{
		std::vector<std::shared_ptr<IShaderBuildRequest>> Pending;
		{
			std::lock_guard Lock(JobMutex);
			for (const auto& Item : Jobs)
				if (auto Job = Item.lock()) Pending.push_back(std::move(Job));
		}
		std::erase_if(Pending, [](const auto& Job) { return Job->IsComplete(); });
		return Pending;
	}

	auto FShaderCompilingManager::FinishShaderJobs() -> void
	{
		Submissions->Wait();
		for (const auto& Job : PendingShaderJobs())
			require(Job->Wait() == EShaderBuildWaitResult::Completed);
	}
}
#endif
