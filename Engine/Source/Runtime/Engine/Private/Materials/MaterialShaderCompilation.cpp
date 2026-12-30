#if DURIN_WITH_EDITOR
#include "MaterialShaderMapCompilation.h"
#include "ShaderCore.h"
#include "Tasks/TaskScheduler.h"
#include "Shader/ShaderCompilingManager.h"
#include "MaterialShaderMapRegistry.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "MaterialTranslatedProgram.h"

#include "DerivedDataRequestOwner.h"
#include "Shader/IShaderBuildModule.h"

namespace Durin
{
	auto FShaderCompilingManager::IsCompiling(uint64 CompilingId) const -> bool
	{
		std::lock_guard Lock(FMaterialShaderMapRegistry::Mutex);
		const auto It = CompilingShaderMaps.find(CompilingId);
		return It != CompilingShaderMaps.end() && !It->second->Owner.Poll();
	}

	auto FShaderCompilingManager::FinishCompilation(uint64 CompilingId) -> void
	{
		std::shared_ptr<FMaterialShaderMapCompilation> Compilation;
		{
			std::lock_guard Lock(FMaterialShaderMapRegistry::Mutex);
			const auto It = CompilingShaderMaps.find(CompilingId);
			if (It == CompilingShaderMaps.end()) return;
			Compilation = It->second;
		}
		Compilation->Owner.SetPriority(DerivedData::ERequestPriority::High);
		Compilation->Owner.Wait();
		require(Compilation->Owner.Poll());
		CleanupFinishedShaderMaps();
	}

	auto FShaderCompilingManager::CleanupFinishedShaderMaps() -> void
	{
		std::vector<std::shared_ptr<FMaterialShaderMapCompilation>> Retired;
		std::lock_guard Lock(FMaterialShaderMapRegistry::Mutex);
		std::erase_if(CompilingShaderMaps, [&](const auto& Entry) {
			const auto& Map = Entry.second;
			if (!Map->Consumers.empty() || !Map->Owner.Poll()) return false;
			Retired.push_back(Map);
			return true;
		});
	}

	auto FShaderCompilingManager::FinishMaterialCompilation() -> void
	{
		std::vector<std::shared_ptr<FMaterialShaderMapCompilation>> Pending;
		{
			std::lock_guard Lock(FMaterialShaderMapRegistry::Mutex);
			for (const auto& [Id, Map] : CompilingShaderMaps)
				if (!Map->Owner.Poll()) Pending.push_back(Map);
		}
		for (const auto& Map : Pending) Map->Owner.SetPriority(DerivedData::ERequestPriority::High);
		for (const auto& Map : Pending) Map->Owner.Wait();
		CleanupFinishedShaderMaps();
	}

	auto FShaderCompilingManager::GetNumRemainingMaterialCompilations() const -> uint64
	{
		std::lock_guard Lock(FMaterialShaderMapRegistry::Mutex);
		uint64 Remaining = 0;
		for (const auto& [Id, Map] : CompilingShaderMaps)
		{
			// Count each pending delivery, or the producer alone while it drains after cancellation.
			if (!Map->Consumers.empty())
				Remaining += Map->Consumers.size();
			else if (!Map->Owner.Poll())
				++Remaining;
		}
		return Remaining;
	}

	namespace
	{
		// Track only outstanding backend work. The submitting stage covers inline completions.
		struct FStageRequest final : DerivedData::IRequest
		{
			FShaderBuildHandle Handle;
			bool Registered = false, Finished = false;
			auto Cancel() -> void override { Handle.RequestCancel(); Wait(); }
			auto Wait() -> void override { require(Handle.Wait() == EShaderBuildWaitResult::Completed); }
			auto SetPriority(DerivedData::ERequestPriority Value) -> void override
			{ Handle.SetPriority(static_cast<EShaderBuildPriority>(Value)); }
		};
	}

	struct FShaderCompilingManager::FMaterialShaderJobs : std::enable_shared_from_this<FShaderCompilingManager::FMaterialShaderJobs>
	{
		std::shared_ptr<FMaterialShaderMapCompilation> Compilation;
		IShaderBuildModule* Backend;
		std::vector<FGeneratedShaderCompileRequest> Inputs;
		std::chrono::steady_clock::time_point Begin;
		std::mutex Mutex;
		size_t Next = 0, Active = 0;
		bool Dispatching = false;

		auto Finish(size_t Index, FStageRequest& Request, FShaderCompilerResult Output) -> void
		{
			DerivedData::IRequestOwner& Owner = Compilation->Owner;
			DerivedData::FRequestBarrier Continuation(Owner, DerivedData::ERequestBarrierFlags::Priority);
			{
				std::lock_guard Lock(Mutex);
				Request.Finished = true;
				if (Request.Registered) Owner.End(&Request);
				try { Compilation->Accept(Index, std::move(Output), Active > 1 || Next < Inputs.size()); }
				catch (...)
				{
					Compilation->Diagnostics.push_back({.Message = "Material shader binding failed."});
				}
				--Active;
			}
			Dispatch();
		}

		auto Dispatch() -> void
		{
			std::unique_lock Lock(Mutex);
			if (Dispatching) return;
			Dispatching = true;
			while (!Compilation->Canceled && Next < Inputs.size() && Active < 2)
			{
				const size_t Index = Next++;
				++Active;
				Lock.unlock();
				auto Request = MakeRefCount<FStageRequest>();
				FShaderBuildRequestOptions Options{
					.Priority = static_cast<EShaderBuildPriority>(Compilation->Owner.GetPriority()),
					.IsCancelled = [Map = Compilation] { return Map->Canceled.load(); },
					.bInlineExecution = !IsTaskSchedulerRunning()};
				Request->Handle = Backend->CompileGenerated(std::move(Inputs[Index]), std::move(Options),
					[Self = shared_from_this(), Index, Request](FShaderCompilerResult Output) {
						Self->Finish(Index, *Request.GetReference(), std::move(Output));
					});
				Lock.lock();
				// Completion and registration race under the same lock.
				if (!Request->Finished)
				{
					DerivedData::IRequestOwner& Owner = Compilation->Owner;
					Owner.Begin(Request.GetReference());
					Request->Registered = true;
				}
			}
			if (Active) { Dispatching = false; return; }
			Compilation->Translation.CompileTime = std::chrono::duration<float>(std::chrono::steady_clock::now() - Begin).count();
			Compilation->Complete();
		}
	};

	auto FMaterialShaderMapCompilation::Start(const DMaterial& Source, FMaterialShaderMapInputs&& Inputs) -> void
	{
		try
		{
			auto Graph = BuildMaterialGraph(Source, Inputs.Environment, &Inputs.Layout->GraphRoots);
			if (!Graph.Diagnostics.empty())
			{
				Diagnostics = std::move(Graph.Diagnostics);
				return Complete();
			}
			Owner.LaunchTask("TranslateMaterial", [Self = shared_from_this(), Graph = std::move(Graph),
				Inputs = std::move(Inputs)]() mutable {
				try
				{
					if (Self->Canceled) return Self->Complete();
					Self->Compile(Graph, Inputs);
				}
				catch (...) { Self->Fail("Material translation failed."); }
			});
		}
		catch (...) { Fail("Material graph preparation failed."); }
	}

	auto FMaterialShaderMapCompilation::Compile(const MIR::FBuildResult& Input, FMaterialShaderMapInputs& Inputs) -> void
	{
		auto& Environment = Inputs.Environment;
		auto Prepared = PrepareMaterialProgram(Input, Environment, *Inputs.Layout);
		if (!Prepared) return Fail(std::move(Prepared.error()));

		Translation.Selection = std::move(Inputs.Layout);
		Translation.Dependencies = std::move(Environment.Dependencies);
		Translation.Target = Environment.Target;
		auto Built = BuildMaterialCompilationOutput(Translation, *Prepared, Environment);
		if (!Built) return Fail(std::move(Built.error()));
		if (Canceled) return Complete();
		const auto Begin = std::chrono::steady_clock::now();
		auto Pending = PrepareMaterialShaderJobs(Translation, Input.IR, Prepared->Evaluation);
		if (!Pending || Pending->empty()) return Fail(Pending ? "Empty material shader job set." : Pending.error());
		auto* Backend = IShaderBuildModule::Get();
		if (!Backend) return Fail("ShaderBuild module is unavailable.");

		auto Jobs = std::make_shared<FShaderCompilingManager::FMaterialShaderJobs>();
		Jobs->Compilation = shared_from_this();
		Jobs->Backend = Backend;
		Jobs->Inputs = std::move(*Pending);
		Jobs->Begin = Begin;
		Code.resize(Jobs->Inputs.size());
		Jobs->Dispatch();
	}

	auto FMaterialShaderMapCompilation::Fail(std::string Error) -> void
	{
		Diagnostics.push_back({.Message = std::move(Error)});
		Complete();
	}

	// Job callbacks are serialized by the dispatcher. Only published slots can be read by the game thread.
	auto FMaterialShaderMapCompilation::Accept(size_t Index, FShaderCompilerResult Output, bool MoreJobs) -> void
	{
		if (Output.Status == EShaderBuildStatus::Canceled) Canceled = true;
		if (Canceled) return;
		if (Output && Output.CompiledShaders.size() != 1)
			Output = FShaderCompilerResult::Failure("Expected one compiled shader per material job.");
		for (const auto& Diagnostic : Output.Errors)
		{
			if (Diagnostics.size() >= MaterialProgramMaxDiagnosticCount) break;
			Diagnostics.push_back({.Message = Diagnostic.GetErrorString()});
		}
		if (!Output) return;
		const auto& Product = Output.CompiledShaders.front();
		if (auto Bound = BindMaterialShaderOutput(Translation, Index, Product); !Bound)
		{
			Diagnostics.push_back({.Message = std::move(Bound.error())});
			return;
		}
		std::lock_guard Lock(FMaterialShaderMapRegistry::Mutex);
		Code[Index] = Product.GetShaderCode();
		if (MoreJobs && Translation.Output.bIncludeEditorPasses) QueueUpdate();
	}

	auto FMaterialShaderMapCompilation::QueueUpdate() -> void
	{
		if (Queued || Consumers.empty()) return;
		Queued = true;
		FShaderCompilingManager::Get().ShaderMapsToUpdate.push_back(CompilingId);
	}

	auto FMaterialShaderMapCompilation::Complete() -> void
	{
		std::lock_guard Lock(FMaterialShaderMapRegistry::Mutex);
		Finished = true;
		QueueUpdate();
	}

	auto FMaterialShaderMapCompilation::Assemble(std::span<const FShaderCode> Available, bool Final)
		-> std::shared_ptr<const FMaterialShaderMap>
	{
		if (Canceled || Available.empty()) return {};
		std::vector<FShaderCode> Stages;
		std::vector<uint32> Indices(Available.size(), INDEX_NONE_U32);
		for (size_t I = 0; I < Available.size(); ++I)
		{
			if (!Available[I]) continue;
			Indices[I] = static_cast<uint32>(Stages.size());
			Stages.push_back(Available[I]);
		}

		std::vector<FMaterialShaderRecord> Shaders;
		Shaders.reserve(Translation.Stages.size());
		for (auto& Stage : Translation.Stages)
		{
			const auto Index = Indices[Stage.Shader.ResourceIndex];
			if (Index == INDEX_NONE_U32) continue;
			auto& Shader = Shaders.emplace_back(Final ? std::move(Stage.Shader) : Stage.Shader);
			Shader.ResourceIndex = Index;
		}
		// Each record comes from a distinct selected variant, even when jobs share code.
		const bool CompleteSet = Shaders.size() == Translation.Selection->Entries.size();
		if (Shaders.empty() || (!Translation.Output.bIncludeEditorPasses && !CompleteSet)) return {};

		auto Map = std::shared_ptr<FMaterialShaderMap>(new FMaterialShaderMap);
		Map->ShaderMapId = ShaderMapId;
		Map->bIsComplete = CompleteSet;
		Map->UniformProgram = Translation.UniformProgram;
		Map->CompilationOutput = Final ? std::move(Translation.Output) : Translation.Output;
		Map->Dependencies = Final ? std::move(Translation.Dependencies) : Translation.Dependencies;
		Map->Target = Translation.Target;
		if (Final) Map->CompileTime = Translation.CompileTime;
		if (auto Built = Map->Finalize(std::move(Shaders), std::move(Stages), nullptr); !Built)
		{
			if (Final) Diagnostics.push_back({.Message = std::move(Built.error())});
			return {};
		}
		return Map;
	}
}
#endif
