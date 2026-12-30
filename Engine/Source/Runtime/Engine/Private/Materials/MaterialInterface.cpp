#include "Materials/MaterialInterface.h"
#include "Materials/MaterialShared.h"
#if DURIN_WITH_EDITOR
#include "MaterialEditCompileQueue.h"
#include "Shader/IShaderBuildModule.h"
#endif
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionEditing.h"
#include "Materials/MaterialFunction.h"
#include "MaterialExpressionOwnership.h"
#include "Texture/Texture.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/ObjectCacheContext.h"
#include "Materials/MaterialUpdateContext.h"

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
				const bool ValuesChanged = std::ranges::any_of(Parameters, [&](const auto& Definition) {
					const auto* Old = Root->FindParameterDefinition(Definition.GetType(), Definition.Name);
					return !Old || Old->Value != Definition.Value;
				});
				Root->CachedExpressionData->Parameters = std::move(Parameters);
				if (ValuesChanged) Root->UpdateMaterialParameters();
				continue;
			}
			Root->CachedExpressionData = std::move(Data);
			// The function's StateId already changes the key. Preserve the caller's own identity.
			FMaterialUpdateContext{.Recompile = true, .RefreshBindings = true}.Update(*Root);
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
		std::vector<DMaterialInterface*> Changed;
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
				Material->ScheduleMaterialEdit();
				Changed.push_back(Material);
			}
		if (!Changed.empty())
		{
			const auto Family = FObjectCacheContext{}.GetMaterialsAffectedByMaterials(Changed);
			FMaterialUpdateContext::Refresh(Family);
		}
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
		std::unordered_set<DMaterialInterface*> Changed;
		for (auto* Object : Owners)
			if (auto* Material = Cast<DMaterialInterface>(Object)) Changed.insert(Material);
		if (Changed.empty()) return;
		std::unordered_set<DMaterialInterface*> Visited;
		std::vector<DMaterialInterface*> Broken;
		for (auto* Owner : GDObjectArray.GetObjectsOfClass<DMaterialInterface>(EObjectQueryScope::IncludeUnpublished))
		{
			if (!Owner->RenderProxy || !Owner->HasAnyInternalFlags(EObjectInternalFlags::Reachable)
				|| Owner->HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed)) continue;
			Visited.clear();
			auto* Node = Owner;
			while (Node && !Changed.contains(Node) && Visited.insert(Node).second) Node = Node->GetParent();
			if (!Changed.contains(Node)) continue;
			if (Owner->ResolveShaderResourceOwner()) Owner->RebindProxyParameters();
			else Broken.push_back(Owner);
		}
		RefreshRenderProxies(Broken);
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
	namespace Private
	{
		auto GetMaterialEditCompileQueue() -> FMaterialEditCompileQueue&
		{
			CheckMaterialQueryThread();
			static FMaterialEditCompileQueue Queue;
			return Queue;
		}
	}

	auto DMaterialInterface::UnscheduleMaterialEdit() -> void
	{
		Private::GetMaterialEditCompileQueue().Remove(FWeakObjectPtr(this));
		CompilationState.EditCompileDeadline.reset();
	}

	auto DMaterialInterface::MarkEditSubmitted() -> void
	{
		CompilationState.SubmittedRevision = CompilationState.AuthoredRevision;
		UnscheduleMaterialEdit();
	}

	auto DMaterialInterface::CancelResourceCompilation() -> void
	{
		for (const auto& Resource : MaterialResources)
			Resource->CancelCompilation();
		UnscheduleMaterialEdit();
	}

	auto DMaterialInterface::GetMaterialContentRevision() const -> uint64
	{
		CheckGameThread();
		if (IsDynamicInstance()) return IsValid(GetParent()) ? GetParent()->GetMaterialContentRevision() : 1;
		return CompilationState.AuthoredRevision;
	}

	auto DMaterialInterface::ScheduleMaterialEdit() -> void
	{
		CheckMaterialQueryThread();
		if (IsDynamicInstance()) return;
		for (const auto& Resource : MaterialResources) Resource->InvalidateShaders();
		RescheduleMaterialEdit();
	}

	auto DMaterialInterface::RescheduleMaterialEdit() -> void
	{
		if (IsDynamicInstance() || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		CompilationState.LastObservedShaderProperties = CanonicalizeMaterialShaderProperties(GetStaticProperties());
		const auto* Base = GetMaterial();
		const auto Mode = Base ? Base->GetEditCompileMode() : EMaterialEditCompileMode::Immediate;
		if (Mode == EMaterialEditCompileMode::Immediate)
		{
			RequestMaterialRecompile(*this);
			return;
		}
		UnscheduleMaterialEdit();
		if (Mode == EMaterialEditCompileMode::Automatic)
			CompilationState.EditCompileDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
		if (CompilationState.EditCompileDeadline)
			Private::GetMaterialEditCompileQueue().Add(FWeakObjectPtr(this));
	}

	auto DMaterialInterface::HasPendingCompilation() const -> bool
	{
		CheckMaterialQueryThread();
		const auto* Owner = ResolveShaderResourceOwner();
		return Owner && std::ranges::any_of(Owner->MaterialResources, [](const auto& Resource) {
			return Resource->HasPendingCompilation();
		});
	}

	auto RequestMaterialRecompile(DMaterialInterface& Material) -> bool
	{
		if (Material.IsDynamicInstance() || GetAssetRuntimeConfiguration().RequiresCookedPayload() || !IShaderBuildModule::Get()) return false;
		if (FWeakObjectPtr(&Material).GetKey().IsNull() && IsMaterialCompilationAcceptingRequests()) return true;
		auto* Owner = Material.ResolveShaderResourceOwner();
		// Keep the diagnostic for a broken chain local to the requesting asset.
		if (!Owner) Owner = &Material;
		const auto Default = Owner->GetDefaultCompilationResource(true);
		// Select configurations before a resident hit can notify components inline.
		std::vector<std::shared_ptr<FMaterialResource>> Resources{Default};
		for (const auto& Resource : Owner->MaterialResources)
			if (Resource != Default && Resource->Configuration.MatchesBackendAndQuality(Default->Configuration))
				Resources.push_back(Resource);

		bool Accepted = true;
		for (const auto& Resource : Resources)
			Accepted = Resource->BeginCacheShaders(EMaterialShaderPrecompileMode::Background) && Accepted;
		return Accepted;
	}

	void DMaterialInterface::InvalidateMaterialCompilation(bool OnlyIfShaderChanged)
	{
		if (IsDynamicInstance() || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		auto& State = CompilationState;
		if (const auto* Source = ResolveShaderResourceOwner(); Source && Source != this)
		{
			const bool WasLocal = !MaterialResources.empty() || State.LastObservedShaderProperties.has_value();
			if (WasLocal)
			{
				ReleaseCompilationResources();
				State.LastObservedShaderProperties.reset();
			}
			if (WasLocal || !OnlyIfShaderChanged) State.AdvanceAuthoredRevision();
			State.SubmittedRevision = State.AuthoredRevision;
			return;
		}
		if (OnlyIfShaderChanged && CanonicalizeMaterialShaderProperties(GetStaticProperties()) == State.LastObservedShaderProperties) return;
		State.AdvanceAuthoredRevision();
		ScheduleMaterialEdit();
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
			if (!Instance->GetStaticBoolOverrides().empty()) Owner = Instance;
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

#if DURIN_WITH_EDITOR
	auto DMaterialInterface::CancelEditCompilation() -> void
	{
		CheckMaterialQueryThread();
		UnscheduleMaterialEdit();
		if (const auto Resource = GetDefaultCompilationResource()) Resource->CancelCompilation();
	}
#endif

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
		const auto* Owner = ResolveShaderResourceOwner();
		if (!Owner) return;
		const auto Active = GetRenderingConfiguration();
		for (const auto& Resource : Owner->MaterialResources)
			if (Resource->Configuration.MatchesBackendAndQuality(Active))
				Gather(Resource->GetGameThreadShaderMap().get());
	}

	auto DMaterialInterface::GetRenderProxy() const -> FMaterialRenderProxy*
	{
		CheckMaterialQueryThread();
		if (IsTemplateObject() || HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed)) return nullptr;
		if (!RenderProxy || (!RenderProxy->bPublished_GameThread && IsRenderingThreadRunning()))
		{
			if (!RenderProxy) RenderProxy.reset(new FMaterialRenderProxy);
			const DMaterialInterface* Single[] = {this};
			RefreshRenderProxies(Single);
		}
		return RenderProxy.get();
	}

	auto DMaterialInterface::BeginDestroy() -> void
	{
		RenderProxy.reset();
		FAssetCompilingManager::Get().MarkCompilationAsCanceled(*this);
		ReleaseCompilationResources();
		// Dynamic instances cannot have children.
		if (IsDynamicInstance())
		{
			Super::BeginDestroy();
			return;
		}
		FObjectCacheContext Context;
		std::vector<DMaterialInterface*> Broken;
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
				Resource->RejectShaderMap(Error.error());
			Broken.push_back(Owner);
		}
		FMaterialUpdateContext::Refresh(Broken);
		Super::BeginDestroy();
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
		if (RenderProxy && IsRenderingThreadRunning()) RenderProxy->RefreshTextureBindings();
	}

	void DMaterialInterface::RebindProxyParameters() const
	{
		if (RenderProxy) RenderProxy->RebindParameters(CaptureProxyParameters());
	}

#if DURIN_WITH_EDITOR
	void DMaterialInterface::RebindMaterialParameters()
	{
		FObjectCacheContext Context;
		const auto Dependents = Context.GetMaterialsAffectedByMaterial(this);
		const auto Rebind = [](DMaterialInterface& Owner) {
			if (auto* Instance = Cast<DMaterialInstance>(&Owner)) Instance->RefreshParameterBindings();
			Owner.RebindProxyParameters();
		};
		Rebind(*this);
		for (auto* Owner : Dependents)
			if (IsValid(Owner) && Owner != this) Rebind(*Owner);
	}
#endif

	void DMaterialInterface::UpdateMaterialParameters(std::optional<FMaterialParameterKey> Key, const FMaterialParameterValue* Value)
	{
		if (!RenderProxy) return;
		std::vector<FMaterialRenderProxy*> Proxies;
		if (!IsDynamicInstance())
		{
			FObjectCacheContext Context;
			for (auto* Owner : Context.GetMaterialsAffectedByMaterial(this))
				if (Owner != this && Owner->RenderProxy) Proxies.push_back(Owner->RenderProxy.get());
		}
		if (Key) RenderProxy->UpdateParameter(*Key, Value, std::move(Proxies));
		else RenderProxy->RebindParameters(CaptureProxyParameters(), std::move(Proxies));
	}
}
