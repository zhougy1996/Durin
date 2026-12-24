#pragma once

#include "CoreMinimal.h"
#include "RHITransition.h"
#include "RHIContext.h"
#include "Backend/RHIValidationTracker.h"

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
#if ENABLE_RHI_VALIDATION
		explicit FContextScope(const FRHIQueueCapabilities& Caps)
			: Replay(Caps.Graphics, Caps.HasIndependentComputeQueue() ? Caps.Compute : Caps.Graphics) {}
#endif
		FContextScope(const FContextScope&) = delete;
		FContextScope& operator=(const FContextScope&) = delete;
		RHI_API auto Get(IRHICommandContext* Native) -> IRHICommandContext*;
#if ENABLE_RHI_VALIDATION
	private:
		friend class Durin::FValidationRHI;
		friend class Durin::FValidationContext;
		FTracker Tracker;
		FQueueReplay Replay;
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

	RHI_API void SetAccess(const FRHIResourceRange& Resource, ERHIAccess Access, ERHIPipeline Pipeline = ERHIPipeline::Graphics);
#else
	#define RHI_VALIDATION_CHECK(Expression) ((void)0)
	#define RHI_VALIDATION_CHECKF(Expression, ...) ((void)0)

	inline void SetAccess(const FRHIResourceRange&, ERHIAccess, ERHIPipeline = ERHIPipeline::Graphics) {}
#endif

	// The containing state identifies the generation. Never keep a borrowed
	// resource pointer between the begin and end of a split.
	struct FPendingSplit
	{
		uint64 Offset, Size;
		FRHITextureSubresourceRange Range;
		ERHIAccess Before, After;
		bool bDiscardContents;
		ERHIPipeline Blocked = ERHIPipeline::All;
		ERHIPipeline Sources = ERHIPipeline::None;
		ERHIPipeline Destinations = ERHIPipeline::None;
		bool Overlaps(uint64 Start, uint64 Length) const;
		bool Overlaps(const FRHITextureSubresourceRange& Other) const;
		auto operator==(const FPendingSplit&) const -> bool = default;
	};

	// Exclusive destinations replicate the access to both roles. A fork
	// installs each reader independently as its exact split token closes.
	struct FSubresourceState
	{
		std::array<ERHIAccess, size_t(ERHIPipeline::Num)> Access{};
		ERHIPipeline Pipelines = ERHIPipeline::None;
#if ENABLE_RHI_VALIDATION
		// Keep the last access for barrier sources and publication after a UAV write.
		bool bUAVWritten = false;
#endif
		std::array<uint64, size_t(ERHIPipeline::Num)> LastTransitionFences{};
		bool operator==(const FSubresourceState&) const = default;
		bool Validate(ERHIAccess Expected, ERHIAccess& Tracked, EAccessCheck Mode,
			ERHIPipeline RequiredPipelines, ERHIAccess AllowedReads) const;
		void Apply(ERHIAccess After, ERHIPipeline Target, ERHIPipeline Participant);
	};

	// One object per backing generation. Pending ranges must still match
	// exactly even when access tracking uses the whole resource.
	struct FResourceState
	{
#if ENABLE_RHI_VALIDATION
		enum class ELifetime : uint8 { Persistent, Acquired, Discarded };
		ELifetime Lifetime = ELifetime::Persistent;
		// Allocation occupancy is independent of any native handle's reference count.
		struct FAliasAllocation { bool bOccupied = false; };
		std::shared_ptr<FAliasAllocation> Allocation;
		bool bAliasRoot = false;
		RHI_API void InitTransient(const FResourceState* Source = nullptr);
#endif
		std::vector<FPendingSplit> PendingSplits;
		FSubresourceState Whole;
	};

	class RHI_API FBufferState : public FResourceState
	{
	public:
		FBufferState() { Whole.Pipelines = ERHIPipeline::Graphics; }
		bool Validate(ERHIAccess Expected, ERHIAccess& OutTracked,
			EAccessCheck Mode = EAccessCheck::Exact, ERHIPipeline Pipelines = ERHIPipeline::None) const;
		void Apply(ERHIAccess Access, ERHIPipeline Pipelines = ERHIPipeline::Graphics,
			ERHIPipeline Participant = ERHIPipeline::None);
	};

	class RHI_API FTextureState : public FResourceState
	{
	public:
		FTextureState(uint32 NumMips, uint32 NumLayers, ERHITextureAspect Aspects);
		bool Contains(const FRHITextureSubresourceRange& Range) const;
		bool Validate(const FRHITextureSubresourceRange& Range, ERHIAccess Expected, ERHIAccess& OutTracked,
			EAccessCheck Mode = EAccessCheck::Exact, ERHIPipeline Pipelines = ERHIPipeline::None) const;
		void Apply(const FRHITextureSubresourceRange& Range, ERHIAccess Access, ERHIPipeline Pipelines = ERHIPipeline::Graphics,
			ERHIPipeline Participant = ERHIPipeline::None);
		auto Get(ERHITextureAspect Aspect, uint32 Mip, uint32 Layer) const -> ERHIAccess;
		auto GetExpandedStateCount() const -> size_t { return States.size(); }

	private:
		friend struct FResourceIdentity;
		friend struct FTransientLifetime;
		const FRHITextureSubresourceRange FullRange;
		std::vector<FSubresourceState> States;
		auto GetIndex(ERHITextureAspect Aspect, uint32 Mip, uint32 Layer) const -> size_t;
		void ExpandForWrite(const FRHITextureSubresourceRange& Range);
		template<class T> static void Visit(T& Self, const FRHITextureSubresourceRange& Range, const auto& Function);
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
		ConflictingAccess,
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
