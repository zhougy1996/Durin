#if DURIN_WITH_EDITOR
#include "MaterialShaderReload.h"
#include "MaterialCollectionBinding.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Shader/ShaderCompilingManager.h"
#include "MaterialEditCompileQueue.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialRenderProxy.h"
#include "MaterialTranslatedProgram.h"
#include "DerivedDataRequestOwner.h"
#include "Materials/MaterialUpdateContext.h"
#include "Materials/ObjectCacheContext.h"
#include "Materials/MaterialShaderMap.h"
#include "Asset/OfflinePreparation.h"
#include "Asset/Load.h"
#include "Asset/Asset.h"
#include "DObject/Package.h"
#include "Materials/MaterialCompileLifecycle.h"

#include "Asset/AssetCompilingManager.h"
#include "CoreGlobals.h"
#include "Materials/Material.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include "RenderingThread.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		auto CheckMaterialCompileGameThread() -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
		}
	}

	FMaterialResource::FMaterialResource(FMaterialCompilationConfiguration Key) : FMaterial(Key)
	{
		bForCooking = true;
	}

	namespace Private
	{
		auto GetMaterialEditCompileQueue() -> FMaterialEditCompileQueue&
		{
			CheckMaterialCompileGameThread();
			static FMaterialEditCompileQueue Queue;
			return Queue;
		}
	}

	auto FMaterial::PublishShaderMap() -> void
	{
		EnqueueRenderCommand("PublishMaterialShaderMap", [Material = shared_from_this(), Map = ShaderMap,
			Properties = EffectiveProperties, Preparing = HasPendingPreparation()](FRHICommandListImmediate&) mutable {
			Material->SetRenderingThreadShaderMap(std::move(Map), Properties, Preparing);
		});
	}

	auto DMaterialInterface::CancelResourceCompilation() -> void
	{
		for (const auto& Resource : MaterialResources)
			Resource->CancelCompilation();
		Private::GetMaterialEditCompileQueue().Remove(FWeakObjectPtr(this));
		CompilationState.EditCompileDeadline.reset();
	}

	auto FMaterial::CancelCompilation() -> void
	{
		CheckGameThread();
		if (!HasPendingPreparation()) return;
		FShaderCompilingManager::Get().RemoveCompilingDependency(shared_from_this());
		if (!bForCooking && IsRenderingThreadRunning()) PublishShaderMap();
	}

	auto DMaterialInterface::GetMaterialContentRevision() const -> uint64
	{
		CheckGameThread();
		if (IsDynamicInstance()) return IsValid(GetParent()) ? GetParent()->GetMaterialContentRevision() : 1;
		return CompilationState.AuthoredRevision;
	}

	auto DMaterialInterface::GetMaterialCompileDebugInfo() const -> FMaterialCompileDebugInfo
	{
		CheckGameThread();
		const auto& Configuration = GetRenderingConfiguration();
		FMaterialCompileDebugInfo Info;
		if (const auto Resource = GetCompilationResource(Configuration.FeatureLevel, Configuration.Quality)) {
			Info.RequestId = Resource->RequestId;
			Info.CacheInfo = Resource->CacheInfo;
			if (const auto Program = Resource->ShaderMap)
				Info.Target = GetMaterialTargetLabel(Program->Target);
			if (const auto& Pending = Resource->PendingShaderMapLayout)
				Info.Target = GetMaterialTargetLabel(Pending->ManifestOptions.Target);
		}
		return Info;
	}

	auto FMaterial::FinishCompilation() const -> void
	{
		CheckGameThread();
		if (HasPendingPreparation()) FShaderCompilingManager::Get().FinishResourceCompilation(shared_from_this());
	}

	auto FMaterial::PrepareAuthoredShaders(DMaterialInterface& Owner, EMaterialShaderPrecompileMode Mode,
		FObjectCacheContext* Context) -> bool
	{
		MaterialReload::Discover();
		for (;;)
		{
			if (!CacheAuthoredShaders(Owner, Context)) return false;
			if (Mode != EMaterialShaderPrecompileMode::Synchronous || !HasPendingPreparation()) return true;
			FinishCompilation();
			if (HasPendingPreparation()) continue;
			return GetResourceStatus().IsReady();
		}
	}

	auto FMaterial::InstallCompiledShaderMap(DMaterialInterface* Owner, std::shared_ptr<const FMaterialShaderMap> Map,
		const FShaderTargetIdentity& Target, const FMaterialShaderEntrySet& RequiredEntries,
		std::span<const FMaterialParameterCollectionLayout> Collections, FObjectCacheContext* Context) -> bool
	{
		const auto& Output = Map->GetCompilationOutput();
		if (Output.Quality != Configuration.Quality || Output.FeatureLevel != Configuration.FeatureLevel
			|| Map->Target != Target || !Map->IsComplete(RequiredEntries) || (Owner && !Map->HasCompatibleParameters(*Owner)))
		{
			Diagnostics.push_back({.Message = "Material parameters or compilation configuration differ from the shader map."});
			RetireProgram(EMaterialResourceFailure::IncompatibleAsset, Context);
			return false;
		}
		auto Bound = MaterialBuildPrivate::BindCompiledCollections(*Map, Collections, Owner);
		if (!Bound)
		{
			Diagnostics.push_back({.Message = std::move(Bound.error())});
			RetireProgram(EMaterialResourceFailure::IncompatibleAsset, Context);
			return false;
		}
		SetGameThreadShaderMap(Owner, std::move(Map), std::move(*Bound), Context);
		if (Owner) MaterialReload::Track(shared_from_this());
		return true;
	}

	auto FMaterial::CacheAuthoredShaders(DMaterialInterface& Owner, FObjectCacheContext* Context) -> bool
	{
		FMaterialCompilerEnvironment Environment;
		FMaterialShaderMapLayoutPtr Selection;
		const auto Built = BuildMaterialShaderMapId(Environment, Owner, Configuration, Selection);
		if (!Built)
		{
			BeginRequest(Owner);
			MaterialReload::TrackFailedEnvironment(shared_from_this());
			Diagnostics = {{.Message = Built.error()}};
			RetireProgram(EMaterialResourceFailure::Compilation, Context);
			return false;
		}
		const auto Id = *Built;
		Owner.CompilationState.LastObservedShaderProperties = Selection->ShaderProperties;
		if (HasPendingPreparation() && FShaderCompilingManager::Get().GetPendingShaderMapId(GameThreadCompilingShaderMapId) == Id)
			return true;
		if (ShaderMap && ShaderMap->ShaderMapId == Id)
		{
			if (HasPendingPreparation()) CancelCompilation();
			return true;
		}
		BeginRequest(Owner);
		if (auto Resident = FMaterialShaderMap::FindId(Id); Resident && IsMaterialCompilationAcceptingRequests())
		{
			CacheInfo = {.bRetainedHit = true};
			return InstallCompiledShaderMap(&Owner, std::move(Resident), Environment.Target, Selection->GetVariants(), {}, Context);
		}
		std::vector<FMaterialProgramDiagnostic> CaptureErrors;
		auto Snapshot = CaptureGraph(Owner, Id.Digest, Environment, Selection, CaptureErrors);
		if (!Snapshot)
		{
			Diagnostics = std::move(CaptureErrors);
			RetireProgram(EMaterialResourceFailure::Compilation, Context);
			return false;
		}
		return BeginCompileShaderMap(std::move(Snapshot),
			std::move(Environment), Context, std::move(Selection), Id);
	}

	auto FMaterial::BeginRequest(DMaterialInterface& Material) -> void
	{
		CheckMaterialCompileGameThread();
		FShaderCompilingManager::Get().RemoveCompilingDependency(shared_from_this());

		auto& NextId = Material.CompilationState.NextRequestId;
		if (!++NextId) ++NextId;
		RequestId = NextId;
		CacheInfo = {};
		if (Configuration == Material.GetRenderingConfiguration())
		{
			Material.CompilationState.SubmittedRevision = Material.CompilationState.AuthoredRevision;
			Material.CompilationState.EditCompileDeadline.reset();
			Private::GetMaterialEditCompileQueue().Remove(FWeakObjectPtr(&Material));
		}
		Failure = EMaterialResourceFailure::None;
		Diagnostics.clear();
	}

	auto DMaterialInterface::ScheduleMaterialEdit(FObjectCacheContext* Context) -> void
	{
		CheckMaterialCompileGameThread();
		if (IsDynamicInstance()) return;
		for (const auto& Resource : MaterialResources)
		{
			FShaderCompilingManager::Get().RemoveCompilingDependency(Resource);
			Resource->ClearAcceptedProgram();
			Resource->Diagnostics.clear();
			MaterialReload::Forget(*Resource);
		}
		UpdateMaterialStructure(Context);
		RescheduleMaterialEdit(Context);
	}

	auto DMaterialInterface::RescheduleMaterialEdit(FObjectCacheContext* Context) -> void
	{
		if (IsDynamicInstance() || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		DMaterialInterface* Root = this;
		for (uint32 Depth = 0; Root && Root->GetParent() && Depth < MaterialMaximumParentDepth; ++Depth)
			Root = Root->GetParent();
		const auto* Base = Cast<DMaterial>(Root);
		const auto Mode = Base ? Base->GetEditCompileMode() : EMaterialEditCompileMode::Immediate;
		if (Mode == EMaterialEditCompileMode::Immediate)
		{
			RequestMaterialRecompile(*this, Context);
			return;
		}
		Private::GetMaterialEditCompileQueue().Remove(FWeakObjectPtr(this));
		CompilationState.LastObservedShaderProperties =
			CanonicalizeMaterialShaderProperties(GetStaticProperties());
		if (const auto Resource = GetDefaultCompilationResource())
		{
			Resource->CacheInfo = {};
		}
		CompilationState.EditCompileDeadline.reset();
		if (Mode == EMaterialEditCompileMode::Automatic)
			CompilationState.EditCompileDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
		if (CompilationState.EditCompileDeadline)
			Private::GetMaterialEditCompileQueue().Add(FWeakObjectPtr(this));
	}

	auto FMaterial::SetCompilingShaderMap(FMaterialShaderMap& Map, std::shared_ptr<const FMaterialGraphCapture> Capture,
		FMaterialShaderMapLayoutPtr Layout) -> void
	{
		check(!GameThreadCompilingShaderMapId);
		GameThreadCompilingShaderMapId = Map.CompilingId;
		PendingGraphCapture = std::move(Capture);
		PendingShaderMapLayout = std::move(Layout);
		Map.CompilingMaterialDependencies.push_back(shared_from_this());
	}

	auto FMaterial::BeginCompileShaderMap(std::shared_ptr<const FMaterialGraphCapture> Capture,
		FMaterialCompilerEnvironment Environment, FObjectCacheContext* Context,
		FMaterialShaderMapLayoutPtr Layout, FMaterialShaderMapId Id) -> bool
	{
		CheckMaterialCompileGameThread();
		auto& Manager = FShaderCompilingManager::Get();
		const auto& Input = Capture->Graph;
		const auto Fail = [&](std::string Error) {
			Diagnostics.push_back({.Message = std::move(Error)});
			RetireProgram(EMaterialResourceFailure::Compilation, Context);
			return false;
		};
		if (auto Error = ValidateMaterialCompileRequest(Input, Environment); !Error.empty()) return Fail(std::move(Error));
		if (!Id.IsValid()) return Fail("Material compilation requires a valid shader map ID.");
		if (!Manager.Accepting) return Fail("Shader compilation manager is stopped.");

		Manager.CleanupFinishedShaderMaps();
		// A worker can publish during capture. Keep this final lookup and attachment atomic with publication.
		std::unique_lock Lock(Manager.MaterialMutex);
		if (auto Resident = FMaterialShaderMap::FindId(Id))
		{
			Lock.unlock();
			CacheInfo.bRetainedHit = true;
			return InstallCompiledShaderMap(bForCooking ? nullptr : GetMaterialInterface(), std::move(Resident),
				Layout->ManifestOptions.Target, Layout->GetVariants(), Input.Collections, Context);
		}
		auto Map = FMaterialShaderMap::FindCompiling(Id);
		const bool Joined = Map != nullptr;
		if (!Joined)
		{
			Map = std::make_shared<FMaterialShaderMap>();
			Map->ShaderMapId = Id;
			FMaterialShaderMap::AcquireCompilingId(Map);
		}
		CacheInfo.bSharedCompilation = Joined;
		SetCompilingShaderMap(*Map, std::move(Capture), std::move(Layout));
		const auto Track = [&] {
			Lock.unlock();
			if (!bForCooking) MaterialReload::Track(shared_from_this(), &Environment);
		};
		if (Joined) Track();
		else
		{
			DerivedData::FRequestBarrier Submission(*Map->Owner);
			Track();
			Manager.LaunchTask(Map, [Map, Environment = std::move(Environment),
				Capture = PendingGraphCapture, Selection = PendingShaderMapLayout] {
				FMaterialShaderMap::Compile(Map, *Capture, Environment, Selection);
			});
		}
		if (!bForCooking && IsRenderingThreadRunning()) PublishShaderMap();
		if (bForCooking || (Manager.IsAcceptingMaterialRequests() && !FScopedOfflinePreparation::IsActive())) return true;
		Manager.FinishCompilation(GameThreadCompilingShaderMapId);
		std::vector<FWeakObjectPtr> CompiledAssets;
		Manager.ProcessMaterialResults(1, {}, CompiledAssets, this, Context);
		return GetResourceStatus().IsReady();
	}

	auto FMaterial::ApplyCompilationResult(DMaterialInterface* Material, const FMaterialShaderMap& CompilingMap,
		FObjectCacheContext* Context) -> bool
	{
		CheckMaterialCompileGameThread();
		check(!GameThreadCompilingShaderMapId && PendingGraphCapture && PendingShaderMapLayout);
		const auto Layout = std::move(PendingShaderMapLayout);
		const auto Capture = std::move(PendingGraphCapture);
		if (const auto* Base = Cast<DMaterial>(Material); Base && Base->GetFunctionPreviewOutput().IsValid()
			&& !Capture->MatchesExpressionData(*Material))
		{
			if (!bForCooking && IsRenderingThreadRunning()) PublishShaderMap();
			return false;
		}
		const auto& Result = CompilingMap.FinalizedShaderMap;
		if (CompilingMap.bCanceled || (Material && Result && !MaterialReload::AreCurrent(Result->Target, Result->Dependencies)))
		{
			if (!bForCooking && IsRenderingThreadRunning()) PublishShaderMap();
			return false;
		}
		const auto& Input = Capture->Graph;
		for (const auto& Diagnostic : CompilingMap.CompileDiagnostics)
		{
			if (Diagnostics.size() >= MaterialProgramMaxDiagnosticCount) break;
			auto& Local = Diagnostics.emplace_back(Diagnostic);
			if (Local.Message.size() > MaterialProgramMaxDiagnosticMessageBytes)
				Local.Message.resize(MaterialProgramMaxDiagnosticMessageBytes);
		}
		if (!Result)
		{
			if (Diagnostics.empty()) Diagnostics.push_back({.Message = "Material compile request completed without a result."});
			RetireProgram(EMaterialResourceFailure::Compilation, Context);
			return false;
		}
		return InstallCompiledShaderMap(Material, Result, Layout->ManifestOptions.Target,
			Layout->GetVariants(), Input.Collections, Context);
	}

	auto IsMaterialCompilationAcceptingRequests() -> bool
	{
		return FShaderCompilingManager::Get().IsAcceptingMaterialRequests();
	}

	auto DMaterialInterface::HasPendingCompilation() const -> bool
	{
		CheckMaterialCompileGameThread();
		return std::ranges::any_of(MaterialResources, [](const auto& Resource) {
			return Resource->HasPendingPreparation();
		});
	}

	auto RequestMaterialRecompile(DMaterialInterface& Material, FObjectCacheContext* Context) -> bool
	{
		if (Material.IsDynamicInstance() || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return false;
		if (FWeakObjectPtr(&Material).GetKey().IsNull() && IsMaterialCompilationAcceptingRequests()) return true;
		const auto Default = Material.GetDefaultCompilationResource(true);
		// A resident hit can publish proxies inline, so select configurations before submitting.
		std::vector<std::shared_ptr<FMaterialResource>> Resources{Default};
		for (const auto& Key : Material.GetActiveRenderConfigurations())
			if (Key != Default->Configuration) Resources.push_back(Material.GetCompilationResource(Key, true));

		bool Accepted = true;
		for (const auto& Resource : Resources)
			Accepted = Resource->BeginCacheShaders(EMaterialShaderPrecompileMode::Background, Context) && Accepted;
		return Accepted;
	}

}
#endif
