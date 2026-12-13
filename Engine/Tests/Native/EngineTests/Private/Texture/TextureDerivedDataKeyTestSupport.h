#pragma once

#include "CoreMinimal.h"
#include "Asset/DerivedDataCacheKeyProxy.h"
#include "Runtime/Engine/Private/Texture/TextureDerivedDataBuild.h"
#include "Texture/TextureSource.h"
#include "../DerivedDataBuildTestSupport.h"

namespace Durin::Testing
{
	struct FTextureActionVersionOverrides
	{
		std::optional<uint32> FunctionVersion;
		std::optional<uint32> OutputSchemaVersion;
	};

	inline auto CreateTextureAction(
		const std::expected<DerivedData::FBuildDefinition, DerivedData::FBuildDefinitionError>& Definition,
		ETextureBuildKind Kind, FXxHash128 SourceIdentity, ETextureSourceKind SourceKind, FTextureActionVersionOverrides Versions,
		ETextureSourceFormat Format = ETextureSourceFormat::Invalid)
		-> std::expected<DerivedData::FBuildAction, std::string>
	{
		if (!Definition) return std::unexpected("Invalid texture build definition.");
		auto Descriptor = GetTextureBuildDescriptor(Kind);
		Descriptor.Version = Versions.FunctionVersion.value_or(Descriptor.Version);
		Descriptor.OutputSchema = Versions.OutputSchemaVersion.value_or(Descriptor.OutputSchema);
		const std::array Identities{TexturePrivate::MakeTextureSourceInputReference(SourceIdentity, SourceKind, Format)};
		return CreateFixtureBuildAction(*Definition, std::move(Descriptor), Identities);
	}

	inline auto MakeTexture2DBuildAction(const FTexture2DBuildKeyInput& Input, FTextureActionVersionOverrides Versions = {})
		-> std::expected<DerivedData::FBuildAction, std::string>
	{
		if (!Input.IsValid()) return std::unexpected("Invalid Texture2D build definition.");
		return CreateTextureAction(TexturePrivate::MakeTexture2DSessionDefinition(Input), ETextureBuildKind::Texture2D,
			Input.SourceIdentity, ETextureSourceKind::Texture2D, Versions);
	}

	inline auto MakeTextureCubeBuildAction(const FTextureCubeBuildKeyInput& Input, FTextureActionVersionOverrides Versions = {})
		-> std::expected<DerivedData::FBuildAction, std::string>
	{
		const bool Panorama = Input.SourceLayout == ETextureCubeBuildSourceLayout::EquirectangularPanorama;
		return CreateTextureAction(TexturePrivate::MakeTextureCubeSessionDefinition(Input), ETextureBuildKind::TextureCube,
			Input.CanonicalSourceIdentity, Panorama ? ETextureSourceKind::LongLatCube : ETextureSourceKind::TextureCube, Versions, Input.SourceFormat);
	}

	inline auto MakeVolumeTextureBuildAction(const FVolumeTextureBuildKeyInput& Input, FTextureActionVersionOverrides Versions = {})
		-> std::expected<DerivedData::FBuildAction, std::string>
	{
		return CreateTextureAction(TexturePrivate::MakeVolumeTextureSessionDefinition(Input), ETextureBuildKind::VolumeTexture,
			Input.CanonicalSourceIdentity, ETextureSourceKind::Volume, Versions);
	}

	inline auto BuildTexture2DDerivedDataKey(const FTexture2DBuildKeyInput& Input) -> FCacheKeyProxy
	{
		const auto Action = MakeTexture2DBuildAction(Input);
		return Action ? FCacheKeyProxy(Action->GetKey()) : FCacheKeyProxy{};
	}

	inline auto BuildTextureCubeDerivedDataKey(const FTextureCubeBuildKeyInput& Input, std::string& Error) -> FCacheKeyProxy
	{
		const auto Action = MakeTextureCubeBuildAction(Input);
		Error = Action ? "" : "Invalid TextureCube build definition.";
		return Action ? FCacheKeyProxy(Action->GetKey()) : FCacheKeyProxy{};
	}

	inline auto BuildVolumeTextureDerivedDataKey(const FVolumeTextureBuildKeyInput& Input, std::string& Error) -> FCacheKeyProxy
	{
		const auto Action = MakeVolumeTextureBuildAction(Input);
		Error = Action ? "" : "Invalid volume texture build definition.";
		return Action ? FCacheKeyProxy(Action->GetKey()) : FCacheKeyProxy{};
	}
}
