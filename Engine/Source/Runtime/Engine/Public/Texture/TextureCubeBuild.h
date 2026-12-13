#pragma once

#include "CoreMinimal.h"
#include "Asset/CookedAsset.h"
#include "Misc/Build.h"
#if DURIN_WITH_EDITORONLY_DATA

#include "Texture/TextureBuildOperation.h"

#include "EngineAPI.h"
#include "Texture/TextureCubeBuildTypes.h"
#include "Texture/TextureCube.h"

namespace Durin::DerivedData { class FRequestOwner; }

namespace Durin
{
	// Synchronous source views and cache policy. No borrowed faces escape the call.
	struct FTextureCubeBuildRequest
	{
		FTextureCubePixels Input;
		ECookTargetPlatform TargetPlatform = GetHostCookPlatform();
		ECookTargetProfile TargetProfile = ECookTargetProfile::Game;
		bool bPersistDerivedData = true;
		DerivedData::FRequestOwner* RequestOwner = nullptr;
	};

	ENGINE_API auto BuildTextureCubeDetached(const FTextureCubeBuildRequest& Request)
		-> std::expected<FTextureCubePlatformData, FTextureBuildOperationError>;

}

#endif
