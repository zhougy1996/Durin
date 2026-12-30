#pragma once
#include "CoreMinimal.h"
#include "Shader/ShaderCompilerCore.h"
#include "DerivedDataBuildOutput.h"

namespace Durin
{
	// Accessed under the compile job table lock.
	class FShaderOutputCache
	{
	public:
		auto Find(FXxHash128 Key, uint64 MaximumOutputBytes) -> std::optional<FShaderCompilerResult>;
		auto Store(FXxHash128 Key, const FShaderCompilerResult& Output, const DerivedData::FBuildOutput& Product) -> void;
	private:
		struct FEntry
		{
			FShaderCompilerResult Output;
			DerivedData::FBuildOutput Product;
			std::list<FXxHash128>::iterator Recency;
			uint64 Bytes = 0;
		};
		std::list<FXxHash128> Recency;
		std::unordered_map<FXxHash128, FEntry> Entries;
		uint64 BytesRetained = 0;
	};
}
