#include "Components/PrimitiveComponent.h"

#include "CoreGlobals.h"
#include "DObject/WeakObjectPtr.h"
#include "DynamicRHI.h"
#include "Engine/Engine.h"
#include "Engine/Actor.h"
#include "Engine/World.h"
#include "IRendererModule.h"
#include "Materials/MaterialInterface.h"
#include "Rendering/SceneInterface.h"
#include "RenderingThread.h"

namespace Durin
{
	namespace
	{
		EComponentPSOPrecacheMode GComponentPSOPrecacheMode = EComponentPSOPrecacheMode::Automatic;
		// Weak owners of automatic requests; woken on global policy or Renderer changes.
		std::unordered_set<FObjectKey> GPrecacheComponentOwners;
		std::unordered_set<FObjectKey> GPendingPrecacheComponents;
		bool GProcessingPrecacheComponents = false;
	}
	auto GetComponentPSOPrecacheMode() -> EComponentPSOPrecacheMode
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		return GComponentPSOPrecacheMode;
	}
	auto SetComponentPSOPrecacheMode(EComponentPSOPrecacheMode Mode) -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (GComponentPSOPrecacheMode == Mode) return;
		GComponentPSOPrecacheMode = Mode;
		GPendingPrecacheComponents.insert(GPrecacheComponentOwners.begin(), GPrecacheComponentOwners.end());
	}
	auto IsComponentPSOPrecachingEnabled() -> bool
	{
		switch (GetComponentPSOPrecacheMode())
		{
		case EComponentPSOPrecacheMode::Enabled: return true;
		case EComponentPSOPrecacheMode::Disabled: return false;
		default:
			// Use the host, not the current world: PIE/preview worlds in an
			// editor host retain the editor policy. Game hosts in editor-capable
			// builds still get the runtime default.
			return GEngine ? GEngine->GetInitialWorldType() == EWorldType::Game : !DURIN_WITH_EDITOR;
		}
	}
	auto DPrimitiveComponent::ResetPSOPrecacheIfDisabled() -> bool
	{
		if (IsComponentPSOPrecachingEnabled()) return false;
		UntrackPSOPrecache();
		if (PSOPrecacheComponentData.IsPSOPrecacheCalled()) PSOPrecacheComponentData.Reset();
		return true;
	}
	auto DPrimitiveComponent::UntrackPSOPrecache() -> void
	{
		const FObjectKey Key(this);
		GPendingPrecacheComponents.erase(Key);
		GPrecacheComponentOwners.erase(Key);
	}
	auto DPrimitiveComponent::GetPendingPSOPrecacheComponentCount() -> size_t { return GPendingPrecacheComponents.size(); }
	auto DPrimitiveComponent::GetPSOPrecacheRenderer() const -> IRendererModule*
	{
		if (auto* Scene = GetRenderScene()) if (auto* Renderer = Scene->GetRendererModule()) return Renderer;
		return GEngine ? GEngine->GetRendererModule() : nullptr;
	}
	auto DPrimitiveComponent::PostLoad() -> void
	{
		Super::PostLoad();
		PrecachePSOs();
	}
	auto DPrimitiveComponent::CollectPSOPrecacheData(const FPSOPrecacheParams&, FComponentPSOPrecacheParamsList&) -> void {}
	auto DPrimitiveComponent::PrecachePSOs() -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (IsTemplateObject() || IsPendingKill() || bProcessingPSOPrecache) return;
		if (ResetPSOPrecacheIfDisabled()) return;
		bProcessingPSOPrecache = true;
		struct FScope { bool& Flag; ~FScope() { Flag = false; } } Scope{bProcessingPSOPrecache};
		const FObjectKey Owner(this);
		PSOPrecacheComponentData.Reset();
		const auto* Scene = GetRenderScene();
		const auto Quality = Scene ? Scene->GetMaterialQuality() : GetMaterialQualityLevel();
		const auto FeatureLevel = Scene ? Scene->GetFeatureLevel() : FSceneInterface::GetDefaultFeatureLevel();
		FComponentPSOPrecacheParamsList Params;
		FPSOPrecacheParams PrecacheParams;
		SetupPrecachePSOParams(PrecacheParams);
		CollectPSOPrecacheData(PrecacheParams, Params);
		if (Params.empty()) UntrackPSOPrecache();
		else GPrecacheComponentOwners.insert(Owner);
		std::vector<FMaterialPSOPrecacheRequestID> Requests;
		auto* Renderer = GetPSOPrecacheRenderer();
		if (Renderer && GDynamicRHI && GDynamicRHI->RHIGetCapabilities())
			for (const auto& Param : Params)
				if (Param.MaterialInterface)
					Param.MaterialInterface->PrecachePSOs(*Renderer, FeatureLevel, Param.VertexFactoryDataList,
						Param.PSOPrecacheParams, Param.Priority, Requests, Quality);
		PSOPrecacheComponentData.SetRequests(std::move(Requests),
			PSOPrecacheProxyCreationStrategy == EPSOPrecacheProxyCreationStrategy::AlwaysCreate ? FObjectKey{} : Owner);
	}

	auto DPrimitiveComponent::CheckPSOPrecachingAndBoostPriority(EPSOPrecachePriority Priority) -> bool
	{
		if (ResetPSOPrecacheIfDisabled()) return false;
		if (!PSOPrecacheComponentData.IsPSOPrecacheCalled()) PrecachePSOs();
		return PSOPrecacheComponentData.CheckPSOPrecachingAndBoostPriority(Priority);
	}
	auto DPrimitiveComponent::IsPSOPrecacheReadyForProxyCreation() -> bool
	{
		const bool bVisible = IsVisible() && (!GetOwner() || !GetOwner()->IsHidden());
		const bool Pending = CheckPSOPrecachingAndBoostPriority(bVisible ? EPSOPrecachePriority::Highest : EPSOPrecachePriority::High);
		return !Pending || PSOPrecacheProxyCreationStrategy == EPSOPrecacheProxyCreationStrategy::AlwaysCreate;
	}
	auto DPrimitiveComponent::SetPSOPrecacheProxyCreationStrategy(EPSOPrecacheProxyCreationStrategy Strategy) -> void
	{
		if (PSOPrecacheProxyCreationStrategy == Strategy) return;
		PSOPrecacheProxyCreationStrategy = Strategy;
		RecreateRenderState();
	}
	auto DPrimitiveComponent::ProcessPSOPrecacheRequests(DWorld* World) -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (GProcessingPrecacheComponents) return;
		GProcessingPrecacheComponents = true;
		struct FScope { ~FScope() { GProcessingPrecacheComponents = false; } } Scope;
		if (FMaterialPSORequestManager::Get().TakeCompletions(GPendingPrecacheComponents))
		{
			// Only renderer-wide changes need to revisit dormant owners.
			const auto Owners = GPrecacheComponentOwners;
			for (const auto& Key : Owners)
			{
				if (auto* Component = Cast<DPrimitiveComponent>(FWeakObjectPtr(Key).Get()))
					Component->MarkRenderStateDirty();
				else GPrecacheComponentOwners.erase(Key);
			}
		}
		const auto Components = std::exchange(GPendingPrecacheComponents, {});
		for (const auto& Key : Components)
		{
			const FWeakObjectPtr Weak(Key);
			auto* Component = Cast<DPrimitiveComponent>(Weak.Get());
			if (!Component || Component->IsPendingKill()) { GPrecacheComponentOwners.erase(Key); continue; }
			if (World && Component->GetPhysicsWorld() && Component->GetPhysicsWorld() != World)
			{ GPendingPrecacheComponents.insert(Key); continue; }
			// Pending recreation will collect the final material set at publication.
			if (auto* Scene = Component->GetRenderScene();
				Scene && Scene->GetWorld()->PendingRenderStateUpdates.contains(Component)) continue;
			if (Component->IsRegistered() && !Component->SceneProxy)
				Component->CreateRenderState();
			else
				Component->ResetPSOPrecacheIfDisabled();
		}
	}

}
