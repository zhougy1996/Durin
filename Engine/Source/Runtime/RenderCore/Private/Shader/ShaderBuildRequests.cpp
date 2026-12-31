#if DURIN_WITH_EDITOR
#include "Shader/IShaderBuildModule.h"

namespace Durin
{
	auto IShaderBuildModule::Get() -> IShaderBuildModule*
	{
		return static_cast<IShaderBuildModule*>(FModuleManager::Get().GetModule("ShaderBuild"));
	}

	auto GetShaderCookInputIdentity(std::string& OutIdentity, const std::function<bool()>& IsCancelled) -> FShaderCompletion
	{
		if (auto* Module = IShaderBuildModule::Get()) return Module->GetCookInputIdentity(OutIdentity, IsCancelled);
		OutIdentity.clear();
		return std::unexpected(std::string("ShaderBuild module is unavailable."));
	}

	auto CompileCookedShaderMaps(EShaderTargetPlatform Platform, EShaderTargetProfile Profile,
		const std::function<bool()>& IsCancelled) -> FShaderCompletion
	{
		auto* Module = IShaderBuildModule::Get();
		if (!Module) return FShaderCompletion::Failure("ShaderBuild module is unavailable.");
		return Module->CompileLibraryShaders(Platform, Profile, FShaderLibraryCooker::AddShaderMap, {}, IsCancelled);
	}
}
#endif
