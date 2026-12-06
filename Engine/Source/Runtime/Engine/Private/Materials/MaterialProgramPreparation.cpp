#include "Shader/ShaderCompilerCore.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialProgramCompiler.h"
#include "MaterialPreparationQueue.h"
#include "MaterialShaderReload.h"
#include "MaterialTranslatedProgram.h"
#include "MaterialCookedProgram.h"
#include "Materials/Material.h"
#include "Asset/Asset.h"
#include "Asset/Load.h"
#include "Asset/AssetCompilationNotifications.h"
#include "DObject/WeakObjectPtr.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include "Threading/TaskRuntime.h"
#include "Threading/RunnableThread.h"
#include "Shader/ShaderCompilingManager.h"
#include "Materials/MaterialCompileTypes.h"
#include "Materials/MaterialShaderMap.h"
#include "RenderingThread.h"

namespace Durin
{
	namespace
	{
		std::atomic<EMaterialQualityLevel> GMaterialQualityLevel{
			EMaterialQualityLevel::High};
	}

	auto GetMaterialQualityLevel() -> EMaterialQualityLevel
	{
		return GMaterialQualityLevel.load(std::memory_order_acquire);
	}

	auto SetMaterialQualityLevel(EMaterialQualityLevel Quality) -> bool
	{
		if (!IsSupportedMaterialQualityLevel(Quality)) return false;
		GMaterialQualityLevel.store(Quality, std::memory_order_release);
		return true;
	}

	static auto PreparationBackend() -> ERHIBackend
	{
		return GetActiveRHIBackend().value_or(ResolveRHIBackend(std::getenv("DURIN_RHI_BACKEND")).value_or(ERHIBackend::Vulkan));
	}
	static auto PreparationFeatureLevel() -> ERHIFeatureLevel
	{
		return GDynamicRHI && GDynamicRHI->RHIGetCapabilities() ? GDynamicRHI->RHIGetCapabilities()->FeatureLevel : ERHIFeatureLevel::SM5;
	}
	auto DMaterialInterface::GetCompilationResource(ERHIFeatureLevel Level, EMaterialQualityLevel Quality, bool Create) const
		-> std::shared_ptr<FMaterialResource>
	{
		return GetCompilationResource({Level, Quality, PreparationBackend()}, Create);
	}

	auto DMaterialInterface::GetCompilationResource(const FMaterialCompilationConfiguration& Key, bool Create) const
		-> std::shared_ptr<FMaterialResource>
	{
		for (const auto& Resource : CompilationState.Resources)
			if (Resource->Configuration == Key) return Resource;
		if (!Create) return {};
		auto Resource = std::make_shared<FMaterialResource>(Key);
		Resource->Material.SetKey(FObjectKey(this));
		CompilationState.Resources.push_back(Resource);
		return Resource;
	}

	auto DMaterialInterface::GetRenderingConfiguration() -> FMaterialCompilationConfiguration
	{ return {PreparationFeatureLevel(), GetMaterialQualityLevel(), PreparationBackend()}; }

	auto DMaterialInterface::CaptureCompilationInputStamp(const FMaterialResource& Resource) const -> FMaterialCompilationInputStamp
	{
		return {CompilationState.AuthoredRevision, Resource.ShaderDependencyGeneration};
	}

	// A reload checks the material's selected roots against the installed map or in-flight snapshot.
	auto DMaterialInterface::RefreshShaderDependencies(FMaterialResource& Resource) const -> void
	{
		if (GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		MaterialReload::Discover();
		const uint64 Generation = Resource.ShaderDependencyGeneration;
		if (Resource.LastShaderDependencyCheck == Generation) return;
		Resource.LastShaderDependencyCheck = Generation;

		const auto Request = Resource.Compilation.lock();
		const bool Pending = Request && Request->Selection;
		const auto* Map = Resource.ShaderMap.get();
		if ((!Map || Resource.CompiledDependencyRevision == Generation)
			&& (!Pending || Resource.RequestedInput.ShaderRevision == Generation)) return;

		if (Map && MaterialReload::AreCurrent(Map->Target, Map->Dependencies))
		{
			Resource.CompiledDependencyRevision = Generation;
			if (!Request && Resource.Outcome == EMaterialCompileState::Ready)
				Resource.RequestedInput.ShaderRevision = Generation;
		}
		if (Pending && MaterialReload::AreCurrent(Request->CompilerInput->Environment.Target, Request->Selection->Dependencies))
			Resource.RequestedInput.ShaderRevision = Generation;
	}

	auto DMaterialInterface::GetResourceCompileStatus(const std::shared_ptr<FMaterialResource>& Resource) const -> FMaterialCompileStatus
	{
		FMaterialCompileStatus Status;
		Status.bHasUnsubmittedEdits = CompilationState.SubmittedRevision != CompilationState.AuthoredRevision;
		if (!Resource) return Status;
		RefreshShaderDependencies(*Resource);
		Status.State = Resource->HasPendingPreparation() ? EMaterialCompileState::Running : Resource->Outcome;
		Status.bCurrent = Resource->ShaderMap
			&& Resource->ShaderMap->ShaderMapId.IsValid()
			&& Resource->CompiledRevision == CompilationState.AuthoredRevision
			&& Resource->CompiledDependencyRevision == Resource->ShaderDependencyGeneration;
		return Status;
	}

	auto DMaterialInterface::GetMaterialContentRevision() const -> uint64
	{
		CheckGameThread();
		if (IsDynamicInstance()) return IsValid(GetParent()) ? GetParent()->GetMaterialContentRevision() : 1;
		return CompilationState.AuthoredRevision;
	}

	auto DMaterialInterface::GetMaterialCompileDebugInfo() const -> FMaterialCompileDebugInfo
	{
		const auto* Owner = ResolveShaderResourceOwner();
		if (!Owner) return {};
		const auto& Configuration = Owner->CompilationState.SelectedConfiguration;
		return GetMaterialCompileDebugInfo(Configuration.FeatureLevel, Configuration.Quality);
	}

	auto DMaterialInterface::GetMaterialCompileDebugInfo(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const -> FMaterialCompileDebugInfo
	{
		CheckGameThread();
		const auto* Owner = ResolveShaderResourceOwner();
		if (!Owner) return {};
		FMaterialCompileDebugInfo Info;
		Info.AuthoredRevision = Owner->CompilationState.AuthoredRevision;
		Info.SubmittedRevision = Owner->CompilationState.SubmittedRevision;
		if (const auto Resource = Owner->GetCompilationResource(Level, Quality)) {
			Info.CompiledRevision = Resource->CompiledRevision;
			Info.CompiledDependencyRevision = Resource->CompiledDependencyRevision;
			Info.RequestId = Resource->RequestId;
			Info.CacheInfo = Resource->CacheInfo;
			if (const auto Program = Resource->ShaderMap) {
				Info.CompiledIdentity = Program->ShaderMapId;
				Info.Target = Program->Target;
			}
			if (const auto Request = Resource->Compilation.lock(); Request && Request->Selection)
				Info.Target = Request->CompilerInput->Environment.Target;
		}
		return Info;
	}

	auto DMaterialInterface::CacheResourceShadersForRendering(EMaterialShaderPrecompileMode Mode) -> void
	{
		CheckGameThread();
		if (Mode == EMaterialShaderPrecompileMode::None || IsPendingKill()) return;
		auto* Owner = ResolveShaderResourceOwner();
		if (!Owner || Owner->IsPendingKill()) return;
		auto& Key = Owner->CompilationState.SelectedConfiguration;
		Key.Backend = PreparationBackend();
		Owner->GetSelectedResource(true)->BeginCacheShaders(Mode);
	}

	auto DMaterialInterface::CacheResourceShadersForRendering(ERHIFeatureLevel Level, EMaterialShaderPrecompileMode Mode) -> void
	{ CacheResourceShadersForRendering(Level, GetMaterialQualityLevel(), Mode); }

	auto DMaterialInterface::CacheResourceShadersForRendering(ERHIFeatureLevel Level, EMaterialQualityLevel Quality, EMaterialShaderPrecompileMode Mode) -> void
	{
		CheckGameThread();
		if (Mode == EMaterialShaderPrecompileMode::None || IsPendingKill()
			|| !IsSupportedMaterialFeatureLevel(Level) || !IsSupportedMaterialQualityLevel(Quality)) return;
		auto* Owner = ResolveShaderResourceOwner();
		if (Owner && !Owner->IsPendingKill()) Owner->GetCompilationResource(Level, Quality, true)->BeginCacheShaders(Mode);
	}

	auto FMaterial::BuildShaderMapId() const -> FMaterialShaderMapId
	{
		CheckGameThread();
		if (GetAssetRuntimeConfiguration().RequiresCookedPayload())
			return ShaderMap ? ShaderMap->ShaderMapId : FMaterialShaderMapId{};
		const auto* Owner = Cast<DMaterialInterface>(Material.Get());
		if (!IsValid(Owner)) return {};
		FMaterialCompilerEnvironment Environment;
		FMaterialShaderSelection Selection;
		if (!BuildMaterialCompilerEnvironment(Environment, *Owner, Configuration, Selection)) return {};
		if (!ResolveMaterialExpressionDependencies(*Owner, Environment)) return {};
		return BuildAuthoredShaderMapId(Environment, Owner->GetStaticProperties(), *Selection);
	}

	auto FMaterial::FinishCompilation() const -> void
	{
		CheckGameThread();
		if (auto Request = Compilation.lock()) FShaderCompilingManager::Get().FinishResourceCompilation(Request->Resource);
	}

	auto FMaterial::BeginCacheShaders(EMaterialShaderPrecompileMode Mode) -> void
	{
		CheckGameThread();
		auto* Owner = Cast<DMaterialInterface>(Material.Get());
		if (Mode == EMaterialShaderPrecompileMode::None || !IsValid(Owner)) return;
		const auto Resource = shared_from_this();
		const bool Synchronous = Mode == EMaterialShaderPrecompileMode::Synchronous;
		bRequested = true;
		const auto FailPreparation = [&](std::string Message) {
			Private::FMaterialCompilationLifecycle::ResetRequest(*Owner, Resource);
			Diagnostics.push_back({.Message = std::move(Message)});
			bRequested = false;
			RetireProgram(*Owner, nullptr);
		};
		if (Configuration.FeatureLevel > PreparationFeatureLevel())
			return FailPreparation("Material feature level exceeds RHI capability.");
		if (GetAssetRuntimeConfiguration().RequiresCookedPayload())
		{
			if (ShaderMap && Outcome == EMaterialCompileState::Ready) { bRequested = false; return; }
			if (!Owner->CookedProgramData.HasData()) return FailPreparation("Cooked material programs are unavailable.");
			auto Read = Owner->CookedProgramData.AcquireRead();
			if (!Read) return FailPreparation(Read.error().Message);
			auto Result = DecodeMaterialCookedMap(Read->GetBytes(), GetAssetRuntimeConfiguration().GetCookTargetPlatform(), Configuration);
			if (!Result) return FailPreparation(Result.error());
			const auto& Map = Result->GetShaderMap();
			const auto& Output = Map.GetCompilationOutput();
			FResolvedMaterialProperties Resolved;
			if (!ResolveMaterialProperties(*Owner, Resolved)) return FailPreparation("Missing cooked material owner.");
			const auto* Root = Cast<DMaterial>(ResolveObjectKey(Resolved.Root));
			if (!Root || Root->GetDomain() != Output.Domain || Output.StaticProperties != CanonicalizeMaterialShaderProperties(Resolved.Properties))
				return FailPreparation("Cooked material properties do not match the asset.");
			for (const auto& Collection : Result->ActiveCollections)
			{
				FSoftObjectPath Path;
				if (!FSoftObjectPath::TryCreate(Collection.AssetPath, Path) || !LoadObject<DMaterialParameterCollection>(Path))
					return FailPreparation("Missing cooked material parameter collection.");
			}
			FMaterialCompilerEnvironment Environment;
			Environment.Target = Map.Target;
			Environment.FeatureLevel = Configuration.FeatureLevel;
			Environment.Quality = Configuration.Quality;
			RequestedInput = Owner->CaptureCompilationInputStamp(*Resource);
			Diagnostics.clear();
			SetGameThreadShaderMap(*Owner, FMaterialShaderMap::Register(Result->ShaderMap), Environment, Map.RequiredEntries,
				Result->ActiveCollections, Resolved.Properties, false, std::nullopt, nullptr);
			bRequested = false;
			return;
		}
		for (;;)
		{
			Owner->RefreshShaderDependencies(*Resource);
			const auto Stamp = Owner->CaptureCompilationInputStamp(*Resource);
			const bool SameInput = RequestedInput == Stamp;
			if (!SameInput)
			{
				FShaderCompilingManager::Get().CancelCompilation(Resource);
				Outcome = EMaterialCompileState::NeverRequested;
			}
			if (SameInput && HasPendingPreparation())
			{
				if (!Synchronous) return;
				FinishCompilation();
			}
			else if (SameInput && Outcome == EMaterialCompileState::Ready)
			{ bRequested = false; return; }
			else
			{
				Owner->RequestProgramCompile(nullptr, std::nullopt, Resource);
				if (HasPendingPreparation())
				{
					if (Synchronous) FinishCompilation();
					else Private::GetMaterialPreparationQueue().Add(Material);
				}
			}
			if (!Synchronous || Stamp == Owner->CaptureCompilationInputStamp(*Resource)) return;
		}
	}

	auto DMaterialInterface::GetGameThreadShaderMap(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const -> std::shared_ptr<const FMaterialShaderMap>
	{
		const auto* Resource = GetMaterialResource(Level, Quality);
		return Resource ? Resource->ShaderMap : nullptr;
	}

	auto DMaterialInterface::GetMaterialResource(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const -> const FMaterialResource*
	{
		if (!IsSupportedMaterialFeatureLevel(Level) || !IsSupportedMaterialQualityLevel(Quality)) return nullptr;
		const auto* Owner = ResolveShaderResourceOwner();
		return Owner ? Owner->GetCompilationResource(Level, Quality).get() : nullptr;
	}
	auto DMaterialInterface::GetMaterialResourceProperties(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const -> FMaterialStaticProperties
	{
		const auto* Resource = GetMaterialResource(Level, Quality);
		return Resource ? ResolveResourceProperties(*Resource) : FMaterialStaticProperties{};
	}
	auto DMaterialInterface::GetMaterialRenderParameters(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const -> FMaterialInstanceParameterSet
	{
		const auto* Resource = GetMaterialResource(Level, Quality);
		return Resource ? BuildMaterialRenderParameters(*Resource) : FMaterialInstanceParameterSet{};
	}

	auto DMaterialInterface::GetMaterialCompileStatus(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const -> FMaterialCompileStatus
	{
		if (!IsSupportedMaterialFeatureLevel(Level) || !IsSupportedMaterialQualityLevel(Quality)) return {.State = EMaterialCompileState::Failed};
		const auto* Owner = ResolveShaderResourceOwner();
		return Owner ? Owner->GetResourceCompileStatus(Owner->GetCompilationResource(Level, Quality)) : FMaterialCompileStatus{};
	}

	auto DMaterialInterface::GetMaterialCompileDiagnostics(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const
		-> std::span<const FMaterialProgramDiagnostic>
	{
		if (!IsSupportedMaterialFeatureLevel(Level) || !IsSupportedMaterialQualityLevel(Quality))
		{
			static const std::array Diagnostics{FMaterialProgramDiagnostic{.Message = "Unsupported material configuration."}};
			return Diagnostics;
		}
		const auto* Owner = ResolveShaderResourceOwner();
		if (!Owner)
		{
			static const std::array Diagnostics{FMaterialProgramDiagnostic{.Message = "Missing material parent."}};
			return Diagnostics;
		}
		const auto Resource = Owner->GetCompilationResource(Level, Quality);
		return Resource ? std::span<const FMaterialProgramDiagnostic>(Resource->Diagnostics) : std::span<const FMaterialProgramDiagnostic>{};
	}

	auto DMaterialInterface::HasReferencedRenderProxy(const FMaterialCompilationConfiguration& Key) const -> bool
	{
		const auto It = ConfiguredRenderProxies.find(Key);
		return It != ConfiguredRenderProxies.end() && It->second.Proxy->GetRefCount() > 1;
	}

	auto DMaterialInterface::GetRenderProxy(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const -> FMaterialRenderProxyRef
	{
		CheckGameThread();
		if (IsTemplateObject() || !bAcceptingMaterialProxyPublications
			|| !IsSupportedMaterialFeatureLevel(Level) || !IsSupportedMaterialQualityLevel(Quality)) return {};
		auto& Entry = ConfiguredRenderProxies[{Level, Quality, PreparationBackend()}];
		if (!Entry.Proxy) Entry.Proxy = MakeRefCount<FMaterialRenderProxy>();
		if (IsRenderingThreadRunning())
		{
			if (!Entry.bInitialized)
			{
				SubmitMaterialProxyUpdates(*Entry.Proxy, GetMaterialResource(Level, Quality), EMaterialRenderDirtyFlags::AllRenderState);
				Entry.bInitialized = true;
			}
			Entry.Proxy->SetCompiling_GameThread(GetMaterialCompileStatus(Level, Quality).State == EMaterialCompileState::Running);
		}
		return Entry.Proxy;
	}

	auto DMaterialInterface::PublishCompilationResources(EMaterialRenderDirtyFlags Flags, std::span<const FMaterialParameterInfo> ChangedParameters) const -> void
	{
		if (!bAcceptingMaterialProxyPublications) return;
		const bool bLocalProgram = ResolveShaderResourceOwner() == this;
		for (const auto& Resource : CompilationState.Resources)
		{
			if (bLocalProgram && Resource->ShaderMap && EnumHasAnyFlags(Flags,
				EMaterialRenderDirtyFlags::ShaderMap | EMaterialRenderDirtyFlags::ParentChain | EMaterialRenderDirtyFlags::DynamicParameters)
				&& !Resource->ShaderMap->HasCompatibleParameters(*this))
			{
				Resource->ClearAcceptedProgram();
				Resource->Diagnostics.push_back({.Message = "Material parameters no longer match the compiled shader map."});
			}
			if (bLocalProgram && Resource->ShaderMap && EnumHasAnyFlags(Flags, EMaterialRenderDirtyFlags::ShaderMap
				| EMaterialRenderDirtyFlags::ParentChain | EMaterialRenderDirtyFlags::PipelineState))
				Resource->AcceptedProperties = ResolveResourceProperties(*Resource);
			if (bLocalProgram && (Resource->bRequested || !Resource->Compilation.expired()))
				Private::GetMaterialPreparationQueue().Add(FWeakObjectPtr(const_cast<DMaterialInterface*>(this)));
		}
		for (auto& [Key, Entry] : ConfiguredRenderProxies)
		{
			if (Key.Backend == PreparationBackend() && IsRenderingThreadRunning())
			{
				SubmitMaterialProxyUpdates(*Entry.Proxy, GetMaterialResource(Key.FeatureLevel, Key.Quality),
					Entry.bInitialized ? Flags : EMaterialRenderDirtyFlags::AllRenderState, ChangedParameters);
				Entry.bInitialized = true;
			}
			if (bLocalProgram && Entry.Proxy->GetRefCount() > 1)
				Private::GetMaterialPreparationQueue().Add(FWeakObjectPtr(const_cast<DMaterialInterface*>(this)));
		}
	}

	auto DMaterialInterface::ReleaseCompilationResources() -> void
	{
		CancelResourceCompilation();
		for (const auto& Resource : CompilationState.Resources)
			MaterialReload::Forget(*Resource);
		for (auto& [Key, Entry] : ConfiguredRenderProxies)
			ReleaseMaterialRenderProxy_GameThread(std::move(Entry.Proxy));
		ConfiguredRenderProxies.clear();
	}

	auto DMaterialInterface::ReloadResourceShaders(const std::shared_ptr<FMaterialResource>& Resource, EMaterialShaderReloadScope Scope) -> void
	{
		if (ResolveShaderResourceOwner() != this || IsTemplateObject() || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		if (Scope == EMaterialShaderReloadScope::All)
			Resource->ShaderDependencyGeneration = GetShaderReloadGeneration();
		else
		{
			const bool Demanded = Resource->bRequested || !Resource->Compilation.expired()
				|| HasReferencedRenderProxy(Resource->Configuration)
				|| (Resource->Configuration == CompilationState.SelectedConfiguration && MaterialRenderProxy && MaterialRenderProxy->GetRefCount() > 1);
			if (!Demanded) return;
			RefreshShaderDependencies(*Resource);
			if (!Resource->RequestId || Resource->RequestedInput.ShaderRevision == Resource->ShaderDependencyGeneration) return;
		}
		RequestProgramCompile(nullptr, std::nullopt, Resource);
	}

	auto DMaterialInterface::PumpResourcePreparations(const FAssetCompileProcessParams& Params) -> bool
	{
		if (ResolveShaderResourceOwner() != this) return false;
		for (const auto& [Key, Entry] : ConfiguredRenderProxies)
			if (Entry.Proxy->GetRefCount() > 1) GetCompilationResource(Key, true);
		bool Pending = false;
		// Capture resources: starting a request may select or allocate another configuration.
		const auto Resources = CompilationState.Resources;
		for (const auto& Resource : Resources)
		{
			if (Params.Deadline && std::chrono::steady_clock::now() >= *Params.Deadline) return true;
			const bool Demanded = Resource->bRequested || HasReferencedRenderProxy(Resource->Configuration);
			if (Demanded && Resource->RequestedInput != CaptureCompilationInputStamp(*Resource)
				&& CompilationState.SubmittedRevision == CompilationState.AuthoredRevision)
				Resource->BeginCacheShaders(EMaterialShaderPrecompileMode::Background);
			Pending |= Resource->HasPendingPreparation();
		}
		return Pending;
	}

	auto DMaterialInterface::CancelResourceCompilation() -> void
	{
		for (const auto& Resource : CompilationState.Resources)
		{
			if (Resource->HasPendingPreparation()) Resource->Outcome = EMaterialCompileState::Canceled;
			FShaderCompilingManager::Get().CancelCompilation(Resource);
			Resource->bRequested = false;
		}
	}

}
