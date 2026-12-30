#include "Components/PrimitiveComponent.h"

#include "CoreGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/DObjectArray.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Materials/MaterialInterface.h"
#include "Rendering/SceneInterface.h"
#include "RenderingThread.h"

namespace Durin
{
	auto IsComponentPSOPrecachingEnabled() -> bool
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		// PIE and previews in an editor host retain the editor policy.
		return GEngine ? GEngine->GetInitialWorldType() == EWorldType::Game : !DURIN_WITH_EDITOR;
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
		if (!IsComponentPSOPrecachingEnabled()) return;
		bProcessingPSOPrecache = true;
		struct FScope { bool& Flag; ~FScope() { Flag = false; } } Scope{bProcessingPSOPrecache};
		PSOPrecacheComponentData.Reset();
		const auto* Scene = GetRenderScene();
		const auto FeatureLevel = Scene ? Scene->GetFeatureLevel() : FSceneInterface::GetDefaultFeatureLevel();
		FComponentPSOPrecacheParamsList Params;
		FPSOPrecacheParams PrecacheParams;
		SetupPrecachePSOParams(PrecacheParams);
		CollectPSOPrecacheData(PrecacheParams, Params);
		std::vector<FMaterialPSOPrecacheRequestID> Requests;
		std::vector<Tasks::FTask> CompileEvents;
		for (const auto& Param : Params)
			if (Param.MaterialInterface)
			{
				auto Events = Param.MaterialInterface->PrecachePSOs(FeatureLevel, Param.VertexFactoryDataList,
					Param.PSOPrecacheParams, Param.Priority, Requests);
				CompileEvents.append_range(std::move(Events) | std::views::as_rvalue);
			}
		// Registration recollects PostLoad work for the actual scene.
		const bool Wait = !SceneProxy && IsRegistered() && PSOPrecacheProxyCreationStrategy == EPSOPrecacheProxyCreationStrategy::DelayUntilPSOPrecached;
		PSOPrecacheComponentData.SetRequests(std::move(Requests), CompileEvents, Wait ? this : nullptr);
	}

	void DPrimitiveComponent::RefreshMaterialPSOs()
	{
		if (bProcessingPSOPrecache || !IsRegistered() || IsPendingKill()) return;
		auto* Scene = GetRenderScene();
		auto* World = Scene ? Scene->GetWorld() : nullptr;
		if (!World || !World->IsLive() || World->PendingRenderStateUpdates.contains(this)) return;

		// Replacing a pending set cancels its wake-up. An empty or resident set has no callback.
		const bool Withheld = !SceneProxy && IsPSOPrecaching();
		if (Withheld && (IsGarbageCollecting() || GDObjectArray.IsReconstructingObjects()))
		{
			// Creation must wait for the next World publication boundary.
			World->PendingRenderStateUpdates.insert(this);
			return;
		}
		PrecachePSOs();
		if (Withheld) CreateRenderState();
	}

	auto DPrimitiveComponent::CheckPSOPrecachingAndBoostPriority(EPSOPrecachePriority Priority) -> bool
	{
		if (!IsComponentPSOPrecachingEnabled()) return false;
		if (!PSOPrecacheComponentData.IsPSOPrecacheCalled()) PrecachePSOs();
		return PSOPrecacheComponentData.CheckPSOPrecachingAndBoostPriority(Priority);
	}
	auto DPrimitiveComponent::IsPSOPrecacheReadyForProxyCreation() -> bool
	{
		const auto Priority = ShouldRender() ? EPSOPrecachePriority::Highest : EPSOPrecachePriority::High;
		const bool Pending = CheckPSOPrecachingAndBoostPriority(Priority);
		return !Pending || PSOPrecacheProxyCreationStrategy == EPSOPrecacheProxyCreationStrategy::AlwaysCreate;
	}
	auto DPrimitiveComponent::SetPSOPrecacheProxyCreationStrategy(EPSOPrecacheProxyCreationStrategy Strategy) -> void
	{
		if (PSOPrecacheProxyCreationStrategy == Strategy) return;
		PSOPrecacheProxyCreationStrategy = Strategy;
		RecreateRenderState();
	}
	auto DPrimitiveComponent::OnPSOPrecacheFinished() -> void
	{
		if (IsPendingKill() || !IsRegistered() || SceneProxy) return;
		auto* Scene = GetRenderScene();
		auto* World = Scene ? Scene->GetWorld() : nullptr;
		if (!World || !World->IsLive() || World->PendingRenderStateUpdates.contains(this)) return;
		// A queued structural update owns replacement. Resume only the withheld proxy.
		CreateRenderState();
	}
}
