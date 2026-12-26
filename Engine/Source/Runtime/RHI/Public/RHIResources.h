#pragma once

#include "CoreMinimal.h"
#include "Experimental/RHITransientAliasing.h"

#include "RHIAPI.h"
#include "RHIAccess.h"
#include "RHITransition.h"
#include "RHIFwd.h"
#include "RHIShaderBindingLayout.h"
#include "RHIDefinitions.h"
#if ENABLE_RHI_VALIDATION
#include "Templates/AtomicSharedPtr.h"
#endif
#include "PixelFormat.h"
#include "RHIPresentation.h"

#include "Math/MathFwd.h"

namespace Durin
{
	class FRHIBufferUploadData;
	class FRHIBufferMappedWrite;
	class FDynamicRHI;
	struct FRHICapabilities;

	// Identifies the concrete resource category tracked by the RHI lifetime system.
	enum class ERHIResourceType : uint8
	{
		Viewport,
		Buffer,
		UniformBuffer,
		UniformBufferView,
		Texture,
		TextureReference,
		Sampler,
		Shader,
		VertexDeclaration,
		PipelineState,
		GPUTimingQuery,
		ShaderResourceView,
		UnorderedAccessView,
	};

	// Provides thread-safe intrusive lifetime tracking for backend-owned GPU resources.
	// Once the published reference count reaches zero, deferred deletion is irreversible.
	class FRHIResource
	{
	public:
		FRHIResource() = delete;
		RHI_API explicit FRHIResource(ERHIResourceType InResourceType);

	protected:
		// The destructor is protected to prevent deletion directly.
		RHI_API virtual ~FRHIResource();

		// A non-owning backend index must exclude removal while trying to pin.
		auto TryAddRef() const -> bool { return AtomicFlags.TryAddRef(); }

	private:
		RHI_API auto EnqueueForDelete() const -> void;

	public:
		FORCEINLINE auto AddRef() const -> uint32
		{
			checkf(AtomicFlags.CanAddRef(std::memory_order_relaxed),
				"Cannot add a reference after deferred deletion begins: resource={}, type={}.",
				static_cast<const void*>(this), static_cast<uint32>(ResourceType));
			return AtomicFlags.AddRef();
		}

		FORCEINLINE auto Release() const -> uint32
		{
			const uint32 NewRefCount = AtomicFlags.Release();

			if (NewRefCount == 0)
			{
				EnqueueForDelete();
			}
			return NewRefCount;
		}

		FORCEINLINE auto GetRefCount() const -> uint32
		{
			return AtomicFlags.GetRefCount(std::memory_order_relaxed);
		}

		FORCEINLINE auto GetResourceType() const -> ERHIResourceType { return ResourceType; }

		static RHI_API auto DeleteResources(const std::vector<FRHIResource*>& ResourcesToDelete) -> void;
		static RHI_API auto GatherResourcesToDelete(std::vector<FRHIResource*>& OutResourcesToDelete) -> void;
		static RHI_API auto GetNumPendingDeletes() -> size_t;

	private:
		// Packs reference count and deferred-deletion flags into one atomic lifetime state.
		class FAtomicFlags
		{
			static constexpr uint32 DeletingBit = 1 << 31;
			static constexpr uint32 MarkedForDeleteBit = 1 << 30;
			static constexpr uint32 NumRefsMask = ~(MarkedForDeleteBit | DeletingBit);

			std::atomic_uint Packed = {0};

		public:
			auto TryAddRef() -> bool
			{
				auto Value = Packed.load(std::memory_order_relaxed);
				while (Value && Value < NumRefsMask)
					if (Packed.compare_exchange_weak(Value, Value + 1, std::memory_order_acquire, std::memory_order_relaxed))
						return true;
				return false;
			}

			auto AddRef() -> uint32
			{
				uint32 OldPacked = Packed.load(std::memory_order_relaxed);
				while (true)
				{
					if ((OldPacked & (MarkedForDeleteBit | DeletingBit)) != 0)
					{
						check(false); // Cannot add a reference after deferred deletion begins.
						std::terminate();
					}

					const uint32 OldRefCount = OldPacked & NumRefsMask;
					if (OldRefCount == NumRefsMask)
					{
						check(false); // RHI resource reference count overflowed.
						std::terminate();
					}

					const uint32 NewPacked = OldPacked + 1;
					if (Packed.compare_exchange_weak(
							OldPacked, NewPacked,
							std::memory_order_acquire,
							std::memory_order_relaxed))
					{
						return OldRefCount + 1;
					}
				}
			}

			auto Release() -> uint32
			{
				uint32 OldPacked = Packed.load(std::memory_order_relaxed);
				while (true)
				{
					const uint32 OldRefCount = OldPacked & NumRefsMask;
					if ((OldPacked & (MarkedForDeleteBit | DeletingBit)) != 0
						|| OldRefCount == 0)
					{
						check(false); // Cannot release an unreferenced or deleting RHI resource.
						std::terminate();
					}

					const uint32 NewRefCount = OldRefCount - 1;
					const uint32 NewPacked = NewRefCount == 0
						? MarkedForDeleteBit
						: NewRefCount;
					if (Packed.compare_exchange_weak(
							OldPacked, NewPacked,
							std::memory_order_release,
							std::memory_order_relaxed))
					{
						return NewRefCount;
					}
				}
			}

			auto GetRefCount(std::memory_order MemoryOrder) const -> uint32
			{
				return Packed.load(MemoryOrder) & NumRefsMask;
			}

			auto IsUnpublished(std::memory_order MemoryOrder) const -> bool
			{
				return Packed.load(MemoryOrder) == 0;
			}

			auto CanAddRef(std::memory_order MemoryOrder) const -> bool
			{
				return (Packed.load(MemoryOrder)
					& (MarkedForDeleteBit | DeletingBit)) == 0;
			}

			auto BeginDelete() -> bool
			{
				uint32 Expected = MarkedForDeleteBit;
				return Packed.compare_exchange_strong(
					Expected,
					MarkedForDeleteBit | DeletingBit,
					std::memory_order_acq_rel,
					std::memory_order_acquire);
			}

			auto IsValid(std::memory_order MemoryOrder) const -> bool
			{
				const uint32 LocalPacked = Packed.load(MemoryOrder);
				return (LocalPacked & MarkedForDeleteBit) == 0 && (LocalPacked & NumRefsMask) != 0;
			}
		};

		mutable FAtomicFlags AtomicFlags;
		// Reserved in the resource itself so final release never allocates queue storage.
		mutable FRHIResource* NextPendingDelete = nullptr;

		ERHIResourceType ResourceType;
	};

	enum class ERHIGPUTimingResultState : uint8
	{
		Unsupported,
		Pending,
		Ready,
		Invalid,
	};

	struct FRHIGPUTimingResult
	{
		ERHIGPUTimingResultState State = ERHIGPUTimingResultState::Unsupported;
		uint64 DurationNanoseconds = 0;
	};

	// Represents one reusable begin/end GPU timestamp interval.
	class FRHIGPUTimingQuery : public FRHIResource
	{
	public:
		RHI_API FRHIGPUTimingQuery();
		RHI_API auto GetResult() const -> FRHIGPUTimingResult;
		RHI_API auto TryReserveRecording() -> bool;
		RHI_API auto CommitRecording() -> bool;
		RHI_API auto CancelRecording() -> void;
		RHI_API static auto RecordInvalidRecording() -> void;
		RHI_API static auto GetInvalidRecordingCount() -> uint64;
		RHI_API static auto ResetInvalidRecordingCount() -> void;

	protected:
		RHI_API ~FRHIGPUTimingQuery() override = default;
		RHI_API auto PublishReady(uint64 InDurationNanoseconds) -> void;
		RHI_API auto PublishInvalid() -> void;

	private:
		enum class ERecordingState : uint8 { Idle, Recorded, Committed };
		std::atomic<ERecordingState> RecordingState = ERecordingState::Idle;
		std::atomic<ERHIGPUTimingResultState> ResultState =
			ERHIGPUTimingResultState::Invalid;
		std::atomic<uint64> DurationNanoseconds = 0;
		static std::atomic<uint64> InvalidRecordingCount;
	};

	struct FRHIStaticUniformBinding
	{
		ERHIUniformBufferStaticSlot StaticSlot;
		uint32 SetIndex, BindingIndex;
		ERHIBindingType Type;
		uint32 ResourceIndex = INDEX_NONE_U32;
	};
	struct FRHIShaderStaticSlotLayout
	{
		struct FLocation { uint32 SetIndex, BindingIndex; };
		ERHIUniformBufferStaticSlot Slot = ERHIUniformBufferStaticSlot::Count;
		std::optional<FLocation> Storage, DrawOffset;
		uint64 ExpectedLayoutId = 0;
		RHI_API static auto GetInstanceCullingMember(std::string_view Name, ERHIBindingType Type) -> FShaderStaticUniformMember;
		RHI_API static auto ExpectedIdForReflection(const FShaderReflectionData& Reflection) -> uint64;
		RHI_API static auto FromReflection(const FShaderReflectionData& Reflection) -> FRHIShaderStaticSlotLayout;
	};

	struct FRHIShaderDesc
	{
		explicit FRHIShaderDesc(EShaderFrequency InFrequency, FXxHash128 InHash)
			: Hash(InHash)
			, Frequency(InFrequency)
		{
		}

		auto operator==(const FRHIShaderDesc& Other) const -> bool
		{
			return Frequency == Other.Frequency && Hash == Other.Hash
				&& ComputeThreadGroupSize == Other.ComputeThreadGroupSize
				&& Target == Other.Target && CodeFormat == Other.CodeFormat
				&& ShaderIdentity == Other.ShaderIdentity;
		}

		auto operator!=(const FRHIShaderDesc& Other) const -> bool
		{
			return !(*this == Other);
		}

		FXxHash128 Hash;

		EShaderFrequency Frequency = EShaderFrequency::Vertex;
		std::array<uint32, 3> ComputeThreadGroupSize{};
		FShaderTargetIdentity Target;
		EShaderCodeFormat CodeFormat = EShaderCodeFormat::Spirv15;
		FXxHash128 ShaderIdentity{};
	};

	// Extends shader identity with non-owning compiled-code input used during creation.
	struct FRHIShaderCreateDesc : public FRHIShaderDesc
	{
		using FCodeView = FByteView;

		static auto Create(const char* InDebugName, EShaderFrequency InFrequency, FCodeView InCode, FXxHash128 InHash) -> FRHIShaderCreateDesc
		{
			auto Desc = FRHIShaderCreateDesc(InDebugName, InFrequency, InCode, InHash);
			return Desc;
		}

		static auto CreateVertex(const char* InDebugName, FCodeView InCode, FXxHash128 InHash) -> FRHIShaderCreateDesc
		{
			auto Desc = FRHIShaderCreateDesc(InDebugName, EShaderFrequency::Vertex, InCode, InHash);
			return Desc;
		}

		static auto CreateFragment(const char* InDebugName, FCodeView InCode, FXxHash128 InHash) -> FRHIShaderCreateDesc
		{
			auto Desc = FRHIShaderCreateDesc(InDebugName, EShaderFrequency::Fragment, InCode, InHash);
			return Desc;
		}

		FRHIShaderCreateDesc(const char* InDebugName, EShaderFrequency InFrequency, FCodeView InCode, FXxHash128 InHash)
			: FRHIShaderDesc(InFrequency, InHash)
			, Code(InCode)
			, DebugName(InDebugName)
		{
		}

		auto SetEntryPoint(const char* InEntryPoint) -> void
		{
			EntryPoint = InEntryPoint;
		}

		FCodeView Code{};
		std::shared_ptr<const FShaderCode> CodeOwner;

		const char* EntryPoint = "main";

		const char* DebugName = nullptr;
	};

	// Represents backend shader code together with its stage and stable content hash.
	class FRHIShader : public FRHIResource
	{
	public:
		FRHIShader() = delete;
		explicit FRHIShader(const FRHIShaderDesc& Desc)
			: FRHIShader(Desc, {}) {}
		RHI_API explicit FRHIShader(const FRHIShaderCreateDesc& Desc);

		auto GetFrequency() const -> EShaderFrequency { return Frequency; }
		auto GetComputeThreadGroupSize() const -> std::array<uint32, 3>
		{ return ComputeThreadGroupSize; }

		auto GetHash() const -> FXxHash128 { return Hash; }
		auto GetTarget() const -> const FShaderTargetIdentity& { return Target; }
		auto GetCodeFormat() const -> EShaderCodeFormat { return CodeFormat; }
		auto GetShaderIdentity() const -> FXxHash128 { return ShaderIdentity; }
		RHI_API auto MatchesViewBinding(uint32 Set, uint32 Slot, uint32 Element, ERHIBindingType Type,
			EShaderResourceShape Shape) const -> bool;
		auto GetStaticBindings() const -> std::span<const FRHIStaticUniformBinding> { return StaticBindings; }
		auto GetStaticSlotLayout() const -> const FRHIShaderStaticSlotLayout& { return StaticSlotLayout; }
		auto GetEntryPoint() const -> std::string_view { return EntryPoint; }

	protected:
		EShaderFrequency Frequency = EShaderFrequency::Vertex;
		std::array<uint32, 3> ComputeThreadGroupSize{};

		FXxHash128 Hash;
		FShaderTargetIdentity Target;
		EShaderCodeFormat CodeFormat = EShaderCodeFormat::Spirv15;
		FXxHash128 ShaderIdentity{};
		std::string EntryPoint = "main";
	private:
		FRHIShader(const FRHIShaderDesc& Desc, FRHIShaderStaticSlotLayout Layout)
			: FRHIResource(ERHIResourceType::Shader), Frequency(Desc.Frequency), ComputeThreadGroupSize(Desc.ComputeThreadGroupSize),
			  Hash(Desc.Hash), Target(Desc.Target), CodeFormat(Desc.CodeFormat), ShaderIdentity(Desc.ShaderIdentity), StaticSlotLayout(Layout) {}
		const FRHIShaderStaticSlotLayout StaticSlotLayout;
		std::vector<FRHIStaticUniformBinding> StaticBindings;
		struct FViewBinding
		{
			uint32 Set, Slot, Count;
			ERHIBindingType Type;
			EShaderResourceShape Shape;
		};
		std::vector<FViewBinding> ViewBindings;
#if ENABLE_RHI_VALIDATION
		friend class FValidationContext;
		struct FUniformRequirement
		{
			std::string Name;
			uint32 SetIndex, BindingIndex, ArraySize, MinimumSize;
		};
		std::string ValidationEntryPoint;
		std::vector<FUniformRequirement> UniformRequirements;
#endif
	};

	// Selects which clear-value representation is valid for an attachment.
	enum class EClearBinding
	{
		None,  // No clear binding, the render target will not do hardware clears.
		Color, // Target has a
		DepthStencil,
	};

	// Carries the typed clear value associated with a render-target attachment.
	struct FClearValueBinding
	{
		// Stores the paired depth and stencil values used by a depth attachment clear.
		struct FDepthStencilValue
		{
			float Depth;
			uint32 Stencil;
		};

		FClearValueBinding()
			: Binding(EClearBinding::Color)
		{
			ClearValue.Color[0] = 0.0f;
			ClearValue.Color[1] = 0.0f;
			ClearValue.Color[2] = 0.0f;
			ClearValue.Color[3] = 0.0f;
		}

		explicit FClearValueBinding(EClearBinding NoBinding)
			: Binding(NoBinding)
		{
			check(Binding == EClearBinding::None);
			ClearValue.Color[0] = 0.0f;
			ClearValue.Color[1] = 0.0f;
			ClearValue.Color[2] = 0.0f;
			ClearValue.Color[3] = 0.0f;

			ClearValue.DSValue.Depth = 0.0f;
			ClearValue.DSValue.Stencil = 0;
		}

		constexpr FClearValueBinding(float R, float G, float B, float A = 1.0f)
			: Binding(EClearBinding::Color)
		{
			ClearValue.Color[0] = R;
			ClearValue.Color[1] = G;
			ClearValue.Color[2] = B;
			ClearValue.Color[3] = A;
		}

		constexpr FClearValueBinding(float InDepth, uint32 InStencil)
			: Binding(EClearBinding::DepthStencil)
		{
			ClearValue.DSValue.Depth = InDepth;
			ClearValue.DSValue.Stencil = InStencil;
		}

		union FClearValue
		{
			float Color[4];
			FDepthStencilValue DSValue{};
		} ClearValue;

		EClearBinding Binding;
	};

	// Describes the shape, format, usage, and subresource layout of a texture.
	struct FRHITextureDesc
	{
		FRHITextureDesc() = default;

		explicit FRHITextureDesc(ETextureDimension InDimension)
			: Dimension(InDimension)
		{
		}

		auto IsTexture2D() const -> bool { return Dimension == ETextureDimension::Texture2D || Dimension == ETextureDimension::Texture2DArray; }

		auto IsTexture3D() const -> bool { return Dimension == ETextureDimension::Texture3D; }

		auto IsTextureCube() const -> bool { return Dimension == ETextureDimension::TextureCube; }

		auto IsTextureArray() const -> bool { return Dimension == ETextureDimension::Texture2DArray || Dimension == ETextureDimension::TextureCubeArray; }

		auto IsMipChain() const -> bool { return NumMips > 1; }

		auto IsMultisample() const -> bool { return NumSamples > 1; }

		auto GetSize() const -> FIntVector
		{
			return {Extent.x, Extent.y, Depth};
		}

		ETextureDimension Dimension = ETextureDimension::Texture2D;

		ETextureCreateFlags Flags = ETextureCreateFlags::None;

		EPixelFormat Format = EPixelFormat::Unknown;

		FClearValueBinding ClearValue{};

		FIntPoint Extent = FIntPoint(1, 1);

		// Depth of the texture if the dimension is 3D
		uint16 Depth = 1;

		// The number of array elements in the texture. (Keep at 1 if dimension is 3D).
		uint16 ArraySize = 1;

		// Number of mips in the texture mip-map chain.
		uint8 NumMips = 1;

		// Number of samples in the texture.
		uint8 NumSamples = 1;
	};

	// Adds diagnostic identity to the immutable texture creation contract.
	struct FRHITextureCreateDesc : public FRHITextureDesc
	{
		// Permits distinct native resources to share this allocation under explicit handoffs.
		ERHITransientAliasing Aliasing = ERHITransientAliasing::Disabled;
		static auto Create(const char* InDebugName, ETextureDimension InDimension) -> FRHITextureCreateDesc
		{
			return {InDebugName, InDimension};
		}

		static auto Create2D(const char* InDebugName) -> FRHITextureCreateDesc
		{
			return {InDebugName, ETextureDimension::Texture2D};
		}

		static auto Create2DArray(const char* InDebugName) -> FRHITextureCreateDesc
		{
			return {InDebugName, ETextureDimension::Texture2DArray};
		}

		static auto Create3D(const char* InDebugName) -> FRHITextureCreateDesc
		{
			return {InDebugName, ETextureDimension::Texture3D};
		}

		static auto CreateCube(const char* InDebugName) -> FRHITextureCreateDesc
		{
			return FRHITextureCreateDesc(InDebugName, ETextureDimension::TextureCube)
				.SetArraySize(TextureCubeFaceCount);
		}

		static auto CreateCubeArray(const char* InDebugName) -> FRHITextureCreateDesc
		{
			return FRHITextureCreateDesc(InDebugName, ETextureDimension::TextureCubeArray)
				.SetArraySize(TextureCubeFaceCount);
		}

		static auto Create2D(const char* InDebugName, uint32 InWidth, uint32 InHeight, EPixelFormat InFormat) -> FRHITextureCreateDesc
		{
			return Create2D(InDebugName)
				.SetExtent(InWidth, InHeight)
				.SetFormat(InFormat);
		}

		static auto Create2D(const char* InDebugName, FIntPoint InExtent, EPixelFormat InFormat) -> FRHITextureCreateDesc
		{
			return Create2D(InDebugName)
				.SetExtent(InExtent)
				.SetFormat(InFormat);
		}

		FRHITextureCreateDesc() = default;

		FRHITextureCreateDesc(const char* InDebugName, ETextureDimension InDimension)
			: FRHITextureDesc(InDimension)
			, DebugName(InDebugName)
		{
		}

		// clang-format off
		auto SetFlags(ETextureCreateFlags InFlags) -> FRHITextureCreateDesc& { Flags = InFlags; return *this; }
		auto AddFlags(ETextureCreateFlags InFlags) -> FRHITextureCreateDesc& { Flags |= InFlags; return *this; }
		auto SetClearValue(FClearValueBinding InClearValue) -> FRHITextureCreateDesc& { ClearValue = InClearValue; return *this; }
		auto SetExtent(const FIntPoint& InExtent) -> FRHITextureCreateDesc& { Extent = InExtent; return *this; }
		auto SetExtent(uint32 InWidth, uint32 InHeight) -> FRHITextureCreateDesc& { Extent = FIntPoint(InWidth, InHeight); return *this; }
		auto SetExtent(int32 InWidth, int32 InHeight) -> FRHITextureCreateDesc& { Extent = FIntPoint(InWidth, InHeight); return *this; }
		auto SetExtent(uint32 InExtent) -> FRHITextureCreateDesc& { Extent = FIntPoint(static_cast<int32>(InExtent)); return *this; }
		auto SetDepth(uint16 InDepth) -> FRHITextureCreateDesc& { Depth = InDepth; return *this; }
		auto SetArraySize(uint16 InArraySize) -> FRHITextureCreateDesc& { ArraySize = InArraySize; return *this; }
		auto SetNumMips(uint8 InNumMips) -> FRHITextureCreateDesc& { NumMips = InNumMips; return *this; }
		auto SetNumSamples(uint8 InNumSamples) -> FRHITextureCreateDesc& { NumSamples = InNumSamples; return *this; }
		auto SetFormat(EPixelFormat InFormat) -> FRHITextureCreateDesc& { Format = InFormat; return *this; }
		auto SetDimension(ETextureDimension InDimension) -> FRHITextureCreateDesc& { Dimension = InDimension; return *this; }
		// clang-format on

		const char* DebugName = nullptr;
	};

	/** Specifies an update region for a texture */
	struct FUpdateTextureRegion2D
	{
		/** offset in texture */
		uint32 DestX = 0;
		uint32 DestY = 0;

		/** texel offset from the beginning of SourceData passed to RHIUpdateTexture2D */
		int32 SrcX = 0;
		int32 SrcY = 0;

		/** size of region to copy */
		uint32 Width = 0;
		uint32 Height = 0;

		FUpdateTextureRegion2D() = default;
		FUpdateTextureRegion2D(uint32 InDestX, uint32 InDestY, int32 InSrcX, int32 InSrcY, uint32 InWidth, uint32 InHeight)
			: DestX(InDestX)
			, DestY(InDestY)
			, SrcX(InSrcX)
			, SrcY(InSrcY)
			, Width(InWidth)
			, Height(InHeight)
		{
		}
	};

	// Names one source and destination voxel box for a three-dimensional upload.
	struct FUpdateTextureRegion3D
	{
		uint32 DestX = 0;
		uint32 DestY = 0;
		uint32 DestZ = 0;
		int32 SrcX = 0;
		int32 SrcY = 0;
		int32 SrcZ = 0;
		uint32 Width = 0;
		uint32 Height = 0;
		uint32 Depth = 0;

		FUpdateTextureRegion3D() = default;
		FUpdateTextureRegion3D(
			uint32 InDestX, uint32 InDestY, uint32 InDestZ,
			int32 InSrcX, int32 InSrcY, int32 InSrcZ,
			uint32 InWidth, uint32 InHeight, uint32 InDepth)
			: DestX(InDestX), DestY(InDestY), DestZ(InDestZ)
			, SrcX(InSrcX), SrcY(InSrcY), SrcZ(InSrcZ)
			, Width(InWidth), Height(InHeight), Depth(InDepth)
		{
		}
	};

	// Resolves a nonzero Durin-space direction to the documented cube face and top-left-origin image UV.
	RHI_API auto ResolveTextureCubeFaceUv(
		const FVector3& Direction,
		ETextureCubeFace& OutFace,
		FVector2f& OutUv
	) -> bool;

	// Resolves a top-left-origin cube-face pixel center to its normalized Durin-space direction.
	RHI_API auto ResolveTextureCubeFacePixelDirection(
		ETextureCubeFace Face,
		uint32 PixelX,
		uint32 PixelY,
		uint32 FaceDimension,
		FVector3& OutDirection
	) -> bool;

	namespace RHIValidation { class FBufferState; class FTextureState; struct FResourceIdentity; }

	class FRHIViewableResource : public FRHIResource
	{
	public:
		auto GetTrackedAccess() const -> FRHITrackedAccess { return TrackedAccess; }

	protected:
		friend class IRHIComputeContext;
		void SetTrackedAccess(FRHITrackedAccess Value) { TrackedAccess = Value; }
		explicit FRHIViewableResource(ERHIResourceType Type) : FRHIResource(Type) {}
		FRHITrackedAccess TrackedAccess;
	};

	// Represents a backend texture created from an immutable texture descriptor.
	class FRHITexture : public FRHIViewableResource
	{
	public:
		RHI_API FRHITexture();
		RHI_API explicit FRHITexture(const FRHITextureDesc& InDesc);
		RHI_API ~FRHITexture() override;
#if ENABLE_RHI_VALIDATION
		RHI_API auto GetValidationGeneration() const -> std::shared_ptr<RHIValidation::FTextureState>;
		auto GetValidationState() const -> RHIValidation::FTextureState& { return *GetValidationGeneration(); }
#endif

		auto GetDimension() const -> ETextureDimension { return Dimension; }
		auto GetSizeX() const -> uint32 { return SizeX; }
		auto GetSizeY() const -> uint32 { return SizeY; }
		auto GetSizeZ() const -> uint32 { return SizeZ; }
		auto GetFormat() const -> EPixelFormat { return PixelFormat; }
		auto GetArraySize() const -> uint16 { return ArraySize; }
		auto GetNumMips() const -> uint8 { return NumMips; }
		auto GetNumSamples() const -> uint8 { return NumSamples; }
		auto GetFlags() const -> ETextureCreateFlags { return Flags; }
		// Backend allocation including alignment when the implementation exposes it.
		virtual auto GetBackendAllocationBytes() const -> uint64 { return 0; }
		virtual auto HasExternalBacking() const -> bool { return false; }

	protected:
		RHI_API explicit FRHITexture(ERHIResourceType InResourceType);

		ETextureDimension Dimension = ETextureDimension::Texture2D;
		uint32 SizeX = 0;
		uint32 SizeY = 0;
		uint32 SizeZ = 1;
		EPixelFormat PixelFormat = EPixelFormat::Unknown;
		uint16 ArraySize = 1;
		uint8 NumMips = 1;
		uint8 NumSamples = 1;
		ETextureCreateFlags Flags = ETextureCreateFlags::None;
		void SwapAccess(FRHITexture& Other)
		{
			std::swap(TrackedAccess, Other.TrackedAccess);
#if ENABLE_RHI_VALIDATION
			ValidationState.Store(Other.ValidationState.Exchange(ValidationState.Load()));
#endif
		}
#if ENABLE_RHI_VALIDATION
		mutable TAtomicSharedPtr<RHIValidation::FTextureState> ValidationState;
#endif
	};

	// Represents a window presentation surface and its backend swapchain state.
	class FRHIViewport : public FRHIResource
	{
	public:
		FRHIViewport()
			: FRHIResource(ERHIResourceType::Viewport)
		{
		}
		RHI_API virtual auto Tick(float DeltaTime) -> void {};
		// Returns the logical target for recording. Native acquisition is ordered before its uses on replay.
		RHI_API virtual auto GetBackBuffer(FRHICommandListImmediate& RHICmdList) -> TRefCountPtr<FRHITexture> = 0;
		RHI_API virtual auto GetFormat() const -> EPixelFormat = 0;
		// Thread-safe request, applied at the next window drawing boundary.
		// Backends without runtime policy support retain their creation policy.
		RHI_API virtual auto RequestPresentationPolicy(EViewportPresentationPolicy Policy) -> void {}
		// Thread-safe snapshot; unavailable includes unsupported diagnostics.
		RHI_API virtual auto GetPresentMode() const -> EViewportPresentMode { return EViewportPresentMode::Unavailable; }
		// Successful presentation admission for this exact viewport generation.
		// This is runtime state, independent of profiling and monitor scanout.
		auto GetPresentationSerial() const -> uint64 { return PresentationSerial.load(std::memory_order_acquire); }
		auto RecordSuccessfulPresentation() -> void { PresentationSerial.fetch_add(1, std::memory_order_release); }
	private:
		std::atomic<uint64> PresentationSerial{0};
	};

	// Defines how an attachment's previous contents are treated at pass start.
	enum class ERHIRenderTargetLoadAction : uint8
	{
		Load,
		Clear,
		DontCare,
	};

	// Defines whether an attachment's contents remain valid after a pass.
	enum class ERHIRenderTargetStoreAction : uint8
	{
		Store,
		DontCare,
	};

	// Describes one render-pass attachment's format and load/store actions. Transitions are explicit.
	struct FRHIAttachmentLayout
	{
		EPixelFormat Format = EPixelFormat::Unknown;
		uint8 NumSamples = 1;
		ERHIRenderTargetLoadAction LoadAction = ERHIRenderTargetLoadAction::Clear;
		ERHIRenderTargetStoreAction StoreAction = ERHIRenderTargetStoreAction::Store;
		ERHIRenderTargetLoadAction StencilLoadAction = ERHIRenderTargetLoadAction::DontCare;
		ERHIRenderTargetStoreAction StencilStoreAction = ERHIRenderTargetStoreAction::DontCare;

		auto operator==(const FRHIAttachmentLayout&) const -> bool = default;
	};

	// Extends an attachment layout with optional multisample resolve state.
	struct FRHIColorAttachmentLayout
	{
		FRHIAttachmentLayout RenderTarget;
		FRHIAttachmentLayout ResolveTarget;
		bool bHasResolveTarget = false;

		auto operator==(const FRHIColorAttachmentLayout&) const -> bool = default;
	};

	// Defines the attachment compatibility contract used to create render passes and pipelines.
	struct FRHIRenderTargetLayout
	{
		std::array<FRHIColorAttachmentLayout, MaxSimultaneousRenderTargets> ColorAttachments{};
		FRHIAttachmentLayout DepthStencilAttachment{};
		ERHIAccess DepthStencilAccess = ERHIAccess::DepthStencilReadWrite;
		uint8 NumColorRenderTargets = 0;
		bool bHasDepthStencil = false;

		auto operator==(const FRHIRenderTargetLayout&) const -> bool = default;

		auto IsValid() const -> bool
		{
			if (NumColorRenderTargets > MaxSimultaneousRenderTargets || (NumColorRenderTargets == 0 && !bHasDepthStencil))
			{
				return false;
			}
			auto IsValidAttachment = [](const FRHIAttachmentLayout& Attachment) {
				const bool bValidSamples = Attachment.NumSamples == 1 || Attachment.NumSamples == 2 || Attachment.NumSamples == 4
					|| Attachment.NumSamples == 8 || Attachment.NumSamples == 16;
				return Attachment.Format != EPixelFormat::Unknown && bValidSamples;
			};

			uint8 RasterSamples = 0;
			for (uint32 Index = 0; Index < NumColorRenderTargets; ++Index)
			{
				const auto& Color = ColorAttachments[Index];
				if (!IsValidAttachment(Color.RenderTarget)) return false;
				RasterSamples = RasterSamples == 0 ? Color.RenderTarget.NumSamples : RasterSamples;
				if (RasterSamples != Color.RenderTarget.NumSamples) return false;
				if (Color.bHasResolveTarget
					&& (!IsValidAttachment(Color.ResolveTarget) || Color.RenderTarget.NumSamples == 1
						|| Color.ResolveTarget.NumSamples != 1 || Color.ResolveTarget.Format != Color.RenderTarget.Format))
				{
					return false;
				}
			}
			if (bHasDepthStencil)
			{
				if (!IsValidAttachment(DepthStencilAttachment)
					|| (DepthStencilAccess != ERHIAccess::DepthStencilReadWrite && !IsReadOnlyDepthAccess(DepthStencilAccess))) return false;
				if (IsReadOnlyDepthAccess(DepthStencilAccess)
					&& (DepthStencilAttachment.LoadAction != ERHIRenderTargetLoadAction::Load
						|| DepthStencilAttachment.StoreAction != ERHIRenderTargetStoreAction::Store
						|| DepthStencilAttachment.StencilLoadAction == ERHIRenderTargetLoadAction::Clear)) return false;
				RasterSamples = RasterSamples == 0 ? DepthStencilAttachment.NumSamples : RasterSamples;
				if (RasterSamples != DepthStencilAttachment.NumSamples) return false;
			}
			return true;
		}
	};

	// Produces a stable cache hash from render-target compatibility fields.
	struct FRHIRenderTargetLayoutHasher
	{
		auto operator()(const FRHIRenderTargetLayout& Layout) const -> size_t
		{
			auto Combine = [](size_t Seed, size_t Value) {
				return Seed ^ (Value + 0x9e3779b97f4a7c15ull + (Seed << 6) + (Seed >> 2));
			};
			auto HashAttachment = [&Combine](size_t Seed, const FRHIAttachmentLayout& Attachment) {
				Seed = Combine(Seed, static_cast<size_t>(Attachment.Format));
				Seed = Combine(Seed, Attachment.NumSamples);
				Seed = Combine(Seed, static_cast<size_t>(Attachment.LoadAction));
				Seed = Combine(Seed, static_cast<size_t>(Attachment.StoreAction));
				Seed = Combine(Seed, static_cast<size_t>(Attachment.StencilLoadAction));
				return Combine(Seed, static_cast<size_t>(Attachment.StencilStoreAction));
			};

			size_t Hash = Combine(0, Layout.NumColorRenderTargets);
			for (uint32 Index = 0; Index < Layout.NumColorRenderTargets; ++Index)
			{
				const auto& Color = Layout.ColorAttachments[Index];
				Hash = HashAttachment(Hash, Color.RenderTarget);
				Hash = Combine(Hash, Color.bHasResolveTarget);
				if (Color.bHasResolveTarget) Hash = HashAttachment(Hash, Color.ResolveTarget);
			}
			Hash = Combine(Hash, Layout.bHasDepthStencil);
			return Layout.bHasDepthStencil ? HashAttachment(Combine(Hash, static_cast<size_t>(Layout.DepthStencilAccess)), Layout.DepthStencilAttachment) : Hash;
		}
	};

	// Binds a render-target layout to concrete attachments and clear values for one pass.
	struct FRHIRenderPassInfo
	{
		FRHIRenderTargetLayout RenderTargetLayout{};
		FRHITexture* ColorRenderTargets[MaxSimultaneousRenderTargets]{};
		FRHITexture* ColorResolveTargets[MaxSimultaneousRenderTargets]{};
		FRHITexture* DepthStencilRenderTarget = nullptr;
		// An omitted range selects mip zero and layer zero of the attachment texture.
		std::optional<FRHITextureSubresourceRange> ColorRenderTargetRanges[MaxSimultaneousRenderTargets]{};
		std::optional<FRHITextureSubresourceRange> ColorResolveTargetRanges[MaxSimultaneousRenderTargets]{};
		std::optional<FRHITextureSubresourceRange> DepthStencilRange{};
		FClearValueBinding ColorClearValues[MaxSimultaneousRenderTargets]{};
		FClearValueBinding DepthStencilClearValue{1.0f, 0u};
	};

	// Stores one canonical vertex element without backend object identity.
	struct FRHIVertexElementIdentity
	{
		uint8 StreamIndex = 0;
		uint8 Offset = 0;
		EVertexElementType Type = EVertexElementType::None;
		uint8 AttributeIndex = 0;
		uint16 Stride = 0;
		enum class EInputRate : uint8
		{
			Vertex,
			Instance,
			Count,
		};
		EInputRate InputRate = EInputRate::Vertex;

		auto operator==(const FRHIVertexElementIdentity&) const -> bool = default;
	};

	// Maps one vertex-buffer field to the shader attribute that consumes it.
	struct FVertexElement
	{
		// The vertex stream index this element comes from.
		uint8 StreamIndex = 0;
		// The offset in bytes of this element in the vertex stream.
		uint8 Offset = 0;
		// The data type of this element.
		EVertexElementType Type = EVertexElementType::None;
		// The attribute index this element will be consumed as in shader. eg: for HLSL, this is the value specified in the semantic, for GLSL, this is the location.
		uint8 AttributeIndex = 0;

		uint16 Stride = 0;
		FRHIVertexElementIdentity::EInputRate InputRate =
			FRHIVertexElementIdentity::EInputRate::Vertex;

		FVertexElement() = default;
		FVertexElement(uint8 InStreamIndex, uint8 InOffset, EVertexElementType InType,
			uint8 InAttributeIndex, uint16 InStride,
			FRHIVertexElementIdentity::EInputRate InInputRate =
				FRHIVertexElementIdentity::EInputRate::Vertex)
			: StreamIndex(InStreamIndex)
			, Offset(InOffset)
			, Type(InType)
			, AttributeIndex(InAttributeIndex)
			, Stride(InStride)
			, InputRate(InInputRate)
		{
		}

		bool operator==(const FVertexElement& Other) const
		{
			return StreamIndex == Other.StreamIndex
				   && Offset == Other.Offset
				   && Type == Other.Type
				   && AttributeIndex == Other.AttributeIndex
				   && Stride == Other.Stride
				   && InputRate == Other.InputRate;
		}
	};

	using FVertexDeclarationElementList = std::array<FVertexElement, MaxVertexElementCount>;

	// Represents the backend mapping from vertex streams to shader attributes.
	class FRHIVertexDeclaration : public FRHIResource
	{
	public:
		FRHIVertexDeclaration()
			: FRHIResource(ERHIResourceType::VertexDeclaration)
		{
		}

		virtual auto GetElements() const -> const FVertexDeclarationElementList& = 0;
	};

	// Groups the shader stages currently bound to a graphics pipeline.
	struct FBoundShaders
	{
		FRHIShader* VertexShader = nullptr;
		FRHIShader* FragmentShader = nullptr;
		auto operator==(const FBoundShaders&) const -> bool = default;
	};

	// Uniform parameter range, backed by a uniform resource or a native buffer.
	// Factories retain ownership across preparation/recording lists.
	struct FRHIUniformBufferRange
	{
		FRHIResource* Buffer = nullptr;
		uint32 Offset = 0;
		uint32 Size = 0;
		TRefCountPtr<FRHIResource> ResourceOwner;
	};

	// Native static-slot descriptor range after validating the logical SRV.
	struct FRHIAlignedBufferRange
	{
		FRHIBuffer* Buffer = nullptr;
		uint32 Offset = 0;
		uint32 Size = 0;
	};

	// Selects texel reconstruction filtering for a sampler.
	enum class ESamplerFilter : uint8
	{
		Nearest,
		Linear,
	};

	// Selects filtering between adjacent mip levels.
	enum class ESamplerMipmapMode : uint8
	{
		Nearest,
		Linear,
	};

	// Defines how texture coordinates outside the normalized range are resolved.
	enum class ESamplerAddressMode : uint8
	{
		Repeat,
		MirroredRepeat,
		ClampToEdge,
		ClampToBorder,
	};

	// Selects the comparison applied by a depth-comparison sampler.
	enum class ESamplerCompareOp : uint8
	{
		Never,
		Less,
		Equal,
		LessOrEqual,
		Greater,
		NotEqual,
		GreaterOrEqual,
		Always,
	};

	// Selects the fixed border value returned by clamp-to-border sampling.
	enum class ESamplerBorderColor : uint8
	{
		FloatTransparentBlack,
		IntTransparentBlack,
		FloatOpaqueBlack,
		IntOpaqueBlack,
		FloatOpaqueWhite,
		IntOpaqueWhite,
	};

	// Describes immutable filtering, addressing, comparison, and LOD sampler state.
	struct FRHISamplerDesc
	{
		auto operator<=>(const FRHISamplerDesc&) const = default;

		static auto PointClamp() -> FRHISamplerDesc
		{
			FRHISamplerDesc Desc;
			Desc.MinFilter = ESamplerFilter::Nearest;
			Desc.MagFilter = ESamplerFilter::Nearest;
			Desc.MipmapMode = ESamplerMipmapMode::Nearest;
			Desc.AddressU = ESamplerAddressMode::ClampToEdge;
			Desc.AddressV = ESamplerAddressMode::ClampToEdge;
			Desc.AddressW = ESamplerAddressMode::ClampToEdge;
			return Desc;
		}

		static auto PointRepeat() -> FRHISamplerDesc
		{
			FRHISamplerDesc Desc = PointClamp();
			Desc.AddressU = ESamplerAddressMode::Repeat;
			Desc.AddressV = ESamplerAddressMode::Repeat;
			Desc.AddressW = ESamplerAddressMode::Repeat;
			return Desc;
		}

		static auto LinearClamp() -> FRHISamplerDesc
		{
			FRHISamplerDesc Desc;
			Desc.MinFilter = ESamplerFilter::Linear;
			Desc.MagFilter = ESamplerFilter::Linear;
			Desc.MipmapMode = ESamplerMipmapMode::Linear;
			Desc.AddressU = ESamplerAddressMode::ClampToEdge;
			Desc.AddressV = ESamplerAddressMode::ClampToEdge;
			Desc.AddressW = ESamplerAddressMode::ClampToEdge;
			return Desc;
		}

		static auto LinearRepeat() -> FRHISamplerDesc
		{
			FRHISamplerDesc Desc = LinearClamp();
			Desc.AddressU = ESamplerAddressMode::Repeat;
			Desc.AddressV = ESamplerAddressMode::Repeat;
			Desc.AddressW = ESamplerAddressMode::Repeat;
			return Desc;
		}

		static auto AnisotropicClamp(float InMaxAnisotropy = 8.0f) -> FRHISamplerDesc
		{
			FRHISamplerDesc Desc = LinearClamp();
			Desc.bEnableAnisotropy = true;
			Desc.MaxAnisotropy = InMaxAnisotropy;
			return Desc;
		}

		static auto AnisotropicRepeat(float InMaxAnisotropy = 8.0f) -> FRHISamplerDesc
		{
			FRHISamplerDesc Desc = LinearRepeat();
			Desc.bEnableAnisotropy = true;
			Desc.MaxAnisotropy = InMaxAnisotropy;
			return Desc;
		}

		ESamplerFilter MinFilter = ESamplerFilter::Linear;
		ESamplerFilter MagFilter = ESamplerFilter::Linear;
		ESamplerMipmapMode MipmapMode = ESamplerMipmapMode::Linear;

		ESamplerAddressMode AddressU = ESamplerAddressMode::ClampToEdge;
		ESamplerAddressMode AddressV = ESamplerAddressMode::ClampToEdge;
		ESamplerAddressMode AddressW = ESamplerAddressMode::ClampToEdge;

		float MipLodBias = 0.0f;
		bool bEnableAnisotropy = false;
		float MaxAnisotropy = 1.0f;

		bool bEnableCompare = false;
		ESamplerCompareOp CompareOp = ESamplerCompareOp::Always;

		float MinLod = 0.0f;
		float MaxLod = 1000.0f;
		ESamplerBorderColor BorderColor = ESamplerBorderColor::FloatTransparentBlack;
		bool bUnnormalizedCoordinates = false;
	};

	// Represents backend sampler state used by texture bindings.
	class FRHISampler : public FRHIResource
	{
	public:
		FRHISampler()
			: FRHIResource(ERHIResourceType::Sampler)
		{
		}

		virtual auto IsImmutable() const -> bool { return false; }
	};

	// Selects filled or line rasterization for pipeline primitives.
	enum class ERHIPolygonMode : uint8
	{
		Fill,
		Line,
		Count,
	};

	enum class ERHICullMode : uint8
	{
		None,
		Front,
		Back,
		Count,
	};

	enum class ERHIFrontFace : uint8
	{
		Clockwise,
		CounterClockwise,
		Count,
	};

	struct FRasterizerStateInitializerRHI
	{
		ERHIPolygonMode PolygonMode = ERHIPolygonMode::Fill;
		ERHICullMode CullMode = ERHICullMode::Back;
		ERHIFrontFace FrontFace = ERHIFrontFace::Clockwise;
		bool bEnableDepthClamp = false;
		bool bEnableDepthBias = false;
		float DepthBiasConstantFactor = 0.0f;
		float DepthBiasClamp = 0.0f;
		float DepthBiasSlopeFactor = 0.0f;
		float LineWidth = 1.0f;

		auto operator==(const FRasterizerStateInitializerRHI&) const -> bool = default;
	};

	enum class ERHIDepthCompareOp : uint8
	{
		Never,
		Less,
		Equal,
		LessOrEqual,
		Greater,
		NotEqual,
		GreaterOrEqual,
		Always,
		Count,
		DepthNear = Greater,
		DepthNearOrEqual = GreaterOrEqual,
		DepthFarther = Less,
		DepthFartherOrEqual = LessOrEqual,
	};

	enum class ERHIStencilOp : uint8
	{
		Keep,
		Zero,
		Replace,
		IncrementClamp,
		DecrementClamp,
		Invert,
		IncrementWrap,
		DecrementWrap,
		Count,
	};

	// Defines one independently configured face of stencil testing.
	struct FRHIStencilFaceState
	{
		ERHIDepthCompareOp CompareOp = ERHIDepthCompareOp::Always;
		ERHIStencilOp FailOp = ERHIStencilOp::Keep;
		ERHIStencilOp PassOp = ERHIStencilOp::Keep;
		ERHIStencilOp DepthFailOp = ERHIStencilOp::Keep;

		auto operator==(const FRHIStencilFaceState&) const -> bool = default;
	};

	// Defines immutable depth and independent front/back stencil behavior.
	struct FDepthStencilStateInitializerRHI
	{
		bool bEnableTest = false;
		bool bEnableWrite = false;
		ERHIDepthCompareOp CompareOp = ERHIDepthCompareOp::Less;
		bool bEnableStencil = false;
		FRHIStencilFaceState FrontFace;
		FRHIStencilFaceState BackFace;
		uint32 StencilCompareMask = 0xff;
		uint32 StencilWriteMask = 0xff;
		uint32 StencilReference = 0;

		auto operator==(const FDepthStencilStateInitializerRHI&) const -> bool = default;
	};

	// Defines immutable multisample behavior and must match the pass layout.
	struct FRHIMultisampleState
	{
		uint8 RasterSamples = 1;
		bool bEnableAlphaToCoverage = false;

		auto operator==(const FRHIMultisampleState&) const -> bool = default;
	};

	enum class ERHIBlendFactor : uint8
	{
		Zero,
		One,
		SrcColor,
		OneMinusSrcColor,
		DstColor,
		OneMinusDstColor,
		SrcAlpha,
		OneMinusSrcAlpha,
		DstAlpha,
		OneMinusDstAlpha,
		ConstantColor,
		OneMinusConstantColor,
		ConstantAlpha,
		OneMinusConstantAlpha,
		SrcAlphaSaturate,
		Count,
	};

	enum class ERHIBlendOp : uint8
	{
		Add,
		Subtract,
		ReverseSubtract,
		Min,
		Max,
		Count,
	};

	enum class ERHIColorWriteMask : uint8
	{
		None = 0,
		Red = 1 << 0,
		Green = 1 << 1,
		Blue = 1 << 2,
		Alpha = 1 << 3,
		All = (1 << 0) | (1 << 1) | (1 << 2) | (1 << 3),
	};
	ENUM_CLASS_FLAGS(ERHIColorWriteMask);

	struct FRHIColorBlendState
	{
		bool bEnable = false;
		ERHIBlendFactor SrcColorFactor = ERHIBlendFactor::One;
		ERHIBlendFactor DstColorFactor = ERHIBlendFactor::Zero;
		ERHIBlendOp ColorOp = ERHIBlendOp::Add;
		ERHIBlendFactor SrcAlphaFactor = ERHIBlendFactor::One;
		ERHIBlendFactor DstAlphaFactor = ERHIBlendFactor::Zero;
		ERHIBlendOp AlphaOp = ERHIBlendOp::Add;
		ERHIColorWriteMask ColorWriteMask = ERHIColorWriteMask::All;

		static auto StraightAlpha() -> FRHIColorBlendState
		{
			return {
				.bEnable = true,
				.SrcColorFactor = ERHIBlendFactor::SrcAlpha,
				.DstColorFactor = ERHIBlendFactor::OneMinusSrcAlpha,
				.ColorOp = ERHIBlendOp::Add,
				.SrcAlphaFactor = ERHIBlendFactor::One,
				.DstAlphaFactor = ERHIBlendFactor::OneMinusSrcAlpha,
				.AlphaOp = ERHIBlendOp::Add,
				.ColorWriteMask = ERHIColorWriteMask::All,
			};
		}

		auto operator==(const FRHIColorBlendState&) const -> bool = default;
	};

	using FBlendStateInitializerRHI = std::array<FRHIColorBlendState, MaxSimultaneousRenderTargets>;

	// Vulkan and Metal bake these immutable CPU descriptions into a native PSO.
	class FRHIRasterizerState
	{
	public:
		explicit FRHIRasterizerState(const FRasterizerStateInitializerRHI& InInitializer) : Initializer(InInitializer) {}
		auto GetInitializer() const -> const FRasterizerStateInitializerRHI& { return Initializer; }
	private:
		FRasterizerStateInitializerRHI Initializer;
	};
	using FRasterizerStateRHIRef = std::shared_ptr<const FRHIRasterizerState>;
	RHI_API auto RHICreateRasterizerState(const FRasterizerStateInitializerRHI& Initializer = {}) -> FRasterizerStateRHIRef;

	class FRHIDepthStencilState
	{
	public:
		explicit FRHIDepthStencilState(const FDepthStencilStateInitializerRHI& InInitializer) : Initializer(InInitializer) {}
		auto GetInitializer() const -> const FDepthStencilStateInitializerRHI& { return Initializer; }
	private:
		FDepthStencilStateInitializerRHI Initializer;
	};
	using FDepthStencilStateRHIRef = std::shared_ptr<const FRHIDepthStencilState>;
	RHI_API auto RHICreateDepthStencilState(const FDepthStencilStateInitializerRHI& Initializer = {}) -> FDepthStencilStateRHIRef;

	class FRHIBlendState
	{
	public:
		explicit FRHIBlendState(const FBlendStateInitializerRHI& InInitializer) : Initializer(InInitializer) {}
		auto GetInitializer() const -> const FBlendStateInitializerRHI& { return Initializer; }
	private:
		FBlendStateInitializerRHI Initializer;
	};
	using FBlendStateRHIRef = std::shared_ptr<const FRHIBlendState>;
	RHI_API auto RHICreateBlendState(const FBlendStateInitializerRHI& Initializer = {}) -> FBlendStateRHIRef;

	// Collects all immutable state required to create a graphics pipeline.
	class FGraphicsPipelineStateInitializer
	{
	public:
		FBoundShaders BoundShaders;

		FRHIRenderTargetLayout RenderTargetLayout{};

		FRHIVertexDeclaration* VertexDeclaration = nullptr;

		FPipelineLayoutDesc PipelineLayout;

		FRasterizerStateRHIRef RasterizerState = RHICreateRasterizerState();

		FRHIMultisampleState MultisampleState;

		FDepthStencilStateRHIRef DepthStencilState = RHICreateDepthStencilState();

		FBlendStateRHIRef BlendState = RHICreateBlendState();

		// Defines how submitted vertices are assembled into primitives.
		enum class EPrimitiveTopology : uint8
		{
			TriangleList,
			LineList,
			Count,
		};

		EPrimitiveTopology PrimitiveTopology = EPrimitiveTopology::TriangleList;

		auto SetRenderTargets(const FRHIRenderTargetLayout& Targets) -> void
		{
			RenderTargetLayout = Targets;
			MultisampleState.RasterSamples = Targets.NumColorRenderTargets
				? Targets.ColorAttachments[0].RenderTarget.NumSamples : Targets.DepthStencilAttachment.NumSamples;
		}

		auto operator==(const FGraphicsPipelineStateInitializer&) const -> bool = default;

		RHI_API auto IsValid() const -> bool;
	};

	// Collects the shader and reflected layout required to create a compute pipeline.
	class FComputePipelineStateInitializer
	{
	public:
		FRHIShader* ComputeShader = nullptr;
		FPipelineLayoutDesc PipelineLayout;

		RHI_API auto IsValid() const -> bool;
	};

	// Describes one non-indexed direct draw, including instancing.
	struct FRHIDrawArguments
	{
		uint32 VertexCount = 0;
		uint32 InstanceCount = 1;
		uint32 FirstVertex = 0;
		uint32 FirstInstance = 0;

		auto operator==(const FRHIDrawArguments&) const -> bool = default;
	};

	// Describes one indexed direct draw, including base vertex and instancing.
	struct FRHIDrawIndexedArguments
	{
		uint32 IndexCount = 0;
		uint32 InstanceCount = 1;
		uint32 FirstIndex = 0;
		int32 VertexOffset = 0;
		uint32 FirstInstance = 0;

		auto operator==(const FRHIDrawIndexedArguments&) const -> bool = default;
	};

	// Portable GPU-authored records. Layout is frozen to the native Vulkan ABI.
	struct FRHIDrawIndirectArguments
	{
		uint32 VertexCount = 0;
		uint32 InstanceCount = 0;
		uint32 FirstVertex = 0;
		uint32 FirstInstance = 0;
	};

	struct FRHIDrawIndexedIndirectArguments
	{
		uint32 IndexCount = 0;
		uint32 InstanceCount = 0;
		uint32 FirstIndex = 0;
		int32 VertexOffset = 0;
		uint32 FirstInstance = 0;
	};

	struct FRHIDispatchIndirectArguments
	{
		uint32 GroupCountX = 0;
		uint32 GroupCountY = 0;
		uint32 GroupCountZ = 0;
	};

	static_assert(std::is_standard_layout_v<FRHIDrawIndirectArguments>
		&& sizeof(FRHIDrawIndirectArguments) == 16
		&& alignof(FRHIDrawIndirectArguments) == alignof(uint32)
		&& offsetof(FRHIDrawIndirectArguments, InstanceCount) == 4
		&& offsetof(FRHIDrawIndirectArguments, FirstVertex) == 8
		&& offsetof(FRHIDrawIndirectArguments, FirstInstance) == 12);
	static_assert(std::is_standard_layout_v<FRHIDrawIndexedIndirectArguments>
		&& sizeof(FRHIDrawIndexedIndirectArguments) == 20
		&& alignof(FRHIDrawIndexedIndirectArguments) == alignof(uint32)
		&& std::is_signed_v<decltype(FRHIDrawIndexedIndirectArguments::VertexOffset)>
		&& offsetof(FRHIDrawIndexedIndirectArguments, InstanceCount) == 4
		&& offsetof(FRHIDrawIndexedIndirectArguments, FirstIndex) == 8
		&& offsetof(FRHIDrawIndexedIndirectArguments, VertexOffset) == 12
		&& offsetof(FRHIDrawIndexedIndirectArguments, FirstInstance) == 16);
	static_assert(std::is_standard_layout_v<FRHIDispatchIndirectArguments>
		&& sizeof(FRHIDispatchIndirectArguments) == 12
		&& alignof(FRHIDispatchIndirectArguments) == alignof(uint32));

	// Render-pass operations and transitions do not affect pipeline compatibility.
	// Valid layouts have one raster sample count and matching single-sample resolves.
	struct FGraphicsPipelineRenderTargets
	{
		std::array<EPixelFormat, MaxSimultaneousRenderTargets> ColorFormats{};
		std::array<bool, MaxSimultaneousRenderTargets> Resolve{};
		EPixelFormat DepthStencilFormat = EPixelFormat::Unknown;
		uint8 NumColorRenderTargets = 0;
		bool bReadOnlyDepth = false;

		FGraphicsPipelineRenderTargets() = default;
		explicit FGraphicsPipelineRenderTargets(const FRHIRenderTargetLayout& Layout)
			: NumColorRenderTargets(Layout.NumColorRenderTargets)
		{
			check(NumColorRenderTargets <= MaxSimultaneousRenderTargets);
			for (uint32 Index = 0; Index < NumColorRenderTargets; ++Index)
			{
				ColorFormats[Index] = Layout.ColorAttachments[Index].RenderTarget.Format;
				Resolve[Index] = Layout.ColorAttachments[Index].bHasResolveTarget;
			}
			if (Layout.bHasDepthStencil)
			{
				DepthStencilFormat = Layout.DepthStencilAttachment.Format;
				bReadOnlyDepth = IsReadOnlyDepthAccess(Layout.DepthStencilAccess);
			}
		}
		auto operator==(const FGraphicsPipelineRenderTargets&) const -> bool = default;
	};

	// Canonical immutable identity. Shared descriptions are interned by value;
	// copies retain their CPU-only data independently of backend/device lifetime.
	struct FGraphicsPipelineStateKey
	{
		FShaderTargetIdentity Target;
		EShaderCodeFormat CodeFormat = EShaderCodeFormat::Spirv15;
		FXxHash128 VertexShaderHash;
		FXxHash128 FragmentShaderHash;
		FXxHash128 VertexShaderIdentity{};
		FXxHash128 FragmentShaderIdentity{};
		std::string VertexEntryPoint;
		std::string FragmentEntryPoint;
		FGraphicsPipelineRenderTargets RenderTargets;
		std::shared_ptr<const std::vector<FRHIVertexElementIdentity>> VertexElements;
		std::shared_ptr<const FPipelineLayoutDesc> PipelineLayout;
		FRasterizerStateInitializerRHI RasterizerState;
		FRHIMultisampleState MultisampleState;
		FDepthStencilStateInitializerRHI DepthStencilState;
		std::shared_ptr<const std::vector<FRHIColorBlendState>> ColorBlendStates;
		FGraphicsPipelineStateInitializer::EPrimitiveTopology PrimitiveTopology =
			FGraphicsPipelineStateInitializer::EPrimitiveTopology::TriangleList;

		auto operator==(const FGraphicsPipelineStateKey&) const -> bool = default;
	};

	struct FGraphicsPipelineStateKeyHasher
	{
		RHI_API auto operator()(const FGraphicsPipelineStateKey& Key) const -> size_t;
	};

	enum class ERHIGraphicsPipelineError : uint8
	{
		InvalidFixedState,
		InvalidBlendState,
		MissingShaders,
		ShaderStageMismatch,
		ShaderTargetMismatch,
		InvalidReflectedLayout,
		InvalidPushConstants,
		InvalidRenderTargets,
		SampleCountMismatch,
		MissingDepthAttachment,
		MissingStencilAttachment,
		MissingVertexDeclaration,
		InvalidVertexDeclaration,
		InconsistentVertexStream,
		OverlappingVertexElements,
		TooManyColorAttachments,
		UnsupportedSampleCount,
		UnsupportedFillMode,
		UnsupportedDepthClamp,
		UnsupportedWideLines,
	};

	RHI_API auto ToString(ERHIGraphicsPipelineError Error) -> std::string_view;

	// CPU-only validation shared by PSO precache descriptions and native requests.
	// Elements after the first None are outside the RHI declaration identity.
	RHI_API auto ValidateVertexDeclarationElements(const FVertexDeclarationElementList& Elements)
		-> std::expected<void, ERHIGraphicsPipelineError>;

	// Validates and canonicalizes one complete graphics initializer.
	RHI_API auto BuildGraphicsPipelineStateKey(
		const FGraphicsPipelineStateInitializer& Initializer,
		const FRHICapabilities* Capabilities) -> std::expected<FGraphicsPipelineStateKey, ERHIGraphicsPipelineError>;

	// Canonical immutable identity used by compute-pipeline caches.
	struct FComputePipelineStateKey
	{
		FShaderTargetIdentity Target;
		EShaderCodeFormat CodeFormat = EShaderCodeFormat::Spirv15;
		FXxHash128 ComputeShaderHash;
		std::array<uint32, 3> ComputeThreadGroupSize{};
		FXxHash128 ShaderIdentity{};
		std::string EntryPoint;
		std::shared_ptr<const FPipelineLayoutDesc> PipelineLayout;

		auto operator==(const FComputePipelineStateKey&) const -> bool = default;
	};

	struct FComputePipelineStateKeyHasher
	{
		RHI_API auto operator()(const FComputePipelineStateKey& Key) const -> size_t;
	};

	inline auto GetPipelineKeyOwnedBytes(const FGraphicsPipelineStateKey& Key) -> uint64
	{ return sizeof(Key) + Key.VertexEntryPoint.capacity() + Key.FragmentEntryPoint.capacity() + 2; }
	inline auto GetPipelineKeyOwnedBytes(const FComputePipelineStateKey& Key) -> uint64
	{ return sizeof(Key) + Key.EntryPoint.capacity() + 1; }

	enum class ERHIComputePipelineError : uint8
	{
		MissingShader,
		ShaderStageMismatch,
		ShaderTargetMismatch,
		InvalidReflectedLayout,
		InvalidPushConstants,
		OverlappingPushConstants,
		MissingDispatchLimits,
	};

	RHI_API auto ToString(ERHIComputePipelineError Error) -> std::string_view;

	// Validates and canonicalizes one complete compute initializer.
	RHI_API auto BuildComputePipelineStateKey(
		const FComputePipelineStateInitializer& Initializer,
		const FRHICapabilities* Capabilities) -> std::expected<FComputePipelineStateKey, ERHIComputePipelineError>;

	// Describes the byte size, element stride, and allowed usages of a buffer.
	struct FRHIBufferDesc
	{
		uint32 Size{};
		uint32 Stride{};
		EBufferUsageFlags Usage{};

		FRHIBufferDesc() = default;
		FRHIBufferDesc(uint32 InSize, uint32 InStride, EBufferUsageFlags InUsage)
			: Size(InSize)
			, Stride(InStride)
			, Usage(InUsage)
		{
		}

		static auto Null() -> FRHIBufferDesc
		{
			return {0, 0, EBufferUsageFlags::NullResource};
		}

		auto IsNull() const -> bool
		{
			if (EnumHasAnyFlags(Usage, EBufferUsageFlags::NullResource))
			{
				// The null resource descriptor should have its other fields zeroed, and no additional flags.
				check(Size == 0 && Stride == 0 && Usage == EBufferUsageFlags::NullResource);
				return true;
			}

			return false;
		}
	};

	// References caller-owned initial buffer bytes consumed during resource creation.
	struct FResourceArrayUploadInfo
	{
		const void* Data = nullptr;
		uint32 Size = 0;
	};

	// Adds initial upload data and diagnostic identity to buffer creation.
	struct FRHIBufferCreateDesc : public FRHIBufferDesc
	{
		ERHITransientAliasing Aliasing = ERHITransientAliasing::Disabled;
		static auto Create(const char* InDebugName, EBufferUsageFlags InUsage) -> FRHIBufferCreateDesc
		{
			return {InDebugName, InUsage};
		}

		static auto Create(const char* InDebugName, uint32 InSize, uint32 InStride, EBufferUsageFlags InUsage) -> FRHIBufferCreateDesc
		{
			return {InDebugName, InSize, InStride, InUsage};
		}

		static auto Create(const char* InDebugName, const FRHIBufferDesc& InDesc) -> FRHIBufferCreateDesc
		{
			return {InDebugName, InDesc};
		}

		static auto CreateNull(const char* InDebugName) -> FRHIBufferCreateDesc
		{
			return Create(InDebugName, 0, 0, EBufferUsageFlags::NullResource);
		}

		static auto CreateVertex(const char* InDebugName) -> FRHIBufferCreateDesc
		{
			return Create(InDebugName, EBufferUsageFlags::VertexBuffer);
		}

		static auto CreateVertex(const char* InDebugName, uint32 InSize) -> FRHIBufferCreateDesc
		{
			return Create(InDebugName, InSize, 0, EBufferUsageFlags::VertexBuffer);
		}

		static auto CreateIndex(const char* InDebugName) -> FRHIBufferCreateDesc
		{
			return Create(InDebugName, EBufferUsageFlags::IndexBuffer);
		}

		static auto CreateIndex(const char* InDebugName, uint32 InSize, uint32 InStride) -> FRHIBufferCreateDesc
		{
			return Create(InDebugName, InSize, InStride, EBufferUsageFlags::IndexBuffer);
		}

		FRHIBufferCreateDesc() = default;

		FRHIBufferCreateDesc(const char* InDebugName, EBufferUsageFlags InUsage)
			: DebugName(InDebugName)
		{
			Usage = InUsage;
		}

		FRHIBufferCreateDesc(const char* InDebugName, uint32 InSize, uint32 InStride, EBufferUsageFlags InUsage)
			: FRHIBufferDesc(InSize, InStride, InUsage)
			, DebugName(InDebugName)
		{
		}

		FRHIBufferCreateDesc(const char* InDebugName, const FRHIBufferDesc& InOtherDesc)
			: FRHIBufferDesc(InOtherDesc)
			, DebugName(InDebugName)
		{
		}

		FResourceArrayUploadInfo InitialData{};

		const char* DebugName = nullptr;
	};

	enum class ERHIBufferLifetimeUsage : uint8 { SingleDraw, SingleFrame, MultiFrame };
	struct FRHIUniformBufferResource
	{
		ERHIBindingType Type = ERHIBindingType::Texture;
		std::string StaticMemberName;
		auto operator==(const FRHIUniformBufferResource&) const -> bool = default;
	};
	struct FRHIUniformBufferLayout
	{
		uint32 ConstantBufferSize = 0;
		std::vector<FRHIUniformBufferResource> Resources;
		ERHIUniformBufferStaticSlot StaticSlot = ERHIUniformBufferStaticSlot::Count;
		RHI_API auto ComputeStaticLayoutId() const -> uint64;
		RHI_API static auto InstanceCulling() -> const FRHIUniformBufferLayout&;
		auto operator==(const FRHIUniformBufferLayout&) const -> bool = default;
	};
	struct FRHIBufferUploadStats
	{
		uint64 LiveBytes = 0;
		uint64 PeakBytes = 0;
		uint64 BackingLiveBytes = 0;
		uint64 BackingPeakBytes = 0;
		uint64 BackingReservedCapacity = 0;
	};
	RHI_API auto GetBufferUploadStats() -> FRHIBufferUploadStats;

	// GPU buffer identity; usage and views describe how commands consume its contents.
	class FRHIBuffer : public FRHIViewableResource
	{
	public:
		RHI_API explicit FRHIBuffer(const FRHIBufferCreateDesc& InCreateDesc);
		RHI_API ~FRHIBuffer() override;
		// Suballocated pages can have ownership outside the graph's control.
		virtual bool SupportsQueueHandoffs() const { return true; }
#if ENABLE_RHI_VALIDATION
		// Deferred uses must retain the backing selected at encoding, even after a discard write.
		virtual auto GetValidationBacking() const -> const FRHIBuffer* { return this; }
		auto GetValidationState() const -> RHIValidation::FBufferState& { return GetValidationBacking()->GetBackingState(); }
#endif

		auto GetDesc() const -> FRHIBufferDesc const& { return Desc; }

		/** @return The number of bytes in the buffer. */
		auto GetSize() const -> uint32 { return Desc.Size; }

		/** @return The stride in bytes of the buffer. */
		auto GetStride() const -> uint32 { return Desc.Stride; }

		/** @return The usage flags used to create the buffer. */
		auto GetUsage() const -> EBufferUsageFlags { return Desc.Usage; }

		// Called by the recording thread for discard locks only. A null mapping uses
		// the existing owned upload path; native allocation and waits are forbidden.
		virtual auto TryAcquireMappedWrite(uint32 Offset, uint32 Size)
			-> std::shared_ptr<FRHIBufferMappedWrite> { return {}; }
		virtual auto PrepareDiscardWrite(IRHICommandContext& Context) -> void {}

	protected:
		FRHIBufferDesc Desc;
#if ENABLE_RHI_VALIDATION
	private:
		friend struct RHIValidation::FResourceIdentity;
		RHI_API auto GetBackingState() const -> RHIValidation::FBufferState&;
		mutable TAtomicSharedPtr<RHIValidation::FBufferState> ValidationState;
#endif
	};

	// Layout-defined shader parameters. Native backends own the current allocation;
	// pending initial bytes survive an unsubmitted preparation list.
	class FRHIUniformBuffer : public FRHIResource
	{
	public:
		RHI_API FRHIUniformBuffer(const FRHIUniformBufferLayout& InLayout,
			ERHIBufferLifetimeUsage Usage, FByteView InitialData,
			std::span<FRHIResource* const> References);
		auto GetLayout() const -> const FRHIUniformBufferLayout& { return Layout; }
		auto GetStaticLayoutId() const -> uint64 { return StaticLayoutId; }
		auto GetSize() const -> uint32 { return Layout.ConstantBufferSize; }
		auto GetLifetimeUsage() const -> ERHIBufferLifetimeUsage { return LifetimeUsage; }
		auto GetResourceTable() const -> std::span<const TRefCountPtr<FRHIResource>> { return ResourceTable; }
		// Ordered RHI replay only. Updating does not refresh existing shader bindings.
		RHI_API virtual auto UpdateContents(FByteView Data,
			std::span<FRHIResource* const> References) -> void;
		auto GetPendingData() const -> const std::shared_ptr<const FRHIBufferUploadData>& { return PendingData; }
		auto GetPendingReferences() const -> std::span<const TRefCountPtr<FRHIResource>> { return PendingReferences; }
	protected:
		// Native backends initialize their own storage directly from the caller's bytes.
		RHI_API FRHIUniformBuffer(const FRHIUniformBufferLayout& InLayout,
			ERHIBufferLifetimeUsage Usage, std::span<FRHIResource* const> References);
	private:
		friend class FRHICommandListBase;
		// Recording-thread values; accepted commands retain their own references.
		RHI_API auto SetResourceTable(std::span<FRHIResource* const> References) -> void;
		const FRHIUniformBufferLayout Layout;
		const uint64 StaticLayoutId;
		const ERHIBufferLifetimeUsage LifetimeUsage;
		std::vector<TRefCountPtr<FRHIResource>> ResourceTable;
		std::shared_ptr<const FRHIBufferUploadData> PendingData;
		std::vector<TRefCountPtr<FRHIResource>> PendingReferences;
	};

	inline auto IsBufferResource(const FRHIResource* Resource) -> bool
	{
		return Resource && Resource->GetResourceType() == ERHIResourceType::Buffer;
	}

	// Selects the shader-visible interpretation of a buffer range.
	enum class ERHIBufferViewType : uint8
	{
		Uniform,
		StructuredStorage,
		ByteAddressStorage,
		Formatted
	};

	// Names one exact nonempty byte range and its immutable shader interpretation.
	struct FRHIBufferViewDesc
	{
		uint64 Offset = 0;
		uint64 Size = 0;
		ERHIBufferViewType Type = ERHIBufferViewType::Uniform;
		EPixelFormat Format = EPixelFormat::Unknown;

		auto operator==(const FRHIBufferViewDesc&) const -> bool = default;
	};

	// Selects how one texture subresource range may be consumed.
	enum class ERHITextureViewUsage : uint8
	{
		Sampled,
		Storage,
		ColorAttachment,
		DepthStencilAttachment,
		TransferSource,
		TransferDestination
	};

	// Selects the initial portable image-view shapes supported by the RHI.
	enum class ERHITextureViewDimension : uint8
	{
		Texture2D,
		Texture2DArray,
		Texture3D,
		TextureCube,
		TextureCubeArray
	};

	// Names one exact immutable texture subresource interpretation.
	struct FRHITextureViewDesc
	{
		ERHITextureViewUsage Usage = ERHITextureViewUsage::Sampled;
		ERHITextureViewDimension Dimension = ERHITextureViewDimension::Texture2D;
		EPixelFormat Format = EPixelFormat::Unknown;
		FRHITextureSubresourceRange Range{};

		auto operator==(const FRHITextureViewDesc&) const -> bool = default;
	};

	// Builders distinguish an omitted count from an explicitly empty range.
	struct FRHIViewDesc
	{
		enum class EViewType : uint8 { BufferSRV, BufferUAV, TextureSRV, TextureUAV };
		enum class EBufferType : uint8 { Structured, Raw, Typed, AccelerationStructure };

		struct FViewInfo
		{
			EViewType Type;
			FRHIBufferViewDesc Buffer{};
			FRHITextureViewDesc Texture{};
			uint32 Stride = 0;
			auto IsBuffer() const -> bool { return Type == EViewType::BufferSRV || Type == EViewType::BufferUAV; }
			auto IsSRV() const -> bool { return Type == EViewType::BufferSRV || Type == EViewType::TextureSRV; }
			auto operator==(const FViewInfo&) const -> bool = default;
		};

		static auto CreateBufferSRV() -> FRHIViewDesc { return FRHIViewDesc(EViewType::BufferSRV); }
		static auto CreateBufferUAV() -> FRHIViewDesc { return FRHIViewDesc(EViewType::BufferUAV); }
		static auto CreateTextureSRV() -> FRHIViewDesc { return FRHIViewDesc(EViewType::TextureSRV); }
		static auto CreateTextureUAV() -> FRHIViewDesc { return FRHIViewDesc(EViewType::TextureUAV); }

		auto IsBuffer() const -> bool { return FViewInfo{Type}.IsBuffer(); }
		auto IsTexture() const -> bool { return !IsBuffer(); }
		auto IsSRV() const -> bool { return FViewInfo{Type}.IsSRV(); }
		auto IsUAV() const -> bool { return !IsSRV(); }
		auto SetFormat(EPixelFormat Value) -> FRHIViewDesc& { Format = Value; return *this; }
		auto SetType(EBufferType Value) -> FRHIViewDesc& { BufferType = Value; return *this; }
		auto SetStride(uint32 Value) -> FRHIViewDesc& { Stride = Value; return *this; }
		auto SetOffsetInBytes(uint64 Value) -> FRHIViewDesc& { Offset = Value; return *this; }
		auto SetNumElements(uint64 Value) -> FRHIViewDesc& { Elements = Value; return *this; }
		auto SetAtomicCounter(bool Value) -> FRHIViewDesc& { Counter = Value; return *this; }
		auto SetAppendBuffer(bool Value) -> FRHIViewDesc& { Append = Value; return *this; }
		auto SetDisableSRGB(bool Value) -> FRHIViewDesc& { DisableSRGB = Value; return *this; }
		auto SetPlane(ERHITextureAspect Value) -> FRHIViewDesc& { Plane = Value; return *this; }
		auto SetDimension(ERHITextureViewDimension Value) -> FRHIViewDesc& { Dimension = Value; return *this; }
		auto SetMipLevel(uint32 Mip) -> FRHIViewDesc& { return SetMipRange(Mip, 1); }
		auto SetMipRange(uint32 First, uint32 Count) -> FRHIViewDesc& { Mips = {First, Count}; return *this; }
		// Cube dimensions count cubes. All resolved ranges count physical layers.
		auto SetArrayRange(uint32 First, uint32 Count) -> FRHIViewDesc& { Slices = {First, Count}; return *this; }

		RHI_API auto GetViewInfo(const FRHIViewableResource* Resource) const -> std::expected<FViewInfo, const char*>;

	private:
		explicit FRHIViewDesc(EViewType InType) : Type(InType) {}
		EViewType Type;
		EPixelFormat Format = EPixelFormat::Unknown;
		std::optional<EBufferType> BufferType;
		std::optional<uint32> Stride;
		std::optional<uint64> Offset, Elements;
		std::optional<ERHITextureAspect> Plane;
		std::optional<ERHITextureViewDimension> Dimension;
		struct FRange { uint32 First, Count; };
		std::optional<FRange> Mips, Slices;
		bool Counter = false, Append = false, DisableSRGB = false;
	};

	class FRHIView : public FRHIResource
	{
	public:
		auto GetResource() const -> FRHIViewableResource* { return Resource.GetReference(); }
		auto GetDesc() const -> const FRHIViewDesc::FViewInfo& { return Desc; }
		auto GetBuffer() const -> FRHIBuffer* { require(Desc.IsBuffer()); return static_cast<FRHIBuffer*>(GetResource()); }
		auto GetTexture() const -> FRHITexture* { require(!Desc.IsBuffer()); return static_cast<FRHITexture*>(GetResource()); }
		auto GetBindlessHandle() const -> std::optional<uint32> { return std::nullopt; }

	protected:
		RHI_API FRHIView(ERHIResourceType Role, FRHIViewableResource* Parent, const FRHIViewDesc& Request);

	private:
		const TRefCountPtr<FRHIViewableResource> Resource;
		const FRHIViewDesc::FViewInfo Desc;
	};

	class FRHIShaderResourceView : public FRHIView
	{
	public:
		FRHIShaderResourceView(FRHIViewableResource* Parent, const FRHIViewDesc& Request)
			: FRHIView(ERHIResourceType::ShaderResourceView, Parent, Request) {}
	};

	class FRHIUnorderedAccessView : public FRHIView
	{
	public:
		FRHIUnorderedAccessView(FRHIViewableResource* Parent, const FRHIViewDesc& Request)
			: FRHIView(ERHIResourceType::UnorderedAccessView, Parent, Request) {}
	};

	inline auto IsShaderView(ERHIResourceType Type) -> bool
	{
		return Type == ERHIResourceType::ShaderResourceView || Type == ERHIResourceType::UnorderedAccessView;
	}

	inline auto MatchesShaderView(const FRHIResource* Resource, ERHIBindingType Binding) -> bool
	{
		if (!Resource || !IsShaderView(Resource->GetResourceType())) return false;
		const auto& Info = static_cast<const FRHIView*>(Resource)->GetDesc();
		if (Info.IsBuffer())
			return IsBufferBinding(Binding) && IsBufferUAVBinding(Binding) != Info.IsSRV()
				&& IsTexelBufferBinding(Binding) == (Info.Buffer.Type == ERHIBufferViewType::Formatted);
		return Binding == (Info.IsSRV() ? ERHIBindingType::Texture : ERHIBindingType::StorageImage);
	}

	RHI_API auto CreateShaderBufferView(FRHICommandListBase& RHICmdList, FRHIBuffer* Buffer, ERHIBindingType Type, uint64 Offset, uint64 Size,
		EPixelFormat Format = EPixelFormat::Unknown) -> TRefCountPtr<FRHIView>;

	using FShaderResourceViewRHIRef = TRefCountPtr<FRHIShaderResourceView>;
	using FUnorderedAccessViewRHIRef = TRefCountPtr<FRHIUnorderedAccessView>;

	// Retains a uniform range independently of the dynamic bind offset.
	class FRHIUniformBufferView : public FRHIResource
	{
	public:
		FRHIUniformBufferView(FRHIBuffer* InBuffer, const FRHIBufferViewDesc& InDesc)
			: FRHIResource(ERHIResourceType::UniformBufferView), Buffer(InBuffer), Desc(InDesc)
		{
			require(InBuffer && InDesc.Type == ERHIBufferViewType::Uniform);
		}

		auto GetBuffer() const -> FRHIBuffer* { return Buffer.GetReference(); }
		auto GetDesc() const -> const FRHIBufferViewDesc& { return Desc; }

	protected:
		TRefCountPtr<FRHIBuffer> Buffer;
		FRHIBufferViewDesc Desc;
	};

	// Uniform bindings resolve their current immutable allocation on replay.
	inline auto IsUniformBufferResource(const FRHIResource* Resource) -> bool
	{
		return Resource && Resource->GetResourceType() == ERHIResourceType::UniformBuffer;
	}

	inline auto GetAttachmentExtent(const FRHITexture* Texture,
		const std::optional<FRHITextureSubresourceRange>& Range) -> FIntPoint
	{
		check(Texture);
		const uint32 Shift = Range ? std::min(Range->FirstMip, 31u) : 0u;
		return FIntPoint(std::max(1u, Texture->GetSizeX() >> Shift),
			std::max(1u, Texture->GetSizeY() >> Shift));
	}

	RHI_API auto MakeDefaultBufferViewDesc(
		const FRHIBuffer& Buffer,
		ERHIBufferViewType Type,
		EPixelFormat Format = EPixelFormat::Unknown) -> FRHIBufferViewDesc;
	RHI_API auto MakeDefaultTextureViewDesc(
		const FRHITexture& Texture,
		ERHITextureViewUsage Usage) -> FRHITextureViewDesc;
	// Tests an attachment/view description without exposing diagnostic details.
	RHI_API auto IsTextureViewDescValid(const FRHITexture* Texture,
		const FRHITextureViewDesc& Desc) -> bool;

	// Names one exact nonempty byte range copied between two buffers.
	struct FRHIBufferCopyRegion
	{
		uint64 SourceOffset = 0;
		uint64 DestinationOffset = 0;
		uint64 Size = 0;

		auto operator==(const FRHIBufferCopyRegion&) const -> bool = default;
	};

	// Defines a backend-neutral three-dimensional texel offset.
	struct FRHITextureOffset3D
	{
		int32 X = 0;
		int32 Y = 0;
		int32 Z = 0;

		auto operator==(const FRHITextureOffset3D&) const -> bool = default;
	};

	// Defines a nonempty backend-neutral three-dimensional texel extent.
	struct FRHITextureExtent3D
	{
		uint32 Width = 0;
		uint32 Height = 0;
		uint32 Depth = 0;

		auto operator==(const FRHITextureExtent3D&) const -> bool = default;
	};

	// Names one buffer layout and one exact texture region for a directional copy.
	struct FRHIBufferTextureCopyRegion
	{
		uint64 BufferOffset = 0;
		uint32 BufferRowLength = 0;
		uint32 BufferImageHeight = 0;
		ERHITextureAspect TextureAspect = ERHITextureAspect::Color;
		uint32 TextureMip = 0;
		uint32 TextureFirstArrayLayer = 0;
		uint32 TextureNumArrayLayers = 1;
		FRHITextureOffset3D TextureOffset{};
		FRHITextureExtent3D TextureExtent{};

		auto operator==(const FRHIBufferTextureCopyRegion&) const -> bool = default;
	};

	// Names equal source and destination texture regions for an exact copy.
	struct FRHITextureCopyRegion
	{
		ERHITextureAspect SourceAspect = ERHITextureAspect::Color;
		uint32 SourceMip = 0;
		uint32 SourceFirstArrayLayer = 0;
		ERHITextureAspect DestinationAspect = ERHITextureAspect::Color;
		uint32 DestinationMip = 0;
		uint32 DestinationFirstArrayLayer = 0;
		uint32 NumArrayLayers = 1;
		FRHITextureOffset3D SourceOffset{};
		FRHITextureOffset3D DestinationOffset{};
		FRHITextureExtent3D Extent{};

		auto operator==(const FRHITextureCopyRegion&) const -> bool = default;
	};

	// Represents a backend graphics pipeline compatible with a fixed render-target layout.
	class FRHIGraphicsPipelineState : public FRHIResource
	{
	public:
		explicit FRHIGraphicsPipelineState(FRHIShader* Vertex = nullptr, FRHIShader* Fragment = nullptr)
			: FRHIResource(ERHIResourceType::PipelineState), Shaders{Vertex, Fragment}
		{
		}
		auto GetShaders() const -> const auto& { return Shaders; }
#if ENABLE_RHI_VALIDATION
		virtual auto GetValidationLayout() const -> std::shared_ptr<const FPipelineLayoutDesc> { return {}; }
		virtual bool MatchesValidationShader(const FRHIShader&) const { return true; }
		virtual auto GetValidationVertexElements() const -> FVertexDeclarationElementList { return {}; }
		virtual auto IsCompatibleWithPass(const FRHIRenderTargetLayout&) const -> bool { return true; }
#endif
	private:
		const std::array<TRefCountPtr<FRHIShader>, 2> Shaders;
	};

	// Represents a backend compute pipeline with one reflected layout.
	class FRHIComputePipelineState : public FRHIResource
	{
	public:
#if ENABLE_RHI_VALIDATION
		virtual auto GetValidationLayout() const -> std::shared_ptr<const FPipelineLayoutDesc> { return {}; }
		virtual bool MatchesValidationShader(const FRHIShader&) const { return true; }
#endif
		FRHIComputePipelineState()
			: FRHIResource(ERHIResourceType::PipelineState)
		{
		}
	};

	using FVertexDeclarationRHIRef = TRefCountPtr<FRHIVertexDeclaration>;
	using FViewportRHIRef = TRefCountPtr<FRHIViewport>;
	class FRHITextureViewCache
	{
	public:
		RHI_API auto GetOrCreateShaderView(FRHICommandListBase& RHICmdList, FRHITexture* Resource, const FRHIViewDesc& Desc) -> TRefCountPtr<FRHIView>;

	private:
		std::mutex Mutex;
		std::vector<TRefCountPtr<FRHIView>> ShaderViews;
	};
	using FSamplerRHIRef = TRefCountPtr<FRHISampler>;
	using FUniformBufferViewRHIRef = TRefCountPtr<FRHIUniformBufferView>;
	using FGraphicsPipelineStateRHIRef = TRefCountPtr<FRHIGraphicsPipelineState>;
	using FComputePipelineStateRHIRef = TRefCountPtr<FRHIComputePipelineState>;
	using FGPUTimingQueryRHIRef = TRefCountPtr<FRHIGPUTimingQuery>;
} // namespace Durin
