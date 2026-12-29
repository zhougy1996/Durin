#include "Profiling/Profiling.h"
#include "MaterialParameterValidation.h"
#include "Texture/Texture.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/Package.h"
#include "Materials/MaterialShaderMap.h"
#include "MaterialParameterMutation.h"
#include "MaterialDependencyIndex.h"
#include "Components/PropertyEditValidation.h"
#include "Materials/MaterialUpdateContext.h"
#include "Materials/ObjectCacheContext.h"
#include "Materials/MaterialInstance.h"
#if DURIN_WITH_EDITOR
#include "Shader/IShaderBuildModule.h"
#endif
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialObjectValidation.h"
#include "Materials/MaterialCustomVersion.h"
#include "Logging/LogMacros.h"
#include "Threading/RunnableThread.h"

#include "Asset/Asset.h"
#include "Asset/Load.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/Archive.h"

namespace Durin
{
	namespace
	{
#if DURIN_WITH_EDITOR
		auto FindStaticBool(const DMaterialInstance& Instance, const FMaterialParameterInfo& Info, FGuid Id)
			-> const DMaterialExpressionStaticBool*
		{
			const DMaterialInterface* Root = Instance.GetParent();
			for (uint32 Depth = 0; Root && Root->GetParent() && Depth < MaterialMaximumParentDepth; ++Depth)
				Root = Root->GetParent();
			if (const auto* Material = Cast<DMaterial>(Root))
				for (const auto& Node : Material->GetExpressionCollection().Expressions)
					if (const auto* Bool = Cast<DMaterialExpressionStaticBool>(Node.Get());
						Bool && (Id.IsValid() ? Bool->DeclarationId == Id : Info.IsGlobal() && Info.Name == Bool->Name))
						return Bool;
			return nullptr;
		}
#endif

		auto WouldCreateParentCycle(
			const DMaterialInstance* Instance,
			const DMaterialInterface* CandidateParent
		) -> bool
		{
			std::unordered_set<const DMaterialInterface*> Visited;
			for (const DMaterialInterface* Candidate = CandidateParent;
				Candidate != nullptr;
				Candidate = Candidate->GetParent())
			{
				if (Candidate == Instance || !Visited.insert(Candidate).second
					|| Visited.size() >= MaterialMaximumParentDepth) return true;
			}
			return false;
		}
	}

	DMaterialInstanceEditorOnlyData::DMaterialInstanceEditorOnlyData(const FObjectInitializer& Initializer)
		: Super(Initializer) {}


	DMaterialInstance::DMaterialInstance(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{}

	DMaterialInstanceConstant::DMaterialInstanceConstant(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer) {}

	DMaterialInstanceDynamic::DMaterialInstanceDynamic(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
		SetFlags(EObjectFlags::Transient);
	}

	auto DMaterialInstance::PostInitProperties() -> void
	{
		Super::PostInitProperties();
		if (IsTemplateObject() || IsDynamicInstance()) return;
		InstallMaterialResources();
	}

	auto DMaterialInstanceDynamic::Create(DMaterialInterface* InParent, DObject* Outer, FName Name)
		-> DMaterialInstanceDynamic*
	{
		if (!IsValid(InParent) || InParent->IsDynamicInstance()) return nullptr;
		FResolvedMaterialProperties Resolved;
		if (!ResolveMaterialProperties(*InParent, Resolved)) return nullptr;
		uint32 Depth = 1;
		for (auto* Node = InParent; Node; Node = Node->GetParent())
			if (++Depth > MaterialMaximumParentDepth) return nullptr;
		auto* Instance = NewObject<DMaterialInstanceDynamic>(Outer ? Outer : GetTransientPackage(), Name);
		Instance->Parent = InParent;
		Private::RefreshMaterialDependency(*Instance);
		Instance->UpdateMaterialStructure();
		return Instance;
	}

	auto DMaterialInstance::ValidateParameterStorage(const FPropertyEditProposal* Proposal) const -> std::expected<void, std::string>
	{
		std::unordered_set<FGuid> Ids;
		std::expected<void, std::string> Result;
		VisitParameterValueArrays([&](const auto& Stored) {
			if (!Result) return;
			using TArray = std::decay_t<decltype(Stored)>;
			using TRecord = typename TArray::value_type;
			std::unordered_set<FName> Names;
			const TArray* Records = &Stored;
			if (Proposal && Proposal->MemberProperty && Proposal->MemberProperty->NamePrivate == TRecord::PropertyName())
			{
				if (Proposal->DraftRootProperty != Proposal->MemberProperty || !Proposal->DraftRootContainer)
				{
					Result = std::unexpected("Material parameter edits require complete detached storage.");
					return;
				}
				Records = Proposal->DraftRootProperty->ContainerPtrToValuePtr<TArray>(
					Proposal->DraftRootContainer, Proposal->DraftRootArrayIndex);
			}
			for (uint32 Index = 0; Index < Records->size(); ++Index)
			{
				const auto& Record = (*Records)[Index];
				if (!Record.ParameterId.IsValid() && !Record.ParameterInfo.IsGlobal()) Result = std::unexpected("Material parameter value has an invalid identity.");
				else if (Record.ParameterId.IsValid() && !Ids.insert(Record.ParameterId).second) Result = std::unexpected("Material parameter value identity is duplicated.");
				else if (Record.ParameterInfo != FMaterialParameterInfo{} && (!Record.ParameterInfo.IsGlobal() || !Names.insert(Record.ParameterInfo.Name).second))
					Result = std::unexpected("Material parameter info is invalid or duplicated.");
				else if (!Private::IsFiniteMaterialParameterValue(Record.GetValue())) Result = std::unexpected("Material declaration default must be finite.");
				else if constexpr (std::is_same_v<TRecord, FMaterialTextureParameterValue>)
					if (!Record.Value.IsValid())
						Result = std::unexpected("Material parameter value has an invalid sampling policy.");
				if (!Result)
				{
					Result.error() += std::format(" [parameter {}] [index {}]", Record.ParameterId.ToString(), Index);
					return;
				}
			}
		});
		const auto* StaticData = &StaticParametersRuntime;
		if (Proposal && Proposal->MemberProperty
			&& Proposal->MemberProperty->NamePrivate == FName("StaticParametersRuntime"))
		{
			if (Proposal->DraftRootProperty != Proposal->MemberProperty
				|| !Proposal->DraftRootContainer)
				return std::unexpected("Material parameter edits require complete detached storage.");
			StaticData = Proposal->DraftRootProperty->ContainerPtrToValuePtr<
				FStaticParameterSetRuntimeData>(
					Proposal->DraftRootContainer, Proposal->DraftRootArrayIndex);
		}
		const auto& StaticRecords = StaticData->StaticSwitchParameters;
		std::unordered_set<FGuid> StaticIds;
		std::unordered_set<FName> StaticNames;
		if (StaticRecords.size() > MaterialMaxStaticBoolDeclarations)
			Result = std::unexpected("Material parameter value identity is duplicated.");
		for (uint32 Index = 0; Result && Index < StaticRecords.size(); ++Index)
		{
			const auto& Override = StaticRecords[Index];
			if (!Override.DeclarationId.IsValid() && !Override.ParameterInfo.IsGlobal()) Result = std::unexpected("Material parameter value has an invalid identity.");
			else if ((Override.DeclarationId.IsValid() && !StaticIds.insert(Override.DeclarationId).second)
				|| (Override.ParameterInfo != FMaterialParameterInfo{} && (!Override.ParameterInfo.IsGlobal() || !StaticNames.insert(Override.ParameterInfo.Name).second)))
				Result = std::unexpected("Material parameter value identity is duplicated.");
			if (!Result)
			{
				Result.error() += std::format(" [parameter {}] [index {}]", Override.DeclarationId.ToString(), Index);
			}
		}
		return Result;
	}

	auto DMaterialInstance::Serialize(FStructuredArchive::FRecord& Record) -> void
	{
		auto& Ar = Record.GetArchive();
		if (IsDynamicInstance())
		{
			// Package planning needs the normal field manifest before excluding
			// transient objects from the persisted graph. Other copies are forbidden.
			if (!(Ar.IsSaving() && (Ar.GetPurpose() == EArchivePurpose::Discovery
				|| Ar.GetPurpose() == EArchivePurpose::AuthoredPackage
				|| Ar.GetPurpose() == EArchivePurpose::CookedPackage)))
			{
				Ar.Fail(EArchiveFailureCode::InvalidData, "Dynamic material instances cannot be serialized or duplicated.");
				return;
			}
		}
		if (!FMaterialInstanceVersion::Serialize(Ar)) return;
		Super::Serialize(Record);
		if (Ar.IsError()) return;
		if (Ar.IsLoading())
		{
			// A GUID-only orphan has no runtime address after editor data is stripped.
			if (Ar.IsFilterEditorOnly())
				VisitParameterValueArrays([](auto& Records) {
					std::erase_if(Records, [](const auto& Record) { return Record.ParameterInfo == FMaterialParameterInfo{}; });
				});
			if (!Ar.IsTransacting()) Private::RefreshMaterialDependency(*this);
		}
		const auto Validation = ValidateParameterStorage();
		if (!Validation)
		{
			auto Rejection = RejectMaterialObjectGraph(GetObjectPath(), {{.Message = Validation.error()}});
			if (auto* ObjectArchive = dynamic_cast<FObjectArchive*>(&Ar))
				ObjectArchive->FailValidation(std::move(Rejection.error()));
			else Ar.Fail(EArchiveFailureCode::InvalidData, Validation.error());
		}
	}

#if DURIN_WITH_EDITOR
	auto DMaterialInstanceConstant::SetParentEditorOnly(DMaterialInterface* InParent) -> bool
	{
		return ApplyParentAndPropertyOverrides(InParent, GetPropertyOverrides());
	}

	auto DMaterialInstanceConstant::SetParentAndPropertyOverrides(DMaterialInterface* InParent,
		const FMaterialPropertyOverrides& Overrides) -> bool
	{
		return ApplyParentAndPropertyOverrides(InParent, Overrides);
	}

	auto DMaterialInstance::SetPropertyOverrides(const FMaterialPropertyOverrides& Overrides) -> bool
	{
		return ApplyParentAndPropertyOverrides(Parent.Get(), Overrides);
	}

	auto DMaterialInstance::ApplyParentAndPropertyOverrides(DMaterialInterface* InParent,
		const FMaterialPropertyOverrides& Overrides) -> bool
	{
		if (IsDynamicInstance() || (InParent && InParent->IsDynamicInstance())) return false;
		if (WouldCreateParentCycle(this, InParent)
			|| !ValidateMaterialStaticProperties(Overrides.Values)) return false;
		const bool bParentChanged = Parent != InParent;
		if (!bParentChanged && PropertyOverrides == Overrides) return true;
		Parent = InParent;
		if (bParentChanged) RefreshParameterBindings(true);
		Private::RefreshMaterialDependency(*this);
		PropertyOverrides = Overrides;
		FMaterialUpdateContext Updates;
		FObjectCacheContext Context(Updates);
		InvalidateMaterialCompilation(true, !bParentChanged, &Context);
		MarkPackageDirty();
		Updates.CommitEdit(Context, *this, bParentChanged, bParentChanged);
		return true;
	}
#endif

#if DURIN_WITH_EDITOR
	auto DMaterialInstance::PreEditChangeProperty(FPropertyEditProposal& Proposal) -> std::expected<void, FObjectValidationError>
	{
		if (IsDynamicInstance()) return RejectPropertyEdit(*this, Proposal, EPropertyEditRejection::ModuleRejected);
		if (auto Result = Super::PreEditChangeProperty(Proposal); !Result) return Result;
		if (const auto Validation = ValidateParameterStorage(&Proposal); !Validation)
		{
			return RejectEnginePropertyEdit(*this, Proposal, Validation.error());
		}
		if (Proposal.MemberProperty && Proposal.MemberProperty->NamePrivate == FName("PropertyOverrides")
			&& Proposal.DraftRootProperty == Proposal.MemberProperty && Proposal.DraftRootContainer)
		{
			const auto* Overrides = Proposal.DraftRootProperty->ContainerPtrToValuePtr<FMaterialPropertyOverrides>(
				Proposal.DraftRootContainer, Proposal.DraftRootArrayIndex);
			const auto Validation = ValidateMaterialStaticProperties(Overrides->Values);
			if (!Validation) return RejectEnginePropertyEdit(*this, Proposal, Validation.error());
			return {};
		}
		if (!Proposal.MemberProperty || Proposal.MemberProperty->NamePrivate != FName("Parent")
			|| !Proposal.DraftRootProperty || !Proposal.DraftRootContainer) return {};
		if (Proposal.DraftRootProperty->GetKind() != DurinCodeGen::EPropertyGenFlags::Object)
		{
			return RejectPropertyEdit(*this, Proposal, EPropertyEditRejection::InvalidMetadata);
		}
		DObject* Value = static_cast<const FObjectProperty*>(Proposal.DraftRootProperty)->GetObjectPropertyValue(
			Proposal.DraftRootContainer, Proposal.DraftRootArrayIndex);
		auto* CandidateParent = Value ? Cast<DMaterialInterface>(Value) : nullptr;
		if (CandidateParent && CandidateParent->IsDynamicInstance())
			return RejectPropertyEdit(*this, Proposal, EPropertyEditRejection::ModuleRejected);
		if (Value && !CandidateParent)
		{
			return RejectPropertyEdit(*this, Proposal, EPropertyEditRejection::IncompatibleObject);
		}
		if (WouldCreateParentCycle(this, CandidateParent))
		{
			return RejectPropertyEdit(*this, Proposal, EPropertyEditRejection::ParentCycle);
		}
		return {};
	}

	auto DMaterialInstance::PreEditUndo() -> void
	{
		Super::PreEditUndo();
		if (!IsDynamicInstance()) PreUndoConfiguration.emplace(FObjectKey(Parent.Get()), PropertyOverrides);
	}

	auto DMaterialInstance::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		if (IsDynamicInstance() || Event.Origin != EPropertyChangeOrigin::Edit) return;
		bool bParentChanged = Event.MemberProperty && Event.MemberProperty->NamePrivate == FName("Parent");
		bool bOverridesChanged = Event.MemberProperty && Event.MemberProperty->NamePrivate == FName("PropertyOverrides");
		if (!Event.MemberProperty && PreUndoConfiguration)
		{
			bParentChanged = FObjectKey(Parent.Get()) != PreUndoConfiguration->first;
			bOverridesChanged = PropertyOverrides != PreUndoConfiguration->second;
			PreUndoConfiguration.reset();
		}
		const bool bStaticSwitchesChanged = RefreshParameterBindings(bParentChanged);
		Private::RefreshMaterialDependency(*this);
		FMaterialUpdateContext Updates;
		FObjectCacheContext Context(Updates);
		Super::PostEditChangePropertyWithContext(Event, Context);
		if (!bStaticSwitchesChanged && Event.MemberProperty && Event.MemberProperty->NamePrivate == FName("StaticParametersRuntime")) return;
		if (bParentChanged || bOverridesChanged || bStaticSwitchesChanged)
		{
			InvalidateMaterialCompilation(true, !bParentChanged && !bStaticSwitchesChanged, &Context);
			Updates.CommitEdit(Context, *this, !Event.MemberProperty || !bOverridesChanged, bParentChanged);
		}
		else RebindMaterialParameters(Context);
	}
#endif

	auto DMaterialInstance::GetParent() const -> DMaterialInterface*
	{
		return Parent.Get();
	}

	auto DMaterialInstance::GetStaticProperties() const -> const FMaterialStaticProperties&
	{
		FResolvedMaterialProperties Resolved;
		ResolvedStaticProperties = ResolveMaterialProperties(*this, Resolved)
			? Resolved.Properties : FMaterialStaticProperties{};
		return ResolvedStaticProperties;
	}


	auto DMaterialInstance::GetGameThreadShaderMap() const
		-> std::shared_ptr<const FMaterialShaderMap>
	{
		FResolvedMaterialProperties Resolved;
		const auto Error = ResolveMaterialProperties(*this, Resolved);
		if (!Error) return nullptr;
		return Super::GetGameThreadShaderMap();
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto DMaterialInstance::RefreshStaticSwitchCompileInputs() -> bool
	{
		auto Enabled = GetEnabledStaticBoolOverrides();
		if (std::ranges::is_permutation(LastEnabledStaticOverrides, Enabled)) return false;
		LastEnabledStaticOverrides.assign(Enabled.begin(), Enabled.end());
		return true;
	}

	auto DMaterialInstance::SetStaticBoolOverrideByInfo(const FMaterialParameterInfo& Info, bool Value, bool bOverride) -> bool
	{
		if (IsDynamicInstance() || !Info.IsGlobal()) return false;
		const auto* Declaration = FindStaticBool(*this, Info, {});
		if (!Declaration) return false;
		const FMaterialStaticBoolOverride Record{Declaration->DeclarationId, Value, Info, bOverride};
		auto& StaticBoolOverrides = StaticParametersRuntime.StaticSwitchParameters;
		auto Found = std::ranges::find(StaticBoolOverrides, Info, &FMaterialStaticBoolOverride::ParameterInfo);
		if (Found == StaticBoolOverrides.end())
		{
			if (StaticBoolOverrides.size() >= MaterialMaxStaticBoolDeclarations) return false;
			StaticBoolOverrides.push_back(Record);
		}
		else
		{
			if (*Found == Record) return true;
			*Found = Record;
		}
		if (RefreshStaticSwitchCompileInputs()) InvalidateMaterialCompilation();
		MarkPackageDirty();
		return true;
	}

	auto DMaterialInstance::ClearStaticBoolOverrideByInfo(const FMaterialParameterInfo& Info) -> bool
	{
		if (IsDynamicInstance() || !Info.IsGlobal()) return false;
		auto& StaticBoolOverrides = StaticParametersRuntime.StaticSwitchParameters;
		const auto It = std::ranges::find(StaticBoolOverrides, Info, &FMaterialStaticBoolOverride::ParameterInfo);
		if (It == StaticBoolOverrides.end()) return false;
		StaticBoolOverrides.erase(It);
		if (RefreshStaticSwitchCompileInputs()) InvalidateMaterialCompilation();
		MarkPackageDirty();
		return true;
	}

	auto DMaterialInstance::ClearOrphanedStaticBoolOverride(FGuid DeclarationId) -> bool
	{
		if (IsDynamicInstance() || !DeclarationId.IsValid()) return false;
		auto& StaticBoolOverrides = StaticParametersRuntime.StaticSwitchParameters;
		const auto Removed = std::erase_if(StaticBoolOverrides, [&](const auto& Entry) {
			return Entry.ParameterInfo == FMaterialParameterInfo{} && Entry.DeclarationId == DeclarationId;
		});
		if (!Removed) return false;
		if (RefreshStaticSwitchCompileInputs()) InvalidateMaterialCompilation();
		MarkPackageDirty();
		return true;
	}
#endif

	auto DMaterialInstance::GetParameterDefinitions() const -> std::span<const FMaterialParameterDefinition>
	{
		FResolvedMaterialProperties Resolved;
		const auto Error = ResolveMaterialProperties(*this, Resolved);
		if (!Error) return {};
		auto* Root = Cast<DMaterialInterface>(Resolved.Root.ResolveObjectPtr());
		return Root ? Root->GetParameterDefinitions() : std::span<const FMaterialParameterDefinition>{};
	}

#if DURIN_WITH_EDITOR
	auto DMaterialInstance::RefreshParameterBindings(bool bParentChanged) -> bool
	{
		if (IsDynamicInstance() || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return false;
		auto& StaticBoolOverrides = StaticParametersRuntime.StaticSwitchParameters;
		std::unordered_set<FGuid> PreviousStaticIds;
		for (const auto& Override : StaticBoolOverrides)
			if (Override.DeclarationId.IsValid()) PreviousStaticIds.insert(Override.DeclarationId);
		for (auto& Override : StaticBoolOverrides)
		{
			const auto* Declaration = Override.DeclarationId.IsValid() ? FindStaticBool(*this, {}, Override.DeclarationId) : nullptr;
			if ((bParentChanged || !Declaration) && Override.ParameterInfo.IsGlobal())
			{
				const auto* Named = FindStaticBool(*this, Override.ParameterInfo, {});
				if (Named && !PreviousStaticIds.contains(Named->DeclarationId)) Declaration = Named;
				else if (Named && !Declaration && Override.DeclarationId.IsValid()) Override.ParameterInfo = {};
			}
			if (Declaration)
			{
				Override.DeclarationId = Declaration->DeclarationId;
				Override.ParameterInfo = {.Name = Declaration->Name};
			}
		}
		const bool bStaticSwitchesChanged = RefreshStaticSwitchCompileInputs();
		if (ScalarParameterValues.empty() && VectorParameterValues.empty() && TextureParameterValues.empty())
			return bStaticSwitchesChanged;
		std::unordered_set<FGuid> PreviousIds;
		VisitParameterValueArrays([&](const auto& Records) {
			for (const auto& Record : Records)
				if (Record.ParameterId.IsValid()) PreviousIds.insert(Record.ParameterId);
		});
		const auto Definitions = GetParameterDefinitions();
		VisitParameterValueArrays([&](auto& Records) {
			for (auto& Record : Records)
			{
				const auto ById = Record.ParameterId.IsValid()
					? std::ranges::find(Definitions, Record.ParameterId, &FMaterialParameterDefinition::Id) : Definitions.end();
				auto ByName = std::ranges::find(Definitions, Record.ParameterInfo, &FMaterialParameterDefinition::GetParameterInfo);
				// An existing declaration owns its override when a rename and a stale name converge.
				if (ByName != Definitions.end() && ByName != ById && PreviousIds.contains(ByName->Id))
				{
					ByName = Definitions.end();
					if (ById == Definitions.end() && Record.ParameterId.IsValid()) Record.ParameterInfo = {};
				}
				const auto It = ByName != Definitions.end() && (bParentChanged || ById == Definitions.end()) ? ByName : ById;
				if (It != Definitions.end() && It->Value.HasSameType(Record.GetValue()))
				{
					Record.ParameterInfo = It->GetParameterInfo();
					Record.ParameterId = It->Id;
				}
			}
		});
		return bStaticSwitchesChanged;
	}
#endif

	auto DMaterialInstance::GetLocalParameterValueByInfo(const FMaterialParameterInfo& Info, FMaterialParameterValue& OutValue) const -> bool
	{
		if (!Info.IsGlobal()) return false;
		bool Found = false;
		VisitParameterValueArrays([&](const auto& Records) {
			using TRecord = typename std::decay_t<decltype(Records)>::value_type;
			const auto It = std::ranges::find(Records, Info, &TRecord::ParameterInfo);
			if (It == Records.end()) return;
			if (Found)
			{
				const auto* Definition = FindParameterDefinitionByInfo(Info);
				if (!Definition || !TRecord::SupportsType(Definition->Type)) return;
			}
			OutValue = It->GetValue();
			Found = true;
		});
		return Found;
	}

	auto DMaterialInstanceDynamic::ClearParameterValueByInfo(const FMaterialParameterInfo& Info) -> bool
	{
		if (!Info.IsGlobal()) return false;
		const bool bHadValue = HasLocalParameterValueByInfo(Info);
		const std::array Updates{FMaterialDynamicParameterUpdate::ClearByInfo(Info)};
		return ApplyDynamicParameterUpdates(Updates) && bHadValue;
	}

	auto DMaterialInstance::ClearParameterValueByInfo(const FMaterialParameterInfo& Info) -> bool
	{
		if (!Info.IsGlobal()) return false;
		bool bRemoved = false;
		VisitParameterValueArrays([&](auto& Records) {
			bRemoved |= std::erase_if(Records, [&](const auto& Record) { return Record.ParameterInfo == Info; }) != 0;
		});
		if (!bRemoved) return false;
		MarkPackageDirty();
		UpdateMaterialParameters(std::span(&Info, 1));
		return true;
	}

	auto DMaterialInstance::ResolveParameterValueByInfo(const FMaterialParameterInfo& Info, FResolvedMaterialParameter& OutParameter) const -> bool
	{
		const auto* Definition = FindParameterDefinitionByInfo(Info);
		if (!Definition) return false;
		// Property resolution already bounded and validated this chain. Walk it
		// once instead of recursively repeating declaration lookup at every layer.
		const DMaterialInterface* Owner = this;
		for (uint32 Depth = 0; Owner && Depth < MaterialMaximumParentDepth; ++Depth)
		{
			const auto* Instance = Cast<DMaterialInstance>(Owner);
			if (!Instance) return Owner->ResolveParameterValueByInfo(Info, OutParameter);
			FMaterialParameterValue LocalValue;
			if (Instance->GetLocalParameterValueByInfo(Info, LocalValue) && LocalValue.HasSameType(Definition->Value))
			{
				OutParameter.Definition = Definition;
				OutParameter.Value = std::move(LocalValue);
				OutParameter.Source = const_cast<DMaterialInstance*>(Instance);
				OutParameter.bHasLocalOverride = Instance == this;
				return true;
			}
			Owner = Instance->GetParent();
		}
		return false;
	}

	auto DMaterialInstanceDynamic::SetParameterValueByInfo(const FMaterialParameterInfo& Info, const FMaterialParameterValue& Value) -> std::expected<void, std::string>
	{
		const std::array Updates{FMaterialDynamicParameterUpdate::SetByInfo(Info, Value)};
		return ApplyDynamicParameterUpdates(Updates);
	}

	// A pinned preview can consume inputs absent from the global quality.
	// Query prepared maps only. Parameter edits must never request compilation.
	static auto PreparedPrograms(const DMaterialInstance& Instance)
	{
		std::array<std::shared_ptr<const FMaterialShaderMap>, MaterialSupportedConfigurationCount> Programs;
		size_t Index = 0;
		for (const auto Level : SupportedMaterialFeatureLevels)
			for (const auto Quality : SupportedMaterialQualityLevels)
				Programs[Index++] = Instance.GetGameThreadShaderMap(Level, Quality);
		return Programs;
	}

	static auto HasPreparedInput(std::span<const std::shared_ptr<const FMaterialShaderMap>> Programs,
		const FMaterialParameterDefinition& Definition) -> bool
	{
		return std::ranges::any_of(Programs, [&](const auto& Program) {
			if (!Program) return false;
			const auto Input = Program->FindParameterInput(Definition.GetParameterInfo());
			return Input && Program->GetUniformExpressionSet().Matches(*Input, Definition.Value);
		});
	}

	auto DMaterialInstance::IsParameterActive(const FMaterialParameterDefinition& Definition) const -> bool
	{
#if DURIN_WITH_EDITOR
		if (!IsDynamicInstance() && !GetAssetRuntimeConfiguration().RequiresCookedPayload())
			return GetAuthoredParameterReachability()->ParameterNames.contains(Definition.Name);
#endif
		return HasPreparedInput(PreparedPrograms(*this), Definition);
	}

	auto DMaterialInstance::SetParameterValueByInfo(const FMaterialParameterInfo& Info, const FMaterialParameterValue& Value) -> std::expected<void, std::string>
	{
		const auto* Definition = FindParameterDefinitionByInfo(Info);
		if (!Definition) return std::unexpected("Material parameter does not exist: " + Info.Name.ToString());
		const auto Id = Definition->Id;
		const auto Type = Value.GetType();
		const auto Fail = [&](std::string_view Message) -> std::expected<void, std::string>
		{
			return std::unexpected(std::format("{} [parameter {}]", Message, Id.ToString()));
		};
		if (!Private::IsAuthoringMaterialParameterValue(Value)) return Fail("Material texture overrides must reference assets, not render resources.");
		if (!Definition->Value.HasSameType(Value)) return Fail("Material declaration type is invalid.");
		if (!IsParameterActive(*Definition)) return Fail("The parameter is not reachable from the material outputs.");
		if (!Private::IsFiniteMaterialParameterValue(Value)) return Fail("Material declaration default must be finite.");
		if (Type == EMaterialParameterType::Texture && !Value.GetTexture().IsValid())
			return Fail("Material parameter value has an invalid sampling policy.");
		FMaterialParameterValue StoredValue = Value;
		if (FMaterialVectorParameterValue::SupportsType(Type))
		{
			FMaterialVectorParameterValue Vector;
			Vector.SetValue(Value);
			StoredValue = Vector.GetValue();
		}
		if (!Private::IsFiniteMaterialParameterValue(StoredValue)) return Fail("Material declaration default must be finite.");
		FMaterialParameterValue Existing;
		if (GetLocalParameterValueByInfo(Info, Existing))
		{
			if (!Existing.HasSameType(Value)) return Fail("The existing parameter override has a different type.");
			if (Existing == StoredValue) return {};
		}
		std::expected<void, std::string> Result;
		VisitParameterValueArrays([&](auto& Records) {
			using TRecord = typename std::decay_t<decltype(Records)>::value_type;
			if (!TRecord::SupportsType(Type)) return;
			const auto It = std::ranges::find(Records, Info, &TRecord::ParameterInfo);
			if (It != Records.end())
			{
				It->SetValue(StoredValue);
				return;
			}
			auto& Record = Records.emplace_back();
			Record.ParameterId = Id;
			Record.ParameterInfo = Info;
			Record.SetValue(StoredValue);
			// A retained orphan may still own this declaration's rename ID.
			Result = ValidateParameterStorage();
			if (!Result) Records.pop_back();
		});
		if (!Result) return Result;
		if (!IsDynamicInstance()) MarkPackageDirty();
		UpdateMaterialParameters(std::span(&Info, 1));
#if DURIN_WITH_EDITORONLY_DATA
		if (!IsDynamicInstance()) NotifyObjectPropertyChanged(*this, {});
#endif
		return {};
	}

	auto DMaterialInstanceDynamic::CopyInterpParameters(const DMaterialInstance& Source) -> bool
	{
		const auto* Base = GetMaterial();
		const auto Programs = PreparedPrograms(*this);
		if (!Base || std::ranges::all_of(Programs, std::logical_not{}) || Source.GetMaterial() != Base) return false;
		std::vector<FMaterialDynamicParameterUpdate> Updates;
		for (const auto& Definition : Base->GetParameterDefinitions())
		{
			const auto Info = Definition.GetParameterInfo();
			if (!HasPreparedInput(Programs, Definition)) continue;
			FMaterialParameterValue Local;
			if (!Source.GetLocalParameterValueByInfo(Info, Local)) continue;
			if (!Local.HasSameType(Definition.Value)) return false;
			if (Definition.Type == EMaterialParameterType::Texture && Local.GetTexture().TextureReference)
				Updates.push_back(FMaterialDynamicParameterUpdate::SetTextureReferenceByInfo(Info, Local.GetTexture().TextureReference));
			else Updates.push_back(FMaterialDynamicParameterUpdate::SetByInfo(Info, Local));
		}
		return ApplyDynamicParameterUpdates(Updates).has_value();
	}

	auto DMaterialInstanceDynamic::ClearParameterValues() -> void
	{
		std::vector<FMaterialDynamicParameterUpdate> Updates;
		VisitParameterValueArrays([&](const auto& Records) {
			for (const auto& Record : Records)
				Updates.push_back(FMaterialDynamicParameterUpdate::ClearByInfo(Record.ParameterInfo));
		});
		(void)ApplyDynamicParameterUpdates(Updates);
	}

	auto DMaterialInstanceDynamic::CopyScalarAndVectorParameters(const DMaterialInterface& Source) -> bool
	{
		return InterpolateMaterialInstanceParams(Source, Source, 1.f);
	}

	auto DMaterialInstanceDynamic::InterpolateMaterialInstanceParams(
		const DMaterialInterface& SourceA, const DMaterialInterface& SourceB, float Alpha) -> bool
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		const auto* Base = GetMaterial();
		const auto Programs = PreparedPrograms(*this);
		if (!Base || std::ranges::all_of(Programs, std::logical_not{}) || SourceA.GetMaterial() != Base || SourceB.GetMaterial() != Base ||
			!(Alpha >= 0.f && Alpha <= 1.f)) return false;

		// Resolve both inputs before publishing. The destination may also be SourceA.
		std::vector<FMaterialDynamicParameterUpdate> Updates;
		for (const auto& Definition : Base->GetParameterDefinitions())
		{
			const auto Info = Definition.GetParameterInfo();
			if (Definition.Type == EMaterialParameterType::Texture || !HasPreparedInput(Programs, Definition)) continue;
			const auto Read = [&](const DMaterialInterface& Source, FResolvedMaterialParameter& Result) {
				return Source.ResolveParameterValueByInfo(Info, Result) && Result.Definition &&
					Result.Definition->Id == Definition.Id && Result.Value.HasSameType(Definition.Value) &&
					Private::IsFiniteMaterialParameterValue(Result.Value);
			};
			FResolvedMaterialParameter A, B;
			if (!Read(SourceA, A)) return false;
			if (&SourceA != &SourceB)
			{
				if (!Read(SourceB, B)) return false;
				if (Definition.Type == EMaterialParameterType::Scalar)
					A.Value.GetScalar() = std::lerp(A.Value.GetScalar(), B.Value.GetScalar(), Alpha);
				else if (Definition.Type == EMaterialParameterType::Vector4)
					A.Value.GetVector4() = glm::mix(A.Value.GetVector4(), B.Value.GetVector4(), double(Alpha));
				else return false;
			}
			Updates.push_back(FMaterialDynamicParameterUpdate::SetByInfo(Info, A.Value));
		}
		return ApplyDynamicParameterUpdates(Updates).has_value();
	}

	auto DMaterialInstanceDynamic::ApplyDynamicParameterUpdates(
		std::span<const FMaterialDynamicParameterUpdate> Updates)
		-> std::expected<void, std::string>
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		const auto Reject = [](std::string_view Message, uint32 Index,
			FName Name) -> std::expected<void, std::string>
		{
			return std::unexpected(std::format("{} [parameter {}] [index {}]", Message, Name.ToString(), Index));
		};
		if (Updates.empty()) return {};
		const auto Programs = PreparedPrograms(*this);
		auto CandidateScalars = ScalarParameterValues;
		auto CandidateVectors = VectorParameterValues;
		auto CandidateTextures = TextureParameterValues;
		std::unordered_set<FName> SeenNames;
		std::vector<FMaterialParameterInfo> ChangedParameters;
		for (uint32 Index = 0; Index < Updates.size(); ++Index)
		{
			auto Update = Updates[Index];
			const auto Info = Update.ParameterInfo;
			if (!Info.IsGlobal()) return Reject("Invalid material parameter selector.", Index, {});
			if (!SeenNames.insert(Info.Name).second)
				return Reject("Material parameter value identity is duplicated.", Index, Info.Name);
			const auto Matches = [&](const auto& Record) { return Record.ParameterInfo == Info; };
			if (Update.Operation != EMaterialDynamicParameterUpdateOperation::Set
				&& Update.Operation != EMaterialDynamicParameterUpdateOperation::Clear
				&& Update.Operation != EMaterialDynamicParameterUpdateOperation::SetTextureReference)
				return Reject("Material declaration metadata is invalid.",
					Index, Info.Name);
			if (Update.Operation == EMaterialDynamicParameterUpdateOperation::Clear)
			{
				bool bRemoved = false;
				const auto Erase = [&](auto& Records) {
					bRemoved |= std::erase_if(Records, Matches) != 0;
				};
				Erase(CandidateScalars);
				Erase(CandidateVectors);
				Erase(CandidateTextures);
				if (bRemoved) ChangedParameters.push_back(Info);
				continue;
			}
			const auto* Definition = FindParameterDefinitionByInfo(Info);
			if (!Definition)
				return Reject("Material declaration does not exist.",
					Index, Info.Name);
			if (Update.Operation == EMaterialDynamicParameterUpdateOperation::SetTextureReference)
			{
				if (Definition->Type != EMaterialParameterType::Texture || Update.Value.GetType() != EMaterialParameterType::Texture
					|| Update.Value.GetTexture().Texture || !Update.Value.GetTexture().TextureReference)
					return Reject("A texture reference update requires a texture declaration and an external reference.", Index, Info.Name);
				auto Reference = std::move(Update.Value.GetTexture().TextureReference);
				Update.Value = Definition->Value;
				Update.Value.GetTexture().Texture = nullptr;
				Update.Value.GetTexture().TextureReference = std::move(Reference);
			}
			else if (!Private::IsAuthoringMaterialParameterValue(Update.Value))
				return Reject("Material texture overrides must reference assets, not render resources.", Index, Info.Name);
			FMaterialParameterValue Existing;
			if (GetLocalParameterValueByInfo(Info, Existing) && !Existing.HasSameType(Update.Value))
				return Reject("The existing parameter override has a different type.", Index, Info.Name);
			const EMaterialParameterType Type = Update.Value.GetType();
			if (!Definition->Value.HasSameType(Update.Value))
				return Reject("Material declaration type is invalid.", Index, Info.Name);
			if (!HasPreparedInput(Programs, *Definition))
				return Reject("The parameter is not reachable from the material outputs.", Index, Info.Name);
			if (!Private::IsFiniteMaterialParameterValue(Update.Value))
				return Reject("Material declaration default must be finite.",
					Index, Info.Name);
			if (Type == EMaterialParameterType::Texture
				&& !Update.Value.GetTexture().IsValid())
				return Reject("Material parameter value has an invalid sampling policy.",
					Index, Info.Name);

			FMaterialParameterValue StoredValue = Update.Value;
			if (FMaterialVectorParameterValue::SupportsType(Type))
			{
				FMaterialVectorParameterValue Vector;
				Vector.SetValue(Update.Value);
				StoredValue = Vector.GetValue();
			}
			if (!Private::IsFiniteMaterialParameterValue(StoredValue))
				return Reject("Material declaration default must be finite.",
					Index, Info.Name);
			bool bApplied = false;
			const auto Apply = [&](auto& Records) {
				using TRecord = typename std::decay_t<decltype(Records)>::value_type;
				if (!TRecord::SupportsType(Type)) return;
				auto It = std::ranges::find_if(Records, Matches);
				if (It != Records.end() && It->GetValue() == StoredValue)
				{
					bApplied = true;
					return;
				}
				if (It == Records.end()) It = Records.emplace(Records.end());
				It->ParameterInfo = Info;
				It->SetValue(StoredValue);
				bApplied = true;
				ChangedParameters.push_back(Info);
			};
			Apply(CandidateScalars);
			Apply(CandidateVectors);
			Apply(CandidateTextures);
			if (!bApplied)
				return Reject("Material declaration type is invalid.",
					Index, Info.Name);
		}
		if (ChangedParameters.empty()) return {};
		ScalarParameterValues.swap(CandidateScalars);
		VectorParameterValues.swap(CandidateVectors);
		TextureParameterValues.swap(CandidateTextures);
		UpdateMaterialParameters(ChangedParameters);
		return {};
	}

	auto DMaterialInstance::IsParameterValueOrphanByInfo(const FMaterialParameterInfo& Info) const -> bool
	{
		FMaterialParameterValue Local;
		if (!GetLocalParameterValueByInfo(Info, Local)) return false;
		const auto* Definition = FindParameterDefinitionByInfo(Info);
		if (!Definition || !Definition->Value.HasSameType(Local)) return true;
		return !IsParameterActive(*Definition);
	}

	auto DMaterialInstance::SetScalarParameterValue(FName Name, float Value) -> std::expected<void, std::string>
	{
		const auto* Definition = FindParameterDefinition(Name);
		const auto Validated = ValidateNamedMaterialParameter(Definition, EMaterialParameterType::Scalar);
		if (!Validated) return Validated;
		return SetParameterValueByInfo(Definition->GetParameterInfo(), FMaterialParameterValue::MakeScalar(Value));
	}

	auto DMaterialInstance::SetVector2ParameterValue(FName Name, const FVector2& Value) -> std::expected<void, std::string>
	{
		const auto* Definition = FindParameterDefinition(Name);
		const auto Validated = ValidateNamedMaterialParameter(Definition, EMaterialParameterType::Vector4);
		if (!Validated) return Validated;
		return SetParameterValueByInfo(Definition->GetParameterInfo(), FMaterialParameterValue::MakeVector4(FVector4(Value, 0, 0)));
	}

	auto DMaterialInstance::SetVectorParameterValue(FName Name, const FVector3& Value) -> std::expected<void, std::string>
	{
		const auto* Definition = FindParameterDefinition(Name);
		const auto Validated = ValidateNamedMaterialParameter(Definition, EMaterialParameterType::Vector4);
		if (!Validated) return Validated;
		return SetParameterValueByInfo(Definition->GetParameterInfo(), FMaterialParameterValue::MakeVector4(FVector4(Value, 0)));
	}

	auto DMaterialInstance::SetTextureParameterValue(FName Name, DTexture* Value) -> std::expected<void, std::string>
	{
		const FMaterialParameterDefinition* Definition = FindParameterDefinition(Name);
		const auto Validated = ValidateNamedMaterialParameter(Definition, EMaterialParameterType::Texture);
		if (!Validated) return Validated;
		FResolvedMaterialParameter Resolved;
		if (!ResolveParameterValueByInfo(Definition->GetParameterInfo(), Resolved))
			return std::unexpected(std::format("{} [parameter {}]", "The parameter value could not be resolved.", Definition->Id.ToString()));
		Resolved.Value.GetTexture().Texture = Value;
		Resolved.Value.GetTexture().TextureReference = {};
		return SetParameterValueByInfo(Definition->GetParameterInfo(), Resolved.Value);
	}

	auto DMaterialInstance::ValidateLoadedObjectGraph(const FObjectGraphLoadContext& Context) const -> std::expected<void, FObjectValidationError>
	{
		if (IsDynamicInstance() || (Parent && Parent->IsDynamicInstance()))
			return RejectLoadedObjectGraph(GetObjectPath(), "Dynamic material instances cannot participate in persistent object graphs.");
		if (auto Result = Super::ValidateLoadedObjectGraph(Context); !Result) return Result;
#if DURIN_WITH_EDITORONLY_DATA
		if (!Context.bCooked && !IsTemplateObject()
			&& (!IsValid(GetEditorOnlyData()) || GetEditorOnlyData()->GetOuter() != this))
			return RejectLoadedObjectGraph(GetObjectPath(), "Material instance requires its own editor-only data.");
#endif
		if (WouldCreateParentCycle(this, Parent.Get()))
			return RejectLoadedObjectGraph(GetObjectPath(), "Material instance parent chain contains a cycle.");
		if (auto Validation = ValidateMaterialStaticProperties(PropertyOverrides.Values); !Validation)
			return RejectMaterialObjectGraph(GetObjectPath(), {{.Message = Validation.error()}});
		if (Context.bCooked && !IsValid(Parent.Get()))
			return RejectLoadedObjectGraph(GetObjectPath(), "Cooked material instance requires a parent.");
		if (Context.bCooked && OwnsShaderPermutation() && !CookedProgramData.HasData())
			return RejectMaterialObjectGraph(GetObjectPath(), {{.Message = "Material cooked program is unavailable."}});
		return {};
	}

	auto DMaterialInstance::PostLoad() -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("DMaterialInstance.PostLoad");
		Super::PostLoad();
		// Break corrupt parent chains before any parameter lookup can recurse.
		if (WouldCreateParentCycle(this, Parent.Get()))
		{
			DURIN_ERROR("PostLoad '{}': material instance parent cycle; clearing parent.", GetObjectPath());
			Parent = nullptr;
		}
		if (Parent) Parent->ConditionalPostLoad();
#if DURIN_WITH_EDITOR
		RefreshParameterBindings();
#endif
		Private::RefreshMaterialDependency(*this);
		const auto Error = ValidateMaterialStaticProperties(PropertyOverrides.Values);
		if (!Error)
		{
			DURIN_ERROR("PostLoad '{}': {}; disabling static property overrides.", GetObjectPath(), Error.error());
			PropertyOverrides = {};
		}
#if DURIN_WITH_EDITOR
		if (GetAssetRuntimeConfiguration().RequiresCookedPayload() || IShaderBuildModule::Get())
#endif
			CacheResourceShadersForRendering();
		InstallMaterialResources();
		NotifyParameterChanges();
	}
}
