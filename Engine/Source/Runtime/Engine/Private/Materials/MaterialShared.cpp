#include "Materials/MaterialShared.h"

#include "Materials/MaterialInterface.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialUpdateContext.h"
#include "Materials/Material.h"
#include "Materials/MaterialParameters.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialShaderMapRegistry.h"
#include "Materials/MaterialParameterCollection.h"
#include "MaterialCookedProgram.h"
#include "PSOPrecacheMaterial.h"
#include "Shader/MaterialShader.h"
#include "Asset/Asset.h"
#include "Asset/Load.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"
#include "DObject/ObjectLifecycle.h"
#include "RenderingThread.h"
#if DURIN_WITH_EDITOR
#include "Materials/MaterialCompileLifecycle.h"
#include "MaterialShaderReload.h"
#include "MaterialShaderMapLayout.h"
#include "MaterialShaderMapInputs.h"
#include "Shader/ShaderCompilingManager.h"
#include "Asset/OfflinePreparation.h"
#endif

namespace Durin
{
	auto FMaterialResource::GetMaterialInterface() const -> DMaterialInterface*
	{ return Cast<DMaterialInterface>(Material.Get()); }

	FMaterial::~FMaterial()
	{
		check(PrecachedPSORequestIDs.empty());
	}

	auto FMaterial::InvalidateShaders() -> void
	{
#if DURIN_WITH_EDITOR
		if (HasPendingCompilation()) CancelCompilation();
		MaterialReload::Forget(*this);
#endif
		ClearShaderMap();
		Diagnostics.clear();
	}

	auto FMaterial::ClearShaderMap() -> void
	{
		SetGameThreadShaderMap({});
	}

	auto FMaterial::RejectShaderMap(std::string Error) -> void
	{
		ClearShaderMap();
		Diagnostics = {{.Message = std::move(Error)}};
	}

	auto FMaterial::SetGameThreadShaderMap(std::shared_ptr<const FMaterialShaderMap> Map) -> void
	{
		if (ShaderMap == Map) return;
		FMaterialPSORequestManager::Get().ReleaseMaterial(*this);
		ShaderMap = std::move(Map);
		const auto* Owner = GetMaterialInterface();
		if (!Owner) return;
		if (!IsRenderingThreadRunning())
		{
			RenderingThreadShaderMap = ShaderMap;
			return;
		}
		EnqueueRenderCommand("SetMaterialShaderMap",
			[Resource = shared_from_this(), Installed = ShaderMap, State = Owner->RenderResources](FRHICommandListImmediate&) mutable {
				if (State) FMaterialRenderProxy::PublishResource(*State, Resource, Installed.get());
				Resource->RenderingThreadShaderMap = std::move(Installed);
			});
	}

	void FMaterial::BeginCacheShaders(EMaterialShaderPrecompileMode Mode)
	{
#if DURIN_WITH_EDITOR
		FShaderCompilingManager::FResults Results;
		CacheShaders(&Results.Changed);
		if (Mode == EMaterialShaderPrecompileMode::Synchronous && HasPendingCompilation())
			FShaderCompilingManager::Get().FinishResourceCompilation(*this, Results);
		Results.Publish();
#else
		std::unordered_set<DMaterialInterface*> Changed;
		CacheShaders(&Changed);
		FMaterialUpdateContext::PropagateShaderChanges(Changed);
#endif
	}

	auto FMaterial::CacheShaders(std::unordered_set<DMaterialInterface*>* Changed) -> bool
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		auto* Owner = GetMaterialInterface();
		if (!IsValid(Owner) || Owner->IsDynamicInstance()) return false;
		const auto Active = DMaterialInterface::GetRenderingConfiguration();
		const auto Previous = ShaderMap;
		bool Accepted = false;
		if (Configuration.FeatureLevel > Active.FeatureLevel)
		{
#if DURIN_WITH_EDITOR
			CancelCompilation();
#endif
			RejectShaderMap("Material feature level exceeds RHI capability.");
		}
#if DURIN_WITH_EDITOR
		else if (!GetAssetRuntimeConfiguration().RequiresCookedPayload())
			Accepted = CacheAuthoredShaders(*Owner, FMaterialShaderMapSource(*Owner), true);
#endif
		else Accepted = LoadCookedShaders(*Owner);

		if (Changed && Previous != ShaderMap && Configuration.MatchesBackendAndQuality(Active))
			Changed->insert(Owner);
		return Accepted;
	}

	static auto MatchesCookedMaterial(const FMaterialShaderMap& Map, const DMaterialInterface& Owner) -> bool
	{
		const auto Resolved = ResolveMaterialProperties(Owner);
		if (!Resolved) return false;
		const auto* Root = Resolved->Root;
		const auto& Output = Map.GetCompilationOutput();
		if (Root->GetDomain() != Output.Domain || Resolved->ShaderProperties != Output.StaticProperties) return false;
		const auto& Uniforms = Map.GetUniformExpressionSet();
		bool Compatible = true;
		Uniforms.VisitInputs([&](const FMaterialInputIndex& Input) {
			const auto* Name = Input.Id.GetName();
			const auto* Definition = Name ? Root->FindParameterDefinition(Input.Type, FName(*Name)) : nullptr;
			if (!Definition || !Uniforms.Matches(Input, Definition->Value)) Compatible = false;
		});
		return Compatible;
	}

	auto FMaterial::LoadCookedShaders(DMaterialInterface& Owner) -> bool
	{
		if (ShaderMap) return true;
		const auto Fail = [&](std::string Message) {
			Diagnostics = {{.Message = std::move(Message)}};
			ClearShaderMap();
			return false;
		};
		if (!Owner.CookedProgramData.HasData()) return Fail("Cooked material programs are unavailable.");
		auto Read = Owner.CookedProgramData.AcquireRead();
		if (!Read) return Fail(Read.error().Message);
		auto Program = FMaterialCookedMapCodec::Open(Read->GetBytes(), GetAssetRuntimeConfiguration().GetCookTargetPlatform());
		if (!Program) return Fail(std::move(Program.error()));
		auto Decoded = Program->Decode(Configuration.FeatureLevel, Configuration.Quality);
		if (!Decoded) return Fail(std::move(Decoded.error()));

		if (!MatchesCookedMaterial(*Decoded->Map, Owner))
			return Fail("Cooked material properties or parameters do not match the asset.");

		// Decode already verified the target, permutation and ordered collection layouts.
		for (const auto& Collection : Decoded->Collections)
		{
			FSoftObjectPath Path;
			auto* Asset = FSoftObjectPath::TryCreate(Collection.AssetPath, Path) ? LoadObject<DMaterialParameterCollection>(Path) : nullptr;
			if (!Asset || Asset->GetCollectionId() != Collection.CollectionId)
				return Fail("Missing cooked material parameter collection.");
			auto Current = Asset->BuildLayout();
			if (!Current || !Collection.HasCompatibleSchema(*Current))
				return Fail("Cooked material parameter collection schema differs from the shader map.");
			if (std::ranges::none_of(Owner.CookedCollections, [Asset](const auto& Item) { return Item.Get() == Asset; }))
				Owner.CookedCollections.emplace_back(Asset);
		}
		Diagnostics.clear();
		auto Registered = FMaterialShaderMapRegistry::Register(std::move(Decoded->Map));
		if (!Registered) return Fail("Cannot register cooked material shader map.");
		SetGameThreadShaderMap(std::move(Registered));
		return true;
	}

	auto FMaterial::GetRenderingThreadShaderMap() const -> const std::shared_ptr<const FMaterialShaderMap>&
	{
		check(!IsInGameThread());
		return RenderingThreadShaderMap;
	}

	static auto UsesGameThreadMaterialState() -> bool
	{
		if (IsInGameThread()) return true;
		check(IsInRenderingThread() || IsInWorkerThread());
		return false;
	}

	auto FMaterial::GetShaderMapToUse() const -> const FMaterialShaderMap*
	{
		return UsesGameThreadMaterialState() ? ShaderMap.get() : RenderingThreadShaderMap.get();
	}

	auto FMaterial::TryGetShaders(const FMaterialShaderTypes& Types, const FVertexFactoryType* Factory,
		FMaterialShaders& Out) const -> bool
	{
		if (const auto* Map = GetShaderMapToUse()) return Map->TryGetShaders(Types, Factory, Out);
		Out = {};
		return false;
	}

	auto FMaterial::DeferredDelete(FMaterial* Material) -> void
	{
		// The last reference can belong to a proxy, a queued update or a game-thread owner.
		if (IsRenderingThreadRunning() && !IsInRenderingThread())
			EnqueueRenderCommandDeferred("DeleteMaterial", [Owned = std::unique_ptr<FMaterial>(Material)](FRHICommandListImmediate&) mutable { Owned.reset(); });
		else
			delete Material;
	}

#if DURIN_WITH_EDITOR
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

	auto FMaterial::GetGameThreadCompilingShaderMapId() const -> uint64
	{
		CheckMaterialCompileGameThread();
		return GameThreadCompilingShaderMapId;
	}

	auto FMaterial::CancelCompilation() -> void
	{
		CheckGameThread();
		if (!HasPendingCompilation()) return;
		FShaderCompilingManager::Get().RemoveCompilingDependency(shared_from_this());
	}

	auto FMaterial::FinishCompilation() const -> void
	{
		CheckGameThread();
		if (!HasPendingCompilation()) return;
		FShaderCompilingManager::FResults Results;
		FShaderCompilingManager::Get().FinishResourceCompilation(*this, Results);
		Results.Publish();
	}

	auto FMaterial::InstallCompiledShaderMap(DMaterialInterface* Owner, std::shared_ptr<const FMaterialShaderMap> Map,
		const FMaterialShaderMapId& ExpectedId) -> bool
	{
		const auto Fail = [&](std::string Message) {
			Diagnostics.push_back({.Message = std::move(Message)});
			ClearShaderMap();
			return false;
		};
		if (!Map)
		{
			if (Diagnostics.empty()) return Fail("Material compilation produced no complete shader map.");
			ClearShaderMap();
			return false;
		}
		if (Map->GetShaderMapId() != ExpectedId) return Fail("Unexpected material shader map identity.");
		if (Owner)
		{
			for (const auto& Layout : Map->GetCompilationOutput().CollectionLayouts)
			{
				if (auto Current = ResolveMaterialCollection(*Owner, Layout); !Current)
					return Fail(std::move(Current.error()));
			}
		}
		SetGameThreadShaderMap(std::move(Map));
		if (Owner) MaterialReload::Track(shared_from_this());
		return true;
	}

	auto FMaterial::CacheAuthoredShaders(DMaterialInterface& Owner, const FMaterialShaderMapSource& Source,
		bool Prepare) -> bool
	{
		if (!Prepare && !ShaderMap && !HasPendingCompilation())
		{
			InvalidateShaders();
			return false;
		}
		auto Built = Source.BuildInputs(Configuration);
		if (Built && ShaderMap && ShaderMap->GetShaderMapId() == Built->Id) return true;
		if (Built && HasPendingCompilation()
			&& FShaderCompilingManager::Get().IsCompilingMap(GameThreadCompilingShaderMapId, Built->Id))
			return true;
		if (!Prepare)
		{
			InvalidateShaders();
			return false;
		}
		if (HasPendingCompilation()) CancelCompilation();
		if (!Built)
		{
			MaterialReload::TrackFailedEnvironment(shared_from_this());
			RejectShaderMap(Built.error());
			return false;
		}
		Diagnostics.clear();
		return BeginCompileShaderMap(Owner, *Source.Chain.Root, std::move(*Built));
	}

	auto FMaterial::BeginCompileShaderMap(DMaterialInterface& Source, const DMaterial& Base, FMaterialShaderMapInputs Inputs) -> bool
	{
		CheckMaterialCompileGameThread();
		auto& Manager = FShaderCompilingManager::Get();
		const auto Fail = [&](std::string Error) {
			Diagnostics.push_back({.Message = std::move(Error)});
			ClearShaderMap();
			return false;
		};
		if (Manager.bShuttingDown) return Fail("Shader compilation manager is stopped.");
		const auto Id = Inputs.Id;
		if (auto Map = Manager.FindOrBeginShaderMap(shared_from_this(), Base, std::move(Inputs)))
		{
			return InstallCompiledShaderMap(bForCooking ? nullptr : &Source, std::move(Map), Id);
		}

		// A different ID missed the resident registry. Retire the previous map while its replacement builds.
		ClearShaderMap();
		if (bForCooking || (IsMaterialCompilationAcceptingRequests() && !FScopedOfflinePreparation::IsActive())) return true;
		Manager.FinishCompilation(GameThreadCompilingShaderMapId);
		FShaderCompilingManager::FResults Results;
		Manager.ProcessAsyncResults(1, {}, Results, this);
		// The enclosing preparation publishes this owner, including a synchronous hit.
		Results.Changed.erase(&Source);
		FMaterialUpdateContext::PropagateShaderChanges(Results.Changed);
		return ShaderMap != nullptr;
	}
#endif
}
