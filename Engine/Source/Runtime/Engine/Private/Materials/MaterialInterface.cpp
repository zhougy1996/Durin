#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInheritanceChain.h"
#include "Materials/MaterialShared.h"
#if DURIN_WITH_EDITOR
#include "Shader/IShaderBuildModule.h"
#include "MaterialShaderMapInputs.h"
#endif
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionEditing.h"
#include "Materials/MaterialFunction.h"
#include "MaterialCachedData.h"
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

	auto NotifyMaterialFunctionChanged(const DMaterialFunctionInterface& Function) -> void
	{
		CheckMaterialQueryThread();
		if (GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;

		// An outer can also own detached expressions retained by history or a pending edit.
		std::unordered_set<DObject*> Callers;
		for (auto* Call : GDObjectArray.GetObjectsOfClass<DMaterialExpressionFunctionCall>(EObjectQueryScope::LiveOnly))
			if (Call->Function.Get() == &Function)
				if (auto* Owner = Call->GetOuter(); IsValid(Owner) && (Cast<DMaterial>(Owner) || Cast<DMaterialFunction>(Owner)))
					Callers.insert(Owner);

		// Finish all remaps before a dependent can submit a shader map that includes a wrapper.
		std::vector<FObjectKey> Wrappers;
		std::unordered_set<FObjectKey> Remapped;
		for (auto* Owner : Callers)
		{
			bool Changed = false;
			for (const auto& Expression : FMaterialExpressionEditing::GetExpressions(*Owner))
				if (auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get()); Call && Call->Function.Get() == &Function)
					Changed |= Call->RefreshFunctionBindings();
			if (!Changed) continue;
			if (auto* Wrapper = Cast<DMaterialFunction>(Owner))
			{
				Wrapper->UpdateFunction();
				Wrappers.emplace_back(Wrapper);
			}
			else Remapped.emplace(Owner);
		}

		const FObjectKey Dependency(&Function);
		const auto Roots = QueryLoadedMaterialHandles([&](const DMaterialInterface* Material) {
			const auto* Root = Cast<DMaterial>(Material);
			return Root && (Remapped.contains(FObjectKey(Root))
				|| std::ranges::contains(Root->CachedExpressionData->Functions, Dependency, &FMaterialCachedExpressionData::FFunction::Owner));
		});
		for (const auto Key : Wrappers)
			if (auto* Wrapper = Cast<DMaterialFunction>(Key.ResolveObjectPtr()))
			{
				Wrapper->MarkPackageDirty();
				Wrapper->OnGraphChanged().Broadcast(EMaterialGraphChange::Graph);
			}
		std::vector<DMaterialInterface*> Affected;
		for (const auto Key : Roots)
		{
			auto* Root = Cast<DMaterial>(Key.ResolveObjectPtr());
			if (!Root) continue;
			if (Remapped.contains(Key))
			{
				Root->StateId = FGuid::NewGuid();
				Root->MarkPackageDirty();
			}
			Root->CachedExpressionData = Root->RebuildCachedExpressionData();
			Affected.push_back(Root);
		}
		FMaterialUpdateContext::Update(Affected, FMaterialUpdateContext::EChange::Source);
		for (const auto Key : Remapped)
			if (auto* Root = Cast<DMaterial>(Key.ResolveObjectPtr()))
				Root->OnGraphChanged().Broadcast(EMaterialGraphChange::Graph);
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
				Material->UpdateMaterialCompilation();
				Changed.push_back(Material);
			}
		if (!Changed.empty())
		{
			const auto Family = FObjectCacheContext{}.GetMaterialsAffectedByMaterials(Changed);
			FMaterialUpdateContext::Refresh(Family);
		}
#endif
	}

	FMaterialInheritanceChain::FMaterialInheritanceChain(const DMaterialInterface& Material)
	{
		const auto* Current = &Material;
		while (IsValid(Current))
		{
			Root = Cast<DMaterial>(Current);
			if (Root) return;
			const auto* Instance = Cast<DMaterialInstance>(Current);
			if (!Instance) return;
			if (std::ranges::contains(Instances(), Instance))
			{
				bCycle = true;
				return;
			}
			Parents.Push(Instance);
			Current = Instance->GetParent();
		}
	}

	auto FMaterialInheritanceChain::ResolveProperties(FMaterialPropertySources* Sources) const
		-> std::expected<FResolvedMaterialProperties, std::string>
	{
		if (!Root)
		{
			if (HasCycle()) return std::unexpected("Material parent chain contains a cycle.");
			return std::unexpected("Material parent chain has no valid root material.");
		}
		FResolvedMaterialProperties Result{Root, Root, Root->GetStaticProperties(), {}};
		if (auto Valid = ValidateMaterialStaticProperties(Result.Properties); !Valid) return std::unexpected(Valid.error());
		Result.ShaderProperties = CanonicalizeMaterialShaderProperties(Result.Properties);
		if (Sources) Sources->fill(FObjectKey(Root));
		for (const auto* Instance : Instances() | std::views::reverse)
		{
			if (Instance->IsDynamicInstance()) continue;
			// An explicit switch owns a resource even when its value matches the parent.
			// Unmatched records survive for editor repair but do not select a permutation.
			if (std::ranges::any_of(Instance->StaticParametersRuntime.StaticSwitchParameters, [&](const auto& Switch) {
				return Root->FindParameterDefinitionByInfo(EMaterialParameterType::StaticSwitch, Switch.ParameterInfo) != nullptr;
			})) Result.ShaderOwner = Instance;
			const auto& Overrides = Instance->GetPropertyOverrides();
			if (!Overrides.HasAnyOverride()) continue;
			if (auto Valid = ValidateMaterialStaticProperties(Overrides.Values); !Valid) return std::unexpected(Valid.error());
			// Keep inactive values intact. A child can enable masking after a parent sets its cutoff.
			Overrides.ApplyTo(Result.Properties);
			const auto ShaderProperties = CanonicalizeMaterialShaderProperties(Result.Properties);
			if (ShaderProperties != Result.ShaderProperties) Result.ShaderOwner = Instance;
			Result.ShaderProperties = ShaderProperties;
			if (!Sources) continue;
			const std::array Enabled{Overrides.bOverrideBlendMode, Overrides.bOverrideShadingModel,
				Overrides.bOverrideOpacityMaskThreshold, Overrides.bOverrideTwoSided,
				Overrides.bOverrideDepthWritePolicy};
			for (size_t Field = 0; Field < Enabled.size(); ++Field)
				if (Enabled[Field]) (*Sources)[Field] = FObjectKey(Instance);
		}
		return Result;
	}

	auto ResolveMaterialProperties(const DMaterialInterface& Material, FMaterialPropertySources* Sources)
		-> std::expected<FResolvedMaterialProperties, std::string>
	{
		CheckMaterialQueryThread();
		return FMaterialInheritanceChain(Material).ResolveProperties(Sources);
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
		std::unordered_set<const DMaterialInterface*> Changed;
		for (auto* Object : Owners)
			if (auto* Material = Cast<DMaterialInterface>(Object)) Changed.insert(Material);
		if (Changed.empty()) return;
		std::vector<DMaterialInterface*> Broken;
		for (auto* Owner : GDObjectArray.GetObjectsOfClass<DMaterialInterface>(EObjectQueryScope::IncludeUnpublished))
		{
			if (!Owner->RenderProxy || !Owner->HasAnyInternalFlags(EObjectInternalFlags::Reachable)
				|| Owner->HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed)) continue;
			const FMaterialInheritanceChain Chain(*Owner);
			if (!Changed.contains(Chain.Root) && !std::ranges::any_of(Chain.Instances(),
				[&](const auto* Instance) { return Changed.contains(Instance); })) continue;
			if (Chain.Root) Owner->RenderProxy->RebindParameters(Owner->CaptureProxyParameters(true));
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
	auto DMaterialInterface::CancelResourceCompilation() -> void
	{
		for (const auto& Resource : MaterialResources)
			Resource->CancelCompilation();
	}

	auto DMaterialInterface::GetMaterialContentRevision() const -> uint64
	{
		CheckGameThread();
		if (IsDynamicInstance()) return IsValid(GetParent()) ? GetParent()->GetMaterialContentRevision() : 1;
		return ContentRevision;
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
		const auto Active = DMaterialInterface::GetRenderingConfiguration();
		Owner->FindOrCreateCompilationResource(Active);
		std::unordered_set<DMaterialInterface*> Changed;
		bool Accepted = true;
		for (auto Resources = Owner->MaterialResources; const auto& Resource : Resources)
			if (Resource->Configuration.MatchesBackendAndQuality(Active))
				Accepted = Resource->CacheShaders(&Changed) && Accepted;
		FMaterialUpdateContext::PropagateShaderChanges(Changed);
		return Accepted;
	}

	void DMaterialInterface::CommitParameterEdits()
	{
		CheckMaterialQueryThread();
		// Published descendants already share this proxy's parameter node.
		if (!RenderProxy || IsDynamicInstance() || !IsRenderingThreadRunning()
			|| GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		std::vector<FMaterialRenderProxy*> Descendants;
		for (auto* Material : FObjectCacheContext{}.GetMaterialsAffectedByMaterial(this))
			if (Material != this && Material->RenderProxy) Descendants.push_back(Material->RenderProxy.get());
		if (Descendants.empty()) return;
		EnqueueRenderCommand("InvalidateInheritedUniforms", [Descendants = std::move(Descendants)](FRHICommandListImmediate&) {
			for (auto* Proxy : Descendants) Proxy->InvalidateParameters();
		});
	}

	void DMaterialInterface::UpdateMaterialCompilation()
	{
		if (IsDynamicInstance() || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		++ContentRevision;
		const FMaterialShaderMapSource Source(*this);
		if (Source.Properties && !Source.bOwnsShaders)
		{
			ReleaseCompilationResources();
			return;
		}

		const auto* Base = Cast<DMaterial>(this);
		const bool Prepare = (!Base || !Base->IsPreviewMaterial()) && IShaderBuildModule::Get()
			&& (!FWeakObjectPtr(this).GetKey().IsNull() || !IsMaterialCompilationAcceptingRequests());
		if (!Prepare && MaterialResources.empty()) return;
		const auto Active = GetRenderingConfiguration();
		if (Prepare) FindOrCreateCompilationResource(Active);
		// Offline completion can publish inline. Keep this selection alive through callbacks.
		for (auto Resources = MaterialResources; const auto& Resource : Resources)
		{
			if (Resource->GetMaterialInterface() != this) continue;
			const auto& Key = Resource->Configuration;
			Resource->CacheAuthoredShaders(*this, Source, Prepare && Key.FeatureLevel <= Active.FeatureLevel
				&& Key.MatchesBackendAndQuality(Active));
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

	// The first compatible value in leaf-to-root order owns the result.
	static auto ApplyParameterOverride(FMaterialParameterMetadata& Result, const FMaterialParameterValue& Value,
		const DMaterialInstance* Instance, const FMaterialInheritanceChain& Chain) -> bool
	{
		if (Result.Source || !Value.HasSameType(Result.Value)) return false;
		Result.Value = Value;
		Result.Source = const_cast<DMaterialInstance*>(Instance);
		Result.bHasLocalOverride = Instance == Chain.Instances().front();
		return true;
	}

	static auto ResolveSingleParameter(const FMaterialInheritanceChain& Chain, EMaterialParameterType Type,
		const FMaterialParameterInfo& Info, const FMaterialParameterMetadata* Definition) -> FMaterialParameterMetadata
	{
		const auto FindDefinition = [&]() {
			return Chain.Root ? Chain.Root->FindParameterDefinitionByInfo(Type, Info) : nullptr;
		};
		// Only numeric overrides can be effective before their declaration is available.
		if (!Definition && (Type == EMaterialParameterType::Texture || Type == EMaterialParameterType::StaticSwitch))
		{
			Definition = FindDefinition();
			if (!Definition) return {};
		}
		for (const auto* Instance : Chain.Instances())
		{
			FMaterialParameterValue Value;
			if (!Instance->GetLocalParameterValueByInfo(Type, Info, Value)) continue;
			// A stored value can precede its declaration. Keep editor metadata when available.
			if (!Definition) Definition = FindDefinition();
			auto Result = Definition ? *Definition : FMaterialParameterMetadata{.Name = Info.Name, .Value = Value};
			if (ApplyParameterOverride(Result, Value, Instance, Chain)) return Result;
		}
		if (!Definition) Definition = FindDefinition();
		if (!Definition) return {};
		auto Result = *Definition;
		Result.Source = const_cast<DMaterial*>(Chain.Root);
		return Result;
	}

	auto DMaterialInterface::ResolveParameterValueByInfo(EMaterialParameterType Type, const FMaterialParameterInfo& Info,
		FMaterialParameterMetadata& OutParameter) const -> bool
	{
		if (!Info.IsGlobal()) return false;
		const FMaterialInheritanceChain Chain(*this);
		if (Chain.HasCycle()) return false;
		auto Result = ResolveSingleParameter(Chain, Type, Info, nullptr);
		if (!Result.Source) return false;
		OutParameter = std::move(Result);
		return true;
	}

	auto FMaterialInheritanceChain::ResolveParameter(const FMaterialParameterMetadata& Definition) const -> FMaterialParameterMetadata
	{
		return ResolveSingleParameter(*this, Definition.GetType(), Definition.GetParameterInfo(), &Definition);
	}

	void FMaterialInheritanceChain::VisitParameters(
		const std::function<void(const FMaterialParameterMetadata&, const FMaterialParameterMetadata&)>& Visit,
		std::optional<EMaterialParameterType> Type) const
	{
		if (!Root) return;
		const auto Definitions = Root->GetParameterDefinitions();
		// Only declared keys participate. Scan each instance's override arrays once per batch.
		std::unordered_map<FMaterialParameterKey, FMaterialParameterMetadata, FMaterialParameterKey::FHash> Values;
		for (const auto& Definition : Definitions)
		{
			if (Type && Definition.GetType() != *Type) continue;
			Values.emplace(Definition.GetKey(), Definition);
		}
		if (Values.empty()) return;
		for (const auto* Instance : Instances())
		{
			const auto Apply = [&](const FMaterialParameterInfo& Info, const FMaterialParameterValue& Value) {
				if (!Info.IsGlobal()) return;
				const auto It = Values.find({Value.GetType(), Info.Name});
				if (It != Values.end()) ApplyParameterOverride(It->second, Value, Instance, *this);
			};
			if (!Type || IsDynamicMaterialParameterType(*Type))
				Instance->VisitLocalParameterOverrides([&](const auto& Info, const FGuid&, const auto& Value) { Apply(Info, Value); });
			if (!Type || *Type == EMaterialParameterType::StaticSwitch)
				for (const auto& Switch : Instance->StaticParametersRuntime.StaticSwitchParameters)
					Apply(Switch.ParameterInfo, FMaterialParameterValue::MakeStaticSwitch(Switch.Value));
		}
		for (const auto& Definition : Definitions)
		{
			const auto It = Values.find(Definition.GetKey());
			if (It == Values.end()) continue;
			if (!It->second.Source) It->second.Source = const_cast<DMaterial*>(Root);
			Visit(Definition, It->second);
		}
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
		return FMaterialInheritanceChain(*this).Root;
	}

	auto DMaterialInterface::GetParent() const -> DMaterialInterface*
	{
		return nullptr;
	}

	auto DMaterialInterface::ResolveShaderResourceOwner() const -> const DMaterialInterface*
	{
		const auto Resolved = FMaterialInheritanceChain(*this).ResolveProperties();
		return Resolved ? Resolved->ShaderOwner : nullptr;
	}

	auto DMaterialInterface::ResolveShaderResourceOwner() -> DMaterialInterface*
	{
		return const_cast<DMaterialInterface*>(std::as_const(*this).ResolveShaderResourceOwner());
	}

	auto DMaterialInterface::GetStaticProperties() const -> FMaterialStaticProperties
	{
		const auto Resolved = ResolveMaterialProperties(*this);
		return Resolved ? Resolved->Properties : FMaterialStaticProperties{};
	}

	auto DMaterialInterface::GetUsedTextures(std::vector<DTexture*>& OutTextures) const -> void
	{
		CheckMaterialQueryThread();
		OutTextures.clear();
		const FMaterialInheritanceChain Chain(*this);
		const auto Properties = Chain.ResolveProperties();
		if (!Properties) return;
		const auto Gather = [&](const FMaterialShaderMap* Program) {
			if (!Program) return;
			for (const auto& TextureParameter : Program->GetUniformExpressionSet().TextureParameters)
			{
				const auto* Name = TextureParameter.GetName();
				if (!Name) continue;
				const auto* Definition = Chain.Root->FindParameterDefinition(EMaterialParameterType::Texture, FName(*Name));
				if (!Definition) continue;
				auto* Texture = Chain.ResolveParameter(*Definition).Value.GetTexture().Texture.Get();
				if (IsValid(Texture) && std::ranges::find(OutTextures, Texture) == OutTextures.end()) OutTextures.push_back(Texture);
			}
		};
		const auto Active = GetRenderingConfiguration();
		for (const auto& Resource : Properties->ShaderOwner->MaterialResources)
			if (Resource->Configuration.MatchesBackendAndQuality(Active))
				Gather(Resource->GetGameThreadShaderMap().get());
	}

	auto DMaterialInterface::GetRenderProxy() const -> FMaterialRenderProxy*
	{
		CheckMaterialQueryThread();
		if (IsTemplateObject() || HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed)) return nullptr;
		const auto NeedsPublication = [](const DMaterialInterface& Owner) {
			return !Owner.RenderProxy || (!Owner.RenderProxy->bPublished_GameThread && IsRenderingThreadRunning());
		};
		if (NeedsPublication(*this))
		{
			// Publish missing ancestors first so capturing parent links never recurses up a deep chain.
			const FMaterialInheritanceChain Chain(*this);
			std::vector<const DMaterialInterface*> Pending;
			const auto Add = [&](const DMaterialInterface* Owner) {
				if (!NeedsPublication(*Owner) || Owner->IsTemplateObject()
					|| Owner->HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed)) return;
				if (!Owner->RenderProxy) Owner->RenderProxy.reset(new FMaterialRenderProxy);
				Pending.push_back(Owner);
			};
			if (Chain.Root)
			{
				Add(Chain.Root);
				for (const auto* Instance : Chain.Instances() | std::views::reverse) Add(Instance);
			}
			else Add(this);
			RefreshRenderProxies(Pending);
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
			const auto Resolved = ResolveMaterialProperties(*Owner);
			if (Resolved) continue;
			FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Owner);
			for (const auto& Resource : Owner->MaterialResources)
				Resource->RejectShaderMap(Resolved.error());
			Broken.push_back(Owner);
		}
		FMaterialUpdateContext::Refresh(Broken);
		Super::BeginDestroy();
	}

	auto DMaterialInterface::CaptureProxyParameters(bool HasRoot) const -> FMaterialProxyParameters
	{
		FMaterialProxyParameters State;
		if (const auto* Instance = Cast<DMaterialInstance>(this))
		{
			if (HasRoot)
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

	void DMaterialInterface::RebindMaterialParameters()
	{
		if (RenderProxy) RenderProxy->RebindParameters(CaptureProxyParameters(GetMaterial() != nullptr));
	}

	void DMaterialInterface::UpdateMaterialParameter(FMaterialParameterKey Key, const FMaterialParameterValue* Value)
	{
		if (RenderProxy) RenderProxy->UpdateParameter(Key, Value);
	}
}
