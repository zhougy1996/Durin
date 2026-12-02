#include "Shader/ShaderCompilerCore.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialProgramCompiler.h"
#include "MaterialPreparationQueue.h"
#include "MaterialShaderReload.h"
#include "MaterialTranslatedProgram.h"
#include "Asset/Asset.h"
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
		const FMaterialCompilationConfiguration Key{Level, Quality, PreparationBackend()};
		for (const auto& Resource : CompilationState.Resources)
			if (Resource->Configuration == Key) return Resource;
		if (!Create) return {};
		auto Resource = std::make_shared<FMaterialResource>(Key);
		Resource->Material.SetKey(FObjectKey(this));
		CompilationState.Resources.push_back(Resource);
		return Resource;
	}

	auto DMaterialInterface::GetRenderingCompilationResource() const -> std::shared_ptr<FMaterialResource>
	{ return GetCompilationResource(PreparationFeatureLevel(), GetMaterialQualityLevel(), true); }

	auto DMaterialInterface::CaptureCompilationInputStamp(const FMaterialResource& Resource) const -> FMaterialCompilationInputStamp
	{
		return {CompilationState.AuthoredRevision, Resource.ShaderDependencyGeneration};
	}

	// A reload generation expires the source fingerprint cache. The material remains current
	// when its selected roots still match the installed map or the in-flight snapshot.
	auto DMaterialInterface::RefreshShaderDependencies(FMaterialResource& Resource) const -> void
	{
		if (GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		MaterialReload::Discover();
		const uint64 Generation = Resource.ShaderDependencyGeneration;
		if (Resource.LastShaderDependencyCheck == Generation) return;
		Resource.LastShaderDependencyCheck = Generation;

		const auto Request = Resource.Compilation.lock();
		const bool Pending = Request && Request->Selection;
		const auto* Map = Resource.CompiledProgram ? &Resource.CompiledProgram->GetShaderMap() : nullptr;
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
		Status.bCurrent = !GetAssetRuntimeConfiguration().RequiresCookedPayload() && Resource->CompiledProgram
			&& Resource->CompiledProgram->GetShaderMap().ShaderMapId.IsValid()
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
		if (IsDynamicInstance()) return IsValid(GetParent()) ? GetParent()->GetMaterialCompileDebugInfo() : FMaterialCompileDebugInfo{};
		const auto& Configuration = CompilationState.SelectedResource->Configuration;
		return GetMaterialCompileDebugInfo(Configuration.FeatureLevel, Configuration.Quality);
	}

	auto DMaterialInterface::GetMaterialCompileDebugInfo(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const -> FMaterialCompileDebugInfo
	{
		CheckGameThread();
		if (IsDynamicInstance()) return IsValid(GetParent()) ? GetParent()->GetMaterialCompileDebugInfo(Level, Quality) : FMaterialCompileDebugInfo{};
		FMaterialCompileDebugInfo Info;
		Info.AuthoredRevision = CompilationState.AuthoredRevision;
		Info.SubmittedRevision = CompilationState.SubmittedRevision;
		if (const auto Resource = GetCompilationResource(Level, Quality)) {
			Info.CompiledRevision = Resource->CompiledRevision;
			Info.CompiledDependencyRevision = Resource->CompiledDependencyRevision;
			Info.RequestId = Resource->RequestId;
			Info.CacheInfo = Resource->CacheInfo;
			if (const auto Program = Resource->CompiledProgram) {
				Info.CompiledIdentity = Program->GetShaderMap().ShaderMapId;
				Info.Target = Program->GetShaderMap().Target;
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
		if (IsDynamicInstance()) { if (IsValid(GetParent())) GetParent()->CacheResourceShadersForRendering(Mode); return; }
		const auto& Key = CompilationState.SelectedResource->Configuration;
		CompilationState.SelectedResource = GetCompilationResource(Key.FeatureLevel, Key.Quality, true);
		CompilationState.SelectedResource->BeginCacheShaders(Mode);
	}

	auto DMaterialInterface::CacheResourceShadersForRendering(ERHIFeatureLevel Level, EMaterialShaderPrecompileMode Mode) -> void
	{ CacheResourceShadersForRendering(Level, GetMaterialQualityLevel(), Mode); }

	auto DMaterialInterface::CacheResourceShadersForRendering(ERHIFeatureLevel Level, EMaterialQualityLevel Quality, EMaterialShaderPrecompileMode Mode) -> void
	{
		CheckGameThread();
		if (Mode == EMaterialShaderPrecompileMode::None || IsPendingKill()
			|| !IsSupportedMaterialFeatureLevel(Level) || !IsSupportedMaterialQualityLevel(Quality)) return;
		if (IsDynamicInstance()) { if (IsValid(GetParent())) GetParent()->CacheResourceShadersForRendering(Level, Quality, Mode); return; }
		GetCompilationResource(Level, Quality, true)->BeginCacheShaders(Mode);
	}

	auto FMaterial::BuildShaderMapId() const -> FMaterialShaderMapId
	{
		CheckGameThread();
		if (GetAssetRuntimeConfiguration().RequiresCookedPayload())
			return {};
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
			return FailPreparation("Cooked material programs are unavailable.");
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

	auto DMaterialInterface::GetAcceptedCompiledProgram(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const -> std::shared_ptr<const FMaterialProgram>
	{
		if (!IsSupportedMaterialFeatureLevel(Level) || !IsSupportedMaterialQualityLevel(Quality)) return {};
		if (IsDynamicInstance()) return IsValid(GetParent()) ? GetParent()->GetAcceptedCompiledProgram(Level, Quality) : nullptr;
		const auto Resource = GetCompilationResource(Level, Quality);
		return Resource ? Resource->CompiledProgram : nullptr;
	}

	auto DMaterialInterface::GetMaterialResource(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const -> const FMaterialResource*
	{
		if (!IsSupportedMaterialFeatureLevel(Level) || !IsSupportedMaterialQualityLevel(Quality)) return nullptr;
		if (IsDynamicInstance()) return IsValid(GetParent()) ? GetParent()->GetMaterialResource(Level, Quality) : nullptr;
		return GetCompilationResource(Level, Quality).get();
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
		if (IsDynamicInstance()) return IsValid(GetParent()) ? GetParent()->GetMaterialCompileStatus(Level, Quality) : FMaterialCompileStatus{};
		auto Status = GetResourceCompileStatus(GetCompilationResource(Level, Quality));
		return Status;
	}

	auto DMaterialInterface::GetMaterialCompileDiagnostics(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const
		-> std::span<const FMaterialProgramDiagnostic>
	{
		if (!IsSupportedMaterialFeatureLevel(Level) || !IsSupportedMaterialQualityLevel(Quality))
		{
			static const std::array Diagnostics{FMaterialProgramDiagnostic{.Message = "Unsupported material configuration."}};
			return Diagnostics;
		}
		if (IsDynamicInstance())
		{
			if (auto* Parent = GetParent(); IsValid(Parent)) return Parent->GetMaterialCompileDiagnostics(Level, Quality);
			static const std::array Diagnostics{FMaterialProgramDiagnostic{.Message = "Missing material parent."}};
			return Diagnostics;
		}
		const auto Resource = GetCompilationResource(Level, Quality);
		return Resource ? std::span<const FMaterialProgramDiagnostic>(Resource->Diagnostics) : std::span<const FMaterialProgramDiagnostic>{};
	}

	auto DMaterialInterface::GetRenderProxy(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const -> FMaterialRenderProxyRef
	{
		CheckGameThread();
		if (IsTemplateObject() || !bAcceptingMaterialProxyPublications
			|| !IsSupportedMaterialFeatureLevel(Level) || !IsSupportedMaterialQualityLevel(Quality)) return {};
		const auto Resource = GetCompilationResource(Level, Quality, true);
		if (!Resource->Proxy) { Resource->Proxy = MakeRefCount<FMaterialRenderProxy>(); Resource->bProxyInitialized = false; }
		if (!Resource->bProxyInitialized && IsRenderingThreadRunning())
		{
			SubmitMaterialProxyUpdates(*Resource->Proxy, GetMaterialResource(Level, Quality), EMaterialRenderDirtyFlags::AllRenderState);
			Resource->bProxyInitialized = true;
		}
		if (IsRenderingThreadRunning())
			Resource->Proxy->SetCompiling_GameThread(GetMaterialCompileStatus(Level, Quality).State == EMaterialCompileState::Running);
		return Resource->Proxy;
	}

	auto DMaterialInterface::PublishCompilationResources(EMaterialRenderDirtyFlags Flags, std::span<const FMaterialParameterInfo> ChangedParameters) const -> void
	{
		if (!bAcceptingMaterialProxyPublications) return;
		for (const auto& Resource : CompilationState.Resources)
		{
			// Defaults belong to the immutable program, never to the resource or proxy.
			if (!IsDynamicInstance() && Resource->CompiledProgram)
			{
				if (EnumHasAnyFlags(Flags, EMaterialRenderDirtyFlags::ShaderMap
					| EMaterialRenderDirtyFlags::ParentChain | EMaterialRenderDirtyFlags::DynamicParameters))
				{
					Resource->CompiledProgram = BindMaterialDefaultParameters(Resource->CompiledProgram);
					if (!Resource->CompiledProgram)
						Resource->Diagnostics.push_back({.Message = "Material default parameters no longer match the compiled shader map."});
				}
				if (EnumHasAnyFlags(Flags, EMaterialRenderDirtyFlags::ShaderMap
					| EMaterialRenderDirtyFlags::ParentChain | EMaterialRenderDirtyFlags::PipelineState))
					Resource->AcceptedProperties = ResolveResourceProperties(*Resource);
			}
			if (Resource->Proxy && Resource->Configuration.Backend == PreparationBackend()
				&& IsRenderingThreadRunning())
			{
				SubmitMaterialProxyUpdates(*Resource->Proxy, GetMaterialResource(Resource->Configuration.FeatureLevel, Resource->Configuration.Quality),
					Resource->bProxyInitialized ? Flags : EMaterialRenderDirtyFlags::AllRenderState, ChangedParameters);
				Resource->bProxyInitialized = true;
			}
			if (!IsDynamicInstance() && (Resource->bRequested || !Resource->Compilation.expired()
				|| (Resource->Proxy && Resource->Proxy->GetRefCount() > 1)))
				Private::GetMaterialPreparationQueue().Add(FWeakObjectPtr(const_cast<DMaterialInterface*>(this)));
		}
	}

	auto DMaterialInterface::ReleaseCompilationResources() -> void
	{
		CancelResourceCompilation();
		for (const auto& Resource : CompilationState.Resources)
		{
			MaterialReload::Forget(*Resource);
			ReleaseMaterialRenderProxy_GameThread(std::move(Resource->Proxy));
		}
	}

	auto DMaterialInterface::ReloadResourceShaders(const std::shared_ptr<FMaterialResource>& Resource, EMaterialShaderReloadScope Scope) -> void
	{
		if (IsDynamicInstance() || IsTemplateObject() || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		if (Scope == EMaterialShaderReloadScope::All)
			Resource->ShaderDependencyGeneration = GetShaderReloadGeneration();
		else
		{
			const bool Demanded = Resource->bRequested || !Resource->Compilation.expired()
				|| (Resource->Proxy && Resource->Proxy->GetRefCount() > 1)
				|| (Resource == CompilationState.SelectedResource && MaterialRenderProxy && MaterialRenderProxy->GetRefCount() > 1);
			if (!Demanded) return;
			RefreshShaderDependencies(*Resource);
			if (!Resource->RequestId || Resource->RequestedInput.ShaderRevision == Resource->ShaderDependencyGeneration) return;
		}
		RequestProgramCompile(nullptr, std::nullopt, Resource);
	}

	auto DMaterialInterface::PumpResourcePreparations(const FAssetCompileProcessParams& Params) -> bool
	{
		bool Pending = false;
		// Capture resources: starting a request may select or allocate another configuration.
		const auto Resources = CompilationState.Resources;
		for (const auto& Resource : Resources)
		{
			if (Params.Deadline && std::chrono::steady_clock::now() >= *Params.Deadline) return true;
			if (IsDynamicInstance()) continue;
			const bool Demanded = Resource->bRequested || (Resource->Proxy && Resource->Proxy->GetRefCount() > 1);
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
