#pragma once

#include "CoreMinimal.h"

#include "Misc/Build.h"
#if DURIN_WITH_EDITORONLY_DATA
#if DURIN_WITH_EDITOR
#include "Asset/PreparedBuild.h"
#endif

namespace Durin
{
	enum class ETextureBuildFailure
	{
		InvalidInput,
		BuildFailed,
		Unavailable,
		InvalidBuilderOutput,
		Canceled
	};
	enum class ETextureBuildStage
	{
		Module,
		Normalize,
		Build
	};

	// Build failure context. Diagnostics are presented once by the owning operation.
	struct [[nodiscard]] FTextureBuildError
	{
		ETextureBuildFailure Code = ETextureBuildFailure::BuildFailed;
		ETextureBuildStage Stage = ETextureBuildStage::Module;
		std::string Diagnostic;
	};

#if DURIN_WITH_EDITOR
	namespace TexturePrivate
	{
		struct FTextureLayout;
		using FTextureBuildCompletion = AssetPrivate::TPreparedBuild<FTextureLayout>;

		// Admission failures use the same completion channel as DDC failures.
		auto FailedBuild(std::string Diagnostic) -> FTextureBuildCompletion;
		auto CanceledBuild() -> FTextureBuildCompletion;
		auto GetBuildDiagnostic(const FTextureBuildCompletion& Build) -> std::string;
		auto GetBuildError(const FTextureBuildCompletion& Build) -> FTextureBuildError;
	}
#endif
} // namespace Durin

#endif
