#pragma once

#include "CoreMinimal.h"

#include "Texture/Texture.h"
#if DURIN_WITH_EDITORONLY_DATA
#include "Templates/MoveOnlyFunction.h"
#include "TextureBuildOutcome.h"
#endif

namespace Durin
{
	namespace DerivedData { class IRequestOwner; }
#if DURIN_WITH_EDITORONLY_DATA
	// A worker assembles detached platform data. Only the game thread invokes Apply.
	using FApplyTexturePlatformData = TMoveOnlyFunction<void(DTexture&)>;

	struct FTexturePlatformCacheInput
	{
		virtual ~FTexturePlatformCacheInput() = default;
		FTextureSource Source;
		uint64 EstimatedBytes = 0;
#if DURIN_WITH_EDITOR
		virtual auto Dispatch(DerivedData::IRequestOwner& Owner, const std::function<bool()>& ShouldCancel,
			TexturePrivate::FTextureBuildCompletion::FCallback Completion) const -> void = 0;
		virtual auto Assemble(const TexturePrivate::FTextureLayout& Layout) const -> FApplyTexturePlatformData = 0;
#endif
	};

	auto SubmitTexturePlatformCache(DTexture& Texture,
		std::shared_ptr<const FTexturePlatformCacheInput> Input) -> bool;
#endif

	auto HasPendingTextureCompilation(const DTexture& Texture) -> bool;
	auto FinishTextureCompilation(DTexture& Texture, double TimeoutSeconds) -> bool;
}
