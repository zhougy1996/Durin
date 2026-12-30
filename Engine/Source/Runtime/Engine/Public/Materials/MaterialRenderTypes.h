#pragma once

#include "CoreMinimal.h"
#include "RHITextureReference.h"
#include "RHIResources.h"
#include "UniformBuffer.h"

#include "Materials/MaterialParameterTypes.h"
#include "Materials/MaterialCompiledLayout.h"

namespace Durin
{
	class FMaterialShaderMap;
	struct FMaterialUniformInputs;
	struct FUniformExpressionSet;
	class FRHICommandListImmediate;

	struct FMaterialRenderTexture
	{
		FRHITextureReferenceRef Reference;
		TRefCountPtr<FRHISampler> Sampler;
		EMaterialTextureDimension Dimension = EMaterialTextureDimension::Texture2D;
		EMaterialTextureFallback Fallback = EMaterialTextureFallback::White;
	};

	// Immutable after construction; no reflected object or raw resource pointer
	// is retained in the published representation.
	class FMaterialRenderRepresentation final
	{
	public:
		ENGINE_API FMaterialRenderRepresentation();
		FMaterialRenderRepresentation(const FMaterialRenderRepresentation&) = default;
		auto operator=(const FMaterialRenderRepresentation&) -> FMaterialRenderRepresentation& = default;

		ENGINE_API auto GetLayout() const -> const FMaterialRenderLayout&;
		ENGINE_API auto GetUniformPayload() const -> FByteView;
		ENGINE_API auto GetResources() const
			-> std::span<const FMaterialRenderTexture>;

	private:
		friend struct FUniformExpressionSet;
		struct FStorage;
		std::shared_ptr<const FStorage> Storage;
	};

	struct FUniformExpressionCache
	{
		auto GetRepresentation() const -> const FMaterialRenderRepresentation& { return Representation; }
		ENGINE_API auto Evaluate(const std::shared_ptr<const FMaterialShaderMap>& Map,
			const FMaterialUniformInputs& Parameters) -> bool;
		auto InvalidateUniformExpressionCache() -> void
		{
			bPublished = false;
			EvaluatedMap.reset();
			Representation = {};
		}
		auto ReleaseRHI() -> void
		{
			if (UniformBuffer) UniformBuffer->ReleaseRHI();
			InvalidateUniformExpressionCache();
		}
		auto GetRetainedUniformRange(const FMaterialShaderMap* Map) const -> FRHIUniformBufferRange
		{
			if (!IsUpToDate(Map)) return {};
			auto Range = UniformBuffer->GetRange();
			Range.ResourceOwner = UniformBuffer->GetRHI();
			return Range;
		}
		auto IsUpToDate(const FMaterialShaderMap* Map) const -> bool;
		ENGINE_API auto UpdateUniformBuffer(FRHICommandListImmediate& Commands, const std::shared_ptr<const FMaterialShaderMap>& Map,
			std::span<FRHIResource* const> Resources = {}) -> void;
	private:
		friend class FMaterialRenderProxy;
		ENGINE_API auto IsEvaluatedFor(const FMaterialShaderMap* Map) const -> bool;
		FMaterialRenderRepresentation Representation;
		std::weak_ptr<const FMaterialShaderMap> EvaluatedMap;
		std::shared_ptr<FUniformBuffer> UniformBuffer;
		bool bPublished = false;
	};
	inline auto FUniformExpressionCache::IsUpToDate(const FMaterialShaderMap* Map) const -> bool
	{
		return bPublished && IsEvaluatedFor(Map)
			&& UniformBuffer && UniformBuffer->GetRHI();
	}
}
