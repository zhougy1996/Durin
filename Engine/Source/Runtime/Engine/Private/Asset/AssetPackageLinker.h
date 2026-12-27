#pragma once
#include "CoreMinimal.h"
#include "PackageLoadTransaction.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"

#include "EngineAPI.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/Internal/ObjectLoading.h"
#include "Threading/ThreadEvent.h"
#include "DObject/PackageCapture.h"

#include "AssetSubsystemFwd.h"
#include "AssetPackageDependencyLoadPolicy.h"
#include "AssetPackageCaptureOptions.h"
#include "Asset/PackageResource.h"
#include "Asset/Load.h"
#include "Asset/PackageGraphPreparationError.h"
#include "DObject/PackageFormat.h"

namespace Durin::AssetPrivate
{
	class FValidatedLoosePackage;
	struct FExportTestHooks
	{
		bool bOwnerOnly = false;
		std::function<void(const FPackagePath&, const DClass*, ELoadingOperation, bool)> ObserveWorker;
	};
	ENGINE_API auto SetExportHooksForTests(FExportTestHooks Hooks) -> void;

	struct FExportLanes
	{
		FPackageLoadBatch& Batch;
		std::shared_ptr<FThreadEvent> Progress;
		uint64 ExecutionId;
		int32 Priority;
	};

	struct FLinkerLoadOptions
	{
		std::function<std::expected<void, Durin::UnifiedError::FError>(DPackage*)> OnSkeletonReady;
		std::function<void(DPackage*)> OnSkeletonRollback;
		FXxHash128 MainDigest{};
		uint32 SourceFormatVersion = ObjectPackage::DastFormatVersion;
		bool bCooked = false;
		FArchiveTarget Target;
		FPackageResourceHandle BulkResource;
		std::string_view LooseBulkPath;
		const FValidatedLoosePackage* ValidatedBulk = nullptr;
		std::optional<FAssetPackageDependencyLoadPolicy> DependencyLoadPolicy;
		// Keep capture objects out of public package/object lookup. Requires a closed load policy.
		bool bPrivateGraph = false;
		DPackage* ExistingPackage = nullptr;
		const std::unordered_set<DObject*>* ExistingObjects = nullptr;
	};

	// A validated saved closure; the caller owns path admission and edit/save leases.
	struct FPackageGraphSource
	{
		FPackagePath PackagePath;
		FPreparedPackageResource Storage;
	};

	// Deserialization admission is exact-class and includes constructors, default
	// inners, native serializers, graph validators and struct migration callbacks: these must not
	// mutate live state or pump callbacks during construction. No PostLoad runs.
	struct FPackageGraphPrepareOptions
	{
		std::vector<const DClass*> AdmittedClasses;
		uint64 MaximumPackages = 16;
		uint64 MaximumObjects = 65536;
		// Aggregate source closures, counted per package. Decoded values, parser
		// scratch, external loads and runtime products require separate admission.
		uint64 MaximumRetainedBytes = 512ull * 1024 * 1024;
		// Optional caller-owned scope for ordinary external dependency loads (and
		// their PostLoad). The caller admits that closure separately, retains the
		// scope on failure and releases it after dropping candidate references.
		// Scoped loads require resident targets to prevent recursive publication of them.
		FPackageLoadTransaction* DependencyLoadScope = nullptr;
		std::function<bool()> IsCancelled;
	};

	using Durin::EPackageGraphPrepareStatus;
	using Durin::FPackageGraphPrepareResult;

	class FPreparedPackageGraph;

	// GameThread only, failure preserves Out. All batch skeletons precede values;
	// external dependencies are pinned by exact identity. Missing dependencies require
	// an explicit caller-owned load scope; this seam never releases that scope.
	// Projection fences and active loads fail Busy; other reload admission is caller-owned.
	// After explicit dependency loads, callbacks cannot load/save/unload live assets.
	// Ignored guard rejections fail the batch; callback exceptions become InvalidClosure.
	// Object limits include package/default-inner objects; byte budgets are caller-owned.
	// Graph validators run only after every selected package has restored its values.
	ENGINE_API auto PreparePackageGraphs(std::span<const FPackageGraphSource> Sources,
		const FPackageGraphPrepareOptions& Options, std::vector<FPreparedPackageGraph>& Out)
		-> FPackageGraphPrepareResult;

	// Owns one unpublished deserialized graph and immutable storage. Destruction
	// marks only this private hierarchy as garbage; it never runs a global GC.
	// Ownership, access and destruction stay on GameThread.
	class FPreparedPackageGraph
	{
	public:
		ENGINE_API FPreparedPackageGraph();
		ENGINE_API ~FPreparedPackageGraph();
		ENGINE_API FPreparedPackageGraph(FPreparedPackageGraph&&) noexcept;
		ENGINE_API auto operator=(FPreparedPackageGraph&&) noexcept -> FPreparedPackageGraph&;
		FPreparedPackageGraph(const FPreparedPackageGraph&) = delete;
		auto operator=(const FPreparedPackageGraph&) -> FPreparedPackageGraph& = delete;
		ENGINE_API auto GetPackage() const -> DPackage*;
		ENGINE_API auto GetStorage() const -> const FPreparedPackageResource&;

	private:
		struct FState;
		std::unique_ptr<FState> State;
		friend ENGINE_API auto PreparePackageGraphs(std::span<const FPackageGraphSource>,
			const FPackageGraphPrepareOptions&, std::vector<FPreparedPackageGraph>&)
			-> FPackageGraphPrepareResult;
	};

	auto CaptureRedirectDestinations(DPackage* Package, FPackageCaptureOptions& Capture)
		-> std::expected<void, FPackageCaptureError>;

	auto CaptureLivePackageLinker(
		DPackage* Package,
		const FAssetPackageCaptureOptions& Options,
		ObjectPackage::FLinkerTables& OutLinker) -> std::expected<void, FPackageCaptureError>;

	// A validated summary has no live objects. A component owns all object
	// work from CreateExports through publication or rollback.
	struct FLinkerEvents;
	using FLinkerResult = std::expected<void, UnifiedError::FError>;
	auto PrepareLinker(FLinkerEvents& Events, ObjectPackage::FLinkerTables Linker, const FLinkerLoadOptions& Options) -> FLinkerResult;
	auto MakeLinkerEvents() -> std::shared_ptr<FLinkerEvents>;
	auto GetLinkerTables(const FLinkerEvents& Events) -> const ObjectPackage::FLinkerTables&;
	using FBoundImports = std::unordered_map<FSoftObjectPath, DObject*>;
	auto CreateExports(FLinkerEvents& Events, DPackage*& OutPackage, const FLinkerLoadOptions& Options,
		const FBoundImports& Imports, FExportLanes* Lanes) -> FLinkerResult;
	auto HasPendingExports(const FLinkerEvents& Events) -> bool;
	auto CanAdvanceExports(const FLinkerEvents& Events) -> bool;
	auto TakeExportPins(FLinkerEvents& Events) -> std::vector<TStrongObjectPtr<DObject>>;
	auto PreloadExports(FLinkerEvents& Events, FExportLanes* Lanes = nullptr) -> FLinkerResult;
	auto ValidateExports(FLinkerEvents& Events, FExportLanes* Lanes = nullptr) -> FLinkerResult;
	auto PostLoadExports(FLinkerEvents& Events, FExportLanes* Lanes = nullptr) -> FLinkerResult;
	auto DeferredPostLoadExports(FLinkerEvents& Events) -> void;

	auto ApplyLivePackageLinker(
		ObjectPackage::FLinkerTables Linker,
		const FPackagePath& PackagePath,
		DPackage*& OutPackage,
		const FLinkerLoadOptions& Options = {}) -> std::expected<void, Durin::UnifiedError::FError>;
}
