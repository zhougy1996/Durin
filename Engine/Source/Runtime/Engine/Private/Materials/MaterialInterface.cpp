#if DURIN_WITH_EDITOR
#include "Materials/MaterialProgramCompiler.h"
#include "MaterialEditCompileQueue.h"
#include "MaterialTranslatedProgram.h"
#endif
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionEditing.h"
#include "Materials/MaterialFunction.h"
#include "MaterialExpressionOwnership.h"
#include "Texture/Texture.h"
#include "ShaderCore.h"
#include "Components/PrimitiveComponent.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/Shader.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "RHIGlobals.h"
#include "Materials/ObjectCacheContext.h"
#include "Materials/MaterialUpdateContext.h"
#include "MaterialDependencyIndex.h"

#include "Asset/Asset.h"
#include "Asset/Load.h"
#include "Asset/AssetImportData.h"
#include "Asset/OfflinePreparation.h"
#include "Asset/AssetCompilingManager.h"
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
			FMaterialParameterMetadata Resolved;
			if (!Material.ResolveParameterValueByInfo(Type, {.Name = Name}, Resolved))
				return false;
			OutValue = ReadValue(Resolved.Value);
			return true;
		}

		auto CheckMaterialQueryThread() -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
		}

		const FMaterialStaticProperties GDefaultMaterialStaticProperties;

#if DURIN_WITH_EDITOR
		template <typename Predicate>
		auto QueryLoadedMaterialHandles(Predicate&& PredicateFn) -> std::vector<FObjectKey>
		{
			CheckMaterialQueryThread();
			std::vector<FObjectKey> Result;
			for (auto* Material : GDObjectArray.GetObjectsOfClass<DMaterialInterface>(EObjectQueryScope::LiveOnly))
			{
				if (!PredicateFn(Material)) continue;
				const FObjectKey Handle = FObjectKey(Material);
				if (!Handle.IsNull()) Result.push_back(Handle);
			}
			std::ranges::sort(Result, [](FObjectKey Left, FObjectKey Right) {
				return Left < Right;
			});
			return Result;
		}
#endif
	}

#if DURIN_WITH_EDITOR
	auto GetMaterialFunctionChangedEvent() -> FMaterialFunctionChangedEvent&
	{
		static FMaterialFunctionChangedEvent Event;
		return Event;
	}

	auto NotifyMaterialFunctionChanged(const DMaterialFunctionInterface& Function, EMaterialFunctionChange Change) -> void
	{
		CheckMaterialQueryThread();
		if (GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		std::unordered_set<FObjectKey> Published;
		if (Change == EMaterialFunctionChange::Signature)
		{
			std::vector<TWeakObjectPtr<DObject>> ChangedOwners;
			// Record wrapper identities before a direct material caller can submit a new map.
			auto Owners = GDObjectArray.GetObjectsOfClass(DMaterialFunction::StaticClass(), EObjectQueryScope::LiveOnly);
			Owners.append_range(GDObjectArray.GetObjectsOfClass<DMaterial>(EObjectQueryScope::LiveOnly));
			for (auto* Object : Owners)
			{
				bool Changed = false;
				for (const auto& Expression : FMaterialExpressionEditing::GetExpressions(*Object))
					if (auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get()); Call && Call->Function.Get() == &Function)
						Changed |= Call->RefreshFunctionBindings();
				if (Changed) ChangedOwners.emplace_back(Object);
			}
			for (auto& Owner : ChangedOwners)
			{
				if (!Owner.IsValid()) continue;
				if (auto* Wrapper = Cast<DMaterialFunction>(Owner.Get()))
				{
					// Remapping call bindings cannot change the wrapper's ports. The walk below
					// already covers its callers, including diamonds through other wrappers.
					Wrapper->RecordBodyChange();
					Wrapper->MarkPackageDirty();
					Wrapper->GetGraphChanges().Publish(*Wrapper);
				}
				else
				{
					Published.emplace(Owner.Get());
					FMaterialExpressionEditing::Publish(*Owner.Get());
				}
			}
		}
		const auto Roots = QueryLoadedMaterialHandles([&](const DMaterialInterface* Material) {
			const auto* Root = Cast<DMaterial>(Material);
			return Root && !Published.contains(FObjectKey(Root))
				&& std::ranges::contains(Root->CachedExpressionData->Functions, FObjectKey(&Function), &FMaterialCachedExpressionData::FFunction::Owner);
		});
		for (const auto Key : Roots)
		{
			auto* Root = Cast<DMaterial>(Key.ResolveObjectPtr());
			if (!Root) continue;
			auto Data = Root->RebuildCachedExpressionData();
			if (Change == EMaterialFunctionChange::Parameters && !Data->Error
				&& !Root->CachedExpressionData->Error && Root->CachedExpressionData->IsCurrent())
			{
				// Presentation and uniform value changes do not require shader recompilation.
				auto& Parameters = Data->Parameters;
				if (Parameters == Root->CachedExpressionData->Parameters) continue;
				std::vector<FMaterialParameterKey> Changes;
				for (const auto& Definition : Parameters)
				{
					const auto* Old = Root->FindParameterDefinition(Definition.GetType(), Definition.Name);
					if (!Old || Old->Value != Definition.Value) Changes.push_back(Definition.GetKey());
				}
				Root->CachedExpressionData->Parameters = std::move(Parameters);
				if (Changes.empty()) Root->NotifyParameterChanges();
				else Root->UpdateMaterialParameters(Changes);
				continue;
			}
			Root->CachedExpressionData = std::move(Data);
			// The function's StateId already changes the key. Preserve the caller's own identity.
			FMaterialUpdateContext Updates;
			FObjectCacheContext Context(Updates);
			Root->CompilationState.AdvanceAuthoredRevision();
			Root->InvalidateMaterialCompilation(false, false, &Context);
			Root->ScheduleMaterialEdit(&Context);
			Updates.CommitEdit(Context, *Root, true);
		}
		GetMaterialFunctionChangedEvent().Broadcast(Function);
	}
#endif

	auto NotifyMaterialParameterCollectionChanged(
		DMaterialParameterCollection& Collection, bool bSchemaChanged) -> void
	{
		CheckMaterialQueryThread();
		for (auto* Subsystem : GDObjectArray.GetObjectsOfClass<DMaterialParameterCollectionSubsystem>(EObjectQueryScope::LiveOnly))
			if (auto Refreshed = Subsystem->RefreshCollection(Collection); !Refreshed)
				DURIN_ERROR("Failed to refresh material parameter collection '{}': {}",
					Collection.GetObjectPath(), Refreshed.error().Message);
#if DURIN_WITH_EDITOR
		if (!bSchemaChanged || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		FMaterialUpdateContext Updates;
		FObjectCacheContext Context(Updates);
		const auto Owners = QueryLoadedMaterialHandles(
			[&](const DMaterialInterface* Material) {
				return std::ranges::any_of(Material->MaterialResources, [&](const auto& Resource) {
					const auto& Program = Resource->GetGameThreadShaderMap();
					return Program && std::ranges::contains(Program->GetCompilationOutput().CollectionLayouts,
						Collection.GetCollectionId(), &FMaterialParameterCollectionLayout::CollectionId);
				});
			});
		for (const auto Handle : Owners)
			if (auto* Material = Cast<DMaterialInterface>(Handle.ResolveObjectPtr()))
			{
				Material->CompilationState.AdvanceAuthoredRevision();
				Material->ScheduleMaterialEdit(&Context);
			}
		Context.EndDiscovery();
#endif
	}

	// Walk to a valid base before accepting any override. The depth bound also stops cycles.
	struct FMaterialParentChain
	{
		std::array<const DMaterialInstance*, MaterialMaximumParentDepth - 1> Instances;
		size_t Count = 0;

		auto Gather(const DMaterialInterface* Current) -> const DMaterial*
		{
			while (IsValid(Current))
			{
				if (const auto* Base = Cast<DMaterial>(Current)) return Base;
				const auto* Instance = Cast<DMaterialInstance>(Current);
				if (!Instance || Count == Instances.size()) break;
				Instances[Count++] = Instance;
				Current = Instance->GetParent();
			}
			return nullptr;
		}
	};

	auto ResolveMaterialProperties(const DMaterialInterface& Material,
		FResolvedMaterialProperties& OutProperties) -> std::expected<void, std::string>
	{
		CheckMaterialQueryThread();
		FMaterialParentChain Chain;
		const auto* Root = Chain.Gather(&Material);
		if (!Root)
		{
			if (Chain.Count == Chain.Instances.size())
				return std::unexpected("Material parent chain exceeds 64 owners or contains a cycle.");
			return std::unexpected("Material parent chain has no valid root material.");
		}
		FResolvedMaterialProperties Result;
		Result.Root = FObjectKey(const_cast<DMaterial*>(Root));
		Result.Properties = Root->GetStaticProperties();
		if (const auto Validation = ValidateMaterialStaticProperties(Result.Properties); !Validation) return Validation;
		Result.Sources.fill(Result.Root);
		while (Chain.Count)
		{
			const auto* Instance = Chain.Instances[--Chain.Count];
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

#if DURIN_WITH_EDITOR
	auto GetMaterialProgramStatistics(const DMaterialInterface& Material)
		-> std::optional<FMaterialProgramStatistics>
	{
		CheckMaterialQueryThread();
		const auto* Resource = Material.GetMaterialResource();
		if (!Resource || !Resource->GetResourceStatus().IsReady()) return {};
		const auto& Program = Resource->GetGameThreadShaderMap();
		FMaterialProgramStatistics Result;
		const auto& Uniforms = Program->GetUniformExpressionSet();
		Result.TextureCount = Uniforms.TextureParameters.size();
		Result.PreshaderInstructionCount = Uniforms.Preshader.Instructions.size();
		Result.UniformPayloadBytes = Uniforms.Layout.UniformPayloadSize;
		const auto Stages = Program->GetResource()->GetStages();
		Result.CompiledShaderCount = Stages.size();
		Result.CompileTime = Program->CompileTime;
		for (const auto& Shader : Stages)
		{
			const uint64 Bytes = Shader.GetCode().size();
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
#endif

#if DURIN_WITH_EDITORONLY_DATA
	auto DMaterialInterface::GetAssetRegistryTags(FAssetRegistryTagsContext Context) const -> void
	{
		Super::GetAssetRegistryTags(Context);
		if (const auto* Base = GetMaterial())
			Context.AddTag("MaterialDomain", Base->GetDomain() == EMaterialDomain::PostProcess ? "PostProcess" : "Surface");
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

			if (Owner->RenderProxy) Owner->RenderProxy->RebindParameters(Owner->CaptureProxyParameters());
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

#if DURIN_WITH_EDITOR
	auto DMaterialInterface::InvalidateMaterialCompilation(bool bIncludeSelf, bool bOnlyIfShaderChanged, FObjectCacheContext* Context) -> void
	{
		CheckMaterialQueryThread();
		if (GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		std::optional<FObjectCacheContext> LocalContext;
		if (!Context) { LocalContext.emplace(); Context = &*LocalContext; }
		const auto Affected = Context->GetMaterialsAffectedByMaterial(this);
		// An immediate submission can run before batched publication. Transfer all
		// demand first, including views bound only through a descendant.
		for (auto* Interface : Affected)
		{
			if (!Interface->RenderProxy) continue;
			const auto* Source = Interface->ResolveShaderResourceOwner();
			for (auto& [Key, Binding] : Interface->RenderProxy->Bindings)
				FMaterialUpdateContext::BindDemand(Binding, Source);
		}
		for (auto* Owner : Affected)
		{
			if (Owner->IsDynamicInstance() || (!bIncludeSelf && Owner == this)) continue;
			if (const auto* Source = Owner->ResolveShaderResourceOwner(); Source && Source != Owner)
			{
				auto& State = Owner->CompilationState;
				const bool WasLocal = !Owner->MaterialResources.empty() || State.LastObservedShaderProperties.has_value();
				if (WasLocal)
				{
					Owner->ReleaseCompilationResources();
					State.LastObservedShaderProperties.reset();
				}
				// Editors track inherited content changes without a local shader submission.
				if (WasLocal || !bOnlyIfShaderChanged) State.AdvanceAuthoredRevision();
				State.SubmittedRevision = State.AuthoredRevision;
				if (WasLocal) Owner->UpdateMaterialStructure(Context);
				continue;
			}
			if (bOnlyIfShaderChanged
				&& CanonicalizeMaterialShaderProperties(Owner->GetStaticProperties())
					== Owner->CompilationState.LastObservedShaderProperties) continue;
			Owner->CompilationState.AdvanceAuthoredRevision();
			Owner->ScheduleMaterialEdit(Context);
		}
	}

#endif
	auto DMaterialInterface::GetParameterDefinitions() const -> std::span<const FMaterialParameterMetadata>
	{
		return {};
	}

	auto DMaterialInterface::FindParameterDefinition(const FGuid& Id) const -> const FMaterialParameterMetadata*
	{
		if (!Id.IsValid()) return nullptr;
		const std::span Definitions = GetParameterDefinitions();
		const auto It = std::ranges::find(Definitions, Id, &FMaterialParameterMetadata::Id);
		return It == Definitions.end() ? nullptr : &*It;
	}

	auto DMaterialInterface::FindParameterDefinition(EMaterialParameterType Type, FName Name) const -> const FMaterialParameterMetadata*
	{
		return FindParameterDefinitionByInfo(Type, {.Name = Name});
	}

	auto DMaterialInterface::ResolveParameterValueByInfo(EMaterialParameterType Type, const FMaterialParameterInfo& Info, FMaterialParameterMetadata& OutParameter) const -> bool
	{
		return false;
	}

	auto DMaterialInterface::FindParameterDefinitionByInfo(EMaterialParameterType Type, const FMaterialParameterInfo& Info) const -> const FMaterialParameterMetadata*
	{
		if (!Info.IsGlobal()) return nullptr;
		const std::span Definitions = GetParameterDefinitions();
		const auto It = std::ranges::find(Definitions, FMaterialParameterKey{Type, Info.Name}, &FMaterialParameterMetadata::GetKey);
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

	auto DMaterialInterface::GetMaterial() const -> const DMaterial*
	{
		FMaterialParentChain Chain;
		return Chain.Gather(this);
	}

	auto DMaterialInterface::GetParent() const -> DMaterialInterface*
	{
		return nullptr;
	}

	auto DMaterialInterface::ResolveShaderResourceOwner() const -> const DMaterialInterface*
	{
		FMaterialParentChain Chain;
		const auto* Root = Chain.Gather(this);
		if (!Root) return nullptr;
		auto Properties = Root->GetStaticProperties();
		const DMaterialInterface* Owner = Root;
		while (Chain.Count)
		{
			const auto* Instance = Chain.Instances[--Chain.Count];
			if (Instance->IsDynamicInstance()) continue;
			const auto& Overrides = Instance->GetPropertyOverrides();
			if (!Instance->GetEnabledStaticBoolOverrides().empty()) Owner = Instance;
			if (!Overrides.HasAnyOverride()) continue;
			const auto Parent = CanonicalizeMaterialShaderProperties(Properties);
			Overrides.ApplyTo(Properties);
			if (CanonicalizeMaterialShaderProperties(Properties) != Parent) Owner = Instance;
		}
		return Owner;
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

#if DURIN_WITH_EDITOR
	auto DMaterialInterface::CancelEditCompilation() -> void
	{
		CheckMaterialQueryThread();
		Private::GetMaterialEditCompileQueue().Remove(FWeakObjectPtr(this));
		CompilationState.EditCompileDeadline.reset();
		if (const auto Resource = GetDefaultCompilationResource()) Resource->CancelCompilation();
	}
#endif

	auto DMaterialInterface::GetMaterialResourceStatus() const -> FMaterialResourceStatus
	{
		const auto Config = GetRenderingConfiguration();
		return GetMaterialResourceStatus(Config.FeatureLevel, Config.Quality);
	}

	auto DMaterialInterface::GetUsedTextures(std::vector<DTexture*>& OutTextures) const -> void
	{
		CheckMaterialQueryThread();
		OutTextures.clear();
		const auto Gather = [&](const FMaterialShaderMap* Program) {
			if (!Program) return;
			for (const auto& TextureParameter : Program->GetUniformExpressionSet().TextureParameters)
			{
				FMaterialParameterMetadata Resolved;
				const auto* Name = TextureParameter.Id.GetName();
				if (!Name || !ResolveParameterValueByInfo(EMaterialParameterType::Texture, {.Name = *Name}, Resolved)) continue;
				auto* Texture = Resolved.Value.GetTexture().Texture.Get();
				if (IsValid(Texture) && std::ranges::find(OutTextures, Texture) == OutTextures.end()) OutTextures.push_back(Texture);
			}
		};
		Gather(GetGameThreadShaderMap().get());
		if (!RenderProxy) return;
		const auto Active = GetRenderingConfiguration();
		for (const auto& [Key, Binding] : RenderProxy->Bindings)
			if (Key.Backend == Active.Backend && Key != Active)
				if (const auto Resource = FindMaterialResource(Key)) Gather(Resource->ShaderMap.get());
	}

	auto DMaterialInterface::GetRenderProxy() const -> FMaterialRenderProxy*
	{
		CheckMaterialQueryThread();
		if (IsTemplateObject() || HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed)) return nullptr;
		if (!RenderProxy)
		{
			RenderProxy.reset(new FMaterialRenderProxy);
			*RenderProxy->Parameters = CaptureProxyParameters();
		}
		return RenderProxy.get();
	}

	auto DMaterialInterface::BeginDestroy() -> void
	{
#if DURIN_WITH_EDITOR
		if (RenderProxy)
			for (auto& [Key, Binding] : RenderProxy->Bindings) Binding.SetDemand({});
#endif
		RenderProxy.reset();
		FAssetCompilingManager::Get().MarkCompilationAsCanceled(*this);
		ReleaseCompilationResources();
		FMaterialUpdateContext Updates;
		FObjectCacheContext Context(Updates);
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
			for (const auto& Resource : Owner->MaterialResources)
			{
				Resource->ClearAcceptedProgram();
				Resource->Failure = EMaterialResourceFailure::IncompatibleAsset;
				Resource->Diagnostics = {{.Message = Error.error()}};
			}
			Owner->UpdateMaterialStructure(&Context);
			Notifications.emplace_back(Owner);
		}
		Updates.Update(Context, nullptr, false);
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

	auto DMaterialInterface::GetMaterialResource() const -> const FMaterialResource*
	{
		CheckMaterialQueryThread();
		const auto Config = GetRenderingConfiguration();
		return GetMaterialResource(Config.FeatureLevel, Config.Quality);
	}
	auto DMaterialInterface::GetMaterialRenderParameters() const -> FMaterialUniformInputs
	{
		const auto* Resource = GetMaterialResource();
		if (!Resource || !Resource->ShaderMap) return {};
		const auto& Uniforms = Resource->ShaderMap->GetUniformExpressionSet();
		FMaterialUniformInputs Values(Resource->ShaderMap->GetUniformProgram());
		Uniforms.VisitInputs([&](const FMaterialInputIndex& Input) {
			const auto* Name = Input.Id.GetName();
			FMaterialParameterMetadata Resolved;
			if (Name && ResolveParameterValueByInfo(Input.Type, {.Name = *Name}, Resolved))
				Values.SetParameter(Input, Resolved.Value);
		});
		return Values;
	}

	void DMaterialInterface::InstallMaterialResources() const
	{
		CheckMaterialQueryThread();
		FMaterialUpdateContext Updates;
		CollectMaterialResources(Updates);
		Updates.Submit();
	}

	void DMaterialInterface::CollectRenderBindings(FMaterialUpdateContext& Updates) const
	{
		if (!RenderProxy) return;
		if (!IsRenderingThreadRunning())
		{
			*RenderProxy->Parameters = CaptureProxyParameters();
			return;
		}
		Updates.Parameters.emplace_back(RenderProxy.get(), CaptureProxyParameters());
		const auto Backend = GetRenderingConfiguration().Backend;
		for (auto& [Key, Binding] : RenderProxy->Bindings)
			if (Key.Backend == Backend) Updates.AddBinding(*this, Binding, FindMaterialResource(Key));
	}

	auto DMaterialInterface::CaptureProxyParameters() const -> FMaterialProxyParameters
	{
		FMaterialProxyParameters State;
		if (const auto* Instance = Cast<DMaterialInstance>(this))
		{
			// Gather validates the entire chain before creating any ancestor proxies.
			if (GetMaterial())
				if (auto* Parent = Instance->GetParent()->GetRenderProxy()) State.Parent = Parent->Parameters;
			Instance->VisitLocalParameterOverrides([&](const FMaterialParameterInfo& Info, const FGuid&, const FMaterialParameterValue& Value) {
				if (!Info.IsGlobal()) return;
				State.Local.try_emplace(FMaterialParameterKey{Value.GetType(), Info.Name}, Value);
			});
		}
		else
			for (const auto& Definition : GetParameterDefinitions())
				if (IsDynamicMaterialParameterType(Definition.GetType())) State.Local.try_emplace(Definition.GetKey(), Definition.Value);
		return State;
	}

	auto DMaterialInterface::RefreshTextureBindings() const -> void
	{
		CheckMaterialQueryThread();
		if (!RenderProxy || !IsRenderingThreadRunning()) return;
		const auto Backend = GetRenderingConfiguration().Backend;
		for (auto& [Key, Binding] : RenderProxy->Bindings)
			if (Key.Backend == Backend) Binding.RefreshTextureBindings_GameThread();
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
		for (const auto& Resource : MaterialResources)
			if (Resource->ShaderMap && !Resource->ShaderMap->HasCompatibleParameters(*this))
				return InstallMaterialResources();
		if (RenderProxy) RenderProxy->RebindParameters(CaptureProxyParameters());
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

#if DURIN_WITH_EDITOR
	void DMaterialInterface::RebindMaterialParameters(FObjectCacheContext& Context)
	{
		const auto Dependents = Context.GetMaterialsAffectedByMaterial(this);
		const auto Rebind = [](DMaterialInterface& Owner) {
			if (auto* Instance = Cast<DMaterialInstance>(&Owner)) Instance->RefreshParameterBindings();
			Owner.RebindProxyParameters();
		};
		Rebind(*this);
		for (auto* Owner : Dependents)
			if (IsValid(Owner) && Owner != this) Rebind(*Owner);
		Context.EndDiscovery();
		BroadcastParameterChanges(Dependents);
	}
#endif

	void DMaterialInterface::UpdateMaterialParameters(std::span<const FMaterialParameterKey> Changed)
	{
		if (Changed.empty()) return;
		const auto Publish = [&](std::vector<FMaterialRenderProxy*> Dependents) {
			if (!RenderProxy) return;
			std::vector<FMaterialRenderProxy::FWrite> Writes;
			const auto* Instance = Cast<DMaterialInstance>(this);
			for (const auto& Key : Changed)
			{
				auto& Value = Writes.emplace_back(Key, std::nullopt).second;
				if (Instance)
				{
					if (!Instance->GetLocalParameterValueByInfo(Key.Type, {.Name = Key.Name}, Value.emplace())) Value.reset();
				}
				else if (const auto* Definition = FindParameterDefinition(Key.Type, Key.Name)) Value = Definition->Value;
			}
			RenderProxy->UpdateParameters(std::move(Writes), std::move(Dependents));
		};
		// Dynamic instances cannot be parents. Avoid object discovery on gameplay writes.
		if (IsDynamicInstance())
		{
			Publish({});
			ParameterChanges.Broadcast();
			return;
		}
		FObjectCacheContext Context;
		const auto Dependents = Context.GetMaterialsAffectedByMaterial(this);
		std::vector<FMaterialRenderProxy*> Proxies;
		for (auto* Owner : Dependents)
			if (IsValid(Owner) && Owner != this && Owner->RenderProxy) Proxies.push_back(Owner->RenderProxy.get());
		Publish(std::move(Proxies));
		Context.EndDiscovery();
		BroadcastParameterChanges(Dependents);
	}
}
