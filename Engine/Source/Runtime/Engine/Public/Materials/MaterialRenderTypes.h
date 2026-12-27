#pragma once

#include "CoreMinimal.h"
#include "RHITextureReference.h"
#include "RHIResources.h"
#include "UniformBuffer.h"

#include "Materials/MaterialTypes.h"
#include "Materials/MaterialCompiledLayout.h"
#include "Shader/MaterialShaderIdentity.h"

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
		auto operator==(const FMaterialRenderTexture&) const -> bool = default;
	};

	// Immutable after construction; no reflected object or raw resource pointer
	// is retained in the published representation.
	class FMaterialRenderRepresentation final
	{
	public:
		ENGINE_API FMaterialRenderRepresentation();
		FMaterialRenderRepresentation(const FMaterialRenderRepresentation&) = default;
		auto operator=(const FMaterialRenderRepresentation&) -> FMaterialRenderRepresentation& = default;

		ENGINE_API auto GetProgram() const -> const FUniformExpressionSet*;
		ENGINE_API auto GetLayout() const -> const FMaterialRenderLayout&;
		ENGINE_API auto GetUniformPayload() const -> FByteView;
		ENGINE_API auto GetResources() const
			-> std::span<const FMaterialRenderTexture>;
		ENGINE_API auto operator==(const FMaterialRenderRepresentation& Other) const -> bool;

	private:
		friend struct FUniformExpressionSet;
		friend struct FUniformExpressionCache;
		auto BindResources(const FMaterialUniformInputs& Parameters) -> void;
		auto HasBindings() const -> bool { return Resources || GetLayout().Resources.empty(); }
		std::shared_ptr<const std::vector<FMaterialRenderTexture>> Resources;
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
		auto InvalidateResources() -> void
		{
			if (!Representation.Resources) return;
			bPublished = false;
			Representation.Resources.reset();
		}
		ENGINE_API void ReleaseIncompatibleBuffer(const FMaterialShaderMap* Map);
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
		ENGINE_API auto IsEvaluatedFor(const FMaterialShaderMap* Map) const -> bool;
		auto IsUpToDate(const FMaterialShaderMap* Map) const -> bool;
		ENGINE_API auto UpdateUniformBuffer(FRHICommandListImmediate& Commands, const std::shared_ptr<const FMaterialShaderMap>& Map,
			std::span<FRHIResource* const> Resources = {}) -> void;
	private:
		auto HasNumericSnapshot(const FMaterialShaderMap* Map) const -> bool;
		FMaterialRenderRepresentation Representation;
		std::weak_ptr<const FMaterialShaderMap> EvaluatedMap;
		std::shared_ptr<FUniformBuffer> UniformBuffer;
		bool bPublished = false;
		FMaterialRenderLayoutIdentity PublishedLayout;
	};
	inline auto FUniformExpressionCache::IsUpToDate(const FMaterialShaderMap* Map) const -> bool
	{
		return bPublished && IsEvaluatedFor(Map)
			&& UniformBuffer && UniformBuffer->GetRHI();
	}
}
