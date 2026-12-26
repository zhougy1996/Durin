#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "Misc/Build.h"
#if DURIN_WITH_EDITOR
#include "DerivedDataBuildDefinition.h"
#include "TextureBuildOutcome.h"
#include "Texture2DBuildDiagnostics.h"
#include "TextureOutputLayout.h"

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

	ENGINE_API auto MakeTextureSourceInputReference(FXxHash128 SourceIdentity, ETextureSourceKind Kind,
		ETextureSourceFormat Format = ETextureSourceFormat::Invalid)
		-> DerivedData::FBuildInputReference;
	auto MatchesTextureSourceInputFormat(const DerivedData::FBuildInputReference& Input, ETextureSourceKind Kind,
		ETextureSourceFormat Format = ETextureSourceFormat::Invalid) -> bool;

	ENGINE_API auto MakeTexture2DBuildFunction()
		-> std::shared_ptr<const DerivedData::IBuildFunction>;
	auto MakeTexture2DInputResolver(const FTextureSource& Source, FSharedByteBuffer RetainedDDS)
		-> std::shared_ptr<const DerivedData::IBuildInputResolver>;
	ENGINE_API auto MakeTexture2DSessionDefinition(const FTexture2DBuildKeyInput& Input)
		-> std::expected<DerivedData::FBuildDefinition, DerivedData::FBuildDefinitionError>;
	// Both parts must describe the same verified snapshot, including on asynchronous cache misses.
	struct FPreparedTexture2DBuild
	{
		DerivedData::FBuildDefinition Definition;
		std::shared_ptr<const DerivedData::IBuildInputResolver> Resolver;
	};
	ENGINE_API auto PrepareTexture2DBuild(const FTexture2DBuildRequest& Request)
		-> std::expected<FPreparedTexture2DBuild, FTexture2DBuildError>;

	// Cube and volume recipes share one packed value per mip, in numeric order.
	auto MakeSlicedTextureResolver(const FTextureSource& Source) -> std::shared_ptr<const DerivedData::IBuildInputResolver>;
	auto ReadSlicedTextureMips(const DerivedData::FBuildInput& Input, uint32 MaxAxis)
		-> std::vector<FSharedByteBuffer>;

	ENGINE_API auto MakeTextureCubeBuildFunction() -> std::shared_ptr<const DerivedData::IBuildFunction>;
	ENGINE_API auto MakeTextureCubeInputResolver(const FTextureSource& Source)
		-> std::shared_ptr<const DerivedData::IBuildInputResolver>;
	ENGINE_API auto MakeTextureCubeSessionDefinition(const FTextureCubeBuildKeyInput& Input)
		-> std::expected<DerivedData::FBuildDefinition, DerivedData::FBuildDefinitionError>;

	ENGINE_API auto MakeVolumeTextureBuildFunction() -> std::shared_ptr<const DerivedData::IBuildFunction>;
	ENGINE_API auto MakeVolumeTextureInputResolver(const FTextureSource& Source) -> std::shared_ptr<const DerivedData::IBuildInputResolver>;
	ENGINE_API auto MakeVolumeTextureSessionDefinition(const FVolumeTextureBuildKeyInput& Input)
		-> std::expected<DerivedData::FBuildDefinition, DerivedData::FBuildDefinitionError>;
	ENGINE_API auto PrepareVolumeDefinition(const FVolumeTextureBuildRequest& Request)
		-> std::expected<DerivedData::FBuildDefinition, FTextureBuildError>;

	inline auto BuildPolicy(bool bPersist) -> DerivedData::FBuildPolicy
	{
		using DerivedData::EBuildPolicy;
		return bPersist ? EBuildPolicy::Default : EBuildPolicy::Build | EBuildPolicy::CacheQuery;
	}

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
