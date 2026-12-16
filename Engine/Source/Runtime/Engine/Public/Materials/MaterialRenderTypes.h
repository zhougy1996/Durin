#pragma once

#include "CoreMinimal.h"
#include "RHITextureReference.h"
#include "UniformBuffer.h"

#include "Materials/MaterialTypes.h"
#include "Materials/MaterialCompiledLayout.h"
#include "Shader/MaterialShaderIdentity.h"

namespace Durin
{
	class FMaterialShaderMap;
	class FRHICommandListImmediate;

	struct FMaterialRenderValidationDiagnostic
	{
		std::string Message;
	};

	struct FMaterialRenderRepresentationInput
	{
		FByteBuffer UniformPayload;
		std::vector<FRHITextureReferenceRef> Resources;
		std::vector<FMaterialSamplerState> Samplers;
		std::vector<EMaterialTextureFallback> TextureFallbacks;
	};

	// Immutable after construction; no reflected object or raw resource pointer
	// is retained in the published representation.
	class FMaterialRenderRepresentation final
	{
	public:
		ENGINE_API FMaterialRenderRepresentation();
		FMaterialRenderRepresentation(const FMaterialRenderRepresentation&) = default;
		auto operator=(const FMaterialRenderRepresentation&) -> FMaterialRenderRepresentation& = default;

		ENGINE_API static auto TryCreate(
			FMaterialRenderLayout Layout,
			FMaterialRenderRepresentationInput Input,
			FMaterialRenderRepresentation& OutRepresentation,
			FMaterialRenderValidationDiagnostic& OutDiagnostic
		) -> bool;

		ENGINE_API auto GetLayout() const -> const FMaterialRenderLayout&;
		ENGINE_API auto GetUniformPayload() const -> FByteView;
		ENGINE_API auto GetResources() const
			-> std::span<const FRHITextureReferenceRef>;
		ENGINE_API auto GetSamplers() const -> std::span<const FMaterialSamplerState>;
		ENGINE_API auto GetTextureFallbacks() const -> std::span<const EMaterialTextureFallback>;
		ENGINE_API auto GetRecordId() const -> uint64;
		ENGINE_API auto GetContentHash() const -> uint64;

	private:
		FMaterialRenderRepresentation(
			std::shared_ptr<const FMaterialRenderLayout> InLayout,
			FByteBuffer InUniformPayload,
			std::vector<FRHITextureReferenceRef> InResources,
			std::vector<FMaterialSamplerState> InSamplers,
			std::vector<EMaterialTextureFallback> InFallbacks);

		friend class FMaterialRenderRepresentationBuilder;
		static auto TryCreateFromLayout(std::shared_ptr<const FMaterialRenderLayout> Layout,
			FMaterialRenderRepresentationInput Input, FMaterialRenderRepresentation& OutRepresentation,
			FMaterialRenderValidationDiagnostic& OutDiagnostic) -> bool;
		struct FStorage;
		std::shared_ptr<const FStorage> Storage;
	};

	// Compiles GUID-addressed Engine values into one layout's compact payload.
	// GUID lookup is confined to this Engine-side builder; Renderer consumes the
	// resulting representation through offsets and resource indices.
	class FMaterialRenderRepresentationBuilder final
	{
	public:
		ENGINE_API explicit FMaterialRenderRepresentationBuilder(
			const FMaterialRenderRepresentation& Source);

		ENGINE_API explicit FMaterialRenderRepresentationBuilder(const FMaterialRenderLayout& Layout);
		ENGINE_API auto SetParameter(const FMaterialFieldKey& Id, const FMaterialParameterValue& Value) -> bool;

		ENGINE_API auto SetScalar(const FMaterialFieldKey& ParameterId, float Value) -> bool;
		ENGINE_API auto SetVector(const FMaterialFieldKey& ParameterId, const FVector3& Value) -> bool;
		// Vector2 values occupy XY of a 16-byte render slot; authored values remain
		// two-dimensional.
		ENGINE_API auto SetVector4(const FMaterialFieldKey& ParameterId, const FVector4& Value) -> bool;
		ENGINE_API auto SetVector2(const FMaterialFieldKey& ParameterId, const FVector2& Value) -> bool;
		ENGINE_API auto SetTexture(
			const FMaterialFieldKey& ParameterId,
			const FRHITextureReferenceRef& Value,
			FMaterialSamplerState Sampler = {},
			EMaterialTextureFallback Fallback = EMaterialTextureFallback::White
		) -> bool;
		ENGINE_API auto Build(
			FMaterialRenderRepresentation& OutRepresentation,
			FMaterialRenderValidationDiagnostic& OutDiagnostic
		) -> bool;

	private:
		friend class FMaterialRenderProxy;
		explicit FMaterialRenderRepresentationBuilder(std::shared_ptr<const FMaterialRenderLayout> Layout);
		auto WriteBoundParameter(uint32 FieldIndex, const FMaterialParameterValue& Value) -> bool;
		ENGINE_API auto FindField(const FMaterialFieldKey& ParameterId) const
			-> const FMaterialRenderField*;
		ENGINE_API auto RejectField(const FMaterialFieldKey& ParameterId) -> bool;

		std::shared_ptr<const FMaterialRenderLayout> Layout;
		FMaterialRenderRepresentationInput Input;
		bool bInvalid = false;
		FMaterialFieldKey InvalidParameterId;
	};

	ENGINE_API auto MakeErrorMaterialRenderLayout() -> FMaterialRenderLayout;
	ENGINE_API auto ValidateMaterialRenderLayout(
		const FMaterialRenderLayout& Layout,
		FMaterialRenderValidationDiagnostic& OutDiagnostic
	) -> bool;

	struct FMaterialRenderData;
	struct FUniformExpressionCache
	{
		std::shared_ptr<FUniformBuffer> UniformBuffer;
		auto InvalidateUniformExpressionCache() -> void { CachedShaderMap.reset(); CachedRepresentation = 0; }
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
		auto IsUpToDate(const FMaterialRenderData& Data) const -> bool;
		ENGINE_API auto UpdateUniformBuffer(FRHICommandListImmediate& Commands, const FMaterialRenderData& Data,
			std::span<FRHIResource* const> Resources = {}, std::span<const FRHIUniformBufferResource> Members = {}) -> bool;
	private:
		std::shared_ptr<const FMaterialShaderMap> CachedShaderMap;
		uint64 CachedRepresentation = 0;
	};
	struct FMaterialRenderData
	{
		// A proxy publishes its stable cache here. Independent sources own a cache shared by their copies.
		std::shared_ptr<FUniformExpressionCache> UniformExpressionCache = std::make_shared<FUniformExpressionCache>();
		FMaterialRenderRepresentation Representation;
		std::shared_ptr<const FMaterialShaderMap> ShaderMap;
		ENGINE_API auto GetActiveCollections() const -> std::span<const FMaterialParameterCollectionLayout>;
		bool bPending = false;
		ENGINE_API auto IsError() const -> bool;
		auto IsReadyForRendering() const -> bool
		{ return !bPending && Representation.GetLayout().Identity.Version == CompiledMaterialRenderLayoutVersion; }

		FMaterialStaticProperties StaticProperties{
			.ShadingModel = EMaterialShadingModel::Unlit,
			.bTwoSided = true,
			.DepthWritePolicy = EMaterialDepthWritePolicy::Enabled,
		};
	};

	inline auto FUniformExpressionCache::IsUpToDate(const FMaterialRenderData& Data) const -> bool
	{
		return CachedShaderMap && CachedShaderMap == Data.ShaderMap
			&& CachedRepresentation == Data.Representation.GetRecordId() && UniformBuffer && UniformBuffer->GetRHI();
	}

	// Asset- and RHI-independent terminal for invalid whole-material state.
	// The returned immutable data is safe to inspect from the render thread.
	ENGINE_API auto GetErrorMaterialRenderData() -> const FMaterialRenderData&;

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
	ENGINE_API auto ResetMaterialFallbackDiagnosticsForTests() -> void;
}
