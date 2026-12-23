#pragma once

#include "CoreMinimal.h"
#include "Misc/TargetIdentity.h"

// Must be identical across all modules that share RHI types.
#ifndef ENABLE_RHI_VALIDATION
	#define ENABLE_RHI_VALIDATION (DURIN_BUILD_DEBUG || DURIN_BUILD_RELEASE)
#endif

namespace Durin
{
	enum class EShaderRuntimeBackend : uint32 { Vulkan = 1, Metal = 2 };
	enum class EShaderCodeFormat : uint32 { Spirv15 = 1, Msl20Source = 2, MetalLibrary = 3 };

	struct FShaderTargetIdentity
	{
		EShaderTargetPlatform Platform = EShaderTargetPlatform::Win64;
		EShaderRuntimeBackend Backend = EShaderRuntimeBackend::Vulkan;
		EShaderCodeFormat IntermediateFormat = EShaderCodeFormat::Spirv15;
		EShaderCodeFormat OutputFormat = EShaderCodeFormat::Spirv15;
		// Canonical immutable target-settings profile digest; options belong to ShaderFormat.
		FXxHash128 SettingsDigest{};

		auto operator==(const FShaderTargetIdentity&) const -> bool = default;
	};

	inline constexpr FShaderTargetIdentity VulkanShaderTarget{};
	inline const FShaderTargetIdentity MetalShaderTarget{
		EShaderTargetPlatform::MacOS, EShaderRuntimeBackend::Metal,
		EShaderCodeFormat::Spirv15, EShaderCodeFormat::Msl20Source,
		FXxHash128::HashBuffer("Durin.ShaderTargetProfile.2.1", 29)};
	// Binary libraries use a distinct immutable profile; the editor source profile
	// above retains its original identity and serialized meaning.
	inline const FShaderTargetIdentity MetalLibraryShaderTarget{
		EShaderTargetPlatform::MacOS, EShaderRuntimeBackend::Metal,
		EShaderCodeFormat::Spirv15, EShaderCodeFormat::MetalLibrary,
		FXxHash128::HashBuffer("Durin.ShaderTargetProfile.MetalLibrary.1", sizeof("Durin.ShaderTargetProfile.MetalLibrary.1") - 1)};
	inline auto IsMetalShaderTarget(const FShaderTargetIdentity& Target) -> bool
	{
		return Target == MetalShaderTarget || Target == MetalLibraryShaderTarget;
	}

	constexpr uint32 FrameInFlight = 2;

	// Carries executor-owned RHI frame identity during ordered BeginFrame replay.
	struct FRHIBeginFrameArgs
	{
		uint64 FrameNumber = 0;
	};
	constexpr uint32 MaxSimultaneousRenderTargets = 8U;
	constexpr uint32 MaxSimultaneousRenderTargets_NumBits = 3U;
	static_assert(MaxSimultaneousRenderTargets <= (1U << MaxSimultaneousRenderTargets), "MaxSimultaneousRenderTargets exceeds the number of bits allocated for it.");

	constexpr uint32 MaxVertexElementCount = 17U;
	constexpr uint8 MaxVertexElementCount_NumBits = 5U;
	static_assert(MaxVertexElementCount <= (1U << MaxVertexElementCount_NumBits), "MaxVertexElementCount exceeds the number of bits allocated for it.");

	// Identifies the graphics API implemented by the active dynamic RHI.
	enum class ERHIInterface
	{
		OpenGL,
		Vulkan,
		D3D11,
		D3D12,
		Metal
	};

	// Identifies the programmable pipeline stage targeted by compiled shader code.
	enum class EShaderFrequency
	{
		Vertex,
		Fragment,
		Compute,
		RayGen,
		RayHitGroup,
		RayMiss,
		Count,
	};

	constexpr auto IsValidComputeThreadGroupSize(
		const std::array<uint32, 3>& Size) -> bool
	{
		return Size[0] != 0 && Size[0] <= 1024
			&& Size[1] != 0 && Size[1] <= 1024
			&& Size[2] != 0 && Size[2] <= 1024
			&& uint64(Size[0]) * Size[1] * Size[2] <= 1024;
	}

	// Graphics supports both draw and dispatch. AsyncCompute is compute-only.
	enum class ERHIPipeline : uint8
	{
		Graphics = 1 << 0,
		AsyncCompute = 1 << 1,

		None = 0,
		All = Graphics | AsyncCompute,
		Num = 2
	};

	constexpr auto IsSingleRHIPipeline(ERHIPipeline Pipeline) -> bool
	{
		return Pipeline == ERHIPipeline::Graphics || Pipeline == ERHIPipeline::AsyncCompute;
	}

	// Normalizes PCI vendor identifiers used for backend capability workarounds.
	enum class EGpuVendorId
	{
		Unknown = -1,
		NotQueried = 0, // Not queried yet

		Amd = 0x1002,
		ImgTec = 0x1010,
		Nvidia = 0x10DE,
		Arm = 0x13B5,
		Broadcom = 0x14E4,
		Qualcomm = 0x5143,
		Intel = 0x8086,
		Apple = 0x106B,
	};

	inline EGpuVendorId RHIConvertToGpuVendorId(uint32 VendorId)
	{
		switch (static_cast<EGpuVendorId>(VendorId))
		{
		case EGpuVendorId::NotQueried:
			return EGpuVendorId::NotQueried;

		case EGpuVendorId::Amd:
		case EGpuVendorId::ImgTec:
		case EGpuVendorId::Nvidia:
		case EGpuVendorId::Arm:
		case EGpuVendorId::Broadcom:
		case EGpuVendorId::Qualcomm:
		case EGpuVendorId::Intel:
		case EGpuVendorId::Apple:
			return static_cast<EGpuVendorId>(VendorId);

		default:
			return EGpuVendorId::Unknown;
		}
	}

	// Defines the packed storage and conversion format of a vertex attribute.
	enum class EVertexElementType : uint8
	{
		None = 0,
		Float1,
		Float2,
		Float3,
		Float4,
		PackedNormal,
		UByte4,
		UByte4N,
		Color,
		Short2,
		Short4,
		Short2N,
		Half2,
		Half4,
		Short4N,
		UShort2,
		UShort4,
		UShort2N,
		UShort4N,
		URGB10A2N,
		UInt,

		Count
	};

	// Defines the dimensional shape and array interpretation of an RHI texture.
	enum class ETextureDimension : uint8
	{
		Texture2D,
		Texture2DArray,
		Texture3D,
		TextureCube,
		TextureCubeArray
	};

	// Advertises the texture shapes implemented by the active backend.
	enum class ERHITextureDimensionFlags : uint8
	{
		None = 0,
		Texture2D = 1 << 0,
		Texture2DArray = 1 << 1,
		Texture3D = 1 << 2,
		TextureCube = 1 << 3,
		TextureCubeArray = 1 << 4,
	};
	ENUM_CLASS_FLAGS(ERHITextureDimensionFlags);

	// Advertises portable texture sample counts without exposing backend flags.
	enum class ERHISampleCountFlags : uint8
	{
		None = 0,
		Samples1 = 1 << 0,
		Samples2 = 1 << 1,
		Samples4 = 1 << 2,
		Samples8 = 1 << 3,
		Samples16 = 1 << 4,
	};
	ENUM_CLASS_FLAGS(ERHISampleCountFlags);

	// Identifies one cubemap face and its physical array-layer index.
	enum class ETextureCubeFace : uint8
	{
		PositiveX = 0,
		NegativeX = 1,
		PositiveY = 2,
		NegativeY = 3,
		PositiveZ = 4,
		NegativeZ = 5
	};

	inline constexpr uint16 TextureCubeFaceCount = 6;

	// Declares the allowed hardware usages of an RHI texture.
	enum class ETextureCreateFlags : uint64
	{
		None = 0,
		// Texture can be used as a render target
		RenderTargetable = 1ull << 0,
		// Texture can be used as a resolve target (MSAA back buffer, or for manual resolves of multisampled render targets).
		ResolveTargetable = 1ull << 1,
		// Texture can be used as a depth-stencil target
		DepthStencilTargetable = 1ull << 2,
		// Texture can be used as a shader resource.
		ShaderResource = 1ull << 3,
		// Texture can be bound as a storage image for shader read/write access.
		Storage = 1ull << 4,
		// Texture contents may be copied back to CPU memory for validation or tooling.
		CPUReadback = 1ull << 5,
		// Texture may be the source of an explicit GPU copy.
		SourceCopy = 1ull << 6,
		// Texture may be the destination of an explicit GPU copy.
		DestinationCopy = 1ull << 7
	};
	ENUM_CLASS_FLAGS(ETextureCreateFlags);

	/**
	 *	Resource usage flags - for vertex and index buffers.
	 */
	enum class EBufferUsageFlags : uint32
	{
		None = 0,

		/** The buffer will be written to once. */
		Static = 1 << 0,

		/** The buffer will be written to occasionally, GPU read only, CPU write only.  The data lifetime is until the next update, or the buffer is destroyed. */
		Dynamic = 1 << 1,

		/** The buffer's data will have a lifetime of one frame.  It MUST be written to each frame, or a new one created each frame. */
		Volatile = 1 << 2,

		/** Allows an unordered access view to be created for the buffer. */
		UnorderedAccess = 1 << 3,

		/** Create a byte address buffer, which is basically a structured buffer with a uint32 type. */
		ByteAddressBuffer = 1 << 4,

		/** Buffer that the GPU will use as a source for a copy. */
		SourceCopy = 1 << 5,

		/** Create a buffer which contains the arguments used by DispatchIndirect or DrawIndirect. */
		DrawIndirect = 1 << 7,

		/**
		 * Create a buffer that can be bound as a shader resource.
		 * This is only needed for buffer types which wouldn't ordinarily be used as a shader resource, like a vertex buffer.
		 */
		ShaderResource = 1 << 8,

		/** Request that this buffer is directly CPU accessible. */
		KeepCPUAccessible = 1 << 9,

		/** Buffer should go in fast vram (hint only). Requires BUF_Transient */
		FastVRAM = 1 << 10,

		/** Create a buffer that can be shared with an external RHI or process. */
		Shared = 1 << 12,

		/**
		 * Buffer contains opaque ray tracing acceleration structure data.
		 * Resources with this flag can't be bound directly to any shader stage and only can be used with ray tracing APIs.
		 * This flag is mutually exclusive with all other buffer flags except Static and ReservedResource.
		 */
		AccelerationStructure = 1 << 13,

		VertexBuffer = 1 << 14,
		IndexBuffer = 1 << 15,
		StructuredBuffer = 1 << 16,

		/** Buffer memory is allocated independently for multiple GPUs, rather than shared via driver aliasing */
		MultiGPUAllocate = 1 << 17,

		/**
		 * Tells the render graph to not bother transferring across GPUs in multi-GPU scenarios.  Useful for cases where
		 * a buffer is read back to the CPU (such as streaming request buffers), or written to each frame by CPU (such
		 * as indirect arg buffers), and the other GPU doesn't actually care about the data.
		 */
		MultiGPUGraphIgnore = 1 << 18,

		/** Allows buffer to be used as a scratch buffer for building ray tracing acceleration structure,
		 * which implies unordered access. Only changes the buffer alignment and can be combined with other flags.
		 **/
		RayTracingScratch = (1 << 19) | UnorderedAccess,

		/** The buffer is a placeholder for streaming, and does not contain an underlying GPU resource. */
		NullResource = 1 << 20,

		/** Buffer can be used as uniform buffer on platforms that do support uniform buffer objects. */
		UniformBuffer = 1 << 21,

		/**
		 * EXPERIMENTAL: Allow the buffer to be created as a reserved (AKA tiled/sparse/virtual) resource internally, without physical memory backing.
		 * May not be used with Dynamic and other buffer flags that prevent the resource from being allocated in local GPU memory.
		 */
		ReservedResource = 1 << 22,

		/** Buffer can be the destination of an explicit GPU copy. */
		DestinationCopy = 1 << 23,

		/** Buffer can be exposed through a formatted texel view. */
		FormattedBuffer = 1 << 24,

		/** Opt into bounded mapped discard versions for dynamic vertex, index and shader buffers.
		 * Unsupported backends and exhausted pools retain temporary-memory uploads. */
		CPUWriteDiscard = 1 << 25,

		// Helper bit-masks
		AnyDynamic = (Dynamic | Volatile),
	};
	ENUM_CLASS_FLAGS(EBufferUsageFlags);

	// Identifies the shader stages that can access a binding or push-constant range.
	enum class EShaderStageFlags
	{
		None = 0,
		Vertex = 1 << 0,
		Fragment = 1 << 1,
		Compute = 1 << 2,
		Geometry = 1 << 3,
	};
	ENUM_CLASS_FLAGS(EShaderStageFlags);

	// Defines the CPU access contract requested while locking an RHI resource.
	enum class EResourceLockMode
	{
		ReadOnly,
		WriteOnly,
		WriteOnly_NoOverwrite,
		// Replaces the contents: bytes outside the locked range are undefined.
		WriteOnlyDiscard
	};

} // namespace Durin
