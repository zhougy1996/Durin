#pragma once

#include "CoreMinimal.h"
#include "AssetForge/Builtins/Texture2DImport.h"

namespace Durin::AssetForge::Builtins
{
	inline constexpr std::string_view Texture2DFileFormats[] = {"png", "jpg", "jpeg", "bmp", "tga", "dds"};

	auto ResolveDDSSettings(const FTextureSource& Source, FTexture2DBuildSettings Settings) -> FTexture2DBuildSettings;
}
