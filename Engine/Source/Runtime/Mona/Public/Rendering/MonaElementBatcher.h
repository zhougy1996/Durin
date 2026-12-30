#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Rendering/MonaArtworkAtlas.h"
#include "Rendering/MonaSurfaceSubmission.h"

namespace Durin { class FMonaWidgetRoot; }

namespace Durin::Mona
{
	struct FMonaCachedFastPathRenderingData;

	class FMonaElementBatcher
	{
	public:
		// One batcher per surface. Only immutable root publications may enter this path.
		MONA_API auto AddCachedElements(const std::shared_ptr<const FMonaWindowElementList>& Elements,
			FVector2f Logical, FVector2f Pixels, const FMonaWidgetRoot* Root = nullptr) -> FMonaSurfaceSubmission;

		// Expand a shaped draw into visible raster regions on the font session's UI thread.
		MONA_API static auto ResolveShapedText(const FMonaDrawElement& Element, FMonaWindowElementList& Out) -> void;

		// Stateless full compilation for unretained lists and differential checks.
		MONA_API static auto AddElements(const FMonaWindowElementList& Elements, FVector2f Logical, FVector2f Pixels,
			FArtworkAtlas* Atlas = nullptr) -> FMonaSurfaceSubmission;

	private:
		FArtworkAtlas Atlas;
		std::weak_ptr<const FMonaWindowElementList> Publication;
		std::shared_ptr<const FMonaCachedFastPathRenderingData> Cached;
	};
}
