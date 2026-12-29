#include "Rendering/StaticMeshBatchBinding.h"
#include "Components/PropertyEditValidation.h"
#include "Components/StaticMeshComponent.h"
#include "Rendering/SceneInterface.h"

#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"
#include "DObject/DurinPropertyTypes.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "Materials/MaterialInterface.h"
#include "Physics/BodySetup.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshDerivedData.h"
#include "StaticMesh/StaticMeshResources.h"

namespace Durin
{
	DStaticMeshComponent::DStaticMeshComponent(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{}

	auto DStaticMeshComponent::SetStaticMesh(DStaticMesh* InStaticMesh) -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (StaticMesh == InStaticMesh) return;
		StaticMesh = InStaticMesh;
		MarkPackageDirty();
		HandleStaticMeshChanged();
	}

	auto DStaticMeshComponent::GetLocalStreamingBounds() const -> FBox
	{
		// Generation can run before the editor has published an asynchronous mesh build.
		if (StaticMesh && StaticMesh->IsCompiling()) StaticMesh->FinishCompilation();
		return GetLocalBounds();
	}

	auto DStaticMeshComponent::GetStreamingBounds() const -> FBox
	{
		return GetLocalStreamingBounds().TransformBy(GetWorldTransform().ToMatrix());
	}

	auto DStaticMeshComponent::GetLocalBounds() const -> FBox
	{
		const auto* Data = StaticMesh ? StaticMesh->GetRenderData() : nullptr;
		return Data ? Data->LocalBounds : FBox{};
	}

	auto DStaticMeshComponent::GetStaticMesh() const -> DStaticMesh*
	{
		return StaticMesh.Get();
	}

	auto DStaticMeshComponent::HandleStaticMeshChanged() -> void
	{
		if (StaticMesh) StaticMesh->RequestRenderDataAndResources();

		// Retire the borrowed geometry before the previous mesh can release it.
		HandleStaticMeshRenderDataChanged();
		RecreatePhysicsState();
	}

	auto DStaticMeshComponent::GetBodySetup() const -> DBodySetup*
	{
		return StaticMesh ? StaticMesh->EnsureQualifiedBoxBodySetup() : nullptr;
	}

	auto DStaticMeshComponent::PopulateCollisionGeometry(FPhysicsBodyDesc& Desc) const -> bool
	{
		auto* Setup = GetBodySetup();
		return Setup && Setup->PopulateCollisionGeometry(Desc, GetWorldTransform());
	}

	auto DStaticMeshComponent::GetCollisionStateRevision() const -> uint64
	{
		const DBodySetup* Setup = GetBodySetup();
		return Setup ? Setup->GetRevision() : 0;
	}

	auto DStaticMeshComponent::GetMaterialIndex(FName SlotName) const -> std::optional<uint32>
	{
		return StaticMesh ? StaticMesh->GetMaterialIndex(SlotName) : std::nullopt;
	}

	auto DStaticMeshComponent::GetDefaultMaterial(uint32 SlotIndex) const -> DMaterialInterface*
	{
		const auto* Slot = StaticMesh ? StaticMesh->GetMaterialSlot(SlotIndex) : nullptr;
		return Slot ? Slot->DefaultMaterial.Get() : nullptr;
	}

	auto DStaticMeshComponent::GetNumMaterials() const -> uint32
	{
		return StaticMesh != nullptr ? StaticMesh->GetNumMaterialSlots() : 0;
	}

	auto DStaticMeshComponent::PreEditChangeProperty(FPropertyEditProposal& Proposal) -> std::expected<void, FObjectValidationError>
	{
		if (auto Result = Super::PreEditChangeProperty(Proposal); !Result) return Result;
		if (!Proposal.MemberProperty || !Proposal.DraftRootProperty || !Proposal.DraftRootContainer) return {};
		const FName Name = Proposal.MemberProperty->NamePrivate;
		if (Name == FName("StaticMesh"))
		{
			if (Proposal.DraftRootProperty->GetKind() != DurinCodeGen::EPropertyGenFlags::Object)
			{
				return RejectPropertyEdit(*this, Proposal, EPropertyEditRejection::InvalidMetadata);
			}
			DObject* Value = static_cast<const FObjectProperty*>(Proposal.DraftRootProperty)->GetObjectPropertyValue(
				Proposal.DraftRootContainer, Proposal.DraftRootArrayIndex);
			if (Value && !Cast<DStaticMesh>(Value))
			{
				return RejectPropertyEdit(*this, Proposal, EPropertyEditRejection::IncompatibleObject);
			}
			return {};
		}
		return {};
	}

	auto DStaticMeshComponent::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		Super::PostEditChangeProperty(Event);
		if (Event.Origin != EPropertyChangeOrigin::Edit || !Event.MemberProperty) return;
		if (Event.MemberProperty->NamePrivate == FName("StaticMesh")) HandleStaticMeshChanged();
	}

	auto DStaticMeshComponent::CreateSceneProxy() -> std::unique_ptr<FPrimitiveSceneProxy>
	{
		if (StaticMesh == nullptr)
		{
			return nullptr;
		}

		StaticMesh->RequestRenderDataAndResources();
		const FStaticMeshRenderData* RenderData = StaticMesh->GetRenderData();
		if (RenderData == nullptr
			|| RenderData->LODResources.empty()
			|| RenderData->LODResources[0].GetNumIndices() == 0)
		{
			return nullptr;
		}

		return CreateStaticMeshSceneProxy(RenderData, BuildMaterialRenderBindings(RenderData->MaterialSlots.size()));
	}

	auto DStaticMeshComponent::CreateStaticMeshSceneProxy(const FStaticMeshRenderData* RenderData,
		std::vector<FMaterialRenderBinding*> MaterialBindings) -> std::unique_ptr<FPrimitiveSceneProxy>
	{
		return std::make_unique<FStaticMeshSceneProxy>(RenderData, std::move(MaterialBindings));
	}
	auto DStaticMeshComponent::CollectPSOPrecacheData(const FPSOPrecacheParams& Params, FComponentPSOPrecacheParamsList& OutParams) -> void
	{
		if (StaticMesh) CollectMeshPSOPrecacheData(Params, OutParams, FStaticMeshBatchBinding::StaticType());
	}

	auto DStaticMeshComponent::OnRegister() -> void
	{
		if (StaticMesh) StaticMesh->RequestRenderDataAndResources();
		Super::OnRegister();
	}

	auto DStaticMeshComponent::HandleStaticMeshCollisionSourceChanged(EBodySetupChange) -> void
	{
		// Ordinary components consume the published body directly and need no source rebuild.
	}

	auto DStaticMeshComponent::HandleStaticMeshCollisionDataChanged(EBodySetupChange) -> void
	{
		if (IsRegistered()) RecreatePhysicsState();
	}

	auto DStaticMeshComponent::HandleStaticMeshRenderDataChanged() -> void
	{
		if (IsRegistered()) RecreateRenderState();
		else PrecachePSOs();
	}
}
