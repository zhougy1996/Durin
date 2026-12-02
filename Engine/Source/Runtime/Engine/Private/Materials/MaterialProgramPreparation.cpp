#include "Shader/ShaderCompilerCore.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialCookedProgram.h"
#include "MaterialPreparationQueue.h"
#include "MaterialShaderReload.h"
#include "MaterialPreparedProgram.h"
#include "Asset/Asset.h"
#include "Asset/AssetCompilationNotifications.h"
#include "DObject/WeakObjectPtr.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include "Threading/TaskRuntime.h"
#include "Threading/RunnableThread.h"
#include "Shader/ShaderCompilingManager.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialCompileTypes.h"
#include "Materials/MaterialShaderMap.h"
#include "RenderingThread.h"

namespace Durin
{
	struct FMaterialProgramDecodeResult
	{
		std::atomic_bool Canceled = false;
		FMaterialStaticProperties Properties;
		std::shared_ptr<const FMaterialProgram> Program;
		std::string Diagnostic;
	};
	// Workers retain the detached decode result. The resource owns the package request.
	struct FMaterialProgramPreparationState
	{
		std::optional<FPackageResourceRequest> Request;
		std::shared_ptr<FMaterialProgramDecodeResult> Result = std::make_shared<FMaterialProgramDecodeResult>();
		~FMaterialProgramPreparationState() { Result->Canceled = true; }
	};
	static auto PreparationBackend() -> ERHIBackend
	{
		return GetActiveRHIBackend().value_or(ResolveRHIBackend(std::getenv("DURIN_RHI_BACKEND")).value_or(ERHIBackend::Vulkan));
	}
	static auto PreparationFeatureLevel() -> ERHIFeatureLevel
	{
		return GDynamicRHI && GDynamicRHI->RHIGetCapabilities() ? GDynamicRHI->RHIGetCapabilities()->FeatureLevel : ERHIFeatureLevel::SM5;
	}
	static auto BeginCookedPreparation(const FBulkData& Data, const FMaterialCompilationConfiguration& Configuration, bool Synchronous)
		-> std::shared_ptr<FMaterialProgramPreparationState>
	{
		auto State = std::make_shared<FMaterialProgramPreparationState>();
		const auto Metadata = Data.GetMetadata();
		if (Metadata.Range.Resource && Metadata.Range.Resource->IsRetired())
		{
			State->Result->Diagnostic = "Cooked program resource was retired before publication.";
			return State;
		}
		if (Metadata.LogicalSize == 0 || Metadata.LogicalSize > MaterialCookedProgramMaxPayloadBytes)
		{
			State->Result->Diagnostic = "Cooked program preparation requires bounded cooked data.";
			return State;
		}
		const auto Decode = [Result = State->Result, Configuration](FByteView Bytes) {
			const auto Decoded = DecodeMaterialCookedProgramFamily(Bytes,
				Configuration.Backend == ERHIBackend::Metal ? ECookTargetPlatform::MacOS : ECookTargetPlatform::Win64,
				ECookTargetProfile::Game, Configuration.Quality, Configuration.FeatureLevel, {}, Result->Properties, Result->Program);
			if (!Decoded) Result->Diagnostic = Decoded.error();
		};
		FBulkData Snapshot = Data;
		if (Synchronous)
		{
			auto Read = Snapshot.AcquireRead();
			if (Read) Decode(Read->GetBytes());
			else State->Result->Diagnostic = Read.error().Message;
		}
		else if (IsTaskSchedulerRunning())
		{
			State->Request = FPackageResourceRequest::Transform(Snapshot.ReloadAsync(),
				[Result = State->Result, Decode](FPackageResourceReadResult Read) {
					if (Read && !Result->Canceled) Decode(Read->GetBytes());
					return Read;
				});
		}
		else State->Result->Diagnostic = "Cooked program task scheduler stopped before admission.";
		return State;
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

	static auto MaterialShaderRevision(const FMaterialResource& Resource) -> uint64
	{
		return GetAssetRuntimeConfiguration().RequiresCookedPayload() ? GetShaderReloadGeneration() : Resource.ShaderDependencyGeneration;
	}

	auto DMaterialInterface::CaptureCompilationInputStamp(const FMaterialResource& Resource) const -> FMaterialCompilationInputStamp
	{
		return {CompilationState.AuthoredRevision, MaterialShaderRevision(Resource), CookedProgramData.GetContentRevision(),
			GetAssetRuntimeConfiguration().RequiresCookedPayload(), GetAssetRuntimeConfiguration().GetCookRoot(),
			GetAssetRuntimeConfiguration().GetCookTargetPlatform()};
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
		Status.bCurrent = Resource->CompiledProgram
			&& Resource->CompiledProgram->GetShaderMap().ShaderMapId.IsValid()
			&& Resource->CompiledRevision == CompilationState.AuthoredRevision
			&& Resource->CompiledDependencyRevision == MaterialShaderRevision(*Resource);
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
			return CompiledProgram ? CompiledProgram->GetShaderMap().ShaderMapId : FMaterialShaderMapId{};
		const auto* Owner = Cast<DMaterialInterface>(Material.Get());
		if (!IsValid(Owner)) return {};
		FMaterialCompilerEnvironment Environment;
		FMaterialShaderSelection Selection;
		if (!BuildMaterialCompilerEnvironment(Environment, *Owner, {Configuration.Quality, Configuration.FeatureLevel}, {}, Selection)) return {};
		if (!ResolveMaterialExpressionDependencies(*Owner, Environment)) return {};
		return BuildAuthoredShaderMapId(Environment, Owner->GetStaticProperties(), *Selection);
	}

	auto FMaterial::FinishCompilation() const -> void
	{
		CheckGameThread();
		if (CookedPreparation)
		{
			auto* Owner = Cast<DMaterialInterface>(Material.Get());
			if (IsValid(Owner) && Owner->FinishCookedPreparation(const_cast<FMaterial&>(*this), true))
				AssetPrivate::PublishCompiledAssets(FName("Durin.Shader"), {Material});
		}
		else if (auto Request = Compilation.lock()) FShaderCompilingManager::Get().FinishResourceCompilation(Request->Resource);
	}

	auto FMaterial::BeginCacheShaders(EMaterialShaderPrecompileMode Mode) -> void
	{
		CheckGameThread();
		auto* Owner = Cast<DMaterialInterface>(Material.Get());
		if (Mode == EMaterialShaderPrecompileMode::None || !IsValid(Owner)) return;
		const auto Resource = shared_from_this();
		const bool Synchronous = Mode == EMaterialShaderPrecompileMode::Synchronous;
		bRequested = true;
		if (Configuration.FeatureLevel > PreparationFeatureLevel())
		{
			Private::FMaterialCompilationLifecycle::ResetRequest(*Owner, Resource);
			Outcome = EMaterialCompileState::Failed;
			CookDiagnostic = "Material feature level exceeds RHI capability.";
			bRequested = false;
			ClearAcceptedProgram();
			Owner->MarkRenderDataDirty(EMaterialRenderDirtyFlags::ShaderMap | EMaterialRenderDirtyFlags::PipelineState);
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
				CookedPreparation.reset();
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
				if (Stamp.bCooked)
				{
					Private::FMaterialCompilationLifecycle::ResetRequest(*Owner, Resource);
					CookedPreparation = BeginCookedPreparation(Owner->GetCookedProgramData(), Configuration, Synchronous);
				}
				else
				{
					Owner->RequestProgramCompile(nullptr, std::nullopt, Resource);
				}
				if (HasPendingPreparation())
				{
					if (Synchronous) FinishCompilation();
					else Private::GetMaterialPreparationQueue().Add(Material);
				}
			}
			if (!Synchronous || Stamp == Owner->CaptureCompilationInputStamp(*Resource)) return;
		}
	}

	auto DMaterialInterface::FinishCookedPreparation(FMaterialResource& Resource, bool Synchronous) -> bool
	{
		const auto State = Resource.CookedPreparation;
		if (!State) return false;
		std::string Error;
		const auto Metadata = CookedProgramData.GetMetadata();
		if (Metadata.Range.Resource && Metadata.Range.Resource->IsRetired())
			Error = "Cooked program resource was retired before publication.";
		else if (State->Request)
		{
			if (!Synchronous && !State->Request->IsReady() && IsTaskSchedulerRunning()) return false;
			const auto Read = State->Request->GetResult();
			if (!Read) Error = FormatPackageResourceReadError(Read);
		}
		if (Error.empty()) Error = State->Result->Diagnostic;
		std::shared_ptr<const FMaterialProgram> Program;
		if (Error.empty())
		{
			auto Validated = ValidatePreparedMaterialProgram(State->Result->Properties, State->Result->Program);
			if (Validated) Program = std::move(*Validated);
			else Error = Validated.error();
		}
		// Resolving live collection assets can reenter the material loader.
		if (Resource.CookedPreparation != State) return false;
		Resource.CookedPreparation.reset();
		if (Resource.RequestedInput != CaptureCompilationInputStamp(Resource)) return false;
		Resource.bRequested = false;
		if (!Error.empty())
		{
			Resource.CookDiagnostic = Error;
			Resource.Diagnostics = {{.Message = std::move(Error)}};
			Resource.RetireProgram(*this, nullptr);
			return false;
		}
		InstallCookedProgram(Resource, State->Result->Properties, std::move(Program));
		return true;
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

	auto DMaterialInterface::GetMaterialCookDiagnostic(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const -> std::string
	{
		if (!IsSupportedMaterialFeatureLevel(Level) || !IsSupportedMaterialQualityLevel(Quality)) return "Unsupported material configuration.";
		if (IsDynamicInstance()) return IsValid(GetParent()) ? GetParent()->GetMaterialCookDiagnostic(Level, Quality) : "Missing material parent.";
		const auto Resource = GetCompilationResource(Level, Quality);
		if (!Resource) return {};
		if (!Resource->CookDiagnostic.empty()) return Resource->CookDiagnostic;
		return Resource->Diagnostics.empty() ? std::string{} : FormatMaterialProgramDiagnostics(Resource->Diagnostics, "Material compilation failed.");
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
					Resource->CompiledProgram = BindMaterialDefaultParameters(Resource->CompiledProgram);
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

	auto DMaterialInterface::PumpResourcePreparations(const FAssetCompileProcessParams& Params, std::vector<FWeakObjectPtr>& Published) -> bool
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
			if (FinishCookedPreparation(*Resource, false)) Published.emplace_back(this);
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
			Resource->CookedPreparation.reset();
			Resource->bRequested = false;
		}
	}

}
