#include "Profiling/Profiling.h"
#include "MaterialParameterValidation.h"
#include "Texture/Texture.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/Package.h"
#include "Components/PropertyEditValidation.h"
#include "Materials/MaterialUpdateContext.h"
#include "Materials/MaterialInstance.h"
#if DURIN_WITH_EDITOR
#include "Shader/IShaderBuildModule.h"
#endif
#include "Materials/Material.h"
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
		auto ToStoredValue(const FMaterialParameterValue& Value) -> FMaterialParameterValue
		{
			if (Value.GetType() != EMaterialParameterType::Vector4) return Value;
			FMaterialVectorParameterValue Vector;
			Vector.SetValue(Value);
			return Vector.GetValue();
		}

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
		return Instance;
	}

	auto DMaterialInstance::ValidateParameterStorage(const FPropertyEditProposal* Proposal) const -> std::expected<void, std::string>
	{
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
				if (!Record.ParameterInfo.IsGlobal() || !Names.insert(Record.ParameterInfo.Name).second)
					Result = std::unexpected("Material parameter info is invalid or duplicated.");
				else if (!Private::IsFiniteMaterialParameterValue(Record.GetValue())) Result = std::unexpected("Material declaration default must be finite.");
				else if constexpr (std::is_same_v<TRecord, FMaterialTextureParameterValue>)
					if (!Record.Value.IsValid())
						Result = std::unexpected("Material parameter value has an invalid sampling policy.");
				if (!Result)
				{
					Result.error() += std::format(" [parameter {}] [index {}]", Record.ParameterInfo.Name.ToString(), Index);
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
		std::unordered_set<FName> StaticNames;
		for (uint32 Index = 0; Result && Index < StaticRecords.size(); ++Index)
		{
			const auto& Override = StaticRecords[Index];
			if (!Override.ParameterInfo.IsGlobal() || !StaticNames.insert(Override.ParameterInfo.Name).second)
				Result = std::unexpected("Material parameter value identity is duplicated.");
			if (!Result)
			{
				Result.error() += std::format(" [parameter {}] [index {}]", Override.ParameterInfo.Name.ToString(), Index);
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
			std::erase_if(StaticParametersRuntime.StaticSwitchParameters, [](const auto& Record) { return !Record.bOverride; });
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
		if (bParentChanged) RefreshParameterBindings();
		PropertyOverrides = Overrides;
		MarkPackageDirty();
		FMaterialUpdateContext{.Recompile = true, .OnlyIfShaderChanged = !bParentChanged,
			.RefreshBindings = bParentChanged}.Update(*this);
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
		const bool bStaticSwitchesChanged = RefreshParameterBindings();
		Super::PostEditChangeProperty(Event);
		if (!bStaticSwitchesChanged && Event.MemberProperty && Event.MemberProperty->NamePrivate == FName("StaticParametersRuntime")) return;
		if (bParentChanged || bOverridesChanged || bStaticSwitchesChanged)
		{
			FMaterialUpdateContext{.Recompile = true, .OnlyIfShaderChanged = !bParentChanged && !bStaticSwitchesChanged,
				.RefreshBindings = !Event.MemberProperty || !bOverridesChanged}.Update(*this);
		}
		else RebindMaterialParameters();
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

#if DURIN_WITH_EDITORONLY_DATA
	auto DMaterialInstance::RefreshStaticSwitchCompileInputs() -> bool
	{
		const auto& Enabled = GetStaticBoolOverrides();
		if (std::ranges::is_permutation(LastEnabledStaticOverrides, Enabled)) return false;
		LastEnabledStaticOverrides = Enabled;
		return true;
	}

	auto DMaterialInstance::SetStaticBoolOverrideByInfo(const FMaterialParameterInfo& Info, bool Value) -> bool
	{
		if (IsDynamicInstance() || !Info.IsGlobal()) return false;
		const auto* Declaration = FindParameterDefinitionByInfo(EMaterialParameterType::StaticSwitch, Info);
		if (!Declaration) return false;
		const FMaterialStaticBoolOverride Record{Declaration->Id, Value, Info};
		auto& StaticBoolOverrides = StaticParametersRuntime.StaticSwitchParameters;
		auto Found = std::ranges::find(StaticBoolOverrides, Info, &FMaterialStaticBoolOverride::ParameterInfo);
		if (Found == StaticBoolOverrides.end())
		{
			StaticBoolOverrides.push_back(Record);
		}
		else
		{
			if (*Found == Record) return true;
			*Found = Record;
		}
		if (RefreshStaticSwitchCompileInputs()) FMaterialUpdateContext{.Recompile = true}.Update(*this);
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
		if (RefreshStaticSwitchCompileInputs()) FMaterialUpdateContext{.Recompile = true}.Update(*this);
		MarkPackageDirty();
		return true;
	}
#endif

	auto DMaterialInstance::GetParameterDefinitions() const -> std::span<const FMaterialParameterMetadata>
	{
		FResolvedMaterialProperties Resolved;
		const auto Error = ResolveMaterialProperties(*this, Resolved);
		if (!Error) return {};
		auto* Root = Cast<DMaterialInterface>(Resolved.Root.ResolveObjectPtr());
		return Root ? Root->GetParameterDefinitions() : std::span<const FMaterialParameterMetadata>{};
	}

#if DURIN_WITH_EDITOR
	auto DMaterialInstance::RefreshParameterBindings() -> bool
	{
		if (IsDynamicInstance() || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return false;
		const auto Definitions = GetParameterDefinitions();
		const auto Repair = [&](auto& Records, auto Id, EMaterialParameterType Type) {
			// Prefer a surviving expression on rename. A stale name must not displace it.
			using TRecord = typename std::decay_t<decltype(Records)>::value_type;
			std::unordered_map<FName, TRecord*> Renamed;
			for (auto& Record : Records)
			{
				const auto Guid = Record.*Id;
				if (!Guid.IsValid()) continue;
				const auto It = std::ranges::find(Definitions, Guid, &FMaterialParameterMetadata::Id);
				if (It == Definitions.end() || It->GetType() != Type || Record.ParameterInfo == It->GetParameterInfo()) continue;
				if (Renamed.emplace(It->Name, &Record).second) Record.ParameterInfo = It->GetParameterInfo();
			}
			for (auto& Record : Records)
			{
				if (const auto It = Renamed.find(Record.ParameterInfo.Name); It != Renamed.end())
				{
					if (It->second != &Record) Record.ParameterInfo = {};
					continue;
				}
				const FMaterialParameterKey Key{Type, Record.ParameterInfo.Name};
				const auto It = std::ranges::find(Definitions, Key, &FMaterialParameterMetadata::GetKey);
				if (It != Definitions.end()) Record.*Id = It->Id;
			}
			if (!Renamed.empty())
				std::erase_if(Records, [](const auto& Record) { return !Record.ParameterInfo.IsGlobal(); });
		};
		auto& Switches = StaticParametersRuntime.StaticSwitchParameters;
		std::erase_if(Switches, [](const auto& Record) { return !Record.bOverride; });
		Repair(Switches, &FMaterialStaticBoolOverride::DeclarationId, EMaterialParameterType::StaticSwitch);
		VisitParameterValueArrays([&](auto& Records) {
			using TRecord = typename std::decay_t<decltype(Records)>::value_type;
			Repair(Records, &TRecord::ParameterId, TRecord::Type);
		});
		return RefreshStaticSwitchCompileInputs();
	}
#endif

	auto DMaterialInstance::GetLocalParameterValueByInfo(EMaterialParameterType Type, const FMaterialParameterInfo& Info, FMaterialParameterValue& OutValue) const -> bool
	{
		if (!Info.IsGlobal()) return false;
		if (Type == EMaterialParameterType::StaticSwitch)
		{
			const auto& Enabled = GetStaticBoolOverrides();
			const auto It = std::ranges::find(Enabled, Info, &FMaterialStaticBoolOverride::ParameterInfo);
			if (It == Enabled.end()) return false;
			OutValue = FMaterialParameterValue::MakeStaticSwitch(It->Value);
			return true;
		}
		bool Found = false;
		VisitParameterValueArrays([&](const auto& Records) {
			using TRecord = typename std::decay_t<decltype(Records)>::value_type;
			if (!TRecord::SupportsType(Type)) return;
			const auto It = std::ranges::find(Records, Info, &TRecord::ParameterInfo);
			if (It == Records.end()) return;
			OutValue = It->GetValue();
			Found = true;
		});
		return Found;
	}

	auto DMaterialInstance::ClearParameterValueByInfo(EMaterialParameterType Type, const FMaterialParameterInfo& Info) -> bool
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (!Info.IsGlobal()) return false;
#if DURIN_WITH_EDITORONLY_DATA
		if (Type == EMaterialParameterType::StaticSwitch) return ClearStaticBoolOverrideByInfo(Info);
#endif
		bool bRemoved = false;
		VisitParameterValueArrays([&](auto& Records) {
			using TRecord = typename std::decay_t<decltype(Records)>::value_type;
			if (TRecord::SupportsType(Type))
				bRemoved |= std::erase_if(Records, [&](const auto& Record) { return Record.ParameterInfo == Info; }) != 0;
		});
		if (!bRemoved) return false;
		if (!IsDynamicInstance()) MarkPackageDirty();
		UpdateMaterialParameters(FMaterialParameterKey{Type, Info.Name});
		return true;
	}

	auto DMaterialInstance::ResolveParameterValueByInfo(EMaterialParameterType Type, const FMaterialParameterInfo& Info, FMaterialParameterMetadata& OutParameter) const -> bool
	{
		const auto* Definition = FindParameterDefinitionByInfo(Type, Info);
		if (!Definition) return false;
		// Property resolution already bounded and validated this chain. Walk it
		// once instead of recursively repeating declaration lookup at every layer.
		const DMaterialInterface* Owner = this;
		for (uint32 Depth = 0; Owner && Depth < MaterialMaximumParentDepth; ++Depth)
		{
			const auto* Instance = Cast<DMaterialInstance>(Owner);
			if (!Instance) return Owner->ResolveParameterValueByInfo(Type, Info, OutParameter);
			FMaterialParameterValue LocalValue;
			if (Instance->GetLocalParameterValueByInfo(Type, Info, LocalValue) && LocalValue.HasSameType(Definition->Value))
			{
				OutParameter = *Definition;
				OutParameter.Value = std::move(LocalValue);
				OutParameter.Source = const_cast<DMaterialInstance*>(Instance);
				OutParameter.bHasLocalOverride = Instance == this;
				return true;
			}
			Owner = Instance->GetParent();
		}
		return false;
	}

	auto DMaterialInstance::SetParameterValueByInfo(const FMaterialParameterInfo& Info, const FMaterialParameterValue& Value) -> std::expected<void, std::string>
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (Value.GetType() == EMaterialParameterType::StaticSwitch)
		{
#if DURIN_WITH_EDITORONLY_DATA
			if (SetStaticBoolOverrideByInfo(Info, Value.GetStaticSwitch())) return {};
#endif
			return std::unexpected("Cannot set static switch " + Info.Name.ToString());
		}
		const auto Type = Value.GetType();
		if (!Info.IsGlobal() || !IsDynamicMaterialParameterType(Type))
			return std::unexpected("Invalid material parameter selector or type.");
		FGuid Id;
		if (!IsDynamicInstance() || Type == EMaterialParameterType::Texture)
		{
			const auto* Definition = FindParameterDefinitionByInfo(Type, Info);
			if (!Definition || !Definition->Value.HasSameType(Value))
				return std::unexpected("Missing or incompatible material parameter: " + Info.Name.ToString());
			if (!IsDynamicInstance()) Id = Definition->Id;
		}
		if (Type == EMaterialParameterType::Texture)
		{
			const auto& Texture = Value.GetTexture();
			if (!Texture.IsValid() || (Texture.TextureReference && (!IsDynamicInstance() || Texture.Texture)))
				return std::unexpected("Invalid material texture: " + Info.Name.ToString());
		}
		const auto Stored = ToStoredValue(Value);
		if (!Private::IsFiniteMaterialParameterValue(Stored))
			return std::unexpected("Non-finite material parameter: " + Info.Name.ToString());

		bool Changed = false;
		VisitParameterValueArrays([&](auto& Records) {
			using TRecord = typename std::decay_t<decltype(Records)>::value_type;
			if (!TRecord::SupportsType(Type)) return;
			auto It = std::ranges::find(Records, Info, &TRecord::ParameterInfo);
			if (It == Records.end()) It = Records.emplace(Records.end());
			else if (It->GetValue() == Stored && It->ParameterId == Id) return;
			It->ParameterInfo = Info;
			It->ParameterId = Id;
			It->SetValue(Stored);
			Changed = true;
		});
		if (!Changed) return {};
		if (!IsDynamicInstance()) MarkPackageDirty();
		UpdateMaterialParameters(FMaterialParameterKey{Type, Info.Name}, &Stored);
#if DURIN_WITH_EDITORONLY_DATA
		if (!IsDynamicInstance()) NotifyObjectPropertyChanged(*this, {});
#endif
		return {};
	}

	auto DMaterialInstanceDynamic::CopyInterpParameters(const DMaterialInstance& Source) -> bool
	{
		const auto* Base = GetMaterial();
		if (!Base || Source.GetMaterial() != Base) return false;
		for (const auto& Definition : Base->GetParameterDefinitions())
		{
			if (!IsDynamicMaterialParameterType(Definition.GetType())) continue;
			const auto Info = Definition.GetParameterInfo();
			FMaterialParameterValue Local;
			if (Source.GetLocalParameterValueByInfo(Definition.GetType(), Info, Local)
				&& Local.HasSameType(Definition.Value) && !SetParameterValueByInfo(Info, Local)) return false;
		}
		return true;
	}

	auto DMaterialInstanceDynamic::ClearParameterValues() -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (ScalarParameterValues.empty() && VectorParameterValues.empty() && TextureParameterValues.empty()) return;
		VisitParameterValueArrays([](auto& Records) { Records.clear(); });
		UpdateMaterialParameters();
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
		if (!Base || SourceA.GetMaterial() != Base || SourceB.GetMaterial() != Base ||
			!(Alpha >= 0.f && Alpha <= 1.f)) return false;

		// A rejected post-process source must leave the accumulated blend intact.
		std::vector<std::pair<FMaterialParameterInfo, FMaterialParameterValue>> Blended;
		for (const auto& Definition : Base->GetParameterDefinitions())
		{
			if (!IsDynamicMaterialParameterType(Definition.GetType())) continue;
			const auto Info = Definition.GetParameterInfo();
			if (Definition.GetType() == EMaterialParameterType::Texture) continue;
			const auto Read = [&](const DMaterialInterface& Source, FMaterialParameterMetadata& Result) {
				return Source.ResolveParameterValueByInfo(Definition.GetType(), Info, Result) && Result.Value.HasSameType(Definition.Value) &&
					Private::IsFiniteMaterialParameterValue(Result.Value);
			};
			FMaterialParameterMetadata A, B;
			if (!Read(SourceA, A)) return false;
			if (&SourceA != &SourceB)
			{
				if (!Read(SourceB, B)) return false;
				if (Definition.GetType() == EMaterialParameterType::Scalar)
					A.Value.GetScalar() = std::lerp(A.Value.GetScalar(), B.Value.GetScalar(), Alpha);
				else if (Definition.GetType() == EMaterialParameterType::Vector4)
					A.Value.GetVector4() = glm::mix(A.Value.GetVector4(), B.Value.GetVector4(), double(Alpha));
				else return false;
			}
			if (!Private::IsFiniteMaterialParameterValue(ToStoredValue(A.Value))) return false;
			Blended.emplace_back(Info, std::move(A.Value));
		}
		for (const auto& [Info, Value] : Blended)
			if (!SetParameterValueByInfo(Info, Value)) return false;
		return true;
	}

	auto DMaterialInstance::SetScalarParameterValue(FName Name, float Value) -> std::expected<void, std::string>
	{
		return SetParameterValueByInfo({.Name = Name}, FMaterialParameterValue::MakeScalar(Value));
	}

	auto DMaterialInstance::SetVector2ParameterValue(FName Name, const FVector2& Value) -> std::expected<void, std::string>
	{
		return SetParameterValueByInfo({.Name = Name}, FMaterialParameterValue::MakeVector4(FVector4(Value, 0, 0)));
	}

	auto DMaterialInstance::SetVectorParameterValue(FName Name, const FVector3& Value) -> std::expected<void, std::string>
	{
		return SetParameterValueByInfo({.Name = Name}, FMaterialParameterValue::MakeVector4(FVector4(Value, 0)));
	}

	auto DMaterialInstance::SetTextureParameterValue(FName Name, DTexture* Value) -> std::expected<void, std::string>
	{
		const FMaterialParameterInfo Info{.Name = Name};
		FMaterialParameterMetadata Resolved;
		if (!ResolveParameterValueByInfo(EMaterialParameterType::Texture, Info, Resolved))
			return std::unexpected("Texture parameter could not be resolved: " + Name.ToString());
		Resolved.Value.GetTexture().Texture = Value;
		Resolved.Value.GetTexture().TextureReference = {};
		return SetParameterValueByInfo(Info, Resolved.Value);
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
		if (Context.bCooked && ResolveShaderResourceOwner() == this && !CookedProgramData.HasData())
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
	}

	auto FMaterialPropertyOverrides::ApplyTo(FMaterialStaticProperties& Properties) const -> void
	{
		if (bOverrideBlendMode) Properties.BlendMode = Values.BlendMode;
		if (bOverrideShadingModel) Properties.ShadingModel = Values.ShadingModel;
		if (bOverrideOpacityMaskThreshold) Properties.OpacityMaskThreshold = Values.OpacityMaskThreshold;
		if (bOverrideTwoSided) Properties.bTwoSided = Values.bTwoSided;
		if (bOverrideDepthWritePolicy) Properties.DepthWritePolicy = Values.DepthWritePolicy;
		if (Properties.BlendMode != EMaterialBlendMode::Opaque || Properties.ShadingModel != EMaterialShadingModel::Unlit)
			Properties.bIsSky = false;
	}
}
