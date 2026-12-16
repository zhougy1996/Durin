#pragma once
#include "CoreMinimal.h"
#include "PackageLoadTransaction.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"

#include "EngineAPI.h"

#include "Asset/Cook.h"
#include "Asset/MutationExtensions.h"
#include "Asset/PackageSchema.h"
#include "Asset/References.h"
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
			FPackageLoadTransaction& LoadScope, const FCookState* PreviousState = nullptr);
		FCookDependencyDiscovery(const FCookDependencyDiscovery&) = delete;
		auto operator=(const FCookDependencyDiscovery&) -> FCookDependencyDiscovery& = delete;
		ENGINE_API auto Acquire(std::span<const FPackagePath> Roots, const FAssetReferenceStoreCapture& ExternalRoots,
			DAssetManager& AssetManager, std::span<const FPackagePath> PackagesToNeverCook = {},
			FCookDiscoveryTrace* Trace = nullptr) -> FCookInputResult;
		ENGINE_API auto CheckCancellation() -> FCookInputResult;
		auto ReadInput(const FPackagePath& Path, ECookBuildDependencyKind Kind, std::string_view Name, FByteBuffer& Out) -> FCookInputResult;
		auto GetPackages() const -> const std::vector<FPackagePath>& { return RuntimePackages; }
		auto GetRegistry() const -> const FAssetRegistrySnapshot& { return Registry; }
		auto GetDependencies(const FPackagePath& Path) const -> const std::vector<FCookBuildDependency>& { return Inputs.at(Path).Dependencies; }
		auto GetRetainedBytes() const -> uint64 { return RetainedBytes; }
		auto TakeProjections() -> std::vector<FCookInputProjection>;
		auto GetOmittedPackages() const -> const std::vector<FPackagePath>& { return OmittedPackages; }
		auto GetStatus() const -> ECookInputStatus { return Failure.Status; }
		auto GetFailureInfo() const -> std::shared_ptr<const FCookInputFailure> { return Failure.GetDiagnostic(); }
		auto CanReuseOutput(const FPackagePath& Path) const -> bool;
	private:
		struct FInput
		{
			FByteBuffer PackageIdentity;
			FByteBuffer BulkIdentity;
			std::map<std::string, std::filesystem::path> DeclaredFiles;
			struct FExportIdentity
			{
				std::string Path;
				bool bTopLevel;
			};
			// SourceObjectId is the one-based export index.
			std::vector<FExportIdentity> Exports;
			std::vector<FPackagePath> HardPackages;
			std::vector<FPackagePath> BuildPackages;
			std::vector<FAssetReferenceEdge> References;
			std::vector<FCookBuildDependency> Dependencies;
			std::map<std::pair<ECookBuildDependencyKind, std::string>, FByteBuffer> DeclaredValues;
			bool bDependenciesComplete = true;
			FCookInputProjection Projection;
			std::set<std::string> SchemaClasses;
			std::vector<FCookBuildDependency> VersionInputs;
			std::vector<FPackagePath> TransitiveBuildPackages;
			std::unordered_set<std::string> ExcludedObjects;
			std::vector<std::vector<FCookDependencyDeclaration>> DeclarationGroups;
		};
		auto CaptureProjection(const FPackagePath& Path, FInput& Input, std::set<FGuid> UsedVersions) -> FCookInputResult;
		auto MakeContext(const FPackagePath& Path) -> FObjectCookContext;
		auto ReadSource(const FPackagePath& Path, FInput& Input, std::set<FGuid>& UsedVersions) -> FCookInputResult;
		auto AcquirePackage(const FPackagePath& Path) -> FCookInputResult;
		auto ReadFile(const std::filesystem::path& File, FByteBuffer& Out) -> FCookInputResult;
		auto Resolve(const FPackagePath& Requested, FPackagePath& Final) -> FCookInputResult;
		auto CaptureSchema(FInput& Input, FCookPackageBuildInputs& Node) -> FCookInputResult;
		auto Fail(FCookInputFailure Cause) -> FCookInputResult;
		auto Fail(const FCookInputResult& Result) -> FCookInputResult;
		auto Fail(const std::expected<void, Durin::UnifiedError::FError>& Result) -> FCookInputResult { if (auto Cancellation = CheckCancellation(); !Cancellation) return Cancellation; return Fail(ToCookInputResult(Result)); }
		const FCookRequest& Request;
		const ITargetPlatform* Platform = nullptr;
		FAssetRegistrySnapshot Registry;
		FPackageLoadTransaction& LoadScope;
		std::unordered_map<std::string, const FCookInputProjection*> PreviousProjections;
		std::unordered_map<std::string, FObjectCookContext> NativeSchemas;
		FReflectionSchemaCatalog Schema;
		std::string ShaderBuildIdentity;
		std::unordered_map<std::string, FByteBuffer> SchemaValues;
		FCookInputResult Failure;
		std::unordered_map<FPackagePath, FInput> Inputs;
		std::vector<FPackagePath> RuntimePackages;
		std::vector<FPackagePath> OmittedPackages;
		uint64 RetainedBytes = 0;
	};
}
