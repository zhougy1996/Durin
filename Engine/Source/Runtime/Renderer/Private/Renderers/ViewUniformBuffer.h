#pragma once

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
		RENDERER_API static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*;
	};

	using FViewUniformBufferRef = TRDGUniformBufferRef<FViewUniformShaderParameters>;

	template<typename P, typename T>
	auto MakeViewUniformMetadata(const char* Name, uint32 Offset)
	{
		static_assert(std::is_same_v<T, FViewUniformBufferRef>);
		return WithRDGShaderBinding(MakeRDGUniformBufferMetadata<FViewUniformShaderParameters>(Name, Offset),
			ERHIBindingType::UniformBufferDynamic);
	}

	enum class EMaterialViewMode : uint8 { Scene, Unlit, ShadowDepth };

	auto CreateViewUniformBuffer(FRDGBuilder& Graph, const FSceneView& View, EMaterialViewMode Mode, FRDGBufferSRVRef WaterData) -> FViewUniformBufferRef;
}
