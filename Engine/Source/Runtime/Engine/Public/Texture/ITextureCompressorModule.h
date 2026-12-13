#pragma once

#include "CoreMinimal.h"
#include "Texture/Texture2DData.h"

#include "Misc/Build.h"
#if DURIN_WITH_EDITORONLY_DATA

#include "Modules/ModuleManager.h"
#include "Texture/Texture2DBuildTypes.h"
#include "Texture/TextureCubeBuildTypes.h"
#include "Texture/VolumeTextureBuildTypes.h"
#include "Texture/TextureBuildOperation.h"

namespace Durin
{
	enum class ETextureBuildKind : uint8 { Texture2D, TextureCube, VolumeTexture };

	// Fixed Developer module contract. Builds return detached CPU values only.
	class ITextureCompressorModule : public IModuleInterface
	{
	public:
		ENGINE_API auto StartupModule() -> void override;
		ENGINE_API auto ShutdownModule() -> void override;
		// Borrow the active implementation. Consumers drain work before editor shutdown.
		ENGINE_API static auto Get() -> ITextureCompressorModule*;
		// Nonzero opaque identity combining implementation, algorithm, and dependency versions.
		// Each kind has an independent identity, immutable for the editor lifetime; compare only for equality.
		// Unsupported kinds return zero.
		virtual auto GetBuildVersion(ETextureBuildKind TextureKind) const -> uint64 = 0;
		// Synchronous construction returns an owned diagnostic on failure.
		virtual auto BuildTexture2D(const FTexture2DBuildInput& Request)
			-> std::expected<FTexturePlatformData, std::string> = 0;
		virtual auto NormalizeTextureCube(const FTextureCubeNormalizeRequest& Request)
			-> std::expected<FTextureCubeCanonicalBuildInput, FTextureBuildOperationError> = 0;
		// Synchronous construction returns an owned diagnostic on failure.
		virtual auto BuildTextureCube(const FTextureCubeBuildInput& Request)
			-> std::expected<FTextureCubePlatformData, std::string> = 0;
		// Synchronous construction returns an owned diagnostic on failure.
		virtual auto BuildVolumeTexture(const FVolumeTextureBuildInput& Request)
			-> std::expected<FVolumeTexturePlatformData, std::string> = 0;
	};
}

#endif
