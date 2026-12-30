#include "Shader/GlobalShaderCompilation.h"
#include "Shader/GlobalShader.h"
#include "Shader/ShaderData.h"
#if DURIN_WITH_EDITOR
#include "Shader/ShaderCompilingManager.h"
#endif

namespace Durin
{
	void CompileGlobalShaderMap()
	{
		const auto Profile = GetShaderDataDomain() == EShaderDataDomain::Cooked
			? EShaderTargetProfile::Game : EShaderTargetProfile::EditorValidation;
		const auto Requests = GetRegisteredShaderRuntimeRequests(Profile, EShaderRuntimeRequestCategory::GlobalSet);
#if DURIN_WITH_EDITOR
		FGlobalShaderMap::Compile(Requests, [](const FShaderCompileOptions& Options, FShaderBuildCompletion Complete) {
			return FShaderCompilingManager::Get().SubmitMounted(Options.VirtualShaderPath, Options,
				EShaderBuildPriority::High, std::move(Complete));
		});
#else
		FGlobalShaderMap::Compile(Requests);
#endif
	}
}
