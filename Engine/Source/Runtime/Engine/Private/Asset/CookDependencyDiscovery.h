#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "PackageLoadTransaction.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"

#include "EngineAPI.h"

#include "Asset/Cook.h"
#include "Asset/PackageSchema.h"
#include "AssetRegistry/References.h"
#include "Asset/Load.h"
#include "Misc/MountPaths.h"

namespace Durin { class DAssetManager; }

namespace Durin::AssetPrivate
{
	// Only allocated for a query. First admission retains one acyclic witness per package.
	struct FCookDiscoveryTrace
	{
		struct FParent { FPackagePath Source; std::string Via; };
		std::unordered_map<FPackagePath, FParent> Parents;
		FCookPackageExplanation& Result;

		auto Select(const FPackagePath& Path, std::string_view Reason) -> void
		{
			Result.Selection = Reason;
			Result.Chain.clear();
			auto Current = Path;
			while (Current.IsValid())
			{
				const auto It = Parents.find(Current);
				if (It == Parents.end()) break;
				Result.Chain.push_back({Current, It->second.Via});
				Current = It->second.Source;
			}
			std::ranges::reverse(Result.Chain);
		}

		auto Exclude(const FPackagePath& Target, const FPackagePath& Source,
			std::string_view Rule, std::string Via) -> void
		{
			if (Result.Package != Target || Result.Selection == "included" || !Result.Chain.empty()) return;
			Select(Source, Rule);
			Result.Chain.push_back({Target, std::move(Via)});
		}
	};

	// Evaluates bounded dependency identities from the workflow-stable source tree.
	// Owns metadata and small values; ordinary loading owns objects and lazy resources.
	class FCookDependencyDiscovery
	{
	public:
		ENGINE_API FCookDependencyDiscovery(const FCookRequest& Request, FAssetRegistrySnapshot Registry,
			FPackageLoadTransaction& LoadScope, std::span<FCookInputProjection> Previous = {});
		FCookDependencyDiscovery(const FCookDependencyDiscovery&) = delete;
		auto operator=(const FCookDependencyDiscovery&) -> FCookDependencyDiscovery& = delete;
		ENGINE_API auto Acquire(std::span<const FPackagePath> Roots,
			DAssetManager& AssetManager, std::span<const FPackagePath> PackagesToNeverCook = {},
			FCookDiscoveryTrace* Trace = nullptr) -> FCookInputResult;
		ENGINE_API auto CheckCancellation() -> FCookInputResult;
		auto GetPackages() const -> const std::vector<FPackagePath>& { return RuntimePackages; }
		auto GetRegistry() const -> const FAssetRegistrySnapshot& { return Registry; }
		auto GetDependencies(const FPackagePath& Path) const -> const FCookExpandedDependencies& { return Inputs.at(Path).Dependencies; }
		auto GetReusedSourceProjections() const -> uint64 { return ReusedSourceProjections; }
		auto GetRetainedBytes() const -> uint64 { return RetainedBytes; }
		auto TakeProjections() -> std::vector<FCookInputProjection>;
		auto GetOmittedPackages() const -> const std::vector<FPackagePath>& { return OmittedPackages; }
		auto GetStatus() const -> ECookInputStatus { return Failure.Status; }
		auto GetFailureInfo() const -> std::shared_ptr<const FCookInputFailure> { return Failure.GetDiagnostic(); }
	private:
		struct FClassInputs
		{
			FByteBuffer ReflectedDigest;
			FByteBuffer NativeDigest;
			std::vector<FCookDependencyDeclaration> Declarations;
			std::set<FGuid> UsedVersions;
			bool bComplete = true;
			bool bPreciseVersions = false;
		};
		struct FInput
		{
			bool bCanReuseWithoutLoading = true;
			FCookExpandedDependencies Dependencies;
			std::map<std::pair<ECookBuildDependencyKind, std::string>, FCookDependencyDeclaration> Declarations;
			bool bDependenciesComplete = true;
			FCookInputProjection Projection;
			std::vector<FCookBuildDependency> BuildInputs;
			std::unordered_set<std::string> ExcludedObjects;
		};
		auto CaptureDigest(const FPackagePath& Path, FInput& Input, const FPackageSourceMetadata& Metadata) -> FCookInputResult;
		auto CaptureProjection(const FPackagePath& Path, FInput& Input, const FCookInputProjection* Previous) -> FCookInputResult;
		auto MakeContext(const FPackagePath& Path) -> FObjectCookContext;
		auto ReadSource(const FPackagePath& Path, FInput& Input, const FCookInputProjection*& Previous) -> FCookInputResult;
		auto AcquirePackage(const FPackagePath& Path) -> FCookInputResult;
		auto ReadFile(const std::filesystem::path& File, auto& Out, uint64& Size) -> FCookInputResult;
		auto Resolve(const FPackagePath& Requested, FPackagePath& Final) -> FCookInputResult;
		auto MergeDeclarations(const FPackagePath& Path, FInput& Input, std::span<const FCookDependencyDeclaration> Declarations,
			bool bInstance) -> FCookInputResult;
		auto CaptureClass(const FPackagePath& Path, const std::string& Name, FClassInputs& Out) -> FCookInputResult;
		auto CaptureSchema(const FPackagePath& Path, const std::string& Name, DClass* LiveClass, FByteBuffer& Out) -> FCookInputResult;
		auto Fail(FCookInputFailure Cause) -> FCookInputResult;
		auto Fail(const FCookInputResult& Result) -> FCookInputResult;
		auto Fail(const UnifiedError::FError& Error) -> FCookInputResult
		{
			if (auto Cancellation = CheckCancellation(); !Cancellation) return Cancellation;
			return Fail(ToCookInputResult(Error));
		}
		const FCookRequest& Request;
		const ITargetPlatform* Platform = nullptr;
		FAssetRegistrySnapshot Registry;
		FPackageLoadTransaction& LoadScope;
		std::unordered_map<std::string, FCookInputProjection*> PreviousProjections;
		std::unordered_map<std::string, FClassInputs> ClassInputs;
		FReflectionSchemaCatalog Schema;
		std::string ShaderBuildIdentity;
		FCookInputResult Failure;
		std::unordered_map<FPackagePath, FInput> Inputs;
		std::vector<FPackagePath> RuntimePackages;
		std::vector<FPackagePath> OmittedPackages;
		uint64 RetainedBytes = 0;
		uint64 ReusedSourceProjections = 0;
	};
}
#endif
