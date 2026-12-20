#include "MaterialShaderReload.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialCompileTypes.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionEditing.h"
#include "Materials/MaterialFunction.h"
#include "Shader/ShaderCompilerCore.h"
#include "Texture/Texture.h"
#include "ShaderCore.h"
#include "Components/PrimitiveComponent.h"
#include "Materials/MaterialShaderMap.h"
#include "MaterialEditCompileQueue.h"
#include "MaterialTranslatedProgram.h"
#include "RHIGlobals.h"
#include "Materials/ObjectCacheContext.h"
#include "Materials/MaterialUpdateContext.h"
#include "MaterialLoadedQueryDiagnostics.h"
#include "MaterialDependencyIndex.h"

#include "Asset/Asset.h"
#include "Asset/Load.h"
#include "Asset/AssetImportData.h"
#include "Asset/OfflinePreparation.h"
#include "Shader/ShaderCompilingManager.h"
#include "Asset/AssetCompilingManager.h"
#include "Modules/ModuleManager.h"
#include "CoreGlobals.h"
#include "DObject/DObjectArray.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Property.h"
#include "Materials/MaterialInstance.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Materials/MaterialParameterCollection.h"
#include "Logging/LogMacros.h"
#include "Texture/Texture2D.h"
#include "Threading/RunnableThread.h"
#include "RenderingThread.h"

namespace Durin
{
#if DURIN_WITH_EDITORONLY_DATA
	auto DMaterialInterface::SetAssetImportData(DAssetImportData& Data) -> bool
	{
		CheckGameThread();
		if (IsDynamicInstance() || Data.GetOuter() != this) return false;
		if (AssetImportData.Get() != &Data)
		{
			AssetImportData = &Data;
			MarkPackageDirty();
		}
		return true;
	}
#endif

	namespace
	{
		template <typename TValue, typename TReadValue>
		auto GetTypedParameterValue(const DMaterialInterface& Material, FName Name,
			EMaterialParameterType Type, TValue& OutValue, TReadValue ReadValue) -> bool
		{
			FResolvedMaterialParameter Resolved;
			if (!Material.ResolveParameterValueByInfo({.Name = Name}, Resolved) || Resolved.Value.GetType() != Type)
				return false;
			OutValue = ReadValue(Resolved.Value);
			return true;
		}

		FMaterialLoadedQueryDiagnostics GMaterialLoadedQueryDiagnostics;

		auto CheckMaterialQueryThread() -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
		}

		const FMaterialStaticProperties GDefaultMaterialStaticProperties;

		template <typename Predicate>
		auto QueryLoadedMaterialHandles(
			EMaterialLoadedQueryOperation Operation,
			Predicate&& PredicateFn
		) -> std::vector<FObjectKey>
		{
			CheckMaterialQueryThread();
			std::vector<FObjectKey> Result;
			const auto Materials = GDObjectArray.GetObjectsOfClass<DMaterialInterface>(EObjectQueryScope::LiveOnly);
			++GMaterialLoadedQueryDiagnostics.QueryCount;
			++GMaterialLoadedQueryDiagnostics.SnapshotCount;
			GMaterialLoadedQueryDiagnostics.LastOperation = Operation;
			GMaterialLoadedQueryDiagnostics.ScannedObjectCount += Materials.size();
			GMaterialLoadedQueryDiagnostics.ScannedMaterialCount += Materials.size();
			for (auto* Material : Materials)
			{
				if (!PredicateFn(Material)) continue;
				const FObjectKey Handle = FObjectKey(Material);
				if (!IsObjectKeyNull(Handle)) Result.push_back(Handle);
			}
			std::ranges::sort(Result, [](FObjectKey Left, FObjectKey Right) {
				return Left < Right;
			});
			GMaterialLoadedQueryDiagnostics.LastResultCount = Result.size();
			return Result;
		}
	}

	auto Private::GetMutableMaterialLoadedQueryDiagnostics() -> FMaterialLoadedQueryDiagnostics&
	{
		return GMaterialLoadedQueryDiagnostics;
	}

	auto GetMaterialFunctionChangedEvent() -> FMaterialFunctionChangedEvent&
	{
		static FMaterialFunctionChangedEvent Event;
		return Event;
	}

	auto NotifyMaterialFunctionChanged(const DMaterialFunctionInterface& Function, bool bRefreshCalls) -> void
	{
		CheckMaterialQueryThread();
#if DURIN_WITH_EDITORONLY_DATA
		if (bRefreshCalls && !GetAssetRuntimeConfiguration().RequiresCookedPayload())
		{
			std::vector<TWeakObjectPtr<DObject>> ChangedOwners;
			auto Owners = GDObjectArray.GetObjectsOfClass(DMaterial::StaticClass(), EObjectQueryScope::LiveOnly);
			Owners.append_range(GDObjectArray.GetObjectsOfClass<DMaterialFunction>(EObjectQueryScope::LiveOnly));
			for (auto* Object : Owners)
			{
				bool Changed = false;
				for (const auto& Expression : FMaterialExpressionEditing::GetExpressions(*Object))
					if (auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get()); Call && Call->Function.Get() == &Function)
						Changed |= Call->UpdateFromFunctionResource(false);
				if (Changed) ChangedOwners.emplace_back(Object);
			}
			for (auto& Owner : ChangedOwners)
				if (Owner.IsValid()) FMaterialExpressionEditing::Publish(*Owner.Get());
		}
#endif
		GetMaterialFunctionChangedEvent().Broadcast(Function);
		if (GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
#if DURIN_WITH_EDITORONLY_DATA
		FObjectCacheContext Context;
		const auto Owners = QueryLoadedMaterialHandles(EMaterialLoadedQueryOperation::Dependents,
			[&](const DMaterialInterface* Material) {
				std::unordered_set<const DMaterialFunctionInterface*> Visited;
				const auto Depends = [&](auto&& Self, const DMaterialFunctionInterface* Candidate) -> bool {
					if (Candidate == &Function) return true;
					if (!IsValid(Candidate) || !Visited.emplace(Candidate).second) return false;
					// Malformed excessive closures must still fail/recover when edited.
					if (Visited.size() > MaterialFunctionMaxDependencies) return true;
					for (const auto& Dependency : Candidate->GetFunctionDependencies())
						if (Self(Self, Dependency.Get())) return true;
					return false;
				};
				FResolvedMaterialProperties Resolved;
				const auto Error = ResolveMaterialProperties(*Material, Resolved);
				if (!Error) return false;
				const auto* Root = Cast<DMaterial>(ResolveObjectKey(Resolved.Root));
				if (!Root) return false;
				for (const auto& Expression : Root->GetExpressionCollection().Expressions)
					if (const auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get());
						Call && Depends(Depends, Call->Function.Get())) return true;
				return false;
			});
		for (const auto Handle : Owners)
			if (auto* Material = Cast<DMaterialInterface>(ResolveObjectKey(Handle)); IsValid(Material))
			{
				if (Material->OwnsShaderPermutation())
				{
					Material->CompilationState.AdvanceAuthoredRevision();
					Material->ScheduleMaterialEdit(&Context);
				}
				else
				{
					// A function change retires previous editor requests for parameter-only instances.
					// Their proxies follow the parent's replacement in every rendering configuration.
					Material->ReleaseCompilationResources();
				}
			}
		Context.EndDiscovery();
		for (const auto Key : Owners)
			if (auto* Material = Cast<DMaterialInterface>(Key.ResolveObjectPtr()))
			{
				// Refresh inheriting proxies after every owning parent has invalidated its program.
				if (Material->ResolveShaderResourceOwner() != Material)
					Material->InstallMaterialResources();
				Material->ParameterChanges.Broadcast();
			}
#endif
	}

	auto NotifyMaterialParameterCollectionChanged(
		DMaterialParameterCollection& Collection, bool bSchemaChanged) -> void
	{
		CheckMaterialQueryThread();
		for (auto* Subsystem : GDObjectArray.GetObjectsOfClass<DMaterialParameterCollectionSubsystem>(EObjectQueryScope::LiveOnly))
			if (auto Refreshed = Subsystem->RefreshCollection(Collection); !Refreshed)
				DURIN_ERROR("Failed to refresh material parameter collection '{}': {}",
					Collection.GetObjectPath(), Refreshed.error().Message);
		if (!bSchemaChanged || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		FObjectCacheContext Context;
		const auto Owners = QueryLoadedMaterialHandles(
			EMaterialLoadedQueryOperation::Dependents,
			[&](const DMaterialInterface* Material) {
				return std::ranges::any_of(Material->CompilationState.Resources, [&](const auto& Resource) {
					const auto& Program = Resource->GetGameThreadShaderMap();
					return Program && std::ranges::contains(Program->GetUniformExpressionSet().CollectionLayouts,
						Collection.GetCollectionId(), &FMaterialParameterCollectionLayout::CollectionId);
				});
			});
		for (const auto Handle : Owners)
			if (auto* Material = Cast<DMaterialInterface>(ResolveObjectKey(Handle));
				IsValid(Material))
			{
				Material->CompilationState.AdvanceAuthoredRevision();
				Material->ScheduleMaterialEdit(&Context);
			}
		Context.EndDiscovery();
	}

	auto ResolveMaterialProperties(const DMaterialInterface& Material,
		FResolvedMaterialProperties& OutProperties) -> std::expected<void, std::string>
	{
		CheckMaterialQueryThread();
		std::array<const DMaterialInterface*, MaterialMaximumParentDepth> Chain{};
		size_t Count = 0;
		const DMaterial* Root = nullptr;
		for (auto* Current = &Material; Current; Current = Current->GetParent())
		{
			if (Count == Chain.size()
				|| std::ranges::contains(Chain.begin(), Chain.begin() + Count, Current))
			{
				return std::unexpected("Material parent chain exceeds 64 owners or contains a cycle.");
			}
			if (!IsValid(Current)) break;
			Chain[Count++] = Current;
			if ((Root = Cast<DMaterial>(Current))) break;
		}
		if (!Root)
		{
			return std::unexpected("Material parent chain has no valid root material.");
		}
		FResolvedMaterialProperties Result;
		Result.Root = FObjectKey(const_cast<DMaterial*>(Root));
		Result.Properties = Root->GetStaticProperties();
		if (const auto Validation = ValidateMaterialStaticProperties(Result.Properties); !Validation) return Validation;
		Result.Sources.fill(Result.Root);
		while (Count > 1)
		{
			const auto* Instance = Cast<DMaterialInstance>(Chain[--Count - 1]);
			if (!Instance)
			{
				return std::unexpected("Material parent chain contains an unsupported material owner.");
			}
			const auto& Overrides = Instance->GetPropertyOverrides();
			if (const auto Validation = ValidateMaterialStaticProperties(Overrides.Values); !Validation) return Validation;
			Overrides.ApplyTo(Result.Properties);
			const std::array Enabled{Overrides.bOverrideBlendMode, Overrides.bOverrideShadingModel,
				Overrides.bOverrideOpacityMaskThreshold, Overrides.bOverrideTwoSided,
				Overrides.bOverrideDepthWritePolicy};
			for (size_t Index = 0; Index < Enabled.size(); ++Index)
				if (Enabled[Index]) Result.Sources[Index] = FObjectKey(const_cast<DMaterialInstance*>(Instance));
		}
		Result.ShaderProperties = CanonicalizeMaterialShaderProperties(Result.Properties);
		OutProperties = Result;
		return {};
	}

	auto GetMaterialLoadedQueryDiagnostics() -> FMaterialLoadedQueryDiagnostics
	{
		CheckMaterialQueryThread();
		return GMaterialLoadedQueryDiagnostics;
	}

	auto ResetMaterialLoadedQueryDiagnostics() -> void
	{
		CheckMaterialQueryThread();
		GMaterialLoadedQueryDiagnostics = {};
	}

	auto GetMaterialProgramStatistics(const DMaterialInterface& Material)
		-> FMaterialProgramStatistics
	{
		CheckMaterialQueryThread();
		FMaterialProgramStatistics Result;
		const auto* Resource = Material.GetMaterialResource();
		if (!Resource || !Resource->GetGameThreadShaderMap()) return Result;
		const auto& Program = Resource->GetGameThreadShaderMap();
		Result.State = Resource->GetCompileStatus().IsCurrent()
			? EMaterialProgramStatisticsState::Current
			: EMaterialProgramStatisticsState::LastKnownGood;
		Result.ProgramIdentity = Program->ShaderMapId;
		if (Program->TranslationData) Result.NormalizedIRNodeCount = Program->TranslationData->IR.Nodes.size();
		Result.ActiveParameterCount = Program->GetUniformExpressionSet().ActiveParameters.size();
		Result.UniformPayloadBytes = Program->GetUniformExpressionSet().Layout.UniformPayloadSize;
		Result.TextureCount = std::ranges::count_if(Program->GetUniformExpressionSet().Layout.Fields,
			[](const FMaterialRenderField& Field) {
				return Field.Storage == EMaterialRenderFieldStorage::Resource
					&& (Field.Type == EMaterialRenderValueType::Texture2D || Field.Type == EMaterialRenderValueType::TextureCube);
			});
		Result.SamplerCount = Result.TextureCount;
		Result.CompiledShaderCount = Program->CompiledShaders.size();
		Result.DependencyCount = Program->Dependencies.size();
		Result.CompileTime = Program->CompileTime;
		for (const FShaderCode& Shader : Program->CompiledShaders)
		{
			const uint64 Bytes = Shader.Code.size();
			if (Bytes > std::numeric_limits<uint64>::max() - Result.CompiledCodeBytes)
			{
				Result.CompiledCodeBytes = std::numeric_limits<uint64>::max();
				Result.bSizeOverflow = true;
				break;
			}
			Result.CompiledCodeBytes += Bytes;
		}
		return Result;
	}

	auto GetLoadedMaterialFamilyStatistics(const DMaterialInterface& Material)
		-> FLoadedMaterialFamilyStatistics
	{
		CheckMaterialQueryThread();
		FLoadedMaterialFamilyStatistics Result;
		FResolvedMaterialProperties Resolved;
		if (!ResolveMaterialProperties(Material, Resolved)) return Result;
		auto* Root = Cast<DMaterialInterface>(ResolveObjectKey(Resolved.Root));
		if (!Root) return Result;
		std::vector<FMaterialShaderMapId> Programs;
		std::vector<FMaterialStaticProperties> StaticConfigurations;
		for (const FObjectKey Key : GetLoadedMaterialDependents(Root))
		{
			auto* Owner = Cast<DMaterialInterface>(ResolveObjectKey(Key));
			if (!IsValid(Owner) || Owner->IsDynamicInstance()) continue;
			++Result.LoadedOwnerCount;
			const auto& Status = Owner->GetMaterialCompileStatus();
			const bool bPending = Owner->IsCompiling();
			const bool bFailed = !Status.HasUnsubmittedEdits()
				&& (Status.State == EMaterialCompileState::Failed);
			Result.PendingOwnerCount += bPending;
			Result.FailedOwnerCount += bFailed;
			const auto* Resource = Owner->GetMaterialResource();
			if (!Resource || !Resource->GetGameThreadShaderMap()) continue;
			const auto& Program = Resource->GetGameThreadShaderMap();
			++Result.AcceptedOwnerCount;
			if (!std::ranges::contains(Programs, Program->ShaderMapId))
				Programs.push_back(Program->ShaderMapId);
			const auto& Properties = Resource->GetEffectiveProperties();
			if (!std::ranges::contains(StaticConfigurations, Properties))
				StaticConfigurations.push_back(Properties);
		}
		Result.DistinctProgramCount = Programs.size();
		Result.DistinctStaticConfigurationCount = StaticConfigurations.size();
		return Result;
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto DMaterialInterface::GetAssetRegistryTags(FAssetRegistryTagsContext Context) const -> void
	{
		Super::GetAssetRegistryTags(Context);
		if (const auto* Import = GetAssetImportData())
			Import->GetSourceData().AddSourceFileTag(Context);
	}
#endif

	DMaterialInterface::DMaterialInterface(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
		// Install once even in tools that construct materials without starting the Engine module.
		struct FReferenceEliminationListener
		{
			FDelegateHandle Handle = OnObjectReferencesEliminated().AddStatic(&DMaterialInterface::RefreshEliminatedReferences);
			~FReferenceEliminationListener() { OnObjectReferencesEliminated().Remove(Handle); }
		};
		static FReferenceEliminationListener Listener;
	}

	void DMaterialInterface::RefreshEliminatedReferences(std::span<DObject* const> Owners)
	{
		// Public discovery excludes private graphs and garbage retained by undo.
		const auto& Children = Private::GetMaterialDependencyIndex().Children;
		std::vector<FObjectKey> Pending;
		for (auto* Object : Owners)
			if (auto* Material = Cast<DMaterialInterface>(Object)) Pending.emplace_back(Material);
		std::unordered_set<FObjectKey> Visited;
		while (!Pending.empty())
		{
			const auto Key = Pending.back();
			Pending.pop_back();
			if (!Visited.insert(Key).second) continue;
			if (const auto It = Children.find(Key); It != Children.end()) Pending.append_range(It->second);
			auto* Owner = Cast<DMaterialInterface>(GDObjectArray.Resolve(Key));
			if (!Owner || !Owner->HasAnyInternalFlags(EObjectInternalFlags::Reachable)
				|| Owner->HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed)) continue;

			for (const auto& [Pinned, Entry] : Owner->RenderProxies)
			{
				// Unpublished or inactive proxies may still hold values from a previous admission.
				const auto Resource = Entry.Published ? Owner->FindMaterialResource(*Entry.Published) : nullptr;
				Entry.Proxy->UpdateParameters_GameThread(Resource ? Owner->BuildMaterialRenderParameters(*Resource) : FMaterialInstanceParameterSet{});
			}
		}
	}

	DMaterialInterface::~DMaterialInterface() = default;

	auto DMaterialInterface::PostInitProperties() -> void
	{
		Super::PostInitProperties();
#if DURIN_WITH_EDITORONLY_DATA
		const auto Purpose = GetConstructionPurpose();
		if (IsTemplateObject() || IsDynamicInstance() || Purpose == EObjectConstructionPurpose::AssetLoad
			|| Purpose == EObjectConstructionPurpose::Duplication || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		const auto Flags = EObjectFlags::Transactional | (GetObjectFlags() & EObjectFlags::Transient);
		EditorOnlyData = NewObject<DMaterialInterfaceEditorOnlyData>(GetEditorOnlyDataClass(), this, "EditorOnlyData", Flags);
#endif
	}

	auto FMaterial::CacheAuthoredShaders(DMaterialInterface& Owner, FObjectCacheContext* Context) -> bool
	{
		FModuleManager::Get().LoadModule("RenderCore");
		FMaterialCompilerEnvironment Environment;
		FMaterialShaderMapLayoutPtr Selection;
		FXxHash128 GraphKey{};
		const auto Built = BuildMaterialShaderMapId(Environment, Owner, Configuration, Selection, {}, &GraphKey);
		if (!Built)
		{
			BeginRequest(Owner);
			MaterialReload::TrackFailedEnvironment(shared_from_this());
			Diagnostics = {{.Message = Built.error()}};
			RetireProgram(Context);
			return false;
		}
		const auto Id = *Built;
		Owner.CompilationState.LastObservedShaderProperties = Selection->ShaderProperties;
		if (HasPendingPreparation() && FShaderCompilingManager::Get().GetPendingShaderMapId(GameThreadCompilingShaderMapId) == Id)
			return true;
		if (ShaderMap && ShaderMap->ShaderMapId == Id)
		{
			if (HasPendingPreparation()) CancelCompilation();
			Outcome = EMaterialCompileState::Ready;
			return true;
		}
		BeginRequest(Owner);
		auto Snapshot = FindCapturedMaterialInput(Owner, GraphKey);
#if DURIN_WITH_EDITOR && DURIN_WITH_EDITORONLY_DATA
		if (auto Resident = FMaterialShaderMap::FindId(Id); Resident && Resident->HasAuthoredTranslation() && IsMaterialCompilationAcceptingRequests())
		{
			CacheInfo = {.bRetainedHit = true};
			GraphCapture = Snapshot && Snapshot->InputIdentity == Resident->TranslationData->InputIdentity ? Snapshot : nullptr;
			return SetGameThreadShaderMap(&Owner, std::move(Resident), Environment.Target, Selection->GetVariants(), {}, true, Context);
		}
#endif
		std::vector<FMaterialProgramDiagnostic> CaptureErrors;
		if (!Snapshot) Snapshot = CaptureGraph(Owner, Id, GraphKey, Environment, Selection, CaptureErrors);
		if (!Snapshot)
		{
			Diagnostics = std::move(CaptureErrors);
			RetireProgram(Context);
			return false;
		}
		return BeginCompileShaderMap(std::move(Snapshot),
			std::move(Environment), Context, std::move(Selection), Id);
	}

	auto DMaterialInterface::GetAcceptedExpressionSources() const -> std::span<const MIR::FSource>
	{
		const auto Resource = GetDefaultCompilationResource();
		if (!Resource) return {};
		if (Resource->AcceptedExpressionSources) return *Resource->AcceptedExpressionSources;
		CheckGameThread();
		const auto Program = Resource->ShaderMap;
		if (!Program) return {};
		const auto Revision = CompilationState.AuthoredRevision;
		auto Sources = ResolveMaterialExpressionSources(*this, *Program);
		if (Resource != GetDefaultCompilationResource() || Program != Resource->ShaderMap
			|| Revision != CompilationState.AuthoredRevision) return {};
		Resource->AcceptedExpressionSources = std::move(Sources);
		return *Resource->AcceptedExpressionSources;
	}

	auto DMaterialInterface::RequestPreviewProgramCompile(
		EMaterialQualityLevel Quality, ERHIFeatureLevel FeatureLevel) -> std::shared_ptr<FMaterialResource>
	{
		if (!IsSupportedMaterialQualityLevel(Quality)
			|| !IsSupportedMaterialFeatureLevel(FeatureLevel)
			|| IsDynamicInstance() || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return {};
		FModuleManager::Get().LoadModule("RenderCore");
		if (FeatureLevel > GetRenderingConfiguration().FeatureLevel) return {};
		auto Resource = GetCompilationResource(FeatureLevel, Quality, true);
		Resource->BeginCacheShaders(EMaterialShaderPrecompileMode::Background);
		return Resource;
	}

	auto DMaterialInterface::InvalidateMaterialCompilation(bool bIncludeSelf, bool bOnlyIfShaderChanged, FObjectCacheContext* Context) -> void
	{
		CheckMaterialQueryThread();
		if (GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		std::optional<FObjectCacheContext> LocalContext;
		if (!Context) { LocalContext.emplace(); Context = &*LocalContext; }
		for (auto* Owner : Context->GetMaterialsAffectedByMaterial(this))
		{
			if (!IsValid(Owner) || Owner->IsDynamicInstance() || (!bIncludeSelf && Owner == this)) continue;
			if (bOnlyIfShaderChanged
				&& CanonicalizeMaterialShaderProperties(Owner->GetStaticProperties())
					== Owner->CompilationState.LastObservedShaderProperties) continue;
			Owner->CompilationState.AdvanceAuthoredRevision();
			Owner->ScheduleMaterialEdit(Context);
		}
	}

	auto DMaterialInterface::GetParameterDefinitions() const -> std::span<const FMaterialParameterDefinition>
	{
		return {};
	}

	auto DMaterialInterface::FindParameterDefinition(const FGuid& Id) const -> const FMaterialParameterDefinition*
	{
		if (!Id.IsValid()) return nullptr;
		const std::span Definitions = GetParameterDefinitions();
		const auto It = std::ranges::find(Definitions, Id, &FMaterialParameterDefinition::Id);
		return It == Definitions.end() ? nullptr : &*It;
	}

	auto DMaterialInterface::FindParameterDefinition(FName Name) const -> const FMaterialParameterDefinition*
	{
		return FindParameterDefinitionByInfo({.Name = Name});
	}

	auto DMaterialInterface::ResolveParameterValueByInfo(const FMaterialParameterInfo& Info, FResolvedMaterialParameter& OutParameter) const -> bool
	{
		return false;
	}

	auto DMaterialInterface::FindParameterDefinitionByInfo(const FMaterialParameterInfo& Info) const -> const FMaterialParameterDefinition*
	{
		if (!Info.IsGlobal()) return nullptr;
		const std::span Definitions = GetParameterDefinitions();
		const auto It = std::ranges::find(Definitions, Info.Name, &FMaterialParameterDefinition::Name);
		return It == Definitions.end() ? nullptr : &*It;
	}

	auto DMaterialInterface::GetScalarParameterValue(FName Name, float& OutValue) const -> bool
	{
		return GetTypedParameterValue(*this, Name, EMaterialParameterType::Scalar, OutValue,
			[](const FMaterialParameterValue& Value) { return Value.GetScalar(); });
	}

	auto DMaterialInterface::GetVector2ParameterValue(FName Name, FVector2& OutValue) const -> bool
	{
		return GetTypedParameterValue(*this, Name, EMaterialParameterType::Vector4, OutValue,
			[](const FMaterialParameterValue& Value) { return FVector2(Value.GetVector4()); });
	}

	auto DMaterialInterface::GetVectorParameterValue(FName Name, FVector3& OutValue) const -> bool
	{
		return GetTypedParameterValue(*this, Name, EMaterialParameterType::Vector4, OutValue,
			[](const FMaterialParameterValue& Value) { return FVector3(Value.GetVector4()); });
	}

	auto DMaterialInterface::GetTextureParameterValue(FName Name, DTexture*& OutValue) const -> bool
	{
		return GetTypedParameterValue(*this, Name, EMaterialParameterType::Texture, OutValue,
			[](const FMaterialParameterValue& Value) { return Value.GetTexture().Texture.Get(); });
	}

	auto DMaterialInterface::GetParent() const -> DMaterialInterface*
	{
		return nullptr;
	}

	auto DMaterialInterface::OwnsShaderPermutation() const -> bool
	{
		const auto* Instance = Cast<DMaterialInstance>(this);
		if (!Instance) return true;
		if (Instance->IsDynamicInstance()) return false;
		if (!Instance->GetEnabledStaticBoolOverrides().empty()) return true;
		const auto& Overrides = Instance->GetPropertyOverrides();
		const auto* Parent = Instance->GetParent();
		if (!Overrides.HasAnyOverride() || !IsValid(Parent)) return false;
		const auto& ParentProperties = Parent->GetStaticProperties();
		auto Effective = ParentProperties;
		Overrides.ApplyTo(Effective);
		return CanonicalizeMaterialShaderProperties(Effective) != CanonicalizeMaterialShaderProperties(ParentProperties);
	}

	auto DMaterialInterface::OverridesPipelineState() const -> bool
	{
		const auto* Instance = Cast<DMaterialInstance>(this);
		if (!Instance || Instance->IsDynamicInstance()) return false;
		const auto& Overrides = Instance->GetPropertyOverrides();
		const auto* Parent = Instance->GetParent();
		return Overrides.bOverrideDepthWritePolicy && IsValid(Parent)
			&& Overrides.Values.DepthWritePolicy != Parent->GetStaticProperties().DepthWritePolicy;
	}

	auto DMaterialInterface::ResolveShaderResourceOwner(const DMaterialInterface** DrawingOwner) const -> const DMaterialInterface*
	{
		const DMaterialInterface* Owner = this;
		const DMaterialInterface* PipelineOwner = nullptr;
		for (uint32 Depth = 0; Depth < MaterialMaximumParentDepth && IsValid(Owner); ++Depth)
		{
			if (Owner->OwnsShaderPermutation())
			{
				if (DrawingOwner) *DrawingOwner = PipelineOwner ? PipelineOwner : Owner;
				return Owner;
			}
			if (DrawingOwner && !PipelineOwner && Owner->OverridesPipelineState()) PipelineOwner = Owner;
			Owner = Owner->GetParent();
		}
		if (DrawingOwner) *DrawingOwner = nullptr;
		return nullptr;
	}

	auto DMaterialInterface::ResolveShaderResourceOwner() -> DMaterialInterface*
	{
		return const_cast<DMaterialInterface*>(std::as_const(*this).ResolveShaderResourceOwner());
	}

	auto DMaterialInterface::GetStaticProperties() const -> const FMaterialStaticProperties&
	{
		return GDefaultMaterialStaticProperties;
	}

	auto DMaterialInterface::GetGameThreadShaderMap() const
		-> std::shared_ptr<const FMaterialShaderMap>
	{
		const auto* Resource = GetMaterialResource();
		return Resource ? Resource->ShaderMap : nullptr;
	}

	auto DMaterialInterface::CancelEditCompilation() -> void
	{
		CheckMaterialQueryThread();
		Private::GetMaterialEditCompileQueue().Remove(FWeakObjectPtr(this));
		CompilationState.EditCompileDeadline.reset();
		if (const auto Resource = GetDefaultCompilationResource()) Resource->CancelCompilation();
	}

	auto DMaterialInterface::GetMaterialCompileStatus() const -> FMaterialCompileStatus
	{
		const auto Config = GetRenderingConfiguration();
		return GetMaterialCompileStatus(Config.FeatureLevel, Config.Quality);
	}

	auto DMaterialInterface::HasValidGameThreadShaderMap() const -> bool
	{
		const auto* Resource = GetMaterialResource();
		return Resource && Resource->ShaderMap;
	}

	auto DMaterialInterface::IsCompiling() const -> bool
	{
		CheckMaterialQueryThread();
		return HasPendingMaterialCompilation(*this);
	}

	auto DMaterialInterface::IsComplete() const -> bool
	{
		CheckMaterialQueryThread();
		return GetMaterialCompileStatus().IsCurrent();
	}

	auto DMaterialInterface::GetUsedTextures(std::vector<DTexture*>& OutTextures) const -> void
	{
		CheckMaterialQueryThread();
		OutTextures.clear();
		const auto Gather = [&](const FMaterialShaderMap* Program) {
			if (!Program) return;
			for (uint32 Index = 0; Index < Program->GetUniformExpressionSet().ActiveParameters.size(); ++Index)
			{
				if (Program->GetUniformExpressionSet().ActiveParameters[Index].Type != EMaterialParameterType::Texture) continue;
				FResolvedMaterialParameter Resolved;
				const auto* Name = Program->GetUniformExpressionSet().ActiveParameters[Index].Id.GetName();
				if (!Name || !ResolveParameterValueByInfo({.Name = *Name}, Resolved) || Resolved.Value.GetType() != EMaterialParameterType::Texture) continue;
				auto* Texture = Resolved.Value.GetTexture().Texture.Get();
				if (IsValid(Texture) && std::ranges::find(OutTextures, Texture) == OutTextures.end()) OutTextures.push_back(Texture);
			}
		};
		Gather(GetGameThreadShaderMap().get());
		const auto Active = GetRenderingConfiguration();
		for (const auto& [Pinned, Entry] : RenderProxies)
			if (Entry.Published && Entry.Published->Backend == Active.Backend && *Entry.Published != Active)
				if (const auto Resource = FindMaterialResource(*Entry.Published)) Gather(Resource->ShaderMap.get());
	}

	auto DMaterialInterface::IsDependent(const DMaterialInterface* TestDependency) const -> bool
	{
		CheckMaterialQueryThread();
		if (!TestDependency) return false;

		std::unordered_set<const DMaterialInterface*> Visited;
		for (const DMaterialInterface* Material = this; Material != nullptr; Material = Material->GetParent())
		{
			if (!Visited.insert(Material).second) return false;
			if (Material == TestDependency) return true;
		}
		return false;
	}

	auto DMaterialInterface::GetRenderProxy() const
		-> FMaterialRenderProxyRef
	{
		CheckMaterialQueryThread();
		return AcquireRenderProxy(std::nullopt);
	}

	auto DMaterialInterface::BeginDestroy() -> void
	{
		if (!RenderProxies.empty())
		{
			auto ReleaseProxies = [Proxies = std::exchange(RenderProxies, {})] {
				for (const auto& [Pinned, Entry] : Proxies) Entry.Proxy->ReleaseOwner();
			};
			if (IsRenderingThreadRunning())
				EnqueueRenderCommandDeferred("ReleaseMaterialRenderProxies",
					[Release = std::move(ReleaseProxies)](FRHICommandListImmediate&) { Release(); });
			else ReleaseProxies();
		}
		FAssetCompilingManager::Get().MarkCompilationAsCanceled(*this);
		ReleaseCompilationResources();
		FObjectCacheContext Context;
		std::vector<FWeakObjectPtr> Notifications;
		// A live child must retire a broken chain even if no compile is pending.
		for (auto* Material : Context.GetMaterialsAffectedByMaterial(this))
		{
			auto* Owner = Cast<DMaterialInstance>(Material);
			if (!IsValid(Owner)) continue;
			FResolvedMaterialProperties Resolved;
			const auto Error = ResolveMaterialProperties(*Owner, Resolved);
			if (Error) continue;
			FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Owner);
			for (const auto& Resource : Owner->CompilationState.Resources)
			{
				Resource->ClearAcceptedProgram();
				Resource->Outcome = EMaterialCompileState::Failed;
				Resource->Diagnostics = {{.Message = Error.error()}};
			}
			Owner->UpdateMaterialStructure(&Context);
			Notifications.emplace_back(Owner);
		}
		Context.EndDiscovery();
		for (const auto& Weak : Notifications)
			if (auto* Owner = Cast<DMaterialInterface>(Weak.Get())) Owner->ParameterChanges.Broadcast();
		Private::RemoveMaterialDependency(*this);
		Super::BeginDestroy();
	}

	auto DMaterialInterface::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		FObjectCacheContext Context;
		PostEditChangePropertyWithContext(Event, Context);
	}

	auto DMaterialInterface::PostEditChangePropertyWithContext(const FPropertyChangedEvent& Event, FObjectCacheContext& Context) -> void
	{
		Super::PostEditChangeProperty(Event);
		if (!Event.MemberProperty) return;
		const FName Name = Event.MemberProperty->NamePrivate;
		if (Name == FName("StaticProperties"))
		{
			UpdateMaterialStructure(&Context);
		}
	}

	auto FMaterialResource::GetMaterialInterface() const -> DMaterialInterface*
	{ return Cast<DMaterialInterface>(Material.Get()); }

	auto FMaterialResource::GetMaterialInstance() const -> const DMaterialInstance*
	{ return Cast<DMaterialInstance>(GetMaterialInterface()); }

	auto FMaterialResource::GetMaterial() const -> const DMaterial*
	{
		const auto* Owner = GetMaterialInterface();
		if (const auto* Base = Cast<DMaterial>(Owner)) return Base;
		FResolvedMaterialProperties Resolved;
		if (!Owner || !ResolveMaterialProperties(*Owner, Resolved)) return {};
		return Cast<DMaterial>(ResolveObjectKey(Resolved.Root));
	}

	auto FMaterialResource::GetMaterialId() const -> FGuid
	{
		const auto* Base = GetMaterial();
		return Base ? Base->GetStateId() : FGuid{};
	}

	auto DMaterialInterface::GetMaterialResource() const -> const FMaterialResource*
	{
		CheckMaterialQueryThread();
		const auto Config = GetRenderingConfiguration();
		return GetMaterialResource(Config.FeatureLevel, Config.Quality);
	}
	auto DMaterialInterface::GetMaterialRenderParameters() const -> FMaterialInstanceParameterSet
	{
		const auto* Resource = GetMaterialResource();
		return Resource ? BuildMaterialRenderParameters(*Resource) : FMaterialInstanceParameterSet{};
	}

	auto DMaterialInterface::BuildMaterialRenderParameters(const FMaterialResource& Resource) const -> FMaterialInstanceParameterSet
	{
		if (!Resource.ShaderMap) return {};
		const auto& Active = Resource.ShaderMap->GetUniformExpressionSet().ActiveParameters;
		FMaterialInstanceParameterSet Values;
		for (uint32 Index = 0; Index < Active.size(); ++Index)
		{
			const auto* Name = Active[Index].Id.GetName();
			FResolvedMaterialParameter Resolved;
			if (!Name || !ResolveParameterValueByInfo({.Name = *Name}, Resolved)
				|| !Active[Index].MatchesValue(Resolved.Value)) return {};
			Values.SetParameter(Index, Resolved.Value);
		}
		return Values;
	}

	void DMaterialInterface::InstallMaterialResources() const
	{
		CheckMaterialQueryThread();
		FMaterialUpdateContext Updates;
		CollectMaterialResources(Updates);
		Updates.Submit();
	}

	void DMaterialInterface::InitializeProxy(FRenderProxyEntry& Entry, const FMaterialCompilationConfiguration& Key) const
	{
		// An entry may first become visible after offline preparation or a quality switch.
		FMaterialUpdateContext Updates;
		Updates.AddProxy(*this, *Entry.Proxy, FindMaterialResource(Key));
		Updates.Submit();
		Entry.Published = Key;
	}

	template<class F> void DMaterialInterface::VisitRenderProxies(F&& Visit) const
	{
		if (RenderProxies.empty() || HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed)) return;
		const auto Active = GetRenderingConfiguration();
		for (auto& [Pinned, Entry] : RenderProxies)
		{
			const auto Key = Pinned.value_or(Active);
			if (!IsRenderingThreadRunning() || Key.Backend != Active.Backend)
			{
				Entry.Published.reset();
				continue;
			}
			Visit(Entry, Key);
		}
	}

	void DMaterialInterface::CollectRenderProxies(FMaterialUpdateContext& Updates) const
	{
		VisitRenderProxies([&](FRenderProxyEntry& Entry, const auto& Key) {
			Updates.AddProxy(*this, *Entry.Proxy, FindMaterialResource(Key));
			Entry.Published = Key;
		});
	}

	template<class F> void DMaterialInterface::UpdatePublishedParameters(F&& Write) const
	{
		VisitRenderProxies([&](FRenderProxyEntry& Entry, const auto& Key) {
			if (Entry.Published != Key) return InitializeProxy(Entry, Key);
			// Installation after a missing map builds the latest complete set.
			if (const auto Resource = FindMaterialResource(Key); Resource && Resource->ShaderMap)
				Write(*Entry.Proxy, *Resource);
		});
	}

	auto DMaterialInterface::RecacheUniformExpressions() const -> void
	{
		CheckMaterialQueryThread();
		if (HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed) || !IsRenderingThreadRunning()) return;
		const auto Backend = GetRenderingConfiguration().Backend;
		for (const auto& [Pinned, Entry] : RenderProxies)
			if (Entry.Published && Entry.Published->Backend == Backend)
				Entry.Proxy->InvalidateUniformExpressionCache_GameThread();
	}

	auto DMaterialInterface::RefreshReloadedAssetBindings() -> void
	{
		Private::RefreshMaterialDependency(*this);
		RebindProxyParameters();
		ParameterChanges.Broadcast();
	}

	void DMaterialInterface::RebindProxyParameters() const
	{
		// A changed declaration or reloaded asset can invalidate an accepted program.
		for (const auto& Resource : CompilationState.Resources)
			if (Resource->ShaderMap && !Resource->ShaderMap->HasCompatibleParameters(*this))
				return InstallMaterialResources();
		UpdatePublishedParameters([&](FMaterialRenderProxy& Proxy, const FMaterialResource& Resource) {
			Proxy.UpdateParameters_GameThread(BuildMaterialRenderParameters(Resource));
		});
	}

	auto DMaterialInterface::NotifyParameterChanges() -> void
	{
		CheckMaterialQueryThread();
		FObjectCacheContext Context;
		const auto Dependents = Context.GetMaterialsAffectedByMaterial(this);
		Context.EndDiscovery();
		BroadcastParameterChanges(Dependents);
	}

	auto DMaterialInterface::BroadcastParameterChanges(const TObjectCacheIterator<DMaterialInterface>& Dependents) -> void
	{
		ParameterChanges.Broadcast();
		for (auto* Owner : Dependents)
			if (IsValid(Owner) && Owner != this)
				Owner->ParameterChanges.Broadcast();
	}

	void DMaterialInterface::UpdateMaterialStructure(FObjectCacheContext* Context)
	{
		if (Context && Context->MaterialUpdates)
		{
			Context->MaterialUpdates->AddMaterialInterface(this);
			return;
		}
		FMaterialUpdateContext Updates;
		Updates.AddMaterialInterface(this);
		std::optional<FObjectCacheContext> Local;
		if (!Context) Context = &Local.emplace();
		Updates.Update(*Context, nullptr, false);
	}

	template<class F> void DMaterialInterface::PublishParameterChanges(FObjectCacheContext& Context, F&& Publish)
	{
		const auto Dependents = Context.GetMaterialsAffectedByMaterial(this);
		Publish(*this);
		for (auto* Owner : Dependents)
			if (IsValid(Owner) && Owner != this) Publish(*Owner);
		Context.EndDiscovery();
		BroadcastParameterChanges(Dependents);
	}

	void DMaterialInterface::RebindMaterialParameters(FObjectCacheContext& Context)
	{
		PublishParameterChanges(Context, [](DMaterialInterface& Owner) {
			if (auto* Instance = Cast<DMaterialInstance>(&Owner)) Instance->RefreshParameterBindings();
			if (!++Owner.RenderChangeCount) ++Owner.RenderChangeCount;
			Owner.RebindProxyParameters();
		});
	}

	void DMaterialInterface::UpdateMaterialParameters(std::span<const FMaterialParameterInfo> Changed)
	{
		if (Changed.empty()) return;
		auto Publish = [Changed](DMaterialInterface& Owner) {
			if (!++Owner.RenderChangeCount) ++Owner.RenderChangeCount;
			Owner.UpdatePublishedParameters([&](FMaterialRenderProxy& Proxy, const FMaterialResource& Resource) {
				for (const auto& Info : Changed)
				{
					const auto Field = Resource.ShaderMap->FindParameterField(Info);
					if (!Field) continue;
					FResolvedMaterialParameter Parameter;
					if (!Owner.ResolveParameterValueByInfo(Info, Parameter))
					{
						Proxy.UpdateParameters_GameThread(Owner.BuildMaterialRenderParameters(Resource));
						return;
					}
					Proxy.UpdateParameter_GameThread(*Field, Parameter.Value);
				}
			});
		};
		// Dynamic instances cannot be parents. Avoid object discovery on gameplay writes.
		if (IsDynamicInstance())
		{
			Publish(*this);
			ParameterChanges.Broadcast();
			return;
		}
		FObjectCacheContext Context;
		PublishParameterChanges(Context, Publish);
	}

	auto GetLoadedDirectMaterialChildren(const DMaterialInterface* Parent) -> std::vector<FObjectKey>
	{
		FObjectCacheContext Context;
		std::vector<FObjectKey> Result;
		for (auto* Object : Context.GetDirectMaterialChildren(Parent)) Result.emplace_back(Object);
		return Result;
	}

	auto GetLoadedMaterialDependents(const DMaterialInterface* Dependency) -> std::vector<FObjectKey>
	{
		FObjectCacheContext Context;
		std::vector<FObjectKey> Result;
		for (auto* Object : Context.GetMaterialsAffectedByMaterial(Dependency)) Result.emplace_back(Object);
		return Result;
	}

}
