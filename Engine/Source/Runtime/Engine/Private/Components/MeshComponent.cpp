#include "Components/MeshComponent.h"
#include "Materials/MaterialRenderProxy.h"
#include "Rendering/SceneInterface.h"
#include "Components/PropertyEditValidation.h"

#include "StaticMesh/MaterialOverrideValidation.h"
#include "DObject/DurinPropertyTypes.h"
#include "Logging/LogMacros.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialParameterValidation.h"
#include "Math/Color.h"
#include "Materials/DefaultMaterialService.h"
#include "Materials/MeshMaterialSlot.h"

namespace Durin
{
	namespace
	{
		auto GetOrCreateDynamicMaterial(DMeshComponent& Component, DMaterialInterface* Source,
			FName OptionalName = {}) -> DMaterialInstanceDynamic*
		{
			if (auto* Instance = Cast<DMaterialInstanceDynamic>(Source)) return Instance;
			return DMaterialInstanceDynamic::Create(Source, &Component, OptionalName);
		}

		auto SetParameterValueOnMaterials(DMeshComponent& Component, FName Name,
			const FMaterialParameterValue& Value) -> void
		{
			if (!Private::IsFiniteMaterialParameterValue(Value)) return;
			const uint32 Count = Component.GetNumMaterials();
			for (uint32 Slot = 0; Slot < Count; ++Slot)
			{
				auto* Material = Component.GetMaterial(Slot);
				if (!IsValid(Material)) continue;
				const auto* Definition = Material->FindParameterDefinition(Name);
				if (!Definition || Definition->Type != Value.GetType()) continue;

				// A declared parameter can be inactive in the current shader. Bind only after a successful write.
				auto* Instance = GetOrCreateDynamicMaterial(Component, Material);
				if (!Instance || !Instance->SetParameterValueByInfo({.Name = Name}, Value)) continue;
				if (Instance != Material) Component.SetMaterial(Slot, Instance);
			}
		}
	}

	DMeshComponent::DMeshComponent(const FObjectInitializer& ObjectInitializer) : Super(ObjectInitializer) {}

	auto DMeshComponent::CollectMeshPSOPrecacheData(const FPSOPrecacheParams& Params,
		FComponentPSOPrecacheParamsList& OutParams, std::string_view FactoryName, bool bOrientationChanging) -> void
	{
		if (!Params.Participation.bCastShadow && !Params.Participation.bRenderInMainPass) return;
		const FVertexFactoryType* Factory = nullptr;
		for (auto* Type : FVertexFactoryType::GetTypeList()) if (Type->GetName() == FactoryName) { Factory = Type; break; }
		for (uint32 Slot = 0; Slot < GetNumMaterials(); ++Slot)
		{
			auto* Material = GetMaterial(Slot);
			if (!Material) Material = Durin::GetDefaultMaterial();
			// An unavailable default uses the existing explicit ErrorMaterial path.
			if (!Material) continue;
			auto Options = Params;
			Options.bOrientationChanging = bOrientationChanging;
			if (std::ranges::any_of(OutParams, [&](const auto& Existing) {
				return Existing.MaterialInterface == Material && Existing.PSOPrecacheParams == Options;
			})) continue;
			OutParams.push_back({Material, {FPSOPrecacheVertexFactoryData(Factory)}, Options});
		}
	}
	auto DMeshComponent::GetUsedMaterials(std::vector<DMaterialInterface*>& OutMaterials) const -> void
	{
		const uint32 Count = GetNumMaterials();
		for (uint32 Slot = 0; Slot < Count; ++Slot)
		{
			auto* Material = GetMaterial(Slot);
			if (!Material) Material = Durin::GetDefaultMaterial();
			if (Material) OutMaterials.push_back(Material);
		}
	}

	auto DMeshComponent::GetNumMaterials() const -> uint32
	{
		return 0;
	}

	auto DMeshComponent::GetMaterialIndex(FName) const -> std::optional<uint32>
	{
		return std::nullopt;
	}

	auto DMeshComponent::GetDefaultMaterial(uint32) const -> DMaterialInterface*
	{
		return nullptr;
	}

	auto DMeshComponent::SetMaterial(DMaterialInterface* InMaterial) -> bool
	{
		return SetMaterial(0, InMaterial);
	}

	auto DMeshComponent::SetMaterial(uint32 SlotIndex, DMaterialInterface* InMaterial) -> bool
	{
		if (SlotIndex >= GetNumMaterials()) return false;
		if (GetMaterialOverride(SlotIndex) == InMaterial) return true;
		if (InMaterial)
		{
			if (SlotIndex >= OverrideMaterials.size()) OverrideMaterials.resize(size_t(SlotIndex) + 1);
			OverrideMaterials[SlotIndex] = InMaterial;
		}
		else
		{
			OverrideMaterials[SlotIndex] = nullptr;
			TrimMaterialOverrides();
		}
		MarkPackageDirty();
		MarkMaterialBindingDirty(SlotIndex);
		return true;
	}

	auto DMeshComponent::CreateDynamicMaterialInstance(uint32 SlotIndex,
		DMaterialInterface* SourceMaterial, FName OptionalName) -> DMaterialInstanceDynamic*
	{
		if (SlotIndex >= GetNumMaterials()) return nullptr;
		auto* Source = SourceMaterial ? SourceMaterial : GetMaterial(SlotIndex);
		if (!IsValid(Source)) return nullptr;

		auto* Instance = GetOrCreateDynamicMaterial(*this, Source, OptionalName);
		if (Instance == Source && !SourceMaterial) return Instance;
		return Instance && SetMaterial(SlotIndex, Instance) ? Instance : nullptr;
	}

	auto DMeshComponent::SetScalarParameterValueOnMaterials(FName ParameterName, float Value) -> void
	{
		SetParameterValueOnMaterials(*this, ParameterName, FMaterialParameterValue::MakeScalar(Value));
	}

	auto DMeshComponent::SetVectorParameterValueOnMaterials(FName ParameterName, const FVector3& Value) -> void
	{
		SetColorParameterValueOnMaterials(ParameterName, FLinearColor(Value));
	}

	auto DMeshComponent::SetColorParameterValueOnMaterials(FName ParameterName, const FLinearColor& Value) -> void
	{
		SetParameterValueOnMaterials(*this, ParameterName,
			FMaterialParameterValue::MakeVector4(FVector4(Value.R, Value.G, Value.B, Value.A)));
	}

	auto DMeshComponent::GetMaterial() const -> DMaterialInterface*
	{
		return GetMaterial(0);
	}

	auto DMeshComponent::GetMaterial(uint32 SlotIndex) const -> DMaterialInterface*
	{
		if (SlotIndex >= GetNumMaterials()) return nullptr;
		if (auto* Override = GetMaterialOverride(SlotIndex)) return Override;
		return GetDefaultMaterial(SlotIndex);
	}

	auto DMeshComponent::SetMaterialByName(FName SlotName, DMaterialInterface* InMaterial) -> bool
	{
		const auto Index = GetMaterialIndex(SlotName);
		return Index && SetMaterial(*Index, InMaterial);
	}

	auto DMeshComponent::GetMaterialByName(FName SlotName) const -> DMaterialInterface*
	{
		const auto Index = GetMaterialIndex(SlotName);
		return Index ? GetMaterial(*Index) : nullptr;
	}

	auto DMeshComponent::ResetMaterial(uint32 SlotIndex) -> bool
	{
		return HasMaterialOverride(SlotIndex) && SetMaterial(SlotIndex, nullptr);
	}

	auto DMeshComponent::TrimMaterialOverrides() -> void
	{
		while (!OverrideMaterials.empty() && !OverrideMaterials.back()) OverrideMaterials.pop_back();
	}

	auto DMeshComponent::ClearMaterialOverrides() -> bool
	{
		if (OverrideMaterials.empty()) return false;
		OverrideMaterials.clear();
		MarkPackageDirty();
		MarkRenderStateDirty();
		return true;
	}

	auto DMeshComponent::GetMaterialOverride(uint32 SlotIndex) const -> DMaterialInterface*
	{
		return SlotIndex < OverrideMaterials.size() ? OverrideMaterials[SlotIndex].Get() : nullptr;
	}

	auto DMeshComponent::HasMaterialOverride(uint32 SlotIndex) const -> bool
	{
		return GetMaterialOverride(SlotIndex) != nullptr;
	}

	auto DMeshComponent::ValidateLoadedObjectGraph(const FObjectGraphLoadContext& Context) const -> std::expected<void, FObjectValidationError>
	{
		if (auto Result = Super::ValidateLoadedObjectGraph(Context); !Result) return Result;
		if (const auto Validation = ValidateStaticMeshMaterialOverrides(OverrideMaterials); !Validation)
			return RejectLoadedObjectGraph(GetObjectPath(), FormatStaticMeshMaterialOverrideError(Validation.error(), "mesh component"));
		return {};
	}

	auto DMeshComponent::PostLoad() -> void
	{
		Super::PostLoad();
		if (const auto Validation = ValidateStaticMeshMaterialOverrides(OverrideMaterials); !Validation)
		{
			DURIN_ERROR("PostLoad '{}': {}; clearing material overrides.", GetObjectPath(), FormatStaticMeshMaterialOverrideError(Validation.error(), "mesh component"));
			OverrideMaterials.clear();
		}
		TrimMaterialOverrides();
	}

	auto DMeshComponent::ResolveMaterialRenderProxy(uint32 SlotIndex) const -> FMaterialRenderProxyRef
	{
		auto* Material = GetMaterial(SlotIndex);
		const auto* Scene = GetRenderScene();
		if (!Material)
		{
			RecordMaterialFallbackReason(EMaterialFallbackReason::UnassignedDefault);
			Material = Durin::GetDefaultMaterial();
		}
		if (Material) return Scene ? Material->GetRenderProxy(Scene->GetFeatureLevel(), Scene->GetMaterialQuality())
			: Material->GetRenderProxy(FSceneInterface::GetDefaultFeatureLevel());
		return GetDefaultMaterialRenderProxy();
	}

	auto DMeshComponent::BuildMaterialRenderProxies(size_t SlotCount) const -> std::vector<FMaterialRenderProxyRef>
	{
		std::vector<FMaterialRenderProxyRef> Proxies;
		Proxies.reserve(SlotCount);
		for (uint32 Slot = 0; Slot < SlotCount; ++Slot)
			Proxies.push_back(ResolveMaterialRenderProxy(Slot));
		return Proxies;
	}

	auto DMeshComponent::BuildMaterialRenderProxyBindingUpdate(std::optional<uint32> SlotIndex) const
		-> std::optional<FMaterialRenderProxyBindingUpdate>
	{
		if (SlotIndex) return FMaterialRenderProxyBindingUpdate{*SlotIndex, ResolveMaterialRenderProxy(*SlotIndex)};
		return FMaterialRenderProxyBindingUpdate{BuildMaterialRenderProxies(GetNumMaterials())};
	}

	auto DMeshComponent::PreEditChangeProperty(FPropertyEditProposal& Proposal) -> std::expected<void, FObjectValidationError>
	{
		if (auto Result = Super::PreEditChangeProperty(Proposal); !Result) return Result;
		if (!Proposal.MemberProperty || !Proposal.DraftRootProperty || !Proposal.DraftRootContainer) return {};
		const FName Name = Proposal.MemberProperty->NamePrivate;
		if (Name != FName("OverrideMaterials")) return {};
		if (Proposal.DraftRootProperty->GetKind() != DurinCodeGen::EPropertyGenFlags::Array)
		{
			return RejectPropertyEdit(*this, Proposal, EPropertyEditRejection::InvalidMetadata);
		}
		auto* ArrayProperty = static_cast<const FArrayProperty*>(Proposal.DraftRootProperty);
		if (!ArrayProperty->GetInner() || ArrayProperty->GetInner()->GetKind() != DurinCodeGen::EPropertyGenFlags::Object)
		{
			return RejectPropertyEdit(*this, Proposal, EPropertyEditRejection::InvalidMetadata);
		}
		const auto* Inner = static_cast<const FObjectProperty*>(ArrayProperty->GetInner());
		const auto Count = ArrayProperty->Num(Proposal.DraftRootContainer, Proposal.DraftRootArrayIndex);
		const auto Validation = Private::ValidateMaterialOverrideElements(Count, [&](uint64 Index) {
			return Inner->GetObjectPropertyValue(
				ArrayProperty->GetElementPtr(Proposal.DraftRootContainer, Index, Proposal.DraftRootArrayIndex));
		});
		if (!Validation) return RejectEnginePropertyEdit(*this, Proposal, Validation.error());
		return {};
	}

	auto DMeshComponent::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		Super::PostEditChangeProperty(Event);
		if (Event.Origin != EPropertyChangeOrigin::Edit) return;
		if (Event.MemberProperty && Event.MemberProperty->NamePrivate != FName("OverrideMaterials")) return;
		TrimMaterialOverrides();
		if (Event.MemberProperty) MarkRenderStateDirty();
	}
}
