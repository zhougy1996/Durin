#include "MaterialShaderReload.h"
#include "MaterialTranslatedProgram.h"
#include "Materials/ObjectCacheContext.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/ShaderCompilingManager.h"
#include "MaterialCollectionBinding.h"
#include "MaterialPreparationQueue.h"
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
		Owner.MarkRenderDataDirty(EMaterialRenderDirtyFlags::ShaderMap | EMaterialRenderDirtyFlags::PipelineState, false, Context);
	}

	auto FMaterial::SetGameThreadShaderMap(DMaterialInterface& Owner,
		std::shared_ptr<const FMaterialShaderMap> ShaderMap, const FMaterialCompilerEnvironment& Environment,
		const FMaterialShaderEntrySet& RequiredEntries, std::span<const FMaterialParameterCollectionLayout> Collections, const FMaterialStaticProperties& StaticProperties,
		bool bFromMaterialGraph, std::optional<std::vector<MIR::FSource>> ExpressionSources, FObjectCacheContext* Context) -> bool
	{
		std::vector<FMaterialParameterCollectionLayout> Bound;
		if (!MaterialBuildPrivate::BindMaterialCollections(Bound, ShaderMap, Collections,
			MaterialBuildPrivate::EMaterialCollectionSource::LiveObjects, Diagnostics, bFromMaterialGraph ? &Owner : nullptr)) {
			RetireProgram(Owner, Context);
			return false;
		}
		const auto ShaderProperties = CanonicalizeMaterialShaderProperties(StaticProperties);
		auto Properties = Owner.GetStaticProperties();
		Properties.OpacityMaskThreshold = ShaderProperties.OpacityMaskThreshold;
		Properties.RefractionMethod = ShaderProperties.RefractionMethod;
		Properties.RefractionDepthBias = ShaderProperties.RefractionDepthBias;
		if ((Environment.BaseMaterialId.IsValid() && ShaderMap->GetCompilationOutput().Quality != Environment.Quality)
			|| ShaderMap->GetCompilationOutput().FeatureLevel != Environment.FeatureLevel || ShaderMap->Target != Environment.Target
			|| !ShaderMap->IsComplete(RequiredEntries) || !ShaderMap->HasCompatibleParameters(Owner))
		{
			Diagnostics.push_back({.Message = "Material parameters or compilation configuration differ from the shader map."});
			RetireProgram(Owner, Context);
			return false;
		}
		this->ShaderMap = std::move(ShaderMap);
		CollectionBindings = Bound.empty() ? nullptr : std::make_shared<const std::vector<FMaterialParameterCollectionLayout>>(std::move(Bound));
		MaterialReload::Track(shared_from_this());
		AcceptedProperties = std::move(Properties);
		AcceptedExpressionSources = std::move(ExpressionSources);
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
			Resource->RequestedInput = Material.CaptureCompilationInputStamp(*Resource);
			Resource->RequestId = Material.CompilationState.NextRequestId = AdvanceNonzero(Material.CompilationState.NextRequestId);
			Resource->Outcome = EMaterialCompileState::NeverRequested;
			Resource->CacheInfo = {};
			Resource->Diagnostics.clear();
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
			const auto Handle = Manager.Submit(Request->CompilerInput, {.Selection = Request->Selection, .InputIdentity = Request->InputIdentity},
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
		#if DURIN_WITH_EDITOR && DURIN_WITH_EDITORONLY_DATA
			if (const auto* Base = Cast<DMaterial>(&Material); Base && Base->GetFunctionPreviewOutput().IsValid()
				&& Resource->CachedCompilerInput && !Resource->CachedCompilerInput->MatchesExpressionData(Material))
			{
				Resource->Outcome = EMaterialCompileState::Canceled;
				return false;
			}
		#endif
			auto& Status = *Resource;

			Status.Outcome = Result.Outcome == EMaterialProgramStatus::Ok ? EMaterialCompileState::Ready
				: Result.Outcome == EMaterialProgramStatus::Canceled ? EMaterialCompileState::Canceled : EMaterialCompileState::Failed;
			Status.CacheInfo = Result.CacheInfo;
			Resource->Diagnostics = std::move(Result.Diagnostics);
			if (Result.Outcome == EMaterialProgramStatus::Ok)
			{
				const auto& Request = *Result.Request;
				Resource->AcceptedGraphInput = Request.bFromMaterialGraph && !Request.InputIdentity.IsZero() ? Request.CompilerInput : nullptr;
				Resource->AcceptedInputIdentity = Request.InputIdentity;
				return Resource->SetGameThreadShaderMap(Material, std::move(Result.CompiledShaderMap), Request.CompilerInput->Environment,
					Request.Selection->Names,
					Request.CompilerInput->Collections, Result.StaticProperties, Request.bFromMaterialGraph, std::move(Result.ExpressionSources), Context);
			}
			if (Status.Outcome == EMaterialCompileState::Failed) Resource->RetireProgram(Material, Context);
			return false;
		}

		auto FMaterialCompilationLifecycle::MarkCanceled(
			DMaterialInterface& Material) -> void
		{
			FShaderCompilingManager::Get().CancelCompilation(FWeakObjectPtr(&Material));
			Material.CancelResourceCompilation();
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
			return Resource && Resource->HasPendingPreparation();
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
