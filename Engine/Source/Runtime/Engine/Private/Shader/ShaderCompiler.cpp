#include "Shader/ShaderCompiler.h"
#include "Shader/GlobalShader.h"
#include "Shader/ShaderData.h"
#include "RenderingThread.h"
#if DURIN_WITH_EDITOR
#include "Shader/ShaderCompilingManager.h"
#endif

namespace Durin
{
	void CompileGlobalShaderMap()
	{
		const bool Cooked = GetShaderDataDomain() == EShaderDataDomain::Cooked;
		const auto Profile = Cooked ? EShaderTargetProfile::Game : EShaderTargetProfile::EditorValidation;
		const auto Requests = GetRegisteredShaderRuntimeRequests(Profile, EShaderRuntimeRequestCategory::GlobalSet);
		if (const auto Duplicate = std::ranges::adjacent_find(Requests, {}, &FShaderRuntimeRequest::Name);
			Duplicate != Requests.end())
		{
			DURIN_ERROR("Global shader set '{}' is registered more than once.", Duplicate->Name);
			return;
		}
#if DURIN_WITH_EDITOR
		if (!Cooked) return FShaderCompilingManager::Get().CompileGlobalShaders(Requests);
#endif
		FGlobalShaderMap::FSections Sections;
		for (const auto& Request : Requests)
		{
			std::vector<const FShaderType*> Types;
			auto Section = std::make_shared<FShaderMapBase>();
			auto Result = GetShaderRuntimeRequestBuildTypes(Request, Types);
			if (Result) Result = LoadCookedShaderRuntimeRequest(Request.Name, Types, *Section);
			if (!Result)
			{
				DURIN_ERROR("Global shader set '{}' failed: {}", Request.Name, Result.error());
				return;
			}
			for (const auto* Type : Types) Sections.try_emplace(Type, Section);
		}
		EnqueueRenderCommand("LoadGlobalShaders", [Sections = std::move(Sections)](FRHICommandListImmediate&) mutable {
			auto& Map = GetGlobalShaderMap();
			Map.EndUpdate_RenderThread(Map.BeginUpdate_RenderThread(), std::move(Sections));
		});
	}
}
