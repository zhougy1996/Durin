#pragma once

#include "CoreMinimal.h"

#include "RendererAPI.h"
#include "IRendererModule.h"
#include "RenderPipelineCreation.h"
#include "RenderResourcePreparation.h"

namespace Durin
{
	// CPU descriptions may require another visit. Accepted native requests are polled by the handle.
	struct FViewResourcePreparation
	{
		std::vector<std::shared_ptr<FPipelineState>>* Requests = nullptr;
		ERenderResourcePreparationState Descriptions = ERenderResourcePreparationState::Ready;

		void Retry()
		{
			if (Descriptions == ERenderResourcePreparationState::Ready)
				Descriptions = ERenderResourcePreparationState::Pending;
		}
		void Fail() { Descriptions = ERenderResourcePreparationState::Failed; }

		void ObserveDraw(ERenderViewResult Draw)
		{
			if (Draw == ERenderViewResult::RendererResourcesPending) Retry();
			else if (Draw != ERenderViewResult::Success) Fail();
		}

		struct FBatch : FRenderPipelinePreparationBatch
		{
			explicit FBatch(FViewResourcePreparation& InOwner)
				: FRenderPipelinePreparationBatch(InOwner.Requests != nullptr), Owner(InOwner) {}
			~FBatch()
			{
				if (Owner.Requests) CollectRequests(*Owner.Requests);
				if (HasResourcePending()) Owner.Retry();
			}
			auto Observe(bool bComplete) -> bool
			{
				if (!bComplete && !HasResourcePending()) Owner.Fail();
				return bComplete;
			}
			auto IsPrecaching() const -> bool { return Owner.Requests != nullptr; }
			auto PrecacheGraphicsPipeline(const FGraphicsPipelineStateInitializer& Pipeline, FName Name) -> bool
			{
				auto Request = PipelineStateCache::PrecacheGraphicsPipelineState(Pipeline, Name);
				if (!Request) return false;
				Add(Request);
				const auto Status = Request->GetState();
				return Status != ERHIPipelineState::Failed && Status != ERHIPipelineState::Canceled;
			}
			// Extra variants contribute to warmup coverage. Only a selected variant can withhold this draw.
			auto PrepareVariant(bool bSelected, auto&& Prepare) -> bool
			{
				if (!bSelected && !IsPrecaching()) return true;
				const bool bReady = Prepare();
				Observe(bReady);
				return !bSelected || bReady;
			}
			FViewResourcePreparation& Owner;
		};
	};

	struct FSceneView;
	struct FSceneViewRect;
	struct FSceneViewRenderOptions;
	struct FRendererQualificationPolicy;
	struct FSceneViewRequirements;
	RENDERER_API auto BuildSceneViewRequirements(const FSceneView& View, const FSceneViewRenderOptions& Options,
		const FRendererQualificationPolicy& Qualification) -> FSceneViewRequirements;
	class FRHICommandListImmediate;
	struct FRHIUniformBufferRange;
} // namespace Durin

namespace Durin::RendererPrivate
{
	auto SetViewportAndScissor(FRHICommandListImmediate& Commands, const FSceneViewRect& Rect) -> void;

	struct FMaterialViewUniform
	{
		FVector4f Parameters{0.0f};
		FVector4f CameraWorldPosition{0.0f};
		FVector4f Viewport{0.0f};
		FVector4f ReciprocalViewport{0.0f};
		FMatrix4f WorldToView{1.0f};
		FMatrix4f ViewToWorld{1.0f};
		FMatrix4f WorldToClip{1.0f};
		FVector4f WorldOriginHigh{0.0f};
		FVector4f WorldOriginLow{0.0f};
	};

	auto PrepareMeshViewUniform(FRHICommandListImmediate& Commands, const FSceneView& View, bool bLighting) -> FRHIUniformBufferRange;
}
