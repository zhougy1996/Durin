#pragma once

#include "CoreMinimal.h"
#include "RHITransition.h"
#include "RHIContext.h"

#include "RHIResources.h"
#include "RHIShaderParameters.h"

namespace Durin { class FValidationContext; class FDynamicRHI; class FValidationRHI; }

namespace Durin::RHIValidation
{
	RHI_API auto CreateDevice(std::unique_ptr<FDynamicRHI> Native) -> std::unique_ptr<FDynamicRHI>;

	// Default and physical queues are confined to one device or executor.
	class FContextScope
	{
	public:
		FContextScope() = default;
		FContextScope(const FContextScope&) = delete;
		FContextScope& operator=(const FContextScope&) = delete;
		RHI_API auto Get(IRHICommandContext* Native) -> IRHICommandContext*;
#if ENABLE_RHI_VALIDATION
	private:
		friend class Durin::FValidationRHI;
		friend class Durin::FValidationContext;
		FTracker Tracker;
		std::unique_ptr<IRHICommandSubmission> Submission;
		std::vector<std::unique_ptr<IRHICommandContext>> Contexts;
#endif
	};

#if ENABLE_RHI_VALIDATION
	template<typename... Args>
	[[noreturn]] void ReportValidationFailure(std::string_view Expression, std::source_location Location,
		std::format_string<Args...> Format, Args&&... Arguments) noexcept
	{
		::Durin::Private::ReportFormattedAssertionFailure(Expression, Location, Format, std::forward<Args>(Arguments)...);
	}

	#define RHI_VALIDATION_CHECK(Expression) RHI_VALIDATION_CHECKF(Expression, "{}", #Expression)
	#define RHI_VALIDATION_CHECKF(Expression, ...) \
		do { \
			if (!(Expression)) \
				::Durin::RHIValidation::ReportValidationFailure("RHI validation: " #Expression, std::source_location::current(), __VA_ARGS__); \
		} while (false)

	RHI_API auto CheckTransition(const FRHITransitionInfo& Info, ERHIPipeline Pipelines = ERHIPipeline::None) -> std::expected<void, std::string>;
	RHI_API void SetAccess(const FRHIResourceRange& Resource, ERHIAccess Access, ERHIPipeline Pipeline = ERHIPipeline::Graphics);
	RHI_API void Commit(const FRHITransitionInfo& Info, ERHIPipeline Pipeline = ERHIPipeline::Graphics);
	RHI_API void BeginSplit(std::span<const FRHITransitionInfo> Infos);
	RHI_API void EndSplit(std::span<const FRHITransitionInfo> Infos);
#else
	#define RHI_VALIDATION_CHECK(Expression) ((void)0)
	#define RHI_VALIDATION_CHECKF(Expression, ...) ((void)0)

	inline auto CheckTransition(const FRHITransitionInfo&, ERHIPipeline = ERHIPipeline::None)
		-> std::expected<void, std::string> { return {}; }
	inline void SetAccess(const FRHIResourceRange&, ERHIAccess, ERHIPipeline = ERHIPipeline::Graphics) {}
	inline void Commit(const FRHITransitionInfo&, ERHIPipeline = ERHIPipeline::Graphics) {}
	inline void BeginSplit(std::span<const FRHITransitionInfo>) {}
	inline void EndSplit(std::span<const FRHITransitionInfo>) {}
#endif

	// The containing state identifies the generation. Never keep a borrowed
	// resource pointer between the begin and end of a split.
	struct FPendingSplit
	{
		uint64 Offset, Size;
		FRHITextureSubresourceRange Range;
		ERHIAccess Before, After;
		bool bDiscardContents;
		bool Overlaps(uint64 Start, uint64 Length) const;
		bool Overlaps(const FRHITextureSubresourceRange& Other) const;
		auto operator==(const FPendingSplit&) const -> bool = default;
	};

	// Value-only range algorithms are also used independently by conformance tests.
	class RHI_API FBufferState
	{
	public:
		std::vector<FPendingSplit> PendingSplits;
		struct FInterval
		{
			uint64 Offset = 0;
			uint64 Size = 0;
			ERHIAccess Access = ERHIAccess::None;
			ERHIPipeline Pipelines = ERHIPipeline::Graphics;

			auto operator==(const FInterval&) const -> bool = default;
		};

		explicit FBufferState(uint64 Size);

		auto Validate(uint64 Offset, uint64 Size, ERHIAccess Expected, ERHIAccess& OutTracked,
			EAccessCheck Mode = EAccessCheck::Exact, ERHIPipeline Pipelines = ERHIPipeline::None) const -> bool;
		auto Apply(uint64 Offset, uint64 Size, ERHIAccess Access, ERHIPipeline Pipelines = ERHIPipeline::Graphics) -> void;
		auto GetIntervals() const -> const std::vector<FInterval>& { return Intervals; }
	private:
		static void Update(std::vector<FInterval>& Ranges, uint64 Offset, uint64 Size, ERHIAccess Access, ERHIPipeline Pipelines);
		std::vector<FInterval> Intervals;
	};

	class RHI_API FTextureState
	{
	public:
		std::vector<FPendingSplit> PendingSplits;
		FTextureState(uint32 NumMips, uint32 NumLayers);
		bool Contains(const FRHITextureSubresourceRange& Range) const
		{
			return Range.Aspects != ERHITextureAspect::None && Range.NumMips && Range.NumArrayLayers
				&& Range.FirstMip < MipCount && Range.NumMips <= MipCount - Range.FirstMip
				&& Range.FirstArrayLayer < LayerCount && Range.NumArrayLayers <= LayerCount - Range.FirstArrayLayer;
		}

		auto Validate(const FRHITextureSubresourceRange& Range, ERHIAccess Expected,
			ERHIAccess& OutTracked,
			EAccessCheck Mode = EAccessCheck::Exact, ERHIPipeline Pipelines = ERHIPipeline::None) const -> bool;
		auto Apply(const FRHITextureSubresourceRange& Range, ERHIAccess Access, ERHIPipeline Pipelines = ERHIPipeline::Graphics) -> void;
		auto Get(ERHITextureAspect Aspect, uint32 Mip, uint32 Layer) const -> ERHIAccess;
	private:
		auto GetIndex(ERHITextureAspect Aspect, uint32 Mip, uint32 Layer) const -> size_t;
		uint32 MipCount, LayerCount;
		std::vector<FRHITrackedAccess> States;
	};
}

namespace Durin
{
	// Detailed validation belongs to RHI implementations and conformance fixtures.
	enum class ERHITextureCreateError : uint8
	{
		EmptyExtent,
		EmptyDepth,
		EmptyArray,
		EmptyMips,
		EmptySamples,
		UnknownFormat,
		InvalidSampleCount,
		Invalid2DDepth,
		Invalid2DArraySize,
		InvalidArrayDepth,
		InvalidVolumeArraySize,
		MultisampledVolume,
		UnsupportedVolumeUsage,
		InvalidVolumeFormat,
		NonSquareCube,
		InvalidCubeLayers,
		InvalidCubeDepth,
		NonSquareCubeArray,
		InvalidCubeArrayDepth,
		InvalidCubeArrayLayers,
		InvalidDimension,
		TooManyMips,
		MultisampledMips,
		MultisampledDimension,
		ConflictingDepthUsage,
		MultisampledUsage,
		TooManySubresources,
	};

	RHI_API auto ToString(ERHITextureCreateError Error) -> std::string_view;

	enum class ERHITextureUploadError : uint8
	{
		MipOutOfBounds,
		LayerOutOfBounds,
		NegativeOffset,
		EmptyExtent,
		BoxOutOfBounds,
		InvalidBlockLayout,
		OffsetAlignment,
		ExtentAlignment,
		InsufficientPitch,
	};

	RHI_API auto ToString(ERHITextureUploadError Error) -> std::string_view;

	enum class ERHIVolumeUploadError : uint8
	{
		InvalidDimension,
		MipOutOfBounds,
		NegativeOffset,
		EmptyExtent,
		BoxOutOfBounds,
		InvalidBlockLayout,
		OffsetAlignment,
		ExtentAlignment,
		InsufficientRowPitch,
		RowOffsetOverflow,
		InsufficientDepthPitch,
		FootprintOverflow,
	};

	RHI_API auto ToString(ERHIVolumeUploadError Error) -> std::string_view;

	// Validates the backend-neutral constraints required before creating a texture.
	RHI_API auto ValidateTextureCreateDesc(const FRHITextureCreateDesc& CreateDesc) -> std::expected<void, ERHITextureCreateError>;

	// Validates one two-dimensional mip/slice upload, including block-compressed alignment constraints.
	RHI_API auto ValidateTexture2DUpdate(
		const FRHITextureDesc& TextureDesc,
		uint32 MipIndex,
		uint32 ArraySlice,
		const FUpdateTextureRegion2D& UpdateRegion,
		uint32 SourcePitch) -> std::expected<void, ERHITextureUploadError>;

	// Validates one volume-mip upload, including row/depth pitches and block geometry.
	RHI_API auto ValidateTexture3DUpdate(
		const FRHITextureDesc& TextureDesc,
		uint32 MipIndex,
		const FUpdateTextureRegion3D& UpdateRegion,
		uint32 SourceRowPitch,
		uint32 SourceDepthPitch) -> std::expected<void, ERHIVolumeUploadError>;


	enum class ERHIBufferTransitionError : uint8
	{
		NullResource,
		InvalidResourceType,
		EmptyRange,
		RangeOutOfBounds,
		InvalidAccess,
		IncompatibleUsage,
		OverlappingRanges,
	};

	RHI_API auto ToString(ERHIBufferTransitionError Error) -> std::string_view;

	enum class ERHITextureTransitionError : uint8
	{
		NullResource,
		InvalidResourceType,
		EmptyAspects,
		UnsupportedAspects,
		EmptyRange,
		MipOutOfBounds,
		LayerOutOfBounds,
		IndeterminateLayout,
		InvalidAccess,
		IncompatibleUsage,
		IncompatibleAspects,
		OverlappingRanges,
	};

	RHI_API auto ToString(ERHITextureTransitionError Error) -> std::string_view;

	struct FRHIBufferTransitionError
	{
		ERHIBufferTransitionError Code;
		std::optional<uint32> Index;
		std::optional<uint32> OtherIndex;
	};

	RHI_API auto ToString(const FRHIBufferTransitionError& Error) -> std::string;

	struct FRHITextureTransitionError
	{
		ERHITextureTransitionError Code;
		std::optional<uint32> Index;
		std::optional<uint32> OtherIndex;
	};

	RHI_API auto ToString(const FRHITextureTransitionError& Error) -> std::string;

	RHI_API auto ValidateTransitions(std::span<const FRHITransitionInfo> Infos) -> std::expected<void, std::string>;
	RHI_API auto ValidateTrackedAccess(std::span<const FRHITrackedAccessInfo> Infos) -> std::expected<void, std::string>;
	RHI_API auto ValidateBufferTransition(const FRHITransitionInfo& Transition) -> std::expected<void, ERHIBufferTransitionError>;
	RHI_API auto ValidateTextureTransition(const FRHITransitionInfo& Transition) -> std::expected<void, ERHITextureTransitionError>;
	RHI_API auto ValidateBufferTransitions(std::span<const FRHITransitionInfo> Transitions) -> std::expected<void, FRHIBufferTransitionError>;
	RHI_API auto ValidateTextureTransitions(std::span<const FRHITransitionInfo> Transitions) -> std::expected<void, FRHITextureTransitionError>;


	enum class ERHIIndirectCommandError : uint8
	{
		NullBuffer,
		MissingIndirectUsage,
		MisalignedOffset,
		RangeOutOfBounds,
		Unsupported,
	};

	RHI_API auto ToString(ERHIIndirectCommandError Error) -> std::string_view;
	RHI_API auto ValidateIndirectArgumentBuffer(const FRHIBuffer* Buffer,
		uint64 Offset, uint32 RecordSize, bool bSupported)
		-> std::expected<void, ERHIIndirectCommandError>;


	enum class ERHIBufferViewError : uint8
	{
		NullParent,
		InvalidParentType,
		EmptyRange,
		RangeOutOfBounds,
		UniformFormat,
		UniformUsage,
		UniformAlignment,
		StructuredFormat,
		StructuredUsage,
		StructuredAlignment,
		ByteAddressFormat,
		ByteAddressUsage,
		ByteAddressAlignment,
		FormattedUsage,
		InvalidFormattedFormat,
		FormattedAlignment,
		InvalidType,
	};

	RHI_API auto ToString(ERHIBufferViewError Error) -> std::string_view;

	enum class ERHITextureViewError : uint8
	{
		NullParent,
		InvalidParentType,
		FormatMismatch,
		EmptyAspects,
		UnsupportedAspects,
		EmptyRange,
		MipOutOfBounds,
		LayerOutOfBounds,
		InvalidCubeRange,
		InvalidVolumeRange,
		Invalid2DRange,
		InvalidArrayParent,
		UnsupportedDimension,
		SampledUsage,
		StorageUsage,
		InvalidStorageRange,
		ColorAttachmentUsage,
		InvalidColorAttachmentRange,
		DepthAttachmentUsage,
		InvalidDepthAttachmentRange,
		TransferSourceUsage,
		TransferDestinationUsage,
		InvalidUsage,
	};

	RHI_API auto ToString(ERHITextureViewError Error) -> std::string_view;

	RHI_API auto ValidateBufferViewDesc(
		const FRHIBuffer* Buffer,
		const FRHIBufferViewDesc& Desc) -> std::expected<void, ERHIBufferViewError>;
	RHI_API auto ValidateBufferViewDesc(
		const FRHIBufferDesc& Buffer,
		const FRHIBufferViewDesc& Desc) -> std::expected<void, ERHIBufferViewError>;
	RHI_API auto ValidateTextureViewDesc(
		const FRHITexture* Texture,
		const FRHITextureViewDesc& Desc) -> std::expected<void, ERHITextureViewError>;


	enum class ERHITextureCopyRegionError : uint8
	{
		UnsupportedAspect,
		UnsupportedDepthStencil,
		MipOutOfBounds,
		LayerOutOfBounds,
		NegativeOffset,
		EmptyExtent,
		UnsupportedDimension,
		InvalidVolumeLayer,
		Invalid2DDepth,
		BoxOutOfBounds,
		InvalidBlockLayout,
		BlockAlignment,
	};

	RHI_API auto ToString(ERHITextureCopyRegionError Error) -> std::string_view;

	enum class ERHICopyFootprintError : uint8
	{
		InvalidBlockLayout,
		LayoutTooSmall,
		BlockAlignment,
		OffsetAlignment,
		ImagePitchOverflow,
		FootprintOverflow,
		EmptyFootprint,
	};

	RHI_API auto ToString(ERHICopyFootprintError Error) -> std::string_view;

	enum class ERHIBufferCopyError : uint8
	{
		NullResource,
		SourceUsage,
		DestinationUsage,
		EmptyRange,
		SourceOutOfBounds,
		DestinationOutOfBounds,
		OverlappingDestinations,
		AliasedRanges,
	};

	RHI_API auto ToString(ERHIBufferCopyError Error) -> std::string_view;

	enum class ERHIBufferTextureCopyError : uint8
	{
		NullResource,
		MultisampledTexture,
		BufferSourceUsage,
		TextureDestinationUsage,
		TextureSourceUsage,
		BufferDestinationUsage,
		BufferOutOfBounds,
		OverlappingBufferDestinations,
		OverlappingTextureDestinations,
	};

	RHI_API auto ToString(ERHIBufferTextureCopyError Error) -> std::string_view;

	enum class ERHITextureCopyError : uint8
	{
		NullResource,
		SourceUsage,
		DestinationUsage,
		FormatMismatch,
		MultisampledTexture,
		AspectMismatch,
		OverlappingDestinations,
		AliasedRegions,
	};

	RHI_API auto ToString(ERHITextureCopyError Error) -> std::string_view;

	struct FRHIBufferCopyError
	{
		ERHIBufferCopyError Code;
		std::optional<uint32> Index;
		std::optional<uint32> OtherIndex;
	};

	RHI_API auto ToString(const FRHIBufferCopyError& Error) -> std::string;

	struct FRHIBufferTextureCopyError
	{
		using FCode = std::variant<ERHIBufferTextureCopyError, ERHITextureCopyRegionError, ERHICopyFootprintError>;
		FCode Code;
		std::optional<uint32> Index;
	};

	RHI_API auto ToString(const FRHIBufferTextureCopyError& Error) -> std::string;

	struct FRHITextureCopyError
	{
		using FCode = std::variant<ERHITextureCopyError, ERHITextureCopyRegionError>;
		FCode Code;
		std::optional<uint32> Index;
	};

	RHI_API auto ToString(const FRHITextureCopyError& Error) -> std::string;

	RHI_API auto ValidateBufferCopies(FRHIBuffer* Source, FRHIBuffer* Destination,
		std::span<const FRHIBufferCopyRegion> Regions) -> std::expected<void, FRHIBufferCopyError>;
	RHI_API auto ValidateBufferToTextureCopies(FRHIBuffer* Source, FRHITexture* Destination,
		std::span<const FRHIBufferTextureCopyRegion> Regions) -> std::expected<void, FRHIBufferTextureCopyError>;
	RHI_API auto ValidateTextureToBufferCopies(FRHITexture* Source, FRHIBuffer* Destination,
		std::span<const FRHIBufferTextureCopyRegion> Regions) -> std::expected<void, FRHIBufferTextureCopyError>;
	RHI_API auto ValidateTextureCopies(FRHITexture* Source, FRHITexture* Destination,
		std::span<const FRHITextureCopyRegion> Regions) -> std::expected<void, FRHITextureCopyError>;
	RHI_API auto GetBufferTextureCopyFootprint(const FRHITexture& Texture,
		const FRHIBufferTextureCopyRegion& Region) -> std::expected<uint64, ERHICopyFootprintError>;


	enum class ERHIShaderBindingError : uint8
	{
		InvalidStage,
		SetOutOfRange,
		IncompatibleBinding,
		MissingBinding,
		UnexpectedBinding,
		NullResource,
		TypeMismatch,
		ArrayElementOutOfRange,
		StageMismatch,
	};

	RHI_API auto ToString(ERHIShaderBindingError Error) -> std::string_view;

	struct FRHIShaderBindingError
	{
		ERHIShaderBindingError Code;
		std::optional<uint32> Index;
		std::optional<uint32> SetIndex;
		std::optional<uint32> BindingIndex;
		std::optional<uint32> ArrayElement;
		std::optional<ERHIBindingType> ExpectedBindingType;
		std::optional<ERHIBindingType> ActualBindingType;
	};

	RHI_API auto ToString(const FRHIShaderBindingError& Error) -> std::string;

	RHI_API auto ValidateShaderParameterUpdate(const FPipelineLayoutDesc& Layout,
		EShaderStageFlags ShaderStage,
		std::span<const FRHIShaderParameterResource> Resources) -> std::expected<void, FRHIShaderBindingError>;
	RHI_API auto ValidateShaderBindingCompleteness(const FPipelineLayoutDesc& Layout,
		std::span<const FRHIShaderParameterResource> Resources) -> std::expected<void, FRHIShaderBindingError>;
	RHI_API auto MatchesPipelineShaderIdentity(const FRHIShader& Shader,
		const FGraphicsPipelineStateKey& Key) -> bool;
	RHI_API auto MatchesPipelineShaderIdentity(const FRHIShader& Shader,
		const FComputePipelineStateKey& Key) -> bool;
} // namespace Durin
