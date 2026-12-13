#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "Misc/Build.h"
#if DURIN_WITH_EDITOR
#include "DerivedDataBuildDefinition.h"
#include "Asset/PreparedBuild.h"
#include "Texture2DSharedOutput.h"
#include "TexturePlatformSharedOutput.h"

#include "Texture/Texture2DBuild.h"
#include "Texture/TextureCubeBuildTypes.h"
#include "Texture/TextureSource.h"
#include "Texture/TextureDerivedData.h"
#include "Texture/VolumeTextureBuild.h"
#include "TextureDerivedDataKey.h"

namespace Durin::TexturePrivate
{
	// Admit a maximum-sized product with headroom for metadata and retained backing capacity.
	inline constexpr DerivedData::FCacheDispatchLimits TextureCacheDispatchLimits{
		.MaximumRetainedBytes = MaximumTexturePayloadBytes + DerivedData::FCacheDispatchLimits{}.MaximumRetainedBytes,
	};

	ENGINE_API auto MakeTextureSourceInputReference(FXxHash128 SourceIdentity, ETextureSourceKind Kind)
		-> DerivedData::FBuildInputReference;
	auto MatchesTextureSourceInputFormat(const DerivedData::FBuildInputReference& Input, ETextureSourceKind Kind) -> bool;

	ENGINE_API auto MakeTexture2DBuildFunction()
		-> std::shared_ptr<const DerivedData::IBuildFunction>;
	ENGINE_API auto MakeTexture2DInputResolver(const FTextureSource& Source)
		-> std::shared_ptr<const DerivedData::IBuildInputResolver>;
	ENGINE_API auto MakeTexture2DSessionDefinition(const FTexture2DBuildKeyInput& Input)
		-> std::expected<DerivedData::FBuildDefinition, DerivedData::FBuildDefinitionError>;
	ENGINE_API auto MakeTexture2DSessionDefinition(const FTexture2DBuildRequest& Request)
		-> std::expected<DerivedData::FBuildDefinition, DerivedData::FBuildDefinitionError>;

	ENGINE_API auto MakeTextureCubeBuildFunction() -> std::shared_ptr<const DerivedData::IBuildFunction>;
	ENGINE_API auto MakeTextureCubeInputResolver(const FTextureSource& Source, const FTextureCubeCanonicalBuildInput* Prepared)
		-> std::shared_ptr<const DerivedData::IBuildInputResolver>;
	ENGINE_API auto MakeTextureCubeSessionDefinition(const FTextureCubeBuildKeyInput& Input)
		-> std::expected<DerivedData::FBuildDefinition, DerivedData::FBuildDefinitionError>;

	ENGINE_API auto MakeVolumeTextureBuildFunction() -> std::shared_ptr<const DerivedData::IBuildFunction>;
	ENGINE_API auto MakeVolumeTextureInputResolver(const FTextureSource& Source) -> std::shared_ptr<const DerivedData::IBuildInputResolver>;
	ENGINE_API auto MakeVolumeTextureSessionDefinition(const FVolumeTextureBuildKeyInput& Input)
		-> std::expected<DerivedData::FBuildDefinition, DerivedData::FBuildDefinitionError>;
	ENGINE_API auto MakeVolumeTextureSessionDefinition(const FVolumeTextureBuildRequest& Request)
		-> std::expected<DerivedData::FBuildDefinition, DerivedData::FBuildDefinitionError>;

	// Layout descriptors borrow values from the immutable output in the same completion.
	using FTextureLayout = std::variant<FTexture2DOutputLayout, FTexturePlatformOutputLayout>;
	using FTextureBuildCompletion = AssetPrivate::TPreparedBuild<FTextureLayout>;

	auto ShutdownBuildSessions() -> void;
	auto BuildAsync(DerivedData::FBuildDefinition Definition,
		std::shared_ptr<const DerivedData::IBuildInputResolver> Resolver,
		DerivedData::IRequestOwner& Owner,
		FTextureBuildCompletion::FCallback Completion,
		DerivedData::FBuildPolicy Policy = {}) -> void;
	ENGINE_API auto Build(DerivedData::FBuildDefinition Definition,
		std::shared_ptr<const DerivedData::IBuildInputResolver> Resolver,
		DerivedData::FBuildPolicy Policy = {}, DerivedData::FRequestOwner* RequestOwner = nullptr)
			-> FTextureBuildCompletion;
}
#endif
