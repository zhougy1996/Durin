#if DURIN_WITH_EDITOR
#include "MaterialShaderMapCompilation.h"
#include "Shader/IShaderBuildModule.h"
#include "MaterialShaderReload.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialTypes.h"
#include "Shader/ShaderCompilingManager.h"
#include "MaterialEditCompileQueue.h"
#include "Materials/MaterialInterface.h"
#include "MaterialShaderMapLayout.h"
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
	}

	auto DMaterialInterface::GetMaterialContentRevision() const -> uint64
	{
		CheckGameThread();
		if (IsDynamicInstance()) return IsValid(GetParent()) ? GetParent()->GetMaterialContentRevision() : 1;
		return CompilationState.AuthoredRevision;
	}

	auto FMaterial::FinishCompilation() const -> void
	{
		CheckGameThread();
		if (HasPendingPreparation()) FShaderCompilingManager::Get().FinishResourceCompilation(shared_from_this());
	}

	auto FMaterial::PrepareAuthoredShaders(DMaterialInterface& Owner, EMaterialShaderPrecompileMode Mode,
		FObjectCacheContext* Context) -> bool
	{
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
		const FMaterialShaderMapId& ExpectedId, FObjectCacheContext* Context) -> bool
	{
		const auto Fail = [&](std::string Message) {
			Diagnostics.push_back({.Message = std::move(Message)});
			RetireProgram(EMaterialResourceFailure::IncompatibleAsset, Context);
			return false;
		};
		const auto& Output = Map->GetCompilationOutput();
		if (Output.Quality != Configuration.Quality || Output.FeatureLevel != Configuration.FeatureLevel
			|| Map->GetShaderMapId() != ExpectedId || (Owner && !Map->HasCompatibleParameters(*Owner)))
			return Fail("Material parameters or compilation configuration differ from the shader map.");
		if (Owner)
		{
			for (const auto& Layout : Output.CollectionLayouts)
			{
				if (auto Current = ResolveMaterialCollection(*Owner, Layout); !Current)
					return Fail(std::move(Current.error()));
			}
		}
		SetGameThreadShaderMap(Owner, std::move(Map), Context);
		if (Owner) MaterialReload::Track(shared_from_this());
		return true;
	}

	auto FMaterial::CacheAuthoredShaders(DMaterialInterface& Owner, FObjectCacheContext* Context) -> bool
	{
		auto Built = ResolveMaterialShaderMapInputs(Owner, Configuration);
		if (!Built)
		{
			BeginRequest(Owner);
			MaterialReload::TrackFailedEnvironment(shared_from_this());
			Diagnostics = {{.Message = Built.error()}};
			RetireProgram(EMaterialResourceFailure::Compilation, Context);
			return false;
		}
		const auto Id = Built->Id;
		Owner.CompilationState.LastObservedShaderProperties = Built->Layout->ShaderProperties;
		if (HasPendingPreparation() && FShaderCompilingManager::Get().GetPendingShaderMapId(GameThreadCompilingShaderMapId) == Id)
			return true;
		if (ShaderMap && ShaderMap->IsComplete() && ShaderMap->GetShaderMapId() == Id)
		{
			if (HasPendingPreparation()) CancelCompilation();
			return true;
		}
		BeginRequest(Owner);
		return BeginCompileShaderMap(Owner, std::move(*Built), Context);
	}

	auto FMaterial::BeginRequest(DMaterialInterface& Material) -> void
	{
		CheckMaterialCompileGameThread();
		FShaderCompilingManager::Get().RemoveCompilingDependency(shared_from_this());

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
		CompilationState.LastObservedShaderProperties = CanonicalizeMaterialShaderProperties(GetStaticProperties());
		const auto* Base = GetMaterial();
		const auto Mode = Base ? Base->GetEditCompileMode() : EMaterialEditCompileMode::Immediate;
		if (Mode == EMaterialEditCompileMode::Immediate)
		{
			RequestMaterialRecompile(*this, Context);
			return;
		}
		Private::GetMaterialEditCompileQueue().Remove(FWeakObjectPtr(this));
		CompilationState.EditCompileDeadline.reset();
		if (Mode == EMaterialEditCompileMode::Automatic)
			CompilationState.EditCompileDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
		if (CompilationState.EditCompileDeadline)
			Private::GetMaterialEditCompileQueue().Add(FWeakObjectPtr(this));
	}

	auto FMaterial::BeginCompileShaderMap(DMaterialInterface& Source, FMaterialShaderMapInputs Inputs,
		FObjectCacheContext* Context) -> bool
	{
		CheckMaterialCompileGameThread();
		auto& Manager = FShaderCompilingManager::Get();
		const auto Fail = [&](std::string Error) {
			Diagnostics.push_back({.Message = std::move(Error)});
			RetireProgram(EMaterialResourceFailure::Compilation, Context);
			return false;
		};
		const auto* Base = Source.GetMaterial();
		if (!Base) return Fail("Material has no typed expression owner.");
		if (!Manager.Accepting) return Fail("Shader compilation manager is stopped.");
		const auto Id = Inputs.Id;
		if (auto Map = Manager.FindOrBeginShaderMap(shared_from_this(), *Base, std::move(Inputs)))
		{
			if (!InstallCompiledShaderMap(bForCooking ? nullptr : &Source, std::move(Map), Id, Context))
			{
				CancelCompilation();
				return false;
			}
			if (!HasPendingPreparation()) return true;
		}

		if (bForCooking || (Manager.IsAcceptingMaterialRequests() && !FScopedOfflinePreparation::IsActive())) return true;
		Manager.FinishCompilation(GameThreadCompilingShaderMapId);
		std::vector<FWeakObjectPtr> CompiledAssets;
		Manager.ProcessMaterialResults(1, {}, CompiledAssets, this, Context);
		return GetResourceStatus().IsReady();
	}

	auto FMaterial::ApplyCompilationResult(DMaterialInterface* Material, const FMaterialShaderMapCompilation& CompilingMap,
		const std::weak_ptr<const FMaterialCachedExpressionData>& Preview, FObjectCacheContext* Context) -> bool
	{
		CheckMaterialCompileGameThread();
		if (Material && Material->ResolveShaderResourceOwner() != Material) return false;
		const auto& Result = CompilingMap.Result;
		const auto* Base = Cast<DMaterial>(Material);
		if (CompilingMap.Canceled
			|| (Base && Base->GetFunctionPreviewOutput().IsValid() && Base->GetCachedExpressionData() != Preview.lock())
			|| (Material && Result && !MaterialReload::AreCurrent(Result->Target, Result->Dependencies)))
		{
			return false;
		}
		if (!HasPendingPreparation()) Diagnostics = CompilingMap.Diagnostics;
		if (!Result)
		{
			if (Diagnostics.empty()) Diagnostics.push_back({.Message = "Material compile request completed without a result."});
			RetireProgram(EMaterialResourceFailure::Compilation, Context);
			return false;
		}
		if (!InstallCompiledShaderMap(Material, Result, CompilingMap.ShaderMapId, Context)) return false;
		if (!HasPendingPreparation() && !Result->IsComplete())
		{
			Failure = EMaterialResourceFailure::Compilation;
			return false;
		}
		return true;
	}

	auto IsMaterialCompilationAcceptingRequests() -> bool
	{
		return FShaderCompilingManager::Get().IsAcceptingMaterialRequests();
	}

	auto DMaterialInterface::HasPendingCompilation() const -> bool
	{
		CheckMaterialCompileGameThread();
		const auto* Owner = ResolveShaderResourceOwner();
		return Owner && std::ranges::any_of(Owner->MaterialResources, [](const auto& Resource) {
			return Resource->HasPendingPreparation();
		});
	}

	auto RequestMaterialRecompile(DMaterialInterface& Material, FObjectCacheContext* Context) -> bool
	{
		if (Material.IsDynamicInstance() || GetAssetRuntimeConfiguration().RequiresCookedPayload() || !IShaderBuildModule::Get()) return false;
		if (FWeakObjectPtr(&Material).GetKey().IsNull() && IsMaterialCompilationAcceptingRequests()) return true;
		auto* Owner = Material.ResolveShaderResourceOwner();
		// Keep the diagnostic for a broken chain local to the requesting asset.
		if (!Owner) Owner = &Material;
		const auto Default = Owner->GetDefaultCompilationResource(true);
		// A resident hit can publish proxies inline, so select configurations before submitting.
		std::vector<std::shared_ptr<FMaterialResource>> Resources{Default};
		for (const auto& Key : Owner->GetActiveRenderConfigurations())
			if (Key != Default->Configuration) Resources.push_back(Owner->GetCompilationResource(Key, true));

		bool Accepted = true;
		for (const auto& Resource : Resources)
			Accepted = Resource->BeginCacheShaders(EMaterialShaderPrecompileMode::Background, Context) && Accepted;
		return Accepted;
	}

}
#endif
