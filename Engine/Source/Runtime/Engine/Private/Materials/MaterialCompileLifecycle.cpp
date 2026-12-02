#include "MaterialShaderReload.h"
#include "MaterialPreparedProgram.h"
#include "Materials/ObjectCacheContext.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/ShaderCompilingManager.h"
#include "MaterialCollectionBinding.h"
#include "MaterialPreparationQueue.h"
#include "Asset/OfflinePreparation.h"
#include "Asset/Asset.h"
#include "Asset/CookDependencies.h"
#include "DObject/Package.h"
#include "Materials/MaterialCompileLifecycle.h"

#include "Asset/AssetCompilingManager.h"
#include "CoreGlobals.h"
#include "Materials/Material.h"
#include "Shader/ShaderCompilerCore.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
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

	auto FMaterial::RetireProgram(DMaterialInterface& Owner, FObjectCacheContext* Context) -> void
	{
		Outcome = EMaterialCompileState::Failed;
		ClearAcceptedProgram();
		AcceptedExpressionSources.clear();
		Owner.MarkRenderDataDirty(EMaterialRenderDirtyFlags::ShaderMap | EMaterialRenderDirtyFlags::PipelineState, false, Context);
	}

	auto FMaterial::InstallShaderMap(DMaterialInterface& Owner,
		std::shared_ptr<const FMaterialShaderMap> ShaderMap, const FMaterialCompilerEnvironment& Environment,
		std::span<const FMaterialParameterCollectionLayout> Collections, const FMaterialStaticProperties& StaticProperties,
		FObjectCacheContext* Context) -> bool
	{
		auto Bound = std::make_shared<FMaterialProgram>();
		if (!MaterialBuildPrivate::BindMaterialShaderMap(*Bound, std::move(ShaderMap),
			Environment, Collections,
			MaterialBuildPrivate::EMaterialCollectionSource::LiveObjects, Diagnostics)) {
			RetireProgram(Owner, Context);
			return false;
		}
		const auto ShaderProperties = CanonicalizeMaterialShaderProperties(StaticProperties);
		auto Properties = Owner.GetStaticProperties();
		Properties.OpacityMaskThreshold = ShaderProperties.OpacityMaskThreshold;
		Properties.RefractionMethod = ShaderProperties.RefractionMethod;
		Properties.RefractionDepthBias = ShaderProperties.RefractionDepthBias;
		auto Program = Owner.BindMaterialDefaultParameters(std::move(Bound));
		if (!Program) Diagnostics.push_back({.Message = "Material default parameters no longer match the compiled shader map."});
		else if (const auto Validation = ValidateMaterialProgram(*Program); !Validation) {
			Diagnostics.push_back({.Message = std::format("{} [index {}]", GetMaterialLayoutErrorText(Validation.Error), Validation.FieldIndex)});
			Program.reset();
		}
		if (!Program) { RetireProgram(Owner, Context); return false; }
		CompiledProgram = std::move(Program);
		MaterialReload::Track(shared_from_this());
		AcceptedProperties = std::move(Properties);
		AcceptedExpressionSources = RequestedExpressionSources;
#if DURIN_WITH_EDITOR && DURIN_WITH_EDITORONLY_DATA
		if (AcceptedGraphInput && CachedCompilerInput && CachedCompilerInput->Input == AcceptedGraphInput)
			CacheMaterialInstallData(*CachedCompilerInput, CompiledProgram->GetShaderMap(), AcceptedExpressionSources);
#endif
		Outcome = EMaterialCompileState::Ready;
		CompiledRevision = RequestedInput.ContentRevision;
		CompiledDependencyRevision = RequestedInput.ShaderRevision;
		Owner.MarkRenderDataDirty(
			EMaterialRenderDirtyFlags::ShaderMap
				| EMaterialRenderDirtyFlags::PipelineState, false, Context);
		return true;
	}

	namespace Private
	{
		auto GetMaterialEditCompileQueue() -> FMaterialPreparationQueue&
		{
			CheckMaterialCompileGameThread();
			static FMaterialPreparationQueue Queue;
			return Queue;
		}

		auto FMaterialCompilationLifecycle::ResetRequest(DMaterialInterface& Material,
			const std::shared_ptr<FMaterialResource>& Resource) -> void
		{
			CheckMaterialCompileGameThread();
			FShaderCompilingManager::Get().CancelCompilation(Resource);
			Resource->CookedPreparation.reset();
			Resource->RequestedInput = Material.CaptureCompilationInputStamp(*Resource);
			Resource->RequestId = Material.CompilationState.NextRequestId = AdvanceNonzero(Material.CompilationState.NextRequestId);
			Resource->Outcome = EMaterialCompileState::NeverRequested;
			Resource->CacheInfo = {};
			Resource->CookDiagnostic.clear();
			Resource->Diagnostics.clear();
			Resource->RequestedExpressionSources.clear();
			if (Resource == Material.CompilationState.SelectedResource)
			{
				Material.CompilationState.SubmittedRevision = Material.CompilationState.AuthoredRevision;
				Material.CompilationState.EditCompileDeadline.reset();
				GetMaterialEditCompileQueue().Remove(FWeakObjectPtr(&Material));
			}
		}

		auto FMaterialCompilationLifecycle::Invalidate(DMaterialInterface& Material) -> void
		{
			const auto Detach = [&](const auto& Resource) {
				if (!Resource || Resource->RequestedInput.ContentRevision == Material.CompilationState.AuthoredRevision) return;
				FShaderCompilingManager::Get().CancelCompilation(Resource);
				Resource->CookedPreparation.reset();
				Resource->ClearAcceptedProgram();
				MaterialReload::Forget(*Resource);
			};
			for (const auto& Resource : Material.CompilationState.Resources) Detach(Resource);
		}

		auto FMaterialCompilationLifecycle::ScheduleEdit(DMaterialInterface& Material, FObjectCacheContext* Context) -> void
		{
			CheckMaterialCompileGameThread();
#if DURIN_WITH_EDITORONLY_DATA
			if (Material.IsDynamicInstance()) return;
			Invalidate(Material);
			Material.PublishMaterialRenderProxyState(EMaterialRenderDirtyFlags::ShaderMap | EMaterialRenderDirtyFlags::PipelineState);
			if (GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
			DMaterialInterface* Root = &Material;
			for (uint32 Depth = 0; Root && Root->GetParent() && Depth < MaterialMaximumParentDepth; ++Depth)
				Root = Root->GetParent();
			const auto* Base = Cast<DMaterial>(Root);
			const auto Mode = Base ? Base->GetEditCompileMode() : EMaterialEditCompileMode::Immediate;
			if (Mode == EMaterialEditCompileMode::Immediate)
			{
				RequestCurrent(Material, Context);
				return;
			}
			GetMaterialEditCompileQueue().Remove(FWeakObjectPtr(&Material));
			Material.CompilationState.LastObservedShaderProperties =
				CanonicalizeMaterialShaderProperties(Material.GetStaticProperties());
			auto& Declarations = Material.CompilationState.LastObservedParameters;
			Declarations.clear();
			for (const auto& Definition : Material.GetParameterDefinitions())
				Declarations.push_back({Definition.Id, Definition.Type});
			std::ranges::sort(Declarations, {}, &FMaterialCompilerParameterDeclaration::Id);
			auto& Status = *Material.CompilationState.SelectedResource;
			Status.CacheInfo = {};
			Material.CompilationState.SelectedResource->Diagnostics.clear();
			Material.CompilationState.EditCompileDeadline.reset();
			if (Mode == EMaterialEditCompileMode::Automatic)
				Material.CompilationState.EditCompileDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
			if (Material.CompilationState.EditCompileDeadline)
				GetMaterialEditCompileQueue().Add(FWeakObjectPtr(&Material));
#endif
		}

		auto FMaterialCompilationLifecycle::Submit(
			DMaterialInterface& Material,
			MIR::FCompilerInput Input,
			FObjectCacheContext* Context,
			std::shared_ptr<FMaterialResource> Resource) -> bool
		{
			CheckMaterialCompileGameThread();
			if (!Resource)
			{
				Resource = Material.GetCompilationResource(Input.Environment.FeatureLevel, Input.Environment.Quality, true);
				Material.CompilationState.SelectedResource = Resource;
			}
			return SubmitRequest(Material, std::make_shared<FMaterialCompileRequest>(
				Resource, std::make_shared<const MIR::FCompilerInput>(std::move(Input))), Context);
		}

		auto FMaterialCompilationLifecycle::SubmitRequest(DMaterialInterface& Material,
			std::shared_ptr<FMaterialCompileRequest> Request, FObjectCacheContext* Context) -> bool
		{
			const auto Resource = Request->Resource;

			ResetRequest(Material, Resource);
			Resource->RequestedExpressionSources = Request->CompilerInput->Sources;
			Resource->Material = FWeakObjectPtr(&Material);
			Resource->bRequested = true;
			if (!Request->Selection)
				Request->Selection = ResolveMaterialShaders(Request->CompilerInput->StaticProperties, Request->CompilerInput->Environment, Request->CompilerInput->IR.Domain);
			Resource->Compilation = Request;
			MaterialReload::Track(Resource);
			GetMaterialPreparationQueue().Add(FWeakObjectPtr(&Material));
#if DURIN_WITH_EDITOR
			auto& Manager = FShaderCompilingManager::Get();
			const bool Queue = Manager.IsAcceptingMaterialRequests() && !FScopedOfflinePreparation::IsActive();
			if (Queue)
			{
				Manager.CacheMaterialShaders(std::move(Request));
				return true;
			}
			MaterialBuildPrivate::FMaterialBuildResult Build;
			const auto Handle = Manager.Submit(Request->CompilerInput, {.Selection = Request->Selection, .EncodedInput = Request->EncodedInput},
				[&](auto Result) { Build = std::move(Result); });
			if (Handle) Manager.FinishCompilation(*Handle);
			else Build.Output.Diagnostics.push_back({.Message = Handle.error()});
#else
			auto Build = MaterialBuildPrivate::CompileMaterialInput(*Request->CompilerInput);
#endif
			Admit(Material, FShaderCompilingManager::MakeMaterialResult(Request, Build), Context);
			return Resource->Outcome == EMaterialCompileState::Ready;
		}

		auto FMaterialCompilationLifecycle::Admit(
			DMaterialInterface& Material, FMaterialCompileResult Result, FObjectCacheContext* Context) -> bool
		{
			CheckMaterialCompileGameThread();
			const auto Resource = Result.Request->Resource;
			if (Resource->Compilation.lock() != Result.Request) return false;
			Material.RefreshShaderDependencies(*Resource);
			Resource->Compilation.reset();
			if (Resource->RequestedInput != Material.CaptureCompilationInputStamp(*Resource)) return false;
			Resource->bRequested = false;
			auto& Status = *Resource;
			if (!Result.ExpressionSources.empty()) Resource->RequestedExpressionSources = std::move(Result.ExpressionSources);

			Status.Outcome = Result.Outcome == EMaterialProgramStatus::Ok ? EMaterialCompileState::Ready
				: Result.Outcome == EMaterialProgramStatus::Canceled ? EMaterialCompileState::Canceled : EMaterialCompileState::Failed;
			Status.CacheInfo = Result.CacheInfo;
			Resource->Diagnostics = std::move(Result.Diagnostics);
			if (Result.Outcome == EMaterialProgramStatus::Ok)
			{
				if (!Result.Request->CompilerInput)
				{
					const auto Installed = Material.AdmitCookedProgram(Result.StaticProperties, Result.CookedProgram, Resource);
					if (Installed) return true;
					Resource->Diagnostics.push_back({.Message = Installed.error()});
					Resource->CookDiagnostic = Installed.error();
					Resource->RetireProgram(Material, Context);
					return false;
				}
				const auto& Request = *Result.Request;
				Resource->AcceptedGraphInput = Request.bFromMaterialGraph && !Request.InputIdentity.IsZero() ? Request.CompilerInput : nullptr;
				Resource->AcceptedInputIdentity = Request.InputIdentity;
				return Resource->InstallShaderMap(Material, std::move(Result.CompiledShaderMap), Request.CompilerInput->Environment,
					Request.CompilerInput->Collections, Result.StaticProperties, Context);
			}
			if (Status.Outcome == EMaterialCompileState::Failed) Resource->RetireProgram(Material, Context);
			return false;
		}

		auto FMaterialCompilationLifecycle::MarkCanceled(
			DMaterialInterface& Material) -> void
		{
			FShaderCompilingManager::Get().CancelCompilation(FWeakObjectPtr(&Material));
			Material.CancelResourceCompilation();
			Material.CompilationState.SelectedResource->CookedPreparation.reset();
			GetMaterialEditCompileQueue().Remove(FWeakObjectPtr(&Material));
			GetMaterialPreparationQueue().Remove(FWeakObjectPtr(&Material));
			Material.CompilationState.EditCompileDeadline.reset();
		}

		auto FMaterialCompilationLifecycle::SubmitScheduledEdit(DMaterialInterface& Material) -> void
		{
			if (!Material.CompilationState.EditCompileDeadline
				|| std::chrono::steady_clock::now() < *Material.CompilationState.EditCompileDeadline) return;
			RequestCurrent(Material);
		}

		auto FMaterialCompilationLifecycle::RequestCurrent(
			DMaterialInterface& Material, FObjectCacheContext* Context) -> bool
		{
			if (Material.IsDynamicInstance()) return false;
			if (GetAssetRuntimeConfiguration().RequiresCookedPayload()) return false;
			FResolvedMaterialProperties Resolved;
			const auto Error = ResolveMaterialProperties(Material, Resolved);
			if (!Error)
			{
				ResetRequest(Material, Material.CompilationState.SelectedResource);
				Material.CompilationState.SelectedResource->Outcome = EMaterialCompileState::Failed;
				Material.CompilationState.SelectedResource->Diagnostics = {{
					.Message = Error.error()}};
				Material.RetireFailedMaterialGeneration(Context);
				return false;
			}
			return Material.RequestProgramCompile(Context);
		}
	}

	auto IsMaterialCompilationAcceptingRequests() -> bool
	{
		return FShaderCompilingManager::Get().IsAcceptingMaterialRequests();
	}

	auto HasPendingMaterialCompilation(const DMaterialInterface& Material) -> bool
	{
		CheckMaterialCompileGameThread();
		const auto Pending = [](const auto& Resource) {
			return Resource && !Resource->Compilation.expired();
		};
		return std::ranges::any_of(Material.CompilationState.Resources, Pending);
	}

	auto GetMaterialCompilationStatistics()
		-> FMaterialCompilationStatistics
	{
		return FShaderCompilingManager::Get().GetMaterialStatistics();
	}

	auto RequestMaterialRecompile(
		DMaterialInterface& Material) -> bool
	{
		return Private::FMaterialCompilationLifecycle::RequestCurrent(
			Material);
	}

}
