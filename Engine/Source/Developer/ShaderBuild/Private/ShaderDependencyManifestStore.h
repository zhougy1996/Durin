#pragma once

#include "CoreMinimal.h"

#include "Misc/FileFingerprintCache.h"
#include "Misc/FilePath.h"

namespace Durin
{
	// Records one portable dependency identity beside its machine-local fingerprint.
	struct FShaderPortableDependency
	{
		std::string VirtualPath;
		FXxHash64 ContentHash{};

		auto operator==(const FShaderPortableDependency&) const -> bool = default;
	};

	// Combines a portable source-tree identity with machine-local validation facts.
	struct FShaderMetaData
	{
		FXxHash128 SourceTreeSignature{};
		std::vector<FFileFingerprint> Dependencies;
		std::vector<FShaderPortableDependency> PortableDependencies;
	};

	// Addresses a local dependency manifest before its source-tree signature is known.
	struct FShaderDependencyKey
	{
		FXxHash128 Value{};
	};

	// Identifies one portable shader variant before requested outputs are appended.
	struct FShaderVariantKey
	{
		FXxHash128 Value{};
	};

	// Persists machine-local dependency fingerprints; compiled output is not owned here.
	class FShaderDependencyManifestStore
	{
	public:
		static auto MakePath(std::string_view VirtualShaderPath, const FShaderDependencyKey& DependencyKey) -> FFilePath;
		auto Load(const FFilePath& Path, FShaderMetaData& OutMetaData) -> bool;
		auto Save(const FFilePath& Path, const FShaderMetaData& MetaData) -> bool;
	};
}
