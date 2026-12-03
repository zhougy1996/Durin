#pragma once
#include "CoreMinimal.h"
#include "Shader/ShaderCompilerCore.h"
#include "DerivedDataBuildOutput.h"

namespace Durin
{
	class FShaderOutputCache
	{
	public:
		auto Find(FXxHash128 Key, uint64 MaximumOutputBytes) -> std::optional<FShaderCompilerOutput>;
		auto Store(FXxHash128 Key, const FShaderCompilerOutput& Output, const DerivedData::FBuildOutput& Product) -> void;
		auto Count() const -> size_t;
	private:
		struct FEntry
		{
			FShaderCompilerOutput Output;
			DerivedData::FBuildOutput Product;
			std::list<FXxHash128>::iterator Recency;
			uint64 Bytes = 0;
		};
		mutable std::mutex Mutex;
		std::list<FXxHash128> Recency;
		std::unordered_map<FXxHash128, FEntry> Entries;
		uint64 BytesRetained = 0;
	};
}
