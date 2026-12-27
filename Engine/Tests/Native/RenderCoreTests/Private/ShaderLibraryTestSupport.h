#pragma once

#include "Misc/FileHelper.h"
#include "NativeTestSupport.h"
#include "Shader/ShaderCookedLibrary.h"

namespace Durin::Testing
{
	inline auto MakeLibraryRequest(std::string Name = "Tests.Primary")
		-> FShaderRuntimeRequest
	{
		return {
			.TargetPlatform = EShaderTargetPlatform::Win64,
			.TargetProfile = EShaderTargetProfile::Game,
			.Category = EShaderRuntimeRequestCategory::GlobalSet,
			.Owner = "RenderCoreTests",
			.Name = std::move(Name),
			.Members = {
				{"FTestFragment", "FragmentMain",
					EShaderFrequency::Fragment},
				{"FTestVertex", "VertexMain", EShaderFrequency::Vertex},
			},
		};
	}

	inline auto OpenShaderLibrary(FByteView Bytes, EShaderTargetPlatform Platform, EShaderTargetProfile Profile,
		std::span<const FShaderRuntimeRequest> Requests, FShaderCookedLibrary& Library) -> FShaderOperationResult
	{
		static std::atomic<uint32> Serial{0};
		const auto Path = GetTestWorkDirectory() / std::format("ShaderTest{}.dslb", Serial++);
		if (!FFileHelper::SaveArrayToFile(Bytes, Path)) return std::unexpected("Cannot write test shader library.");
		return FShaderCookedLibrary::Open(Path, Platform, Profile, Requests, Library);
	}
}
