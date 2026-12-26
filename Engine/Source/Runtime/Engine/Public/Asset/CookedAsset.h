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
	enum class ECookLayout : uint8 { Workspace, Delivery };

	namespace CookLayout
	{
		inline constexpr char Content[] = "Content";
		inline constexpr char Prefix[] = "Content/";
		inline constexpr char State[] = "Metadata/CookState.bin";
		inline constexpr char Evidence[] = "Metadata/ExportEvidence.json";
		inline constexpr char Snapshot[] = "Content/RuntimeCook.json";

		inline auto ContentRoot(const std::filesystem::path& Root, ECookLayout Layout) -> std::filesystem::path
		{
			return Layout == ECookLayout::Workspace ? Root / Content : Root;
		}
	}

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
			FAssetRuntimeConfiguration& OutConfiguration,
			ECookLayout Layout = ECookLayout::Workspace
		) -> std::expected<void, Durin::UnifiedError::FError>;

		auto GetExecutionDomain() const -> EAssetExecutionDomain { return ExecutionDomain; }
		auto GetPayloadPolicy() const -> EAssetPayloadPolicy { return PayloadPolicy; }
		auto GetCookRoot() const -> const std::filesystem::path& { return CookRoot; }
		auto GetCookContentRoot() const { return CookLayout::ContentRoot(CookRoot, Layout); }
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
		ECookLayout Layout = ECookLayout::Workspace;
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
