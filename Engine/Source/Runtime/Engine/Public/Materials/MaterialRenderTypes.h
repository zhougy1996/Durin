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
		ENGINE_API auto GetRecordId() const -> uint64;

	private:
		friend struct FUniformExpressionSet;
		struct FStorage;
		std::shared_ptr<const FStorage> Storage;
	};

	ENGINE_API auto MakeErrorMaterialRenderLayout() -> FMaterialRenderLayout;

	struct FUniformExpressionCache
	{
		FMaterialRenderRepresentation Representation;
		std::shared_ptr<FUniformBuffer> UniformBuffer;
		auto InvalidateUniformExpressionCache() -> void { CachedShaderMap.reset(); Representation = {}; }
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
			if (!UniformBuffer) return {};
			auto Range = UniformBuffer->GetRange();
			Range.ResourceOwner = UniformBuffer->GetRHI();
			return Range;
		}
		auto IsEvaluatedFor(const FMaterialRenderLayout& Layout) const -> bool
		{
			return &Representation.GetLayout() == &Layout;
		}
		auto IsUpToDate(const FMaterialShaderMap* Map) const -> bool;
		ENGINE_API auto UpdateUniformBuffer(FRHICommandListImmediate& Commands, const std::shared_ptr<const FMaterialShaderMap>& Map,
			std::span<FRHIResource* const> Resources = {}) -> void;
	private:
		std::shared_ptr<const FMaterialShaderMap> CachedShaderMap;
		FMaterialRenderLayoutIdentity PublishedLayout;
	};
	inline auto FUniformExpressionCache::IsUpToDate(const FMaterialShaderMap* Map) const -> bool
	{
		return CachedShaderMap && CachedShaderMap.get() == Map
			&& UniformBuffer && UniformBuffer->GetRHI();
	}

	enum class EMaterialFallbackReason : uint8
	{
		UnassignedDefault,
		DefaultAssetUnavailable,
		MaterialDataInvalid,
		UnsupportedLayout,
		MissingProxy,
		Count,
	};

	struct FMaterialFallbackDiagnosticsSnapshot
	{
		std::array<uint64, static_cast<size_t>(EMaterialFallbackReason::Count)>
			Counts{};

		auto Get(EMaterialFallbackReason Reason) const -> uint64
		{
			return Counts[static_cast<size_t>(Reason)];
		}
	};

	ENGINE_API auto RecordMaterialFallbackReason(
		EMaterialFallbackReason Reason) -> void;
	ENGINE_API auto GetMaterialFallbackDiagnosticsSnapshot()
		-> FMaterialFallbackDiagnosticsSnapshot;
}
