#include "Shader/ShaderCompilerCore.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialCookedProgram.h"
#include "MaterialPreparationQueue.h"
#include "MaterialShaderReload.h"
#include "MaterialPreparedProgram.h"
#include "Asset/Asset.h"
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
	// Only request identity and detached work live here. The material owns compile
	// status, diagnostics and the accepted render program.
	struct FMaterialProgramPreparationState
	{
		FMaterialCompilationConfiguration Configuration;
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
	struct FPreparedMaterialProgram
	{
		FMaterialStaticProperties Properties;
		std::shared_ptr<const FMaterialProgram> Program;
	};
	static auto CreateProgramPreparation(const FMaterialCompilationConfiguration& Configuration)
		-> std::shared_ptr<FMaterialProgramPreparationState>
	{
		auto State = std::make_shared<FMaterialProgramPreparationState>();
		State->Configuration = Configuration;
		return State;
	}
	static auto PollProgramPreparation(const DMaterialInterface& Material,
		const std::shared_ptr<FMaterialProgramPreparationState>& State, bool bSynchronous)
		-> std::expected<std::optional<FPreparedMaterialProgram>, std::string>
	{
		const auto Finish = [](std::string Diagnostic)
			-> std::expected<std::optional<FPreparedMaterialProgram>, std::string> {
			return std::unexpected(std::move(Diagnostic));
		};
		const auto Metadata = Material.GetCookedProgramData().GetMetadata();
		if (Metadata.Range.Resource && Metadata.Range.Resource->IsRetired())
			return Finish("Cooked program resource was retired before publication.");
		if (!State->Request)
		{
			if (Metadata.LogicalSize == 0 || Metadata.LogicalSize > MaterialCookedProgramMaxPayloadBytes)
				return Finish("Cooked program preparation requires bounded cooked data.");
			const auto Decode = [Result = State->Result, Quality = State->Configuration.Quality,
				Level = State->Configuration.FeatureLevel, Backend = State->Configuration.Backend](FByteView Bytes) {
				const auto Decoded = DecodeMaterialCookedProgramFamily(Bytes,
					Backend == ERHIBackend::Metal ? ECookTargetPlatform::MacOS : ECookTargetPlatform::Win64,
					ECookTargetProfile::Game, Quality, Level, {}, Result->Properties, Result->Program);
				if (!Decoded) Result->Diagnostic = Decoded.error();
			};
			if (bSynchronous)
			{
				FBulkData Snapshot = Material.GetCookedProgramData();
				auto Read = Snapshot.AcquireRead();
				if (!Read) return Finish(Read.error().Message);
				Decode(Read->GetBytes());
			}
			else
			{
				if (!IsTaskSchedulerRunning())
					return Finish("Cooked program task scheduler stopped before admission.");

				FBulkData Snapshot = Material.GetCookedProgramData();
				State->Request = FPackageResourceRequest::Transform(Snapshot.ReloadAsync(),
					[Result = State->Result, Decode](FPackageResourceReadResult Read) {
						if (Result->Canceled) return Read;
						if (!Read) { Result->Diagnostic = FormatPackageResourceReadError(Read); return Read; }
						Decode(Read->GetBytes());
						return Read;
					});
			}
		}
		if (State->Request)
		{
			if (!State->Request->IsReady() && !bSynchronous && IsTaskSchedulerRunning()) return std::optional<FPreparedMaterialProgram>{};
			// Join the existing read/decode even in synchronous mode; never submit it twice.
			const auto Read = State->Request->GetResult();
			if (!Read) return Finish(FormatPackageResourceReadError(Read));
		}
		if (!State->Result->Program || !State->Result->Diagnostic.empty())
		{
			return Finish(State->Result->Diagnostic);
		}
		return FPreparedMaterialProgram{State->Result->Properties, State->Result->Program};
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
		Status.State = Resource->Compilation.expired() ? Resource->Outcome : EMaterialCompileState::Running;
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
			if (SameInput && !Compilation.expired())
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
					auto Request = std::make_shared<FMaterialCompileRequest>(Resource);
					Compilation = Request;
					FShaderCompilingManager::Get().RegisterMaterialRequest(Request);
					CookedPreparation = CreateProgramPreparation(Configuration);
					Owner->PollResourcePreparation(Resource, Synchronous);
				}
				else
				{
					Owner->RequestProgramCompile(nullptr, std::nullopt, Resource);
				}
				if (!Compilation.expired())
				{
					Private::GetMaterialPreparationQueue().Add(Material);
					if (Synchronous) FinishCompilation();
				}
			}
			if (!Synchronous || Stamp == Owner->CaptureCompilationInputStamp(*Resource)) return;
		}
	}

	auto DMaterialInterface::PollResourcePreparation(const std::shared_ptr<FMaterialResource>& Resource, bool Synchronous) -> void
	{
		if (!Resource->CookedPreparation) return;
		const auto Prepared = PollProgramPreparation(*this, Resource->CookedPreparation, Synchronous);
		if (Prepared && !*Prepared) return;
		FMaterialCompileResult Result{.Request = Resource->Compilation.lock()};
		if (!Prepared)
		{
			Resource->CookDiagnostic = Prepared.error();
			Result.Diagnostics = {{.Message = Prepared.error()}};
		}
		else
		{
			Result.StaticProperties = (*Prepared)->Properties;
			Result.CookedProgram = (*Prepared)->Program;
			Result.Outcome = EMaterialProgramStatus::Ok;
		}
		Resource->CookedPreparation.reset();
		FShaderCompilingManager::Get().QueueMaterialResult(std::move(Result));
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
			PollResourcePreparation(Resource, false);
			Pending |= !Resource->Compilation.expired();
		}
		return Pending;
	}

	auto DMaterialInterface::CancelResourceCompilation() -> void
	{
		for (const auto& Resource : CompilationState.Resources)
		{
			if (!Resource->Compilation.expired()) Resource->Outcome = EMaterialCompileState::Canceled;
			FShaderCompilingManager::Get().CancelCompilation(Resource);
			Resource->CookedPreparation.reset();
			Resource->bRequested = false;
		}
	}

}
