#pragma once

#include "Renderers/RendererUniformBufferSlots.h"
#include "CoreMinimal.h"
#include "RendererAPI.h"
#include "RDG/RDGParameters.h"

namespace Durin
{
	struct FSceneView;

	namespace RendererPrivate
	{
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
			FMatrix4f ViewToClip{1.0f};
			FVector4f ClearColor{0.0f};
		};
	}

	struct FViewUniformShaderParameters
	{
		RendererPrivate::FMaterialViewUniform MaterialView;
		FRDGBufferSRVRef WaterData = nullptr;

		static constexpr auto StaticSlot = RendererUniformSlots["View"];
		static constexpr auto GetUniformMembers()
		{
			using P = FViewUniformShaderParameters;
			return std::array{
				RDG_UNIFORM_CONSTANTS(P, MaterialView),
				RDG_MEMBER(P, WaterData)};
		}

		RENDERER_API static auto GetStructMetadata() -> const FShaderParametersMetadata*;
	};

	using FViewUniformBufferRef = TRDGUniformBufferRef<FViewUniformShaderParameters>;

	enum class EMaterialViewMode : uint8 { Scene, Unlit, ShadowDepth };

	auto CreateViewUniformBuffer(FRDGBuilder& Graph, const FSceneView& View, EMaterialViewMode Mode, FRDGBufferSRVRef WaterData) -> FViewUniformBufferRef;
}
