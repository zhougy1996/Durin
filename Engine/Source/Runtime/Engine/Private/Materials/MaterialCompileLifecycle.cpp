#include "MaterialDiagnosticSources.h"
#include "MaterialShaderReload.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialRenderProxy.h"
#include "MaterialTranslatedProgram.h"
#include "MaterialCompileTestSupport.h"
#if DURIN_WITH_EDITOR
#include "DerivedDataRequestOwner.h"
#endif
#include "Materials/ObjectCacheContext.h"
#include "Materials/MaterialCompileTypes.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/ShaderCompilingManager.h"
#include "MaterialCollectionBinding.h"
#include "MaterialEditCompileQueue.h"
#include "Asset/OfflinePreparation.h"
#include "Asset/Load.h"
#include "Asset/Asset.h"
#include "DObject/Package.h"
#include "Materials/MaterialCompileLifecycle.h"

#include "Asset/AssetCompilingManager.h"
#include "CoreGlobals.h"
#include "Materials/Material.h"
#include "Shader/ShaderCompilerCore.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include "RenderingThread.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace {
		thread_local std::function<void()> MaterialCompileStartHook;
	}
	auto MaterialBuildPrivate::SetMaterialCompileStartHookForTests(std::function<void()> Hook) -> void
	{
		MaterialCompileStartHook = std::move(Hook);
	}
	namespace
	{
		auto CheckMaterialCompileGameThread() -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
		}

		auto AdvanceNonzero(uint64 Value) -> uint64
		{
			return Value == std::numeric_limits<uint64>::max() ? 1 : Value + 1;
		}

	}

	FMaterialResource::FMaterialResource(FMaterialCompilationConfiguration Key) : FMaterial(Key)
	{
		bForCooking = true;
	}

	auto FMaterial::RetireProgram(FObjectCacheContext* Context) -> void
	{
		Outcome = EMaterialCompileState::Failed;
		CacheInfo.bRetainedHit = false;
		ClearAcceptedProgram();
		if (!bForCooking)
			GetMaterialInterface()->MarkRenderDataDirty(EMaterialRenderDirtyFlags::ShaderMap | EMaterialRenderDirtyFlags::PipelineState, false, Context);
	}

	auto FMaterial::SetGameThreadShaderMap(DMaterialInterface* Owner,
		std::shared_ptr<const FMaterialShaderMap> ShaderMap, const FShaderTargetIdentity& Target,
		const FMaterialShaderEntrySet& RequiredEntries, std::span<const FMaterialParameterCollectionLayout> Collections,
		bool bFromMaterialGraph, FObjectCacheContext* Context) -> bool
	{
		std::vector<FMaterialParameterCollectionLayout> Bound;
		using MaterialBuildPrivate::EMaterialCollectionSource;
		const auto Source = bForCooking ? EMaterialCollectionSource::RequestSnapshot : EMaterialCollectionSource::LiveObjects;
		if (!MaterialBuildPrivate::BindMaterialCollections(Bound, ShaderMap, Collections, Source, Diagnostics,
			bFromMaterialGraph ? Owner : nullptr))
		{
			RetireProgram(Context);
			return false;
		}
		if ((bFromMaterialGraph && ShaderMap->GetCompilationOutput().Quality != Configuration.Quality)
			|| ShaderMap->GetCompilationOutput().FeatureLevel != Configuration.FeatureLevel || ShaderMap->Target != Target
			|| !ShaderMap->IsComplete(RequiredEntries) || (!bForCooking && !ShaderMap->HasCompatibleParameters(*Owner)))
		{
			Diagnostics.push_back({.Message = "Material parameters or compilation configuration differ from the shader map."});
			RetireProgram(Context);
			return false;
		}
		const bool MapChanged = this->ShaderMap != ShaderMap;
		if (MapChanged)
		{
			EffectiveProperties = ShaderMap->GetCompilationOutput().StaticProperties;
			this->ShaderMap = std::move(ShaderMap);
		}
		CollectionBindings = Bound.empty() ? nullptr : std::make_shared<const std::vector<FMaterialParameterCollectionLayout>>(std::move(Bound));
		Outcome = EMaterialCompileState::Ready;
		if (CacheInfo.bRetainedHit) FShaderCompilingManager::Get().RecordResidentHit();
		if (bForCooking) return true;

		// Batched proxy publication may run after callers observe the new map.
		RefreshEffectiveProperties(MapChanged);
		MaterialReload::Track(shared_from_this());
		AcceptedExpressionSources.reset();
#if DURIN_WITH_EDITORONLY_DATA
		if (bFromMaterialGraph && GraphCapture)
		{
			const auto& Sources = GraphCapture->Graph.Sources;
			if (const auto& Indices = this->ShaderMap->SourceMap)
				AcceptedExpressionSources = MaterialBuildPrivate::RebindMaterialSources(Sources, *Indices);
			if (!AcceptedExpressionSources || AcceptedExpressionSources->empty()) AcceptedExpressionSources = Sources;
		}
#endif
		Owner->MarkRenderDataDirty(
			EMaterialRenderDirtyFlags::ShaderMap
				| EMaterialRenderDirtyFlags::PipelineState, false, Context);
		return true;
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

	auto FMaterial::BeginRequest(DMaterialInterface& Material) -> void
	{
		CheckMaterialCompileGameThread();
		FShaderCompilingManager::Get().RemoveCompilingDependency(shared_from_this());
		RequestId = Material.CompilationState.NextRequestId = AdvanceNonzero(Material.CompilationState.NextRequestId);
		Outcome = EMaterialCompileState::NeverRequested;
		CacheInfo = {};
		Diagnostics.clear();
		if (Configuration == Material.GetRenderingConfiguration())
		{
			Material.CompilationState.SubmittedRevision = Material.CompilationState.AuthoredRevision;
			Material.CompilationState.EditCompileDeadline.reset();
			Private::GetMaterialEditCompileQueue().Remove(FWeakObjectPtr(&Material));
		}
	}

	auto DMaterialInterface::ScheduleMaterialEdit(FObjectCacheContext* Context) -> void
	{
		CheckMaterialCompileGameThread();
#if DURIN_WITH_EDITORONLY_DATA
		if (IsDynamicInstance()) return;
		for (const auto& Resource : CompilationState.Resources)
		{
			FShaderCompilingManager::Get().RemoveCompilingDependency(Resource);
			Resource->ClearAcceptedProgram();
			MaterialReload::Forget(*Resource);
		}
		PublishMaterialRenderProxyState(EMaterialRenderDirtyFlags::ShaderMap | EMaterialRenderDirtyFlags::PipelineState);
		RescheduleMaterialEdit(Context);
#endif
	}

	auto DMaterialInterface::RescheduleMaterialEdit(FObjectCacheContext* Context) -> void
	{
#if DURIN_WITH_EDITORONLY_DATA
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
			Resource->Diagnostics.clear();
		}
		CompilationState.EditCompileDeadline.reset();
		if (Mode == EMaterialEditCompileMode::Automatic)
			CompilationState.EditCompileDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
		if (CompilationState.EditCompileDeadline)
			Private::GetMaterialEditCompileQueue().Add(FWeakObjectPtr(this));
#endif
	}

#if DURIN_WITH_EDITOR
	auto FMaterial::SetCompilingShaderMap(FMaterialShaderMap& Map, std::shared_ptr<const FMaterialGraphCapture> Capture,
		FMaterialShaderMapLayoutPtr Layout) -> void
	{
		check(!GameThreadCompilingShaderMapId);
		GameThreadCompilingShaderMapId = Map.CompilingId;
		GraphCapture = std::move(Capture);
		PendingShaderMapLayout = std::move(Layout);
		Map.AddCompilingDependency(shared_from_this());
	}
#endif

	auto FMaterial::BeginCompileShaderMap(std::shared_ptr<const FMaterialGraphCapture> Capture,
		FMaterialCompilerEnvironment Environment, FObjectCacheContext* Context,
		FMaterialShaderMapLayoutPtr Layout, FMaterialShaderMapId Id) -> bool
	{
		CheckMaterialCompileGameThread();
#if DURIN_WITH_EDITOR
		auto& Manager = FShaderCompilingManager::Get();
		const auto& Input = Capture->Graph;
		const auto Fail = [&](std::string Error) {
			Diagnostics.push_back({.Message = std::move(Error)});
			RetireProgram(Context);
			return false;
		};
		if (auto Error = ValidateMaterialCompileRequest(Input, Environment); !Error.empty()) return Fail(std::move(Error));
		if (!Id.IsValid() && Environment.BaseMaterialId.IsValid())
			Id = BuildAuthoredShaderMapId(Environment, *Layout);
		if (!Id.IsValid()) return Fail("Material compilation requires a valid shader map ID.");
		if (Capture->InputIdentity.IsZero()) return Fail("Material input exceeds the fingerprint bounds.");
		if (!Manager.Accepting) return Fail("Shader compilation manager is stopped.");

		Manager.CleanupFinishedShaderMaps();
		// A worker can publish during capture. Keep this final lookup and attachment atomic with publication.
		std::unique_lock Lock(Manager.MaterialMutex);
		if (auto Resident = FMaterialShaderMap::FindId(Id); Resident && Resident->HasAuthoredTranslation())
		{
			Lock.unlock();
			CacheInfo.bRetainedHit = true;
#if DURIN_WITH_EDITORONLY_DATA
			if (!bForCooking) GraphCapture = Capture;
#endif
			return SetGameThreadShaderMap(bForCooking ? nullptr : GetMaterialInterface(), std::move(Resident),
				Layout->ManifestOptions.Target, Layout->GetVariants(), Input.Collections, true, Context);
		}
		auto Map = FMaterialShaderMap::FindCompiling(Id);
		const bool Joined = Map != nullptr;
		if (!Joined)
		{
			Map = std::make_shared<FMaterialShaderMap>();
			Map->ShaderMapId = Id;
			Map->CompileInput = Capture;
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
			auto Hook = !bForCooking && !Map->Inline ? MaterialCompileStartHook : nullptr;
			Manager.LaunchTask(Map, [Map, Previous = GetGameThreadShaderMap(), Environment = std::move(Environment),
				Selection = PendingShaderMapLayout, Hook = std::move(Hook)] {
				if (Hook) Hook();
				FMaterialShaderMap::Compile(Map, Environment, Selection, Previous.get());
			});
		}
		if (!bForCooking && IsRenderingThreadRunning()) PublishShaderMap();
		if (bForCooking || (Manager.IsAcceptingMaterialRequests() && !FScopedOfflinePreparation::IsActive())) return true;
		Manager.FinishCompilation(GameThreadCompilingShaderMapId);
		std::vector<FWeakObjectPtr> CompiledAssets;
		Manager.ProcessMaterialResults(1, {}, CompiledAssets, this, Context);
		return Outcome == EMaterialCompileState::Ready;
#else
		Diagnostics.push_back({.Message = "Authored compilation requires the editor."});
		RetireProgram(Context);
		return false;
#endif
	}

#if DURIN_WITH_EDITOR
	auto FMaterial::ApplyCompilationResult(DMaterialInterface* Material, const FMaterialShaderMap& CompilingMap,
		FObjectCacheContext* Context) -> bool
	{
		CheckMaterialCompileGameThread();
		check(!GameThreadCompilingShaderMapId && GraphCapture && PendingShaderMapLayout);
		const auto Layout = std::move(PendingShaderMapLayout);
		const auto Capture = std::move(GraphCapture);
#if DURIN_WITH_EDITOR && DURIN_WITH_EDITORONLY_DATA
		if (const auto* Base = Cast<DMaterial>(Material); Base && Base->GetFunctionPreviewOutput().IsValid()
			&& !Capture->MatchesExpressionData(*Material))
		{
			Outcome = EMaterialCompileState::Canceled;
			if (!bForCooking && IsRenderingThreadRunning()) PublishShaderMap();
			return false;
		}
#endif
		const auto& Result = CompilingMap.FinalizedShaderMap;
		if (CompilingMap.bCanceled || (Material && Result && !MaterialReload::AreCurrent(Result->Target, Result->Dependencies)))
		{
			Outcome = EMaterialCompileState::Canceled;
			if (!bForCooking && IsRenderingThreadRunning()) PublishShaderMap();
			return false;
		}
		const auto& Input = Capture->Graph;
		for (const auto& Diagnostic : CompilingMap.CompileDiagnostics)
		{
			if (Diagnostics.size() >= MaterialProgramMaxDiagnosticCount) break;
			auto& Local = Diagnostics.emplace_back(Diagnostic);
			if (CompilingMap.CompileInput != Capture) MaterialBuildPrivate::RemapMaterialDiagnostic(Local, CompilingMap.CompileInput->Graph, Input);
			if (Local.Message.size() > MaterialProgramMaxDiagnosticMessageBytes)
				Local.Message.resize(MaterialProgramMaxDiagnosticMessageBytes);
		}
		if (!Result)
		{
			if (Diagnostics.empty()) Diagnostics.push_back({.Message = "Material compile request completed without a result."});
			RetireProgram(Context);
			return false;
		}
#if DURIN_WITH_EDITORONLY_DATA
		if (!bForCooking) GraphCapture = Capture;
#endif
		return SetGameThreadShaderMap(Material, Result, Layout->ManifestOptions.Target,
			Layout->GetVariants(), Input.Collections, true, Context);
	}
#endif

	auto IsMaterialCompilationAcceptingRequests() -> bool
	{
		return FShaderCompilingManager::Get().IsAcceptingMaterialRequests();
	}

	auto HasPendingMaterialCompilation(const DMaterialInterface& Material) -> bool
	{
		CheckMaterialCompileGameThread();
		const auto Pending = [](const auto& Resource) {
			return Resource && Resource->HasPendingPreparation();
		};
		return std::ranges::any_of(Material.CompilationState.Resources, Pending);
	}

	auto GetMaterialCompilationStatistics()
		-> FMaterialCompilationStatistics
	{
		return FShaderCompilingManager::Get().GetMaterialStatistics();
	}

	auto RequestMaterialRecompile(DMaterialInterface& Material, FObjectCacheContext* Context) -> bool
	{
		if (Material.IsDynamicInstance() || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return false;
		if (FWeakObjectPtr(&Material).GetKey().IsNull() && IsMaterialCompilationAcceptingRequests()) return true;
		const auto Default = Material.GetDefaultCompilationResource(true);
		// A resident hit can publish proxies inline, so select configurations before submitting.
		std::vector<std::shared_ptr<FMaterialResource>> Resources{Default};
		if (Material.ResolveShaderResourceOwner() == &Material)
		{
			for (const auto& [Key, Entry] : Material.ConfiguredRenderProxies)
				if (Key != Default->Configuration && Key.Backend == Default->Configuration.Backend && Entry.Proxy->GetRefCount() > 1)
					Resources.push_back(Material.GetCompilationResource(Key, true));
		}

		bool Accepted = true;
		for (const auto& Resource : Resources)
			Accepted = Resource->BeginCacheShaders(EMaterialShaderPrecompileMode::Background, Context) && Accepted;
		return Accepted;
	}

}
