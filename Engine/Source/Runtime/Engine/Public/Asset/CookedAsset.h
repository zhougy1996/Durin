#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"

#include "EngineAPI.h"
#include "Misc/TargetIdentity.h"
#include "Misc/PackageFilePath.h"
#include "Hash/XxHash.h"

namespace Durin
{
	enum class EAssetExecutionDomain : uint8
	{
		Authored,
		Cooked
	};

	enum class EAssetPayloadPolicy : uint8
	{
		SourceAndDerivedDataAllowed,
		CookedPayloadRequired
	};

	// Fixes the process asset domain and payload policy for one runtime lifetime.
	class FAssetRuntimeConfiguration
	{
	public:
		ENGINE_API static auto Authored() -> FAssetRuntimeConfiguration;
		// Requires a committed Game manifest and leaves OutConfiguration unchanged on failure.
		ENGINE_API static auto Cooked(
			std::filesystem::path CookRoot,
			FAssetRuntimeConfiguration& OutConfiguration
		) -> std::expected<void, Durin::UnifiedError::FError>;

		auto GetExecutionDomain() const -> EAssetExecutionDomain { return ExecutionDomain; }
		auto GetPayloadPolicy() const -> EAssetPayloadPolicy { return PayloadPolicy; }
		auto GetCookRoot() const -> const std::filesystem::path& { return CookRoot; }
		auto GetCookManifestDigest() const -> FXxHash128 { return CookManifestDigest; }
		auto GetCookTargetPlatform() const -> ECookTargetPlatform { return CookTargetPlatform; }
		auto IsAuthored() const -> bool
		{
			return ExecutionDomain == EAssetExecutionDomain::Authored;
		}
		auto IsCooked() const -> bool
		{
			return ExecutionDomain == EAssetExecutionDomain::Cooked;
		}
		auto AllowsSourceFallback() const -> bool
		{
			return PayloadPolicy == EAssetPayloadPolicy::SourceAndDerivedDataAllowed;
		}
		auto AllowsDerivedDataFallback() const -> bool { return AllowsSourceFallback(); }
		auto RequiresCookedPayload() const -> bool
		{
			return PayloadPolicy == EAssetPayloadPolicy::CookedPayloadRequired;
		}
		auto operator==(const FAssetRuntimeConfiguration&) const -> bool = default;

	private:
		FAssetRuntimeConfiguration() = default;

		EAssetExecutionDomain ExecutionDomain = EAssetExecutionDomain::Authored;
		EAssetPayloadPolicy PayloadPolicy = EAssetPayloadPolicy::SourceAndDerivedDataAllowed;
		std::filesystem::path CookRoot;
		FXxHash128 CookManifestDigest{};
		ECookTargetPlatform CookTargetPlatform = ECookTargetPlatform::Win64;
	};

	enum class ECookedPathError : uint8
	{
		None, Root, VirtualPath, Mount, NotNormalized, Escape, PackageExtension
	};
	struct FCookedPathResult
	{
		ECookedPathError Error = ECookedPathError::None;
		std::filesystem::path CookRoot;
		std::string VirtualPath;
		std::filesystem::path PackagePath;
		explicit operator bool() const { return Error == ECookedPathError::None; }
	};
	ENGINE_API auto FormatCookedPathError(const FCookedPathResult& Result) -> std::string;

	// Construct the declared destination without probing the filesystem.
	ENGINE_API auto ResolveCookedPackagePath(
		const std::filesystem::path& CookRoot,
		std::string_view VirtualPackagePath,
		EPackageExtension Extension,
		std::filesystem::path& OutPackagePath
	) -> FCookedPathResult;

	ENGINE_API auto ResolveCookedCompanionPath(
		const std::filesystem::path& CookRoot,
		const std::filesystem::path& PackagePath,
		std::filesystem::path& OutCompanionPath
	) -> FCookedPathResult;

} // namespace Durin
