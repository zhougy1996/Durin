#include "MaterialCompileTestSupport.h"
#include "MaterialShaderReload.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionEditing.h"
#include "Materials/MaterialFunction.h"
#include "Shader/ShaderCompilerCore.h"
#include "Components/PrimitiveComponent.h"
#include "Materials/MaterialShaderMap.h"
#include "MaterialPreparationQueue.h"
#include "MaterialPreparedProgram.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include "Materials/ObjectCacheContext.h"
#include "MaterialLoadedQueryDiagnostics.h"
#include "MaterialDependencyIndex.h"

#include "Asset/Asset.h"
#include "Asset/AssetImportData.h"
#include "Asset/OfflinePreparation.h"
#include "Shader/ShaderCompilingManager.h"
#include "Asset/AssetCompilingManager.h"
#include "Modules/ModuleManager.h"
#include "CoreGlobals.h"
#include "DObject/DObjectArray.h"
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
			const std::vector<DObject*> Objects = GDObjectArray.Snapshot(EObjectQueryScope::LiveOnly);
			++GMaterialLoadedQueryDiagnostics.QueryCount;
			++GMaterialLoadedQueryDiagnostics.SnapshotCount;
			GMaterialLoadedQueryDiagnostics.LastOperation = Operation;
			GMaterialLoadedQueryDiagnostics.ScannedObjectCount += Objects.size();
			for (DObject* Object : Objects)
			{
				auto* Material = Cast<DMaterialInterface>(Object);
				if (!IsValid(Material)) continue;
				++GMaterialLoadedQueryDiagnostics.ScannedMaterialCount;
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
			for (auto* Object : GDObjectArray.Snapshot(EObjectQueryScope::LiveOnly))
			{
				if (!Cast<DMaterial>(Object) && !Cast<DMaterialFunction>(Object)) continue;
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
				auto& Revision = Material->CompilationState.AuthoredRevision;
				Revision = Revision == std::numeric_limits<uint64>::max() ? 1 : Revision + 1;
				Private::FMaterialCompilationLifecycle::ScheduleEdit(*Material, &Context);
			}
		Context.EndDiscovery();
		for (const auto Key : Owners)
			if (auto* Material = Cast<DMaterialInterface>(Key.ResolveObjectPtr()))
			{
				// Dynamic instances have no compile request of their own. Publish only
				// after every static parent has invalidated its obsolete programs.
				if (Material->IsDynamicInstance())
					Material->PublishMaterialRenderProxyState(EMaterialRenderDirtyFlags::ShaderMap | EMaterialRenderDirtyFlags::PipelineState);
				Material->ParameterChanges.Broadcast();
			}
#endif
	}

	auto NotifyMaterialParameterCollectionChanged(
		DMaterialParameterCollection& Collection) -> void
	{
		CheckMaterialQueryThread();
		for (auto* Object : GDObjectArray.Snapshot(EObjectQueryScope::LiveOnly))
			if (auto* Subsystem = Cast<DMaterialParameterCollectionSubsystem>(Object))
				if (auto Refreshed = Subsystem->RefreshCollection(Collection); !Refreshed)
					DURIN_ERROR("Failed to refresh material parameter collection '{}': {}",
						Collection.GetObjectPath(), Refreshed.error().Message);
		if (GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		FObjectCacheContext Context;
		const auto Owners = QueryLoadedMaterialHandles(
			EMaterialLoadedQueryOperation::Dependents,
			[&](const DMaterialInterface* Material) {
				const auto Program = Material->CompilationState.SelectedResource->CompiledProgram;
				return Program && std::ranges::contains(Program->ActiveCollections,
					Collection.GetCollectionId(),
					&FMaterialParameterCollectionLayout::CollectionId);
			});
		for (const auto Handle : Owners)
			if (auto* Material = Cast<DMaterialInterface>(ResolveObjectKey(Handle));
				IsValid(Material))
			{
				auto& Revision =
					Material->CompilationState.AuthoredRevision;
				Revision = Revision == std::numeric_limits<uint64>::max()
					? 1 : Revision + 1;
				Private::FMaterialCompilationLifecycle::ScheduleEdit(*Material, &Context);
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
		const DMaterialInterface* StatusOwner = &Material;
		if (Material.IsDynamicInstance() && IsValid(Material.GetParent()))
			StatusOwner = Material.GetParent();
		const auto& Status = StatusOwner->GetMaterialCompileStatus();
		const auto Program = Material.GetAcceptedCompiledProgram();
		if (!Program) return Result;
		Result.State = Status.IsCurrent()
			? EMaterialProgramStatisticsState::Current
			: EMaterialProgramStatisticsState::LastKnownGood;
		Result.ProgramIdentity = Program->GetShaderMap().ShaderMapId;
		Result.NormalizedIRNodeCount = Program->GetDebugData().IR.Nodes.size();
		Result.ActiveParameterCount = Program->GetShaderMap().ActiveParameters.size();
		Result.UniformPayloadBytes = Program->GetShaderMap().Layout.UniformPayloadSize;
		Result.TextureCount = std::ranges::count_if(Program->GetShaderMap().Layout.Fields,
			[](const FMaterialRenderField& Field) {
				return Field.Storage == EMaterialRenderFieldStorage::Resource
					&& (Field.Type == EMaterialRenderValueType::Texture2D || Field.Type == EMaterialRenderValueType::TextureCube);
			});
		Result.SamplerCount = Result.TextureCount;
		Result.GeneratedSourceBytes = Program->GetDebugData().GeneratedSource.size();
		Result.CompiledShaderCount = Program->GetShaderMap().CompiledShaders.size();
		Result.DependencyCount = Program->GetShaderMap().Dependencies.size();
		Result.CompileTime = Program->GetShaderMap().CompileTime;
		for (const FShaderCode& Shader : Program->GetShaderMap().CompiledShaders)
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
			const auto Program = Owner->GetAcceptedCompiledProgram();
			if (!Program) continue;
			++Result.AcceptedOwnerCount;
			if (!std::ranges::contains(Programs, Program->GetShaderMap().ShaderMapId))
				Programs.push_back(Program->GetShaderMap().ShaderMapId);
			const FMaterialStaticProperties Properties =
				Owner->GetMaterialResourceProperties();
			if (!std::ranges::contains(StaticConfigurations, Properties))
				StaticConfigurations.push_back(Properties);
		}
		Result.DistinctProgramCount = Programs.size();
		Result.DistinctStaticConfigurationCount = StaticConfigurations.size();
		return Result;
	}

	DMaterialInterface::DMaterialInterface(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
		, MaterialRenderProxy(IsTemplateConstructionPurpose(ObjectInitializer.Purpose)
			? FMaterialRenderProxyRef{}
			: MakeRefCount<FMaterialRenderProxy>())
	{
		CompilationState.SelectedResource = GetRenderingCompilationResource();
	}

	auto DMaterialInterface::PostInitProperties() -> void
	{
		Super::PostInitProperties();
		CompilationState.SelectedResource->Material = FWeakObjectPtr(this);
#if DURIN_WITH_EDITORONLY_DATA
		const auto Purpose = GetConstructionPurpose();
		if (IsTemplateObject() || IsDynamicInstance() || Purpose == EObjectConstructionPurpose::AssetLoad
			|| Purpose == EObjectConstructionPurpose::Duplication || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		const auto Flags = EObjectFlags::Transactional | (GetObjectFlags() & EObjectFlags::Transient);
		EditorOnlyData = NewObject<DMaterialInterfaceEditorOnlyData>(GetEditorOnlyDataClass(), this, "EditorOnlyData", Flags);
#endif
	}

	auto DMaterialInterface::RequestProgramCompile(
		FObjectCacheContext* Context,
		std::optional<FMaterialCompilerEnvironment> RequestedEnvironment,
		std::shared_ptr<FMaterialResource> Resource, FMaterialShaderSelection Selection) -> bool
	{
		if (IsDynamicInstance()) return false;
		if (GetAssetRuntimeConfiguration().RequiresCookedPayload()) return false;
		if (FWeakObjectPtr(this).GetKey().IsNull() && IsMaterialCompilationAcceptingRequests()) return true;
		const bool SelectResource = !Resource;
		if (!Resource) Resource = CompilationState.SelectedResource;
		CompilationState.LastObservedShaderProperties = CanonicalizeMaterialShaderProperties(GetStaticProperties());
		FModuleManager::Get().LoadModule("RenderCore");
		FMaterialCompilerEnvironment Environment;
		auto EnvironmentError = RequestedEnvironment
			? std::expected<void, std::string>{}
			: BuildMaterialCompilerEnvironment(Environment, *this, {Resource->Configuration.Quality, Resource->Configuration.FeatureLevel}, {}, Selection);
		if (RequestedEnvironment) Environment = std::move(*RequestedEnvironment);
		if (SelectResource && EnvironmentError)
		{
			if (!RequestedEnvironment)
			{
				Environment.FeatureLevel = CompilationState.SelectedResource->Configuration.FeatureLevel;
				Environment.Quality = CompilationState.SelectedResource->Configuration.Quality;
			}
			Resource = GetCompilationResource(Environment.FeatureLevel, Environment.Quality, true);
			CompilationState.SelectedResource = Resource;
		}
		Environment.FeatureLevel = Resource->Configuration.FeatureLevel;
		Environment.Quality = Resource->Configuration.Quality;
		const bool FailedEnvironment = !EnvironmentError;
		if (EnvironmentError) EnvironmentError = ResolveMaterialExpressionDependencies(*this, Environment, &Selection);
		if (!EnvironmentError)
		{
			Private::FMaterialCompilationLifecycle::ResetRequest(*this, Resource);
			Resource->Material = FWeakObjectPtr(this);
			if (FailedEnvironment) MaterialReload::TrackFailedEnvironment(Resource);
			Resource->Outcome = EMaterialCompileState::Failed;
			Resource->Diagnostics = {{.Message = EnvironmentError.error()}};
			Resource->bRequested = false;
			Resource->ClearAcceptedProgram();
			MarkRenderDataDirty(EMaterialRenderDirtyFlags::ShaderMap, false, Context);
			return false;
		}
		const auto Id = BuildAuthoredShaderMapId(Environment, GetStaticProperties(), *Selection);
		return Resource->BeginCacheShaders(Id, *this, std::move(Environment), std::move(Selection), Context, !RequestedEnvironment);
	}

	auto FMaterial::BeginCacheShaders(FMaterialShaderMapId Id, DMaterialInterface& Owner, FMaterialCompilerEnvironment Environment,
		FMaterialShaderSelection Selection, FObjectCacheContext* Context, bool AllowShaderReload) -> bool
	{
		const auto Resource = shared_from_this();
		std::shared_ptr<const FMaterialCachedCompilerInput> Snapshot;
#if DURIN_WITH_EDITOR && DURIN_WITH_EDITORONLY_DATA
		if (auto Resident = FMaterialShaderMap::FindId(Id); Resident && Resident->DebugData && IsMaterialCompilationAcceptingRequests())
		{
			Private::FMaterialCompilationLifecycle::ResetRequest(Owner, Resource);
			Material = FWeakObjectPtr(&Owner);
			bRequested = false;
			CacheInfo = {.bRetainedHit = true};
			Snapshot = FindCapturedMaterialInput(Owner, Id);
			const auto& Translation = Resident->DebugData->Translation;
			AcceptedInputIdentity = Translation.Input;
			AcceptedGraphInput = Snapshot && Snapshot->Encoded->Identity == AcceptedInputIdentity ? Snapshot->Input : nullptr;
			CachedCompilerInput = Snapshot;
			MaterialBuildPrivate::TraceTranslationStep(MaterialBuildPrivate::ETranslationStep::ResidentHit);
			FShaderCompilingManager::Get().RecordResidentHit();
			return InstallShaderMap(Owner, std::move(Resident), Environment, std::nullopt, Owner.GetStaticProperties(), true, Context);
		}
		Snapshot = FindCapturedMaterialInput(Owner, Id);
		const auto& Saved = Resource->AcceptedGraphInput;
		if (!Snapshot && AllowShaderReload && Saved && Resource->CompiledDependencyRevision != Resource->ShaderDependencyGeneration
			&& Resource->CompiledRevision == Owner.CompilationState.AuthoredRevision && Resource->CachedCompilerInput
			&& Resource->CachedCompilerInput->Input == Saved && Resource->CachedCompilerInput->MatchesExpressionData(Owner)
			&& CanonicalizeMaterialShaderProperties(Saved->StaticProperties) == Owner.CompilationState.LastObservedShaderProperties
			&& IsMaterialCompilationAcceptingRequests() && !FScopedOfflinePreparation::IsActive())
		{
			if (auto Map = MaterialBuildPrivate::FindReusableTranslation(*Resource, *Saved, Resource->AcceptedInputIdentity,
				Environment, *Selection))
			{
				auto Request = std::make_shared<FMaterialCompileRequest>(Resource, Saved, std::move(Selection));
				Request->bFromMaterialGraph = true;
				Request->ShaderMapId = Id;
				Request->InputIdentity = Resource->AcceptedInputIdentity;
				Request->ReusableTranslation = std::move(Map);
				return Private::FMaterialCompilationLifecycle::SubmitRequest(Owner, std::move(Request), Context);
			}
		}
#endif
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
		if (!Snapshot) Snapshot = CaptureMaterialCompilerInput(Owner, Id, std::move(Environment), Selection, Diagnostics);
		if (!Snapshot)
		{
			Private::FMaterialCompilationLifecycle::ResetRequest(Owner, Resource);
			auto& Status = *Resource;
			Status.Outcome = EMaterialCompileState::Failed;
			Resource->Diagnostics = std::move(Diagnostics);
			Resource->bRequested = false;
			Resource->ClearAcceptedProgram();
			Owner.MarkRenderDataDirty(EMaterialRenderDirtyFlags::ShaderMap, false, Context);
			return false;
		}
#if DURIN_WITH_EDITOR && DURIN_WITH_EDITORONLY_DATA
		Resource->CachedCompilerInput = Snapshot;
#endif
		auto Request = std::make_shared<FMaterialCompileRequest>(Resource, Snapshot->Input, std::move(Selection));
		Request->EncodedInput = Snapshot->Encoded;
		Request->bFromMaterialGraph = true;
		Request->ShaderMapId = Id;
		Request->InputIdentity = Snapshot->Encoded->Identity;
		return Private::FMaterialCompilationLifecycle::SubmitRequest(Owner, std::move(Request), Context);
	}

	auto DMaterialInterface::GetAcceptedExpressionSources() const -> std::span<const MIR::FSource>
	{
		const auto Resource = CompilationState.SelectedResource;
		if (Resource->AcceptedExpressionSources) return *Resource->AcceptedExpressionSources;
		CheckGameThread();
		const auto Program = Resource->CompiledProgram;
		const auto Revision = Resource->CompiledRevision;
		if (!Program || Revision != CompilationState.AuthoredRevision) return {};
		auto Sources = ResolveMaterialExpressionSources(*this, Program->GetShaderMap());
		if (Resource != CompilationState.SelectedResource || Program != Resource->CompiledProgram
			|| Revision != CompilationState.AuthoredRevision) return {};
		Resource->AcceptedExpressionSources = std::move(Sources);
		return *Resource->AcceptedExpressionSources;
	}

	auto DMaterialInterface::RequestPreviewProgramCompile(
		EMaterialQualityLevel Quality, ERHIFeatureLevel FeatureLevel) -> bool
	{
		if (!IsSupportedMaterialQualityLevel(Quality)
			|| !IsSupportedMaterialFeatureLevel(FeatureLevel)
			|| IsDynamicInstance() || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return false;
		FModuleManager::Get().LoadModule("RenderCore");
		const auto* Capabilities = GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr;
		if (FeatureLevel > (Capabilities ? Capabilities->FeatureLevel : ERHIFeatureLevel::SM5)) return false;
		FMaterialCompilerEnvironment Environment;
		FMaterialShaderSelection Selection;
		if (!BuildMaterialCompilerEnvironment(Environment, *this, {Quality, FeatureLevel}, {}, Selection)) return false;
		return RequestProgramCompile(nullptr, std::move(Environment), {}, std::move(Selection));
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
			auto& Status = Owner->CompilationState;
			Status.AuthoredRevision = Status.AuthoredRevision == std::numeric_limits<uint64>::max()
				? 1 : Status.AuthoredRevision + 1;
			Private::FMaterialCompilationLifecycle::ScheduleEdit(*Owner, Context);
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

	auto DMaterialInterface::GetStaticProperties() const -> const FMaterialStaticProperties&
	{
		return GDefaultMaterialStaticProperties;
	}

	auto DMaterialInterface::GetMaterialResourceProperties() const -> FMaterialStaticProperties
	{
		const auto* Resource = GetMaterialResource();
		return Resource ? ResolveResourceProperties(*Resource) : FMaterialStaticProperties{};
	}

	auto DMaterialInterface::ResolveResourceProperties(const FMaterialResource& Resource) const
		-> FMaterialStaticProperties
	{
		if (IsDynamicInstance()) return IsValid(GetParent())
			? GetParent()->ResolveResourceProperties(Resource) : FMaterialStaticProperties{};
		const auto& Authored = GetStaticProperties();
		FMaterialStaticProperties Result = Resource.CompiledProgram
			? Resource.AcceptedProperties.value_or(Authored) : Authored;
		if (!Resource.CompiledProgram || CanonicalizeMaterialShaderProperties(Authored)
			== CanonicalizeMaterialShaderProperties(Result))
		{
			Result.bTwoSided = Authored.bTwoSided;
			Result.bIsSky = Authored.bIsSky;
			Result.DepthWritePolicy = Authored.DepthWritePolicy;
		}
		Result.OpacityMaskThreshold = CanonicalizeMaterialShaderProperties(Result).OpacityMaskThreshold;
		return Result;
	}



	auto DMaterialInterface::GetAcceptedCompiledProgram() const
		-> std::shared_ptr<const FMaterialProgram>
	{
		return CompilationState.SelectedResource->CompiledProgram;
	}

	auto DMaterialInterface::GetMaterialCompileStatus() const -> FMaterialCompileStatus
	{
		if (IsDynamicInstance()) return IsValid(GetParent()) ? GetParent()->GetMaterialCompileStatus() : FMaterialCompileStatus{};
		auto Status = GetResourceCompileStatus(CompilationState.SelectedResource);
		Status.bHasScheduledEdits = CompilationState.EditCompileDeadline.has_value();
		return Status;
	}

	auto DMaterialInterface::HasValidGameThreadShaderMap() const -> bool
	{
		if (IsDynamicInstance()) return IsValid(GetParent()) && GetParent()->HasValidGameThreadShaderMap();
		return (CompilationState.SelectedResource->CompiledProgram && CompilationState.SelectedResource->CompiledProgram->HasShaderMap());
	}

	auto DMaterialInterface::IsCompiling() const -> bool
	{
		CheckMaterialQueryThread();
		if (IsDynamicInstance()) return IsValid(GetParent()) && GetParent()->IsCompiling();
		return HasPendingMaterialCompilation(*this);
	}

	auto DMaterialInterface::IsComplete() const -> bool
	{
		CheckMaterialQueryThread();
		if (IsDynamicInstance()) return IsValid(GetParent()) && GetParent()->IsComplete();
		return CompilationState.SelectedResource->CompiledProgram
			&& (GetAssetRuntimeConfiguration().RequiresCookedPayload()
				|| GetMaterialCompileStatus().IsCurrent());
	}

	auto DMaterialInterface::GetUsedTextures(std::vector<DTexture*>& OutTextures) const -> void
	{
		CheckMaterialQueryThread();
		OutTextures.clear();
		const DMaterialInterface* Owner = this;
		while (Owner->IsDynamicInstance() && IsValid(Owner->GetParent())) Owner = Owner->GetParent();
		const auto& Program = Owner->CompilationState.SelectedResource->CompiledProgram;
		if (!Program) return;
		for (uint32 Index = 0; Index < Program->FieldParameters.size(); ++Index)
		{
			if (Program->GetShaderMap().ActiveParameters[Index].Type != EMaterialParameterType::Texture) continue;
			FResolvedMaterialParameter Resolved;
			if (!ResolveParameterValueByInfo(Program->FieldParameters[Index], Resolved) || Resolved.Value.GetType() != EMaterialParameterType::Texture) continue;
			auto* Texture = Resolved.Value.GetTexture().Texture.Get();
			if (IsValid(Texture) && std::ranges::find(OutTextures, Texture) == OutTextures.end()) OutTextures.push_back(Texture);
		}
	}

	auto DMaterialInterface::AdoptParentRuntimeProgram() -> bool
	{
		auto* Parent = GetParent();
		const auto Program = Parent ? Parent->GetAcceptedCompiledProgram() : nullptr;
		if (!Program || CanonicalizeMaterialShaderProperties(GetStaticProperties())
			!= CanonicalizeMaterialShaderProperties(Parent->GetMaterialResourceProperties())) return false;
		const auto Resource = GetCompilationResource(Program->FeatureLevel, Program->Quality, true);
		CompilationState.SelectedResource = Resource;
		FShaderCompilingManager::Get().CancelCompilation(Resource);
		Resource->CookedPreparation.reset();
		Resource->ClearAcceptedProgram();
		Resource->CompiledProgram = Program;
		Resource->AcceptedProperties = GetStaticProperties();
		Resource->Outcome = EMaterialCompileState::Ready;
		Resource->CompiledRevision = CompilationState.SubmittedRevision = CompilationState.AuthoredRevision;
		Resource->CompiledDependencyRevision = Parent->CompilationState.SelectedResource->CompiledDependencyRevision;
		Resource->Material = FWeakObjectPtr(this);
		Resource->RequestedInput = CaptureCompilationInputStamp(*Resource);
		Resource->RequestedInput.ShaderRevision = Resource->CompiledDependencyRevision;
		CompilationState.EditCompileDeadline.reset();
		return true;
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
		if (IsTemplateObject() || !bAcceptingMaterialProxyPublications) return {};
		if (bMaterialProxyPublicationDirty)
		{
			SubmitMaterialRenderProxyState();
		}
		if (MaterialRenderProxy && IsRenderingThreadRunning())
			MaterialRenderProxy->SetCompiling_GameThread(GetMaterialCompileStatus().State == EMaterialCompileState::Running);
		return MaterialRenderProxy;
	}

	auto DMaterialInterface::BeginDestroy() -> void
	{
		PSOPrecacheOwner.Invalidate();
		ReleaseCompilationResources();
		CompilationState.SelectedResource->CookedPreparation.reset();
		Private::GetMaterialPreparationQueue().Remove(FWeakObjectPtr(this));
		Private::GetMaterialEditCompileQueue().Remove(FWeakObjectPtr(this));
		FAssetCompilingManager::Get().MarkCompilationAsCanceled(*this);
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
			auto& Status = *Owner->CompilationState.SelectedResource;
			Status.Outcome = EMaterialCompileState::Failed;
			Owner->CompilationState.SelectedResource->Diagnostics = {{.Message = Error.error()}};
			Owner->RetireFailedMaterialGeneration(&Context);
			Notifications.emplace_back(Owner);
		}
		Context.EndDiscovery();
		for (const auto& Weak : Notifications)
			if (auto* Owner = Cast<DMaterialInterface>(Weak.Get())) Owner->ParameterChanges.Broadcast();
		Private::RemoveMaterialDependency(*this);
		bAcceptingMaterialProxyPublications = false;
		ReleaseMaterialRenderProxy_GameThread(
			std::move(MaterialRenderProxy));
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
			MarkRenderDataDirty(
				EMaterialRenderDirtyFlags::ShaderMap
				| EMaterialRenderDirtyFlags::PipelineState, false, &Context);
		}
	}

	auto FMaterial::GetMaterialId() const -> FGuid
	{
		const auto* Owner = Cast<DMaterialInterface>(Material.Get());
		if (const auto* Base = Cast<DMaterial>(Owner)) return Base->GetStateId();
		FResolvedMaterialProperties Resolved;
		if (!Owner || !ResolveMaterialProperties(*Owner, Resolved)) return {};
		const auto* Base = Cast<DMaterial>(ResolveObjectKey(Resolved.Root));
		return Base ? Base->GetStateId() : FGuid{};
	}

	auto DMaterialInterface::GetMaterialResource() const -> const FMaterialResource*
	{
		CheckMaterialQueryThread();
		if (IsDynamicInstance()) return IsValid(GetParent()) ? GetParent()->GetMaterialResource() : nullptr;
		return CompilationState.SelectedResource.get();
	}
	auto DMaterialInterface::GetMaterialRenderParameters() const -> FMaterialInstanceParameterSet
	{
		const auto* Resource = GetMaterialResource();
		return Resource ? BuildMaterialRenderParameters(*Resource) : FMaterialInstanceParameterSet{};
	}

	auto DMaterialInterface::BindMaterialDefaultParameters(std::shared_ptr<const FMaterialProgram> Program) const
		-> std::shared_ptr<const FMaterialProgram>
	{
		if (!Program) return {};
		FResolvedMaterialProperties Properties;
		if (!ResolveMaterialProperties(*this, Properties)) return {};
		const auto* Root = Cast<DMaterial>(ResolveObjectKey(Properties.Root));
		if (!Root || Root->GetDomain() != Program->GetShaderMap().Domain) return {};
		const auto& Map = Program->GetShaderMap().GetUniformExpressionSet();
		if (Map.ActiveParameters.size() != Map.Layout.Fields.size()) return {};
		std::vector<FMaterialParameterInfo> FieldParameters;
		FMaterialInstanceParameterSet Defaults;
		for (uint32 Index = 0; Index < Map.Layout.Fields.size(); ++Index)
		{
			const auto& Parameter = Map.ActiveParameters[Index];
			if (Parameter.Id != Map.Layout.Fields[Index].ParameterId) return {};
			const auto* Definition = Parameter.Id.GetName() ? Root->FindParameterDefinitionByInfo({.Name = *Parameter.Id.GetName()}) : nullptr;
			if (!Definition || !Parameter.MatchesValue(Definition->Value)) return {};
			FieldParameters.push_back(Definition->GetParameterInfo());
			Defaults.SetParameter(Index, Definition->Value);
		}
		Defaults.ResolveTextureReferences();
		if (Program->FieldParameters == FieldParameters && Program->DefaultParameters == Defaults) return Program;
		auto Bound = std::make_shared<FMaterialProgram>(*Program);
		Bound->FieldParameters = std::move(FieldParameters);
		Bound->DefaultParameters = std::move(Defaults);
		return Bound;
	}

	auto DMaterialInterface::BuildMaterialParameterOverrides(const FMaterialResource& Resource) const
		-> FMaterialInstanceParameterSet
	{
		FMaterialInstanceParameterSet Result;
		if (!Resource.CompiledProgram) return Result;
		FResolvedMaterialProperties Properties;
		if (!ResolveMaterialProperties(*this, Properties)) return Result;
		const auto& Program = *Resource.CompiledProgram;
		for (uint32 Index = 0; Index < Program.FieldParameters.size(); ++Index)
		{
			const auto& Parameter = Program.GetShaderMap().ActiveParameters[Index];
			for (auto* Owner = this; Owner && Owner->GetParent(); Owner = Owner->GetParent())
			{
				const auto* Instance = Cast<DMaterialInstance>(Owner);
				FMaterialParameterValue Value;
				if (Instance && Instance->GetLocalParameterValueByInfo(Program.FieldParameters[Index], Value) && Parameter.MatchesValue(Value))
				{
					Result.SetParameter(Index, Value);
					break;
				}
			}
		}
		return Result;
	}

	auto DMaterialInterface::BuildMaterialRenderParameters(const FMaterialResource& Resource) const
		-> FMaterialInstanceParameterSet
	{
		auto Parameters = Resource.CompiledProgram ? Resource.CompiledProgram->DefaultParameters
			: FMaterialInstanceParameterSet{};
		BuildMaterialParameterOverrides(Resource).VisitParameters([&](uint32 Index, const FMaterialParameterValue& Value) {
			Parameters.SetParameter(Index, Value);
		});
		Parameters.ResolveTextureReferences();
		return Parameters;
	}

	auto DMaterialInterface::RetireFailedMaterialGeneration(FObjectCacheContext* Context) -> void
	{
		CompilationState.SelectedResource->ClearAcceptedProgram();
		MarkRenderDataDirty(EMaterialRenderDirtyFlags::ShaderMap
			| EMaterialRenderDirtyFlags::PipelineState, false, Context);
	}

	auto DMaterialInterface::PublishMaterialRenderProxyState(EMaterialRenderDirtyFlags Flags, std::span<const FMaterialParameterInfo> ChangedParameters) -> void
	{
		CheckMaterialQueryThread();
		if (!bAcceptingMaterialProxyPublications) return;
		const bool NeedsInitialization = bMaterialProxyPublicationDirty;
		bMaterialProxyPublicationDirty = true;
		PublishCompilationResources(Flags, ChangedParameters);
		SubmitMaterialRenderProxyState(NeedsInitialization ? EMaterialRenderDirtyFlags::AllRenderState : Flags, ChangedParameters);
	}

	auto DMaterialInterface::RefreshReloadedAssetBindings() -> void
	{
		Private::RefreshMaterialDependency(*this);
		PublishMaterialRenderProxyState();
		ParameterChanges.Broadcast();
	}

	auto DMaterialInterface::SubmitMaterialRenderProxyState(
		EMaterialRenderDirtyFlags Flags, std::span<const FMaterialParameterInfo> ChangedParameters) const -> void
	{
		if (!bAcceptingMaterialProxyPublications
			|| !MaterialRenderProxy)
		{
			return;
		}
		// A pre-start edit is rebuilt on the next proxy request after render admission opens.
		if (!IsRenderingThreadRunning()) return;

		const auto* Resource = GetMaterialResource();
		SubmitMaterialProxyUpdates(*MaterialRenderProxy, Resource, Flags, ChangedParameters);
		bMaterialProxyPublicationDirty = false;
	}

	auto DMaterialInterface::SubmitMaterialProxyUpdates(FMaterialRenderProxy& Proxy,
		const FMaterialResource* Resource, EMaterialRenderDirtyFlags Flags, std::span<const FMaterialParameterInfo> ChangedParameters) const -> void
	{
		const bool ProgramChanged = EnumHasAnyFlags(Flags, EMaterialRenderDirtyFlags::ShaderMap | EMaterialRenderDirtyFlags::ParentChain);
		if (ProgramChanged || (ChangedParameters.empty() && EnumHasAnyFlags(Flags, EMaterialRenderDirtyFlags::DynamicParameters)))
			Proxy.SetProgram_GameThread(Resource ? Resource->CompiledProgram : nullptr);
		if (ProgramChanged || EnumHasAnyFlags(Flags, EMaterialRenderDirtyFlags::PipelineState))
			Proxy.SetProperties_GameThread(Resource ? std::optional(ResolveResourceProperties(*Resource)) : std::nullopt);
		if (ProgramChanged || EnumHasAnyFlags(Flags, EMaterialRenderDirtyFlags::DynamicParameters))
		{
			if (!ProgramChanged && !ChangedParameters.empty())
			{
				for (const auto& Info : ChangedParameters)
				{
					FResolvedMaterialParameter Parameter;
					if (!Resource || !Resource->CompiledProgram) continue;
					const auto Field = Resource->CompiledProgram->FindParameterField(Info);
					if (Field && ResolveParameterValueByInfo(Info, Parameter) && Cast<DMaterialInstance>(Parameter.Source))
						Proxy.UpdateParameter_GameThread(*Field, Parameter.Value);
				}
			}
			else if (ProgramChanged || GetParent())
			{
				auto Parameters = Resource ? BuildMaterialParameterOverrides(*Resource) : FMaterialInstanceParameterSet{};
				Proxy.InitParameters_GameThread(std::move(Parameters));
			}
		}
		if (ProgramChanged) Proxy.SetCompiling_GameThread(Resource && GetMaterialCompileStatus(Resource->Configuration.FeatureLevel, Resource->Configuration.Quality).State == EMaterialCompileState::Running);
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

	auto DMaterialInterface::MarkRenderDataDirty(EMaterialRenderDirtyFlags DirtyFlags,
		bool bNotifyParameterChanges, FObjectCacheContext* Context, std::span<const FMaterialParameterInfo> ChangedParameters) -> void
	{
		if (DirtyFlags == EMaterialRenderDirtyFlags::None) return;
		auto Publish = [DirtyFlags, ChangedParameters, bNotifyParameterChanges](DMaterialInterface& Owner) {
			if (bNotifyParameterChanges && ChangedParameters.empty())
				if (auto* Instance = Cast<DMaterialInstance>(&Owner))
					Instance->RefreshParameterBindings(EnumHasAnyFlags(DirtyFlags, EMaterialRenderDirtyFlags::ParentChain));
			if (EnumHasAnyFlags(DirtyFlags,
				EMaterialRenderDirtyFlags::ShaderMap | EMaterialRenderDirtyFlags::PipelineState | EMaterialRenderDirtyFlags::ParentChain))
				Owner.PSOPrecacheOwner.Invalidate();
			++Owner.RenderChangeCount;
			if (Owner.RenderChangeCount == 0) ++Owner.RenderChangeCount;
			Owner.PublishMaterialRenderProxyState(DirtyFlags, ChangedParameters);
		};
		// Dynamic instances cannot be material parents. Their stable proxy is the
		// complete dependent boundary, so avoid a loaded-object family query for
		// every gameplay parameter commit.
		if (IsDynamicInstance())
		{
			Publish(*this);
			if (bNotifyParameterChanges) ParameterChanges.Broadcast();
			return;
		}
		std::optional<FObjectCacheContext> LocalContext;
		if (!Context) { LocalContext.emplace(); Context = &*LocalContext; }
		const auto Dependents = Context->GetMaterialsAffectedByMaterial(this);
		Publish(*this);
		for (auto* Owner : Dependents)
		{
			if (IsValid(Owner) && Owner != this) Publish(*Owner);
		}
		if (bNotifyParameterChanges)
		{
			Context->EndDiscovery();
			BroadcastParameterChanges(Dependents);
		}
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
