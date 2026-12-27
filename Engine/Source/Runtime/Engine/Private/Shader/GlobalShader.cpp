#include "Shader/GlobalShader.h"
#if DURIN_WITH_EDITOR
#include "Shader/ShaderCompilingManager.h"
#include "Shader/ShaderBuildRequest.h"
#endif
#include "Shader/ShaderData.h"

#include "RenderingThread.h"

namespace Durin
{
	namespace
	{
		class FGlobalShaderTypeRegistry
		{
		public:
			auto Register(const FGlobalShaderType* Type) -> void
			{
				check(Type);
				const auto It = std::ranges::find_if(Types, [Type](const auto* Existing) {
					return Existing->GetFName() == Type->GetFName();
				});
				checkf(It == Types.end(), "Duplicate global shader implementation: {}", Type->GetName());
				Types.push_back(Type);
			}

			auto GetTypes() const -> const std::vector<const FGlobalShaderType*>&
			{
				return Types;
			}

		private:
			std::vector<const FGlobalShaderType*> Types;
		};

		auto GetGlobalShaderTypeRegistry() -> FGlobalShaderTypeRegistry&
		{
			static FGlobalShaderTypeRegistry Registry;
			return Registry;
		}

	} // namespace

	FGlobalShaderSetRegistration::FGlobalShaderSetRegistration(
		std::string_view Owner,
		std::string_view Name,
		EShaderRequestEligibility Eligibility,
		std::initializer_list<const FGlobalShaderType*> Types)
	{
		FShaderRuntimeRequest Request;
		Request.Category = EShaderRuntimeRequestCategory::GlobalSet;
		Request.Owner = Owner;
		Request.Name = Name;
		std::vector<const FShaderType*> BaseTypes(Types.begin(), Types.end());
		FShaderOperationResult Error;
		Error = RegisterShaderRuntimeRequest(
			std::move(Request), Eligibility, Registration, BaseTypes);
		requiref(Registration.IsValid(),
			"Global Shader set registration failed for '{}': {}", Name, std::string(Error.error()));
	}

	FGlobalShaderType::FGlobalShaderType(
		std::string_view InName,
		std::string_view InVirtualShaderPath,
		EShaderFrequency InFrequency,
		std::string_view InEntryPoint,
		FShaderFactoryFunction InFactory,
		FShaderTypeCallbacks InTypeCallbacks,
		const FShaderParametersMetadata* InParametersMetadata)
		: FShaderType(
			InName, InVirtualShaderPath, InFrequency, InEntryPoint, {}, InFactory,
			InTypeCallbacks,
			InParametersMetadata, EShaderTypeCategory::Global)
	{
		GetGlobalShaderTypeRegistry().Register(this);
	}

	auto FGlobalShaderType::GetTypeList()
		-> const std::vector<const FGlobalShaderType*>&
	{
		return GetGlobalShaderTypeRegistry().GetTypes();
	}

	struct FGlobalShaderMap::FCompilation
	{
		struct FSection
		{
			std::string Name;
			std::string Error;
			std::vector<const FShaderType*> Types;
			std::shared_ptr<FShaderMapBase> Map = std::make_shared<FShaderMapBase>();
#if DURIN_WITH_EDITOR
			FShaderCompileOptions Options{GetRuntimeShaderTarget()};
			std::shared_ptr<FShaderCompilerResult> Output;
			FShaderBuildHandle Job;

			auto BeginCompilation() -> FShaderOperationResult
			{
				if (auto Result = BuildShaderMapCompileOptions(Types, Options); !Result) return Result;
				for (const auto* Type : Types)
					Type->ModifyCompilationEnvironment({Type, Type->GetVirtualShaderPath(), Type->GetEntryPoint(),
						Type->GetFrequency(), Options.Target}, Options);
				auto& Manager = FShaderCompilingManager::Get();
				Output = std::make_shared<FShaderCompilerResult>();
				Job = Manager.PrepareJobs(Options.VirtualShaderPath, Options, {.Priority = EShaderBuildPriority::High},
					[Dest = Output](FShaderCompilerResult Result) { *Dest = std::move(Result); });
				Manager.SubmitJobs(Job);
				return {};
			}
#endif
		};
		std::vector<FSection> Sections;
	};

	void CompileGlobalShaderMap()
	{
		auto Batch = std::make_shared<FGlobalShaderMap::FCompilation>();
		const bool bCooked = GetShaderDataDomain() == EShaderDataDomain::Cooked;
		const auto Profile = bCooked ? EShaderTargetProfile::Game : EShaderTargetProfile::EditorValidation;
		const auto Requests = GetRegisteredShaderRuntimeRequests(Profile, EShaderRuntimeRequestCategory::GlobalSet);
		if (const auto Duplicate = std::ranges::adjacent_find(Requests, {}, &FShaderRuntimeRequest::Name);
			Duplicate != Requests.end())
		{
			DURIN_ERROR("Global shader set '{}' is registered more than once.", Duplicate->Name);
			return;
		}
		for (const auto& Request : Requests)
		{
			auto& Section = Batch->Sections.emplace_back();
			Section.Name = Request.Name;
			auto Result = GetShaderRuntimeRequestBuildTypes(Request, Section.Types);
			if (Result)
			{
#if DURIN_WITH_EDITOR
				if (!bCooked) Result = Section.BeginCompilation();
				else
#endif
					Result = LoadCookedShaderRuntimeRequest(Section.Name, Section.Types, *Section.Map);
			}
			if (!Result) Section.Error = std::move(Result.error());
		}
		auto Publish = [Batch](FRHICommandListImmediate&) {
			auto& Map = GetGlobalShaderMap();
			if (!Map.PendingCompilation) ++Map.PublicationRevision;
			Map.PendingCompilation = Batch;
			Map.ProcessCompilationResults_RenderThread();
		};
#if DURIN_WITH_EDITOR
		if (!IsInRenderingThread())
			for (const auto& Section : Batch->Sections)
				if (!Section.Job.IsComplete()) require(Section.Job.Wait() == EShaderBuildWaitResult::Completed);
#endif
		EnqueueRenderCommand("PublishGlobalShaders", std::move(Publish));
	}

	auto FGlobalShaderMap::ProcessCompilationResults_RenderThread() -> bool
	{
		if (!PendingCompilation) return false;
#if DURIN_WITH_EDITOR
		for (const auto& Section : PendingCompilation->Sections)
			if (!Section.Job.IsComplete()) return false;
#endif
		auto Batch = std::move(PendingCompilation);
		decltype(PublishedShaders) Shaders;
		for (const auto& Section : Batch->Sections)
		{
			if (!Section.Error.empty())
			{
				DURIN_ERROR("Global shader set '{}' failed: {}", Section.Name, Section.Error);
				++PublicationRevision;
				return false;
			}
#if DURIN_WITH_EDITOR
			if (Section.Output)
			{
				const auto& Output = *Section.Output;
				if (!Output)
				{
					if (Output.Status == EShaderBuildStatus::Error)
						DURIN_ERROR("Global shader set '{}' failed: {}", Section.Name, FormatShaderCompilerErrors(Output.Errors));
					++PublicationRevision;
					return false;
				}
				if (auto Result = Section.Map->Initialize(Section.Types, Output, Section.Options.Target); !Result)
				{
					DURIN_ERROR("Global shader set '{}' failed: {}", Section.Name, Result.error());
					++PublicationRevision;
					return false;
				}
			}
#endif
			for (const auto* Type : Section.Types)
				Shaders.try_emplace(Type, Section.Map);
		}
		PublishedShaders.swap(Shaders);
		++PublicationRevision;
		return true;
	}

	auto FGlobalShaderMap::FindSection(const FGlobalShaderType& Type) const -> std::shared_ptr<FShaderMapBase>
	{
		const auto Found = PublishedShaders.find(&Type);
		return Found != PublishedShaders.end() ? Found->second : nullptr;
	}

	auto FGlobalShaderMap::Shutdown_RenderThread() -> void
	{
		PublicationRevision += PendingCompilation ? 1 : 2;
		PendingCompilation.reset();
		PublishedShaders.clear();

	}

	auto GetGlobalShaderMap() -> FGlobalShaderMap&
	{
		static FGlobalShaderMap Map;
		return Map;
	}

} // namespace Durin
