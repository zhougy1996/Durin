#if DURIN_WITH_EDITOR
#include "Shader/ShaderCompilingManager.h"
#include "Shader/ShaderCompiler.h"
#include "Shader/GlobalShader.h"
#include "Shader/ShaderData.h"
#include "RenderingThread.h"
#include "Shader/IShaderBuildModule.h"
#include "Threading/RunnableThread.h"
#include "Threading/ThreadEvent.h"
#include "Threading/Oversubscription.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"

namespace Durin
{
	FShaderCompilingManager::~FShaderCompilingManager() = default;

	auto FShaderCompilingManager::Get() -> FShaderCompilingManager&
	{
		static FShaderCompilingManager Manager;
		return Manager;
	}

	void FShaderCompilingManager::RetireIfCompleteLocked(uint64 Id)
	{
		auto& Batch = ShaderMapJobs.at(Id);
		if (!Batch.IsComplete()) return;
		if (Batch.Discard) ShaderMapJobs.erase(Id);
		CompilationChanged.notify_all();
	}

	void FShaderCompilingManager::CancelJobsLocked(uint64 Id)
	{
		auto& Batch = ShaderMapJobs.at(Id);
		if (!Batch.IsGlobal())
			CompilingMaterials.erase(std::get<FMaterialJobs>(Batch.Owner).Map->GetShaderMapId());
		Batch.Discard = true;
		if (!Batch.NumPendingJobs) return;
		std::visit([](auto& Owner) { Owner.Jobs.clear(); }, Batch.Owner);
		auto Matches = [Id](const FCompileJob& Job) { return Job.Id == Id; };
		*Batch.NumPendingJobs -= std::erase_if(UrgentJobs, Matches) + std::erase_if(NormalJobs, Matches);
		RetireIfCompleteLocked(Id);
	}

	void FShaderCompilingManager::SubmitMaterialJobs(uint64 Id, std::list<FCompileJob> Jobs)
	{
		{
			std::lock_guard Lock(CompileQueueMutex);
			auto& Batch = ShaderMapJobs.at(Id);
			if (Batch.Discard)
			{
				Batch.NumPendingJobs = 0;
				return RetireIfCompleteLocked(Id);
			}
			Batch.NumPendingJobs = Jobs.size();
			auto& Queue = Batch.Priority == EShaderBuildPriority::High ? UrgentJobs : NormalJobs;
			Queue.splice(Queue.end(), Jobs);
		}
		RunPendingJobs();
	}

	void FShaderCompilingManager::RunPendingJobs()
	{
		// Workers bound concurrent builds across maps. Standalone tools prepare inline.
		const auto Workers = GetTaskSchedulerWorkerCount();
		const size_t Limit = std::max(1u, Workers);
		std::unique_lock Lock(CompileQueueMutex);
		while (ActiveJobs < Limit && (!UrgentJobs.empty() || !NormalJobs.empty()))
		{
			auto& Queue = UrgentJobs.empty() ? NormalJobs : UrgentJobs;
			auto Job = std::move(Queue.front());
			Queue.pop_front();
			const auto Priority = ShaderMapJobs.at(Job.Id).Priority;
			++ActiveJobs;
			Lock.unlock();

			auto Done = [this, Id = Job.Id, Index = Job.Index](FShaderCompilerResult Output) {
				ProcessFinishedJob(Id, Index, std::move(Output));
			};
			try
			{
				auto* Mounted = std::get_if<FShaderCompileOptions>(&Job.Input);
				if (!Workers)
					Done(Mounted ? CompileMountedSync(*Mounted) : CompileGeneratedSync(std::get<FGeneratedShaderCompileRequest>(Job.Input)));
				else if (auto* Backend = IShaderBuildModule::Get())
				{
					if (Mounted) Backend->CompileMounted(*Mounted, {.Priority = Priority}, Done);
					else Backend->CompileGenerated(std::move(std::get<FGeneratedShaderCompileRequest>(Job.Input)),
						{.Priority = Priority}, Done);
				}
				else Done(FShaderCompilerResult::Failure("ShaderBuild module is unavailable."));
			}
			catch (...) { Done(FShaderCompilerResult::Failure("Shader submission failed.")); }
			Lock.lock();
		}
	}

	void FShaderCompilingManager::ProcessFinishedJob(uint64 Id, size_t Index, FShaderCompilerResult Output)
	{
		std::unique_lock Lock(CompileQueueMutex);
		auto& Batch = ShaderMapJobs.at(Id);
		if (!Batch.Discard)
			std::visit([&](auto& Owner) { Owner.Jobs[Index].Output = std::move(Output); }, Batch.Owner);
		--*Batch.NumPendingJobs;
		--ActiveJobs;
		RetireIfCompleteLocked(Id);
		// Only a saturated queue needs a wakeup. Inline delivery never recursively submits jobs.
		if (UrgentJobs.empty() && NormalJobs.empty()) return;
		const auto Workers = GetTaskSchedulerWorkerCount();
		if (ActiveJobs + 1 != Workers) return;
		Lock.unlock();
		Tasks::Launch("SubmitShaderJobs", [this] { RunPendingJobs(); }, Tasks::ETaskPriority::High);
	}

	auto FShaderCompilingManager::IsCompiling(uint64 Id) const -> bool
	{
		std::lock_guard Lock(CompileQueueMutex);
		const auto It = ShaderMapJobs.find(Id);
		return It != ShaderMapJobs.end() && !It->second.IsComplete();
	}

	void FShaderCompilingManager::FinishCompilation(uint64 Id)
	{
		std::unique_lock Lock(CompileQueueMutex);
		auto Ready = [&] {
			const auto It = ShaderMapJobs.find(Id);
			return It == ShaderMapJobs.end() || It->second.IsComplete();
		};
		if (Ready()) return;
		auto& Batch = ShaderMapJobs.at(Id);
		if (!Batch.Discard && Batch.Priority == EShaderBuildPriority::Normal)
		{
			Batch.Priority = EShaderBuildPriority::High;
			for (auto It = NormalJobs.begin(); It != NormalJobs.end();)
			{
				auto Job = It++;
				if (Job->Id == Id) UrgentJobs.splice(UrgentJobs.end(), NormalJobs, Job);
			}
		}
		LowLevelTasks::FOversubscriptionScope Blocking;
		CompilationChanged.wait(Lock, Ready);
	}

	void FShaderCompilingManager::BlockOnAllShaderMapCompletion()
	{
		std::unique_lock Lock(CompileQueueMutex);
		LowLevelTasks::FOversubscriptionScope Blocking;
		CompilationChanged.wait(Lock, [&] {
			return std::ranges::all_of(ShaderMapJobs, [](const auto& Item) { return Item.second.IsComplete(); });
		});
	}

	void FShaderCompilingManager::PublishGlobal(FShaderMapJobs Batch)
	{
		const auto& Global = std::get<FGlobalShaderJobs>(Batch.Owner);
		auto BuildSections = [&]() -> std::optional<FGlobalShaderMap::FSections> {
			FGlobalShaderMap::FSections Sections;
			for (const auto& Job : Global.Jobs)
			{
				const auto& Output = Job.Output;
				if (!Output)
				{
					if (Output.Status == EShaderBuildStatus::Error)
						DURIN_ERROR("Global shader set '{}' failed: {}", Job.Name, FormatShaderCompilerErrors(Output.Errors));
					return {};
				}
				auto Section = std::make_shared<FShaderMapBase>();
				if (auto Result = Section->Initialize(Job.Types, Output, Global.Target); !Result)
				{
					DURIN_ERROR("Global shader set '{}' failed: {}", Job.Name, Result.error());
					return {};
				}
				for (const auto* Type : Job.Types) Sections.try_emplace(Type, Section);
			}
			return Sections;
		};
		EnqueueRenderCommand("PublishGlobalShaders",
			[Version = Global.Revision, Sections = BuildSections()](FRHICommandListImmediate&) mutable {
				auto& Map = GetGlobalShaderMap();
				Map.EndUpdate_RenderThread(Version ? Version : Map.BeginUpdate_RenderThread(), std::move(Sections));
			});
	}

	void FShaderCompilingManager::CompileGlobalShaders(std::span<const FShaderRuntimeRequest> Requests)
	{
		const bool OnRenderThread = IsInRenderingThread();
		std::unique_lock Lock(CompileQueueMutex);
		if (bShuttingDown) return;
		if (!IShaderBuildModule::Get())
		{
			DURIN_ERROR("Global shader compilation requires ShaderBuild.");
			return;
		}
		const auto Id = NextCompilingId++;
		FShaderMapJobs Batch{.Owner = FGlobalShaderJobs{.Target = GetRuntimeShaderTarget()}, .Priority = EShaderBuildPriority::High};
		auto& Global = std::get<FGlobalShaderJobs>(Batch.Owner);
		Global.Jobs.resize(Requests.size());
		std::list<FCompileJob> Jobs;
		for (size_t Index = 0; Index < Requests.size(); ++Index)
		{
			const auto& Request = Requests[Index];
			auto& Job = Global.Jobs[Index];
			Job.Name = Request.Name;
			FShaderCompileOptions Options(Global.Target);
			auto Result = GetShaderRuntimeRequestBuildTypes(Request, Job.Types);
			if (Result) Result = BuildShaderMapCompileOptions(Job.Types, Options);
			if (Result) Jobs.push_back({Id, Index, std::move(Options)});
			else Job.Output = FShaderCompilerResult::Failure(std::move(Result.error()));
		}
		for (auto It = ShaderMapJobs.begin(); It != ShaderMapJobs.end();)
		{
			const auto Older = It++;
			if (Older->second.IsGlobal() && !Older->second.Discard) CancelJobsLocked(Older->first);
		}
		if (OnRenderThread) Global.Revision = GetGlobalShaderMap().BeginUpdate_RenderThread();
		Batch.NumPendingJobs = Jobs.size();
		ShaderMapJobs.emplace(Id, std::move(Batch));
		UrgentJobs.splice(UrgentJobs.end(), Jobs);
		Lock.unlock();
		RunPendingJobs();

		if (!OnRenderThread) FinishCompilation(Id);
		Lock.lock();
		const auto It = ShaderMapJobs.find(Id);
		if (It == ShaderMapJobs.end() || !It->second.IsComplete()) return;
		auto Ready = ShaderMapJobs.extract(It);
		Lock.unlock();
		PublishGlobal(std::move(Ready.mapped()));
	}

	namespace
	{
		template<class F>
		auto CompileSync(F&& Submit)
			-> FShaderCompilerResult
		{
			if (IsInRenderingThread())
				return FShaderCompilerResult::Failure("Synchronous shader compilation is forbidden on the rendering thread.");
			auto* Backend = IShaderBuildModule::Get();
			if (!Backend) return FShaderCompilerResult::Failure("ShaderBuild module is unavailable.");
			FShaderCompilerResult Output;
			FThreadEvent Done;
			Submit(*Backend, FShaderBuildRequestOptions{.Priority = EShaderBuildPriority::High, .bInlineExecution = true},
				[&](FShaderCompilerResult Result) { Output = std::move(Result); Done.Trigger(); });
			Done.Wait();
			return Output;
		}
	}

	auto FShaderCompilingManager::CompileGeneratedSync(const FGeneratedShaderCompileRequest& Job) -> FShaderCompilerResult
	{
		return CompileSync([&](auto& Backend, auto Settings, auto Callback) {
			return Backend.CompileGenerated(Job, std::move(Settings), std::move(Callback));
		});
	}

	auto FShaderCompilingManager::CompileMountedSync(const FShaderCompileOptions& Options) -> FShaderCompilerResult
	{
		return CompileSync([&](auto& Backend, auto Settings, auto Callback) {
			return Backend.CompileMounted(Options, std::move(Settings), std::move(Callback));
		});
	}

	auto CompileShaderMapSync(FShaderMapBase& Map, std::span<const FShaderType* const> Types,
		const FShaderTargetIdentity& Target) -> FShaderCompletion
	{
		FShaderCompileOptions Options(Target);
		if (auto Result = BuildShaderMapCompileOptions(Types, Options); !Result) return Result;
		auto Output = FShaderCompilingManager::Get().CompileMountedSync(Options);
		if (!Output) return {Output.Status, FormatShaderCompilerErrors(Output.Errors)};
		return Map.Initialize(Types, Output, Target);
	}
}
#endif
