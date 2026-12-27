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
	struct FMaterialInstanceParameterSet;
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

		ENGINE_API auto GetLayout() const -> const FMaterialRenderLayout&;
		ENGINE_API auto GetUniformPayload() const -> FByteView;
		ENGINE_API auto GetResources() const
			-> std::span<const FMaterialRenderTexture>;
		ENGINE_API auto operator==(const FMaterialRenderRepresentation& Other) const -> bool;

	private:
		friend struct FUniformExpressionSet;
		friend struct FUniformExpressionCache;
		auto BindResources(const FUniformExpressionSet& Expressions, const FMaterialInstanceParameterSet& Parameters) -> bool;
		std::shared_ptr<const std::vector<FMaterialRenderTexture>> Resources;
		struct FStorage;
		std::shared_ptr<const FStorage> Storage;
	};

	ENGINE_API auto MakeErrorMaterialRenderLayout() -> FMaterialRenderLayout;

	struct FUniformExpressionCache
	{
		FMaterialRenderRepresentation Representation;
		std::shared_ptr<FUniformBuffer> UniformBuffer;
		ENGINE_API auto Evaluate(const std::shared_ptr<const FMaterialShaderMap>& Map,
			const FMaterialInstanceParameterSet& Parameters) -> bool;
		auto InvalidateUniformExpressionCache() -> void
		{
			bPublished = false;
			Representation = {};
		}
		auto InvalidateResources() -> void
		{
			bPublished = false;
			Representation.Resources.reset();
		}
		auto RequiresNewBuffer(const FMaterialRenderLayout* Layout) const -> bool
		{
			return UniformBuffer && UniformBuffer->GetRHI() && (!Layout || Layout->Identity != PublishedLayout);
		}
		auto ReleaseRHI() -> void
		{
			if (UniformBuffer) UniformBuffer->ReleaseRHI();
			InvalidateUniformExpressionCache();
		}
		auto GetRetainedUniformRange() const -> FRHIUniformBufferRange
		{
			if (!bPublished || !UniformBuffer) return {};
			auto Range = UniformBuffer->GetRange();
			Range.ResourceOwner = UniformBuffer->GetRHI();
			return Range;
		}
		ENGINE_API auto IsEvaluatedFor(const FMaterialShaderMap* Map) const -> bool;
		auto IsUpToDate(const FMaterialShaderMap* Map) const -> bool;
		ENGINE_API auto UpdateUniformBuffer(FRHICommandListImmediate& Commands, const std::shared_ptr<const FMaterialShaderMap>& Map,
			std::span<FRHIResource* const> Resources = {}) -> void;
	private:
		bool bPublished = false;
		FMaterialRenderLayoutIdentity PublishedLayout;
	};
	inline auto FUniformExpressionCache::IsUpToDate(const FMaterialShaderMap* Map) const -> bool
	{
		return bPublished && IsEvaluatedFor(Map)
			&& UniformBuffer && UniformBuffer->GetRHI();
	}
}
